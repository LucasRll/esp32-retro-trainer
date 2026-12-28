#include "web_server.h"
#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include "commands.h"
#include "ride_recorder.h"
#include "strava.h"
#include "ftms_client.h"
#include "settings.h"
#include "web_assets.h"
#include "wifi_setup.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

namespace web {

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");

static SemaphoreHandle_t g_statusLock = nullptr;
static String g_status = "{}";

static File g_upload;
static bool g_uploadOk = false;
static String g_uploadId;

static String cachedStatus() {
  xSemaphoreTake(g_statusLock, portMAX_DELAY);
  String s = g_status;
  xSemaphoreGive(g_statusLock);
  return s;
}

static bool validId(const String& id) {
  if (id.isEmpty() || id.length() > 40) return false;
  for (size_t i = 0; i < id.length(); i++) {
    char c = id[i];
    if (!isalnum((unsigned char)c) && c != '-' && c != '_') return false;
  }
  return true;
}

static void sendJson(AsyncWebServerRequest* req, const JsonDocument& doc, int code = 200) {
  String out;
  serializeJson(doc, out);
  req->send(code, "application/json", out);
}

static void sendOk(AsyncWebServerRequest* req) { req->send(200, "application/json", "{\"ok\":true}"); }

static void sendError(AsyncWebServerRequest* req, int code, const char* msg) {
  JsonDocument d;
  d["ok"] = false;
  d["error"] = msg;
  sendJson(req, d, code);
}

// ---------- WebSocket: live commands while riding ----------
static void handleWsMessage(const char* text, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, text, len)) return;
  const char* c = doc["c"] | "";
  if (!strcmp(c, "shift")) postCommand(CmdType::Shift, doc["d"] | 1);
  else if (!strcmp(c, "gear")) postCommand(CmdType::SetGear, doc["v"] | 12);
  else if (!strcmp(c, "grade")) postCommand(CmdType::FreeGrade, 0, doc["d"] | 0.0f);
  else if (!strcmp(c, "bias")) postCommand(CmdType::Bias, doc["d"] | 1);
  else if (!strcmp(c, "pause")) postCommand(CmdType::Pause);
  else if (!strcmp(c, "stop")) postCommand(CmdType::Stop);
}

static void onWsEvent(AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType type, void* arg,
                      uint8_t* data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    client->text(cachedStatus());
  } else if (type == WS_EVT_DATA) {
    AwsFrameInfo* info = static_cast<AwsFrameInfo*>(arg);
    if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
      handleWsMessage(reinterpret_cast<const char*>(data), len);
    }
  }
}

// ---------- Routes stored on LittleFS (/routes/<id>.json) ----------
static void listRoutes(AsyncWebServerRequest* req) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  JsonDocument filter;
  filter["name"] = true;
  filter["len"] = true;
  filter["asc"] = true;
  filter["src"] = true;
  File dir = LittleFS.open("/routes");
  if (dir && dir.isDirectory()) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      String fname = f.name();
      if (!fname.endsWith(".json")) continue;
      JsonDocument meta;
      if (deserializeJson(meta, f, DeserializationOption::Filter(filter))) continue;
      JsonObject o = arr.add<JsonObject>();
      o["id"] = fname.substring(fname.lastIndexOf('/') + 1, fname.length() - 5);
      o["name"] = meta["name"] | "Route";
      o["len"] = meta["len"] | 0;
      o["asc"] = meta["asc"] | 0;
      o["src"] = meta["src"] | "";
    }
  }
  sendJson(req, doc);
}

static void onRouteUploadBody(AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
  if (index == 0) {
    g_uploadOk = false;
    g_uploadId = req->hasParam("id") ? req->getParam("id")->value() : "";
    if (!validId(g_uploadId) || total > 300000) return;
    if (g_upload) g_upload.close();
    g_upload = LittleFS.open("/routes/.upload.tmp", "w");
    g_uploadOk = (bool)g_upload;
  }
  if (!g_uploadOk) return;
  if (g_upload.write(data, len) != len) {
    g_uploadOk = false;
    g_upload.close();
    return;
  }
  if (index + len == total) {
    g_upload.close();
    const String path = "/routes/" + g_uploadId + ".json";
    LittleFS.remove(path);
    g_uploadOk = LittleFS.rename("/routes/.upload.tmp", path);
  }
}

