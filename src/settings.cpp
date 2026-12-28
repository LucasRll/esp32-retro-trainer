#include "settings.h"
#include <Preferences.h>

Settings settings;

static const char* NS = "trainer";

void Settings::load() {
  Preferences p;
  p.begin(NS, false);  // read-write: creates the namespace on first boot
  riderKg = p.getFloat("rider", riderKg);
  bikeKg = p.getFloat("bike", bikeKg);
  ftp = p.getUShort("ftp", ftp);
  wheelMm = p.getUShort("wheel", wheelMm);
  difficulty = p.getUChar("diff", difficulty);
  startGear = p.getUChar("gear", startGear);
  cda = p.getFloat("cda", cda);
  crr = p.getFloat("crr", crr);
  trainerAddr = p.getString("taddr", "");
  trainerName = p.getString("tname", "");
  wifiSsid = p.getString("ssid", "");
  wifiPass = p.getString("pass", "");
  hostname = p.getString("host", hostname);
  clickAddrs = p.getString("clicks", "");
  p.end();
  if (startGear < 1 || startGear > 24) startGear = 12;
}

void Settings::save() {
  Preferences p;
  p.begin(NS, false);
  p.putFloat("rider", riderKg);
  p.putFloat("bike", bikeKg);
  p.putUShort("ftp", ftp);
  p.putUShort("wheel", wheelMm);
  p.putUChar("diff", difficulty);
  p.putUChar("gear", startGear);
  p.putFloat("cda", cda);
  p.putFloat("crr", crr);
  p.putString("host", hostname);
  p.end();
}

void Settings::saveTrainer(const String& addr, const String& name) {
  trainerAddr = addr;
  trainerName = name;
  Preferences p;
  p.begin(NS, false);
  p.putString("taddr", addr);
  p.putString("tname", name);
  p.end();
}

void Settings::saveWifi(const String& ssid, const String& pass) {
  wifiSsid = ssid;
  wifiPass = pass;
  Preferences p;
  p.begin(NS, false);
  p.putString("ssid", ssid);
  p.putString("pass", pass);
  p.end();
}

void Settings::clearWifi() { saveWifi("", ""); }

void Settings::saveClicks(const String& addrs) {
  clickAddrs = addrs;
  Preferences p;
  p.begin(NS, false);
  p.putString("clicks", addrs);
  p.end();
}
