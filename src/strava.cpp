#include "strava.h"

#ifndef NO_STRAVA
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "fit_encoder.h"
#include "ride_format.h"
#include "ride_recorder.h"
#include "strava_ca.h"

namespace strava {
namespace {

const char* OAUTH_TOKEN_URL = "https://www.strava.com/oauth/token";
// Strava moves the API to a new host (available from 2027-01-04, required
// from 2027-06-01). We use the new host once it exists and fall back to the
// other one on connection errors.
const char* API_OLD = "https://www.strava.com/api/v3";
const char* API_NEW = "https://api-v3.strava.com";
constexpr uint32_t NEW_API_FROM = 1799020800UL;  // 2027-01-04T00:00:00Z

const char* NS = "strava";
const char* FIT_TMP = "/strava.fit";
const char* BOUNDARY = "----RetroTrainerBoundary7d9f";

enum JobType : uint8_t { JOB_EXCHANGE = 1, JOB_UPLOAD, JOB_SCAN };
struct Job {
  JobType type;
  char arg[128];
};

QueueHandle_t queue = nullptr;
SemaphoreHandle_t lock = nullptr;

// config/state (guarded by `lock`)
String clientId, clientSecret, refreshToken, accessToken, athlete, lastMessage, busyId;
uint32_t expiresAt = 0, since = 0;
bool autoUpload = true;

struct Lock {
  Lock() { xSemaphoreTake(lock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(lock); }
};

uint32_t nowUnix() {
  time_t t = time(nullptr);
  return t > 1600000000 ? (uint32_t)t : 0;
}

void setMessage(const String& m) {
  Lock l;
  lastMessage = m;
  Serial.printf("[Strava] %s\n", m.c_str());
}

void loadConfig() {
  Preferences p;
  p.begin(NS, false);  // read-write: creates the namespace on first boot
  Lock l;
  clientId = p.getString("cid", "");
  clientSecret = p.getString("sec", "");
  refreshToken = p.getString("rt", "");
  accessToken = p.getString("at", "");
  expiresAt = p.getUInt("exp", 0);
  athlete = p.getString("ath", "");
  autoUpload = p.getBool("auto", true);
  since = p.getUInt("since", 0);
  p.end();
}

void saveTokens(const String& rt, const String& at, uint32_t exp) {
  Preferences p;
  p.begin(NS, false);
  p.putString("rt", rt);
  p.putString("at", at);
  p.putUInt("exp", exp);
  p.end();
  Lock l;
  refreshToken = rt;
  accessToken = at;
  expiresAt = exp;
}

String urlEncode(const String& s) {
  String out;
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    const char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += hex[(c >> 4) & 0xF];
      out += hex[c & 0xF];
    }
  }
  return out;
}

String jsonEscape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    const char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c >= 0x20) o += c;
  }
  return o;
}

void writeRideStatus(const String& id, const String& json) {
  File f = LittleFS.open("/rides/" + id + ".st", "w");
  if (f) {
    f.print(json);
    f.close();
  }
}

// POST to the OAuth token endpoint; fills tokens on success.
bool tokenRequest(const String& body, String& err, JsonDocument* out = nullptr) {
  if (WiFi.status() != WL_CONNECTED) { err = "kein WLAN"; return false; }
  WiFiClientSecure client;
  client.setCACert(STRAVA_ROOT_CA);
  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(client, OAUTH_TOKEN_URL)) { err = "Verbindung fehlgeschlagen"; return false; }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  const int code = http.POST(body);
  const String resp = http.getString();
  http.end();
  if (code <= 0) { err = String("Netzwerkfehler ") + code; return false; }
  JsonDocument doc;
  if (deserializeJson(doc, resp)) { err = String("HTTP ") + code; return false; }
  if (code != 200) {
    err = String("HTTP ") + code + ": " + (doc["message"] | "Fehler");
    return false;
  }
  const char* rt = doc["refresh_token"] | "";
  const char* at = doc["access_token"] | "";
  if (!*rt || !*at) { err = "keine Tokens erhalten"; return false; }
  saveTokens(rt, at, doc["expires_at"] | 0);
  if (out) *out = doc;
  return true;
}