// ---------- Recorded rides (/rides/<id>.bin) ----------
static void listRides(AsyncWebServerRequest* req) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  File dir = LittleFS.open("/rides");
  if (dir && dir.isDirectory()) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      String fname = f.name();
      fname = fname.substring(fname.lastIndexOf('/') + 1);
      if (!fname.endsWith(".bin")) continue;
      RideFileHeader h;
      const size_t size = f.size();
      if (size < sizeof(h) || f.read(reinterpret_cast<uint8_t*>(&h), sizeof(h)) != sizeof(h)) continue;
      if (memcmp(h.magic, "RTR1", 4) != 0) continue;
      const size_t samples = (size - sizeof(h)) / sizeof(RideSample);
      RideSample last;
      memset(&last, 0, sizeof(last));
      if (samples > 0) {
        f.seek(sizeof(h) + (samples - 1) * sizeof(RideSample));
        f.read(reinterpret_cast<uint8_t*>(&last), sizeof(last));
      }
      h.name[sizeof(h.name) - 1] = 0;
      JsonObject o = arr.add<JsonObject>();
      o["id"] = fname.substring(0, fname.length() - 4);
      o["name"] = (const char*)h.name;
      o["mode"] = h.mode;
      o["gps"] = h.hasGps;
      o["start"] = h.startUnix;
      o["dur"] = last.t;
      o["dist"] = last.distCm / 100;
      o["n"] = samples;
      o["size"] = size;
      const String st = strava::rideStatusJson(o["id"].as<String>());
      if (st.length()) {
        JsonDocument sd;
        if (!deserializeJson(sd, st)) o["strava"] = sd;
      }
    }
  }
  sendJson(req, doc);
}

// ---------- Settings ----------
static void getSettings(AsyncWebServerRequest* req) {
  JsonDocument d;
  d["riderKg"] = settings.riderKg;
  d["bikeKg"] = settings.bikeKg;
  d["ftp"] = settings.ftp;
  d["wheelMm"] = settings.wheelMm;
  d["difficulty"] = settings.difficulty;
  d["startGear"] = settings.startGear;
  d["cda"] = settings.cda;
  d["crr"] = settings.crr;
  d["trainerName"] = settings.trainerName;
  d["trainerAddr"] = settings.trainerAddr;
  d["hostname"] = settings.hostname;
  sendJson(req, d);
}

static void postSettings(AsyncWebServerRequest* req, JsonVariant& json) {
  JsonObject o = json.as<JsonObject>();
  if (o.isNull()) { sendError(req, 400, "json object expected"); return; }
  Settings s = settings;
  s.riderKg = constrain(o["riderKg"] | s.riderKg, 30.0f, 200.0f);
  s.bikeKg = constrain(o["bikeKg"] | s.bikeKg, 3.0f, 40.0f);
  s.ftp = constrain((int)(o["ftp"] | (int)s.ftp), 50, 600);
  s.wheelMm = constrain((int)(o["wheelMm"] | (int)s.wheelMm), 1000, 2500);
  s.difficulty = constrain((int)(o["difficulty"] | (int)s.difficulty), 0, 100);
  s.startGear = constrain((int)(o["startGear"] | (int)s.startGear), 1, 24);
  s.cda = constrain(o["cda"] | s.cda, 0.15f, 0.6f);
  s.crr = constrain(o["crr"] | s.crr, 0.001f, 0.02f);
  // Settings are copied over in the main loop (see ReloadSettings) to avoid
  // races; here we only persist them.
  s.save();
  postCommand(CmdType::ReloadSettings);
  sendOk(req);
}

// ---------- Wi-Fi setup ----------
static void wifiScan(AsyncWebServerRequest* req) {
  JsonDocument d;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    WiFi.scanNetworks(true);
    d["scanning"] = true;
  } else if (n == WIFI_SCAN_RUNNING) {
    d["scanning"] = true;
  } else {
    JsonArray arr = d["networks"].to<JsonArray>();
    for (int i = 0; i < n; i++) {
      JsonObject o = arr.add<JsonObject>();
      o["ssid"] = WiFi.SSID(i);
      o["rssi"] = WiFi.RSSI(i);
      o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
    d["scanning"] = false;
  }
  sendJson(req, d);
}

static void postWifi(AsyncWebServerRequest* req, JsonVariant& json) {
  const char* ssid = json["ssid"] | "";
  const char* pass = json["pass"] | "";
  if (!*ssid) { sendError(req, 400, "ssid missing"); return; }
  const size_t pl = strlen(pass);
  if (pl > 0 && (pl < 8 || pl > 63)) { sendError(req, 400, "password must have 8-63 characters"); return; }
  settings.saveWifi(ssid, pass);
  sendOk(req);
  postCommand(CmdType::Reboot);
}

static void addJsonPost(const char* uri, ArJsonRequestHandlerFunction fn) {
  auto* h = new AsyncCallbackJsonWebHandler(uri, fn);
  h->setMethod(HTTP_POST);
  h->setMaxContentLength(16384);
  server.addHandler(h);
}

