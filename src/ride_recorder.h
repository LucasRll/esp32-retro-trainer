#pragma once
#include <Arduino.h>

// Records a ride as 1 Hz samples to LittleFS (/rides/<id>.bin).
// The web app converts these files to FIT for Strava, Garmin Connect, etc.
//
// File layout (little endian):
//   RideFileHeader (64 bytes)
//   RideSample * n (24 bytes each)

struct __attribute__((packed)) RideFileHeader {
  char magic[4];       // "RTR1"
  uint8_t version;     // 1
  uint8_t mode;        // 1 free, 2 route, 3 workout
  uint8_t hasGps;      // samples contain real coordinates
  uint8_t reserved0;
  uint32_t startUnix;  // UTC seconds of the ride start (0 = unknown)
  char name[48];
  uint8_t reserved[4];
};
static_assert(sizeof(RideFileHeader) == 64, "header size");

struct __attribute__((packed)) RideSample {
  uint32_t t;          // seconds since start (wall clock, pauses leave gaps)
  int32_t lat;         // semicircles, 0x7FFFFFFF = none
  int32_t lon;         // semicircles, 0x7FFFFFFF = none
  uint32_t distCm;     // total distance
  uint16_t power;      // W
  uint16_t speedMmS;   // mm/s
  int16_t altDm;       // altitude in decimetres
  uint8_t cadence;     // rpm
  uint8_t heartRate;   // bpm, 0 = none
};
static_assert(sizeof(RideSample) == 24, "sample size");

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
  RideSample buf_[32];
  size_t count_ = 0;
};

extern RideRecorder recorder;