bool ensureToken(bool force, String& err) {
  String cid, sec, rt, at;
  uint32_t exp;
  {
    Lock l;
    cid = clientId; sec = clientSecret; rt = refreshToken; at = accessToken; exp = expiresAt;
  }
  if (rt.isEmpty()) { err = "nicht mit Strava verbunden"; return false; }
  const uint32_t now = nowUnix();
  if (!force && !at.isEmpty() && now && exp > now + 600) return true;
  const String body = "client_id=" + urlEncode(cid) + "&client_secret=" + urlEncode(sec) +
                      "&grant_type=refresh_token&refresh_token=" + urlEncode(rt);
  return tokenRequest(body, err);
}

void doExchange(const String& code) {
  String cid, sec;
  {
    Lock l;
    cid = clientId; sec = clientSecret;
  }
  if (cid.isEmpty() || sec.isEmpty()) { setMessage("Client-ID/Secret fehlt"); return; }
  const String body = "client_id=" + urlEncode(cid) + "&client_secret=" + urlEncode(sec) + "&code=" +
                      urlEncode(code) + "&grant_type=authorization_code";
  String err;
  JsonDocument doc;
  if (!tokenRequest(body, err, &doc)) { setMessage("Verbinden fehlgeschlagen: " + err); return; }

  String name = String((const char*)(doc["athlete"]["firstname"] | "")) + " " +
                String((const char*)(doc["athlete"]["lastname"] | ""));
  name.trim();
  // Only rides from now on are uploaded automatically.
  uint32_t s = nowUnix();
  Preferences p;
  p.begin(NS, false);
  p.putString("ath", name);
  if (s) p.putUInt("since", s);
  p.end();
  {
    Lock l;
    athlete = name;
    if (s) since = s;
  }
  setMessage("Verbunden als " + name);
}

// ---- ride file as FIT source / sink on LittleFS
class FileRide : public fit::RideSource {
 public:
  explicit FileRide(File& f) : f_(f) {
    ok_ = f_.read(reinterpret_cast<uint8_t*>(&h_), sizeof(h_)) == sizeof(h_) && !memcmp(h_.magic, "RTR1", 4);
    n_ = ok_ ? (f_.size() - sizeof(h_)) / sizeof(RideSample) : 0;
  }
  bool ok() const { return ok_; }
  const RideFileHeader& header() const override { return h_; }
  size_t count() const override { return n_; }
  bool sample(size_t i, RideSample& out) override {
    const size_t pos = sizeof(h_) + i * sizeof(RideSample);
    if (f_.position() != pos && !f_.seek(pos)) return false;
    return f_.read(reinterpret_cast<uint8_t*>(&out), sizeof(out)) == sizeof(out);
  }

 private:
  File& f_;
  RideFileHeader h_{};
  size_t n_ = 0;
  bool ok_ = false;
};

class FileSink : public fit::ByteSink {
 public:
  explicit FileSink(File& f) : f_(f) {}
  bool write(const uint8_t* d, size_t n) override { return f_.write(d, n) == n; }

 private:
  File& f_;
};

// Multipart body = preamble + FIT file + epilogue, streamed to HTTPClient.
class MultipartStream : public Stream {
 public:
  MultipartStream(const String& pre, File& file, const String& post) : pre_(pre), file_(file), post_(post) {}
  size_t total() const { return pre_.length() + file_.size() + post_.length(); }
  int available() override {
    return (int)(pre_.length() - preIdx_ + file_.available() + post_.length() - postIdx_);
  }
  int read() override {
    if (preIdx_ < pre_.length()) return (uint8_t)pre_[preIdx_++];
    if (file_.available()) return file_.read();
    if (postIdx_ < post_.length()) return (uint8_t)post_[postIdx_++];
    return -1;
  }
  int peek() override {
    if (preIdx_ < pre_.length()) return (uint8_t)pre_[preIdx_];
    if (file_.available()) return file_.peek();
    if (postIdx_ < post_.length()) return (uint8_t)post_[postIdx_];
    return -1;
  }
  size_t write(uint8_t) override { return 0; }