void begin() {
  g_statusLock = xSemaphoreCreateMutex();

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  // Embedded web app (gzip).
  for (size_t i = 0; i < WEB_ASSET_COUNT; i++) {
    const WebAsset* a = &WEB_ASSETS[i];
    auto handler = [a](AsyncWebServerRequest* req) {
      AsyncWebServerResponse* r = req->beginResponse(200, a->mime, a->data, a->len);
      r->addHeader("Content-Encoding", "gzip");
      r->addHeader("Cache-Control", "no-cache");
      req->send(r);
    };
    server.on(a->path, HTTP_GET, handler);
    if (!strcmp(a->path, "/index.html")) server.on("/", HTTP_GET, handler);
  }

  server.on("/api/info", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument d;
    d["version"] = FW_VERSION;
    d["ip"] = wifi_setup::ip();
    d["ap"] = wifi_setup::apMode();
    d["host"] = settings.hostname;
    d["ssid"] = settings.wifiSsid;
    d["wifiErr"] = wifi_setup::lastError();
    d["wifiErrCode"] = wifi_setup::lastErrorCode();
    d["rssi"] = WiFi.RSSI();
    d["heap"] = ESP.getFreeHeap();
    d["psram"] = ESP.getPsramSize();
    d["flash"] = ESP.getFlashChipSize();
    d["fsUsed"] = LittleFS.usedBytes();
    d["fsTotal"] = LittleFS.totalBytes();
    sendJson(req, d);
  });

  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", cachedStatus());
  });

  // Settings
  server.on("/api/settings", HTTP_GET, getSettings);
  addJsonPost("/api/settings", postSettings);

  // Trainer
  server.on("/api/trainer/scan", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::TrainerScan);
    sendOk(req);
  });
  server.on("/api/trainer/devices", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument d;
    JsonArray arr = d.to<JsonArray>();
    for (auto& f : trainer.scanResults()) {
      JsonObject o = arr.add<JsonObject>();
      o["name"] = f.name;
      o["address"] = f.address;
      o["rssi"] = f.rssi;
    }
    sendJson(req, d);
  });
  addJsonPost("/api/trainer/connect", [](AsyncWebServerRequest* req, JsonVariant& json) {
    const char* addr = json["address"] | "";
    if (!*addr) { sendError(req, 400, "address missing"); return; }
    postCommand(CmdType::TrainerConnect, 0, 0, addr);
    sendOk(req);
  });
  server.on("/api/trainer/forget", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::TrainerForget);
    sendOk(req);
  });

  // Recorded rides
  server.on("/api/rides", HTTP_GET, listRides);
  server.on("/api/rides", HTTP_DELETE, [](AsyncWebServerRequest* req) {
    String id = req->hasParam("id") ? req->getParam("id")->value() : "";
    if (!validId(id)) { sendError(req, 400, "invalid id"); return; }
    if (recorder.active() && recorder.id() == id) { sendError(req, 409, "ride is being recorded"); return; }
    LittleFS.remove("/rides/" + id + ".bin");
    LittleFS.remove("/rides/" + id + ".st");
    sendOk(req);
  });
  server.serveStatic("/rides/", LittleFS, "/rides/").setCacheControl("no-cache");

  // Strava
  server.on("/api/strava", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", strava::statusJson());
  });
  addJsonPost("/api/strava/config", [](AsyncWebServerRequest* req, JsonVariant& json) {
    const String cid = json["clientId"] | "";
    const String sec = json["clientSecret"] | "";
    if (cid.isEmpty()) { sendError(req, 400, "client id missing"); return; }
    strava::setConfig(cid, sec, json["auto"] | true);
    sendOk(req);
  });
  addJsonPost("/api/strava/code", [](AsyncWebServerRequest* req, JsonVariant& json) {
    // fallback: the user pastes the redirect URL (or just the code)
    String v = json["code"] | "";
    int i = v.indexOf("code=");
    if (i >= 0) {
      v = v.substring(i + 5);
      int e = v.indexOf('&');
      if (e >= 0) v = v.substring(0, e);
    }
    v.trim();
    if (v.isEmpty() || v.length() > 100) { sendError(req, 400, "no code"); return; }
    strava::requestExchange(v);
    sendOk(req);
  });
  server.on("/strava/callback", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (req->hasParam("error") || !req->hasParam("code")) {
      req->redirect("/?strava=denied");
      return;
    }
    const String scope = req->hasParam("scope") ? req->getParam("scope")->value() : "";
    if (scope.indexOf("activity:write") < 0) {
      req->redirect("/?strava=scope");
      return;
    }
    strava::requestExchange(req->getParam("code")->value());
    req->redirect("/?strava=ok");
  });
  server.on("/api/strava/disconnect", HTTP_POST, [](AsyncWebServerRequest* req) {
    strava::disconnect();
    sendOk(req);
  });
  server.on("/api/strava/upload", HTTP_POST, [](AsyncWebServerRequest* req) {
    String id = req->hasParam("id") ? req->getParam("id")->value() : "";
    if (!validId(id)) { sendError(req, 400, "invalid id"); return; }
    LittleFS.remove("/rides/" + id + ".st");
    strava::requestUpload(id);
    sendOk(req);
  });

  // Zwift Click
  server.on("/api/click/pair", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::ClickPair);
    sendOk(req);
  });
  server.on("/api/click/forget", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::ClickForget);
    sendOk(req);
  });

  // Routes
  server.on("/api/routes", HTTP_GET, listRoutes);
  server.on(
      "/api/routes", HTTP_POST,
      [](AsyncWebServerRequest* req) {
        if (g_uploadOk) sendOk(req);
        else sendError(req, 400, "upload failed (id invalid, too large or flash full)");
      },
      nullptr, onRouteUploadBody);
  server.on("/api/routes", HTTP_DELETE, [](AsyncWebServerRequest* req) {
    String id = req->hasParam("id") ? req->getParam("id")->value() : "";
    if (!validId(id)) { sendError(req, 400, "invalid id"); return; }
    LittleFS.remove("/routes/" + id + ".json");
    sendOk(req);
  });
  server.serveStatic("/routes/", LittleFS, "/routes/").setCacheControl("no-cache");
  server.serveStatic("/workout.json", LittleFS, "/workout.json").setCacheControl("no-cache");

  // Ride control
  addJsonPost("/api/ride/start", [](AsyncWebServerRequest* req, JsonVariant& json) {
    const char* type = json["type"] | "";
    const int32_t ts = json["ts"] | 0;  // browser clock, UTC seconds
    if (!strcmp(type, "free")) {
      postCommand(CmdType::StartFree, ts);
    } else if (!strcmp(type, "route")) {
      String id = json["id"] | "";
      if (!validId(id)) { sendError(req, 400, "invalid route id"); return; }
      postCommand(CmdType::StartRoute, ts, 0, id.c_str());
    } else if (!strcmp(type, "workout")) {
      File f = LittleFS.open("/workout.json", "w");
      if (!f) { sendError(req, 500, "cannot store workout"); return; }
      serializeJson(json, f);
      f.close();
      postCommand(CmdType::StartWorkout, ts);
    } else {
      sendError(req, 400, "unknown ride type");
      return;
    }
    sendOk(req);
  });
  server.on("/api/ride/stop", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::Stop);
    sendOk(req);
  });
  server.on("/api/ride/pause", HTTP_POST, [](AsyncWebServerRequest* req) {
    postCommand(CmdType::Pause);
    sendOk(req);
  });

  // Wi-Fi
  server.on("/api/wifi/scan", HTTP_GET, wifiScan);
  addJsonPost("/api/wifi", postWifi);
  server.on("/api/wifi/reset", HTTP_POST, [](AsyncWebServerRequest* req) {
    settings.clearWifi();
    sendOk(req);
    postCommand(CmdType::Reboot);
  });
  server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest* req) {
    sendOk(req);
    postCommand(CmdType::Reboot);
  });

  // Firmware update from the browser (upload firmware.bin).
  server.on(
      "/update", HTTP_POST,
      [](AsyncWebServerRequest* req) {
        const bool ok = !Update.hasError();
        req->send(ok ? 200 : 500, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        if (ok) postCommand(CmdType::Reboot);
      },
      [](AsyncWebServerRequest*, const String&, size_t index, uint8_t* data, size_t len, bool final) {
        if (index == 0) Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
        if (!Update.hasError()) Update.write(data, len);
        if (final) Update.end(true);
      });

  server.onNotFound([](AsyncWebServerRequest* req) {
    // Captive portal: redirect every unknown host/path to the app.
    if (wifi_setup::apMode() && !req->url().startsWith("/api/")) {
      req->redirect("http://" + WiFi.softAPIP().toString() + "/");
      return;
    }
    req->send(404, "text/plain", "not found");
  });

  server.begin();
}

void publishStatus(const String& json) {
  xSemaphoreTake(g_statusLock, portMAX_DELAY);
  g_status = json;
  xSemaphoreGive(g_statusLock);
  if (ws.count() > 0 && ws.availableForWriteAll()) ws.textAll(json);
}

void loop() {
  static uint32_t last = 0;
  if (millis() - last > 2000) {
    last = millis();
    ws.cleanupClients();
  }
}

}  // namespace web
