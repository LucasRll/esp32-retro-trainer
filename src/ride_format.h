#pragma once
#include <stdint.h>

// Binary format of a recorded ride (/rides/<id>.bin), little endian:
//   RideFileHeader (64 bytes)
//   RideSample * n (24 bytes each, 1 Hz)
// Shared by the recorder, the FIT encoder and the web app (web/js/fit.js).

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
