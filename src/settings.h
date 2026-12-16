#pragma once
#include <Arduino.h>

// Persistent user settings (stored in NVS via Preferences).
struct Settings {
  float riderKg = 75.0f;      // rider weight
  float bikeKg = 9.0f;        // bike weight
  uint16_t ftp = 200;         // functional threshold power (W)
  uint16_t wheelMm = 2105;    // wheel circumference (700x25c ~ 2105 mm)
  uint8_t difficulty = 100;   // % of the real gradient applied (like "trainer difficulty")
  uint8_t startGear = 12;     // 1..24
  float cda = 0.32f;          // drag area (m^2)
  float crr = 0.004f;         // rolling resistance coefficient
  String trainerAddr;         // "aa:bb:cc:dd:ee:ff|type" of the last used trainer
  String trainerName;
  String wifiSsid;
  String wifiPass;
  String hostname = "trainer";
  String clickAddrs;          // saved Zwift Click controllers "addr|type;addr|type"

  void load();
  void save();
  void saveTrainer(const String& addr, const String& name);
  void saveWifi(const String& ssid, const String& pass);
  void clearWifi();
  void saveClicks(const String& addrs);
};

extern Settings settings;
