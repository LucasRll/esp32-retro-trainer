#include "wifi_setup.h"
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include "settings.h"

namespace wifi_setup {

static const char* AP_SSID = "Trainer-Setup";
static DNSServer dns;
static bool g_ap = false;
static uint32_t g_lostSinceMs = 0;
static volatile uint8_t g_lastReason = 0;
static String g_diag;      // human readable reason of the last failed connect
static int g_diagCode = 0;

// Disconnect reasons (esp_wifi_types.h) -> hint for the user.
static String reasonText(uint8_t r) {
  switch (r) {
    case WIFI_REASON_NO_AP_FOUND:
      return "Netz nicht gefunden - nur 5 GHz aktiv, Name falsch oder zu weit weg?";
    case WIFI_REASON_AUTH_FAIL:
      return "Anmeldung abgelehnt - Passwort falsch oder Router auf \"nur WPA3\"?";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
      return "Passwort falsch";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_TOOMANY:
    case WIFI_REASON_NOT_AUTHED:
    case WIFI_REASON_NOT_ASSOCED:
      return "Router lehnt das Geraet ab - \"neue WLAN-Geraete zulassen\" pruefen";
    case WIFI_REASON_BEACON_TIMEOUT:
      return "Signal zu schwach";
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_EXPIRE:
      return "Router antwortet nicht (Zeitueberschreitung)";
    case 0:
      return "Zeitueberschreitung beim Verbinden";
    default:
      return String("Verbindungsfehler (Code ") + r + ")";
  }
}

static const char* authName(wifi_auth_mode_t a) {
  switch (a) {
    case WIFI_AUTH_OPEN: return "offen";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
    case WIFI_AUTH_WPA3_PSK: return "nur WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    default: return "?";
  }
}

// After a failed connect: is the network visible at all (2.4 GHz)?
static void diagnose() {
  g_diagCode = g_lastReason;
  g_diag = reasonText(g_lastReason);
  const int n = WiFi.scanNetworks(false, true);
  int best = -1;
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i) == settings.wifiSsid && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) best = i;
  }
  if (best < 0) {
    if (g_lastReason != WIFI_REASON_NO_AP_FOUND)
      g_diag += " · Netz beim Suchen nicht gefunden (nur 5 GHz? Name pruefen)";
  } else {
    const int rssi = WiFi.RSSI(best);
    g_diag += String(" · Netz gefunden: Kanal ") + WiFi.channel(best) + ", " + rssi + " dBm" +
              (rssi < -80 ? " (schwach)" : "") + ", " + authName(WiFi.encryptionType(best));
    if (WiFi.encryptionType(best) == WIFI_AUTH_WPA2_ENTERPRISE) g_diag += " - Enterprise wird nicht unterstuetzt";
  }
  WiFi.scanDelete();
  Serial.printf("[WiFi] diagnosis: %s\n", g_diag.c_str());
}

static void startAp() {
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  g_ap = true;
  Serial.printf("[WiFi] hotspot \"%s\" at %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

static void startMdns() {
  if (MDNS.begin(settings.hostname.c_str())) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("[WiFi] http://%s.local\n", settings.hostname.c_str());
  }
}

void begin() {
  WiFi.persistent(false);
  WiFi.setHostname(settings.hostname.c_str());
  if (settings.wifiSsid.isEmpty()) {
    startAp();
    startMdns();
    return;
  }
  WiFi.onEvent(
      [](WiFiEvent_t, WiFiEventInfo_t info) {
        g_lastReason = info.wifi_sta_disconnected.reason;
        Serial.printf("[WiFi] disconnected, reason %u\n", g_lastReason);
      },
      ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifiSsid.c_str(), settings.wifiPass.c_str());
  Serial.printf("[WiFi] connecting to %s", settings.wifiSsid.c_str());
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(250);
    Serial.print('.');
    // a wrong password won't get better by waiting
    if (g_lastReason == WIFI_REASON_AUTH_FAIL && millis() - start > 8000) break;
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    // Keep modem sleep ON: ESP-IDF aborts when Bluetooth is started while
    // Wi-Fi power save is disabled (Wi-Fi/BLE coexistence needs it).
    configTime(0, 0, "pool.ntp.org", "time.google.com");  // UTC for ride recordings
    Serial.printf("[WiFi] connected, IP %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("[WiFi] failed, starting hotspot");
    // Stop retrying in the background: the constant channel scanning would
    // make the setup hotspot unstable. "Retry" in the web app reboots.
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    diagnose();
    startAp();
  }
  startMdns();
}

void loop() {
  if (g_ap) {
    dns.processNextRequest();
    return;
  }
  // If the home network is gone for 60 s, open the hotspot as a fallback
  // (station mode keeps retrying in the background).
  if (WiFi.status() != WL_CONNECTED) {
    if (!g_lostSinceMs) g_lostSinceMs = millis();
    if (millis() - g_lostSinceMs > 60000) startAp();
  } else {
    g_lostSinceMs = 0;
  }
}

bool apMode() { return g_ap; }

String lastError() { return g_diag; }
int lastErrorCode() { return g_diagCode; }

String ip() {
  if (WiFi.status() == WL_CONNECTED) return WiFi.localIP().toString();
  return WiFi.softAPIP().toString();
}

}  // namespace wifi_setup