 private:
  String pre_;
  File& file_;
  String post_;
  size_t preIdx_ = 0, postIdx_ = 0;
};

enum class Result { Ok, Duplicate, Failed, Retry };

String apiBase(bool alternate) {
  const bool preferNew = nowUnix() >= NEW_API_FROM;
  return String((preferNew != alternate) ? API_NEW : API_OLD);
}

int postUpload(const String& base, const String& token, const RideFileHeader& h, const String& id, String& resp) {
  File fit = LittleFS.open(FIT_TMP, "r");
  if (!fit) return -100;
  String name = String(h.name).length() ? String(h.name) : String("Retro Trainer");
  auto field = [](const char* k, const String& v) {
    return String("--") + BOUNDARY + "\r\nContent-Disposition: form-data; name=\"" + k + "\"\r\n\r\n" + v + "\r\n";
  };
  String pre = field("data_type", "fit") + field("sport_type", "VirtualRide") + field("trainer", "1") +
               field("name", name) + field("description", "ESP32 Retro Trainer") +
               field("external_id", "retro-trainer-" + id + ".fit");
  pre += String("--") + BOUNDARY + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + id +
         ".fit\"\r\nContent-Type: application/octet-stream\r\n\r\n";
  const String post = String("\r\n--") + BOUNDARY + "--\r\n";
  MultipartStream body(pre, fit, post);

  WiFiClientSecure client;
  client.setCACert(STRAVA_ROOT_CA);
  HTTPClient http;
  http.setTimeout(30000);
  int code = -101;
  if (http.begin(client, base + "/uploads")) {
    http.addHeader("Authorization", "Bearer " + token);
    http.addHeader("Content-Type", String("multipart/form-data; boundary=") + BOUNDARY);
    code = http.sendRequest("POST", &body, body.total());
    resp = http.getString();
    http.end();
  }
  fit.close();
  return code;
}

int getJson(const String& url, const String& token, JsonDocument& doc) {
  WiFiClientSecure client;
  client.setCACert(STRAVA_ROOT_CA);
  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(client, url)) return -101;
  http.addHeader("Authorization", "Bearer " + token);
  const int code = http.GET();
  const String resp = http.getString();
  http.end();
  if (code > 0) deserializeJson(doc, resp);
  return code;
}

