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
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifiSsid.c_str(), settings.wifiPass.c_str());
  Serial.printf("[WiFi] connecting to %s", settings.wifiSsid.c_str());
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setSleep(false);  // lower latency for the WebSocket
    configTime(0, 0, "pool.ntp.org", "time.google.com");  // UTC for ride recordings
    Serial.printf("[WiFi] connected, IP %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("[WiFi] failed, starting hotspot");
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

String ip() {
  if (WiFi.status() == WL_CONNECTED) return WiFi.localIP().toString();
  return WiFi.softAPIP().toString();
}

}  // namespace wifi_setup
