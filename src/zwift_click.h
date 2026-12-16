#pragma once
#include <Arduino.h>

class NimBLEAdvertisedDevice;

// Zwift Click (v1 and v2) / Zwift Ride handlebar controllers as shifters.
//
// The controllers speak Zwift's proprietary BLE protocol. This implementation
// uses the unencrypted mode that third-party projects documented by
// reverse engineering: write "RideOn" to the sync RX characteristic, then the
// controller reports its button state on the async characteristic.
//
// Button mapping:
//   Click v1        : "+" = harder, "-" = easier
//   Click v2 / Ride : right shift button(s) and "A" = harder,
//                     left shift button(s) and "Z" = easier, "Y" = pause
// Holding a shift button repeats the shift.
//
// Note: Zwift locks the LEFT Click v2 puck to its own app on recent
// firmware. If it stays silent, the right puck still works ("+" and "A"
// harder, "Z" easier).
namespace zclick {

void begin(const String& savedAddresses);  // "addr|type;addr|type"
void loop();
void startPairing(uint32_t seconds = 12);
void forget();

// Called from the BLE scan callback for every advertisement.
void onAdvertised(NimBLEAdvertisedDevice* dev);

// {"c":connected,"k":known,"p":pairing,"b":battery%}
String statusJson();

}  // namespace zclick