Result doUpload(const String& id, String& msg) {
  if (WiFi.status() != WL_CONNECTED) { msg = "kein WLAN"; return Result::Retry; }
  if (recorder.active() && recorder.id() == id) { msg = "Fahrt läuft noch"; return Result::Retry; }

  // 1) FIT file
  RideFileHeader header{};
  {
    File ride = LittleFS.open("/rides/" + id + ".bin", "r");
    if (!ride) { msg = "Fahrt nicht gefunden"; return Result::Failed; }
    FileRide src(ride);
    if (!src.ok() || src.count() == 0) { ride.close(); msg = "Aufzeichnung ungültig"; return Result::Failed; }
    header = src.header();
    File out = LittleFS.open(FIT_TMP, "w");
    if (!out) { ride.close(); msg = "Speicher voll"; return Result::Retry; }
    FileSink sink(out);
    const size_t n = fit::encode(src, sink, nowUnix() ? nowUnix() : 1700000000UL);
    out.close();
    ride.close();
    if (!n) { msg = "FIT-Erzeugung fehlgeschlagen"; return Result::Failed; }
  }
  header.name[sizeof(header.name) - 1] = 0;

  // 2) token
  String err;
  if (!ensureToken(false, err)) { msg = err; return Result::Retry; }

  // 3) upload (retry once with a fresh token / the other API host)
  String token, resp;
  { Lock l; token = accessToken; }
  String base = apiBase(false);
  int code = postUpload(base, token, header, id, resp);
  if (code < 0) {
    base = apiBase(true);
    code = postUpload(base, token, header, id, resp);
  }
  if (code == 401) {
    if (!ensureToken(true, err)) { msg = err; return Result::Retry; }
    { Lock l; token = accessToken; }
    code = postUpload(base, token, header, id, resp);
  }
  LittleFS.remove(FIT_TMP);
  if (code < 0 || code >= 500 || code == 429) { msg = String("Strava nicht erreichbar (") + code + ")"; return Result::Retry; }

  JsonDocument doc;
  deserializeJson(doc, resp);
  if (code != 201) {
    msg = String("HTTP ") + code + ": " + (doc["message"] | (doc["error"] | "Fehler"));
    return code == 401 || code == 403 ? Result::Retry : Result::Failed;
  }
  const String uploadId = doc["id_str"] | "";
  if (uploadId.isEmpty()) { msg = "keine Upload-ID"; return Result::Failed; }

  // 4) wait for Strava to process the file
  for (int i = 0; i < 20; i++) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    JsonDocument st;
    const int c = getJson(base + "/uploads/" + uploadId, token, st);
    if (c != 200) continue;
    const char* e = st["error"] | "";
    if (*e) {
      msg = e;
      String low = msg;
      low.toLowerCase();
      return low.indexOf("duplicate") >= 0 ? Result::Duplicate : Result::Failed;
    }
    if (!st["activity_id"].isNull()) {
      char idbuf[24];
      snprintf(idbuf, sizeof(idbuf), "%llu", (unsigned long long)st["activity_id"].as<uint64_t>());
      msg = idbuf;
      return Result::Ok;
    }
  }
  msg = "";
  return Result::Ok;  // accepted, still processing
}

void handleUpload(const String& id) {
  { Lock l; busyId = id; }
  String msg;
  const Result r = doUpload(id, msg);
  { Lock l; busyId = ""; }
  switch (r) {
    case Result::Ok:
      writeRideStatus(id, "{\"s\":\"ok\",\"a\":\"" + msg + "\"}");
      setMessage("Letzte Fahrt hochgeladen");
      break;
    case Result::Duplicate:
      writeRideStatus(id, "{\"s\":\"dup\"}");
      setMessage("Fahrt war schon auf Strava");
      break;
    case Result::Failed:
      writeRideStatus(id, "{\"s\":\"err\",\"m\":\"" + jsonEscape(msg.substring(0, 120)) + "\"}");
      setMessage("Upload fehlgeschlagen: " + msg);
      break;
    case Result::Retry:
      setMessage("Upload später: " + msg);
      break;
  }
}

// Queue all rides that should be uploaded automatically but aren't yet.
void scanPending() {
  uint32_t s;
  bool on;
  {
    Lock l;
    s = since;
    on = autoUpload && !refreshToken.isEmpty();
  }
  if (!on || WiFi.status() != WL_CONNECTED) return;
  File dir = LittleFS.open("/rides");
  if (!dir || !dir.isDirectory()) return;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    if (!n.endsWith(".bin")) continue;
    const String id = n.substring(0, n.length() - 4);
    if (LittleFS.exists("/rides/" + id + ".st")) continue;
    RideFileHeader h;
    if (f.read(reinterpret_cast<uint8_t*>(&h), sizeof(h)) != sizeof(h)) continue;
    if (!h.startUnix || h.startUnix < s) continue;
    if (recorder.active() && recorder.id() == id) continue;
    Job j{JOB_UPLOAD, {0}};
    strlcpy(j.arg, id.c_str(), sizeof(j.arg));
    xQueueSend(queue, &j, 0);
  }
}

