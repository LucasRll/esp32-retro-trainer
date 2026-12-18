#pragma once
#include <Arduino.h>
#include "ride_format.h"

// Records a ride as 1 Hz samples to LittleFS (/rides/<id>.bin).
// The web app converts these files to FIT for Strava, Garmin Connect, etc.
//
// File layout: see ride_format.h

class RideRecorder {
 public:
  static constexpr int32_t NO_POS = 0x7FFFFFFF;
#ifdef MAX_RIDES
  static constexpr size_t MAX_RIDE_FILES = MAX_RIDES;
#else
  static constexpr size_t MAX_RIDE_FILES = 30;
#endif
  static constexpr size_t MIN_FREE_BYTES = 250 * 1024;

  bool start(const String& name, uint8_t mode, bool hasGps, uint32_t startUnix);
  void add(const RideSample& s);
  void finish();
  bool active() const { return active_; }
  const String& id() const { return id_; }
  uint32_t secondsSinceStart() const { return (millis() - startMs_) / 1000; }

 private:
  void flush();
  void makeRoom();

  bool active_ = false;
  String id_;
  String path_;
  uint32_t startMs_ = 0;
  uint32_t startUnix_ = 0;
  RideSample buf_[32];
  size_t count_ = 0;
};

extern RideRecorder recorder;
