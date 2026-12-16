#pragma once
#include <Arduino.h>
#include <vector>

// Bluetooth LE client for the Fitness Machine Service (FTMS, 0x1826).
// Works with any FTMS smart trainer, e.g. the Van Rysel D500.

struct TrainerData {
  float speedKmh = 0;     // speed reported by the trainer
  float cadence = 0;      // rpm
  int16_t power = 0;      // W
  uint8_t heartRate = 0;  // bpm (if the trainer forwards it)
  uint32_t updatedMs = 0; // millis() of the last notification
};

struct FoundDevice {
  String name;
  String address;  // "aa:bb:cc:dd:ee:ff|type"
  int rssi;
};

enum class TrainerState : uint8_t { Idle = 0, Scanning, Connecting, Ready };

class FtmsClient {
 public:
  // Called once after a successful connection (to persist the address).
  using ConnectedCallback = void (*)(const String& address, const String& name);

  void begin(const String& savedAddress, const String& savedName, ConnectedCallback cb);
  void loop();

  void startScan(uint32_t seconds = 8);
  void requestConnect(const String& address);  // async, handled in loop()
  void forget();                               // disconnect and stop auto-reconnect

  TrainerState state() const { return state_; }
  bool ready() const { return state_ == TrainerState::Ready; }
  bool supportsPower() const { return supportsPower_; }
  bool supportsSim() const { return supportsSim_; }
  const String& name() const { return name_; }
  const String& address() const { return address_; }

  TrainerData data();                       // thread-safe copy
  std::vector<FoundDevice> scanResults();   // thread-safe copy

  bool setTargetPower(int16_t watts);
  bool setSimulation(float gradePercent, float crr, float cwKgPerM, float windMs = 0);

  // Internal (called from BLE callbacks).
  void onDisconnected();

 private:
  bool connectNow(const String& address);
  bool writeControl(const uint8_t* data, size_t len);

  TrainerState state_ = TrainerState::Idle;
  bool supportsPower_ = false;
  bool supportsSim_ = false;
  String name_;
  String address_;
  String wanted_;         // address to auto-(re)connect to
  String savedName_;      // name of the saved trainer
  String pending_;        // address requested from the web UI
  bool autoPickFirst_ = false;
  uint32_t lastAttemptMs_ = 0;
  ConnectedCallback onConnected_ = nullptr;
};

extern FtmsClient trainer;