void worker(void*) {
  uint32_t lastScan = 0;
  for (;;) {
    Job j;
    if (xQueueReceive(queue, &j, pdMS_TO_TICKS(30000)) == pdTRUE) {
      if (j.type == JOB_EXCHANGE) doExchange(String(j.arg));
      else if (j.type == JOB_UPLOAD) handleUpload(String(j.arg));
      else if (j.type == JOB_SCAN) scanPending();
    }
    // retry pending uploads every 10 minutes (e.g. after Wi-Fi was down)
    if (millis() - lastScan > 600000UL) {
      lastScan = millis();
      scanPending();
    }
  }
}

}  // namespace

void begin() {
  lock = xSemaphoreCreateMutex();
  queue = xQueueCreate(12, sizeof(Job));
  loadConfig();
  xTaskCreatePinnedToCore(worker, "strava", 16384, nullptr, 1, nullptr, 0);
}

void onRideSaved(const String&, uint32_t) {
  if (!queue) return;
  Job j{JOB_SCAN, {0}};
  xQueueSend(queue, &j, 0);
}

void requestUpload(const String& rideId) {
  if (!queue) return;
  Job j{JOB_UPLOAD, {0}};
  strlcpy(j.arg, rideId.c_str(), sizeof(j.arg));
  xQueueSend(queue, &j, 0);
}

void requestExchange(const String& code) {
  Job j{JOB_EXCHANGE, {0}};
  strlcpy(j.arg, code.c_str(), sizeof(j.arg));
  xQueueSend(queue, &j, 0);
  setMessage("Verbinde ...");
}

bool setConfig(const String& cid, const String& secret, bool autoUp) {
  Preferences p;
  p.begin(NS, false);
  Lock l;
  if (cid != clientId) {
    // another app -> old tokens are useless
    refreshToken = accessToken = athlete = "";
    expiresAt = 0;
    p.putString("rt", "");
    p.putString("at", "");
    p.putString("ath", "");
  }
  clientId = cid;
  if (!secret.isEmpty()) clientSecret = secret;
  autoUpload = autoUp;
  p.putString("cid", clientId);
  p.putString("sec", clientSecret);
  p.putBool("auto", autoUpload);
  p.end();
  return true;
}

void disconnect() {
  Preferences p;
  p.begin(NS, false);
  p.putString("rt", "");
  p.putString("at", "");
  p.putString("ath", "");
  p.putUInt("exp", 0);
  p.end();
  Lock l;
  refreshToken = accessToken = athlete = "";
  expiresAt = 0;
  lastMessage = "Getrennt";
}

String statusJson() {
  Lock l;
  return String("{\"avail\":1,\"cfg\":") + (!clientId.isEmpty() && !clientSecret.isEmpty() ? 1 : 0) +
         ",\"con\":" + (refreshToken.isEmpty() ? 0 : 1) + ",\"cid\":\"" + jsonEscape(clientId) + "\",\"ath\":\"" +
         jsonEscape(athlete) + "\",\"auto\":" + (autoUpload ? 1 : 0) + ",\"busy\":\"" + busyId + "\",\"msg\":\"" +
         jsonEscape(lastMessage) + "\"}";
}

String rideStatusJson(const String& rideId) {
  File f = LittleFS.open("/rides/" + rideId + ".st", "r");
  if (!f) return "";
  String s = f.readString();
  f.close();
  return s;
}

}  // namespace strava

#else  // NO_STRAVA: small boards without room for TLS

namespace strava {
void begin() {}
void onRideSaved(const String&, uint32_t) {}
void requestUpload(const String&) {}
void requestExchange(const String&) {}
bool setConfig(const String&, const String&, bool) { return false; }
void disconnect() {}
String statusJson() { return "{\"avail\":0}"; }
String rideStatusJson(const String&) { return ""; }
}  // namespace strava

#endif
