#pragma once
#include <Arduino.h>

// Wi-Fi handling:
//  - With saved credentials: join the home network, reachable as http://<hostname>.local
//  - Without credentials (or if joining fails): open hotspot "Trainer-Setup"
//    with a captive portal at http://192.168.4.1 to enter the Wi-Fi data.
//    The full app also works in hotspot mode (no internet then).
namespace wifi_setup {
void begin();
void loop();
bool apMode();
String lastError();   // reason of the last failed connect ("" = none)
int lastErrorCode();
String ip();
}  // namespace wifi_setup
