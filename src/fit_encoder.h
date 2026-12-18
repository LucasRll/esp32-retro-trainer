#pragma once
#include <stddef.h>
#include <stdint.h>
#include "ride_format.h"

// Converts a recorded ride into a Garmin FIT activity file.
// Sport "cycling" / sub sport "virtual_activity": Strava lists it as a
// Virtual Ride, with a map when the samples contain GPS positions.
// Same output as web/js/fit.js. Platform independent (unit-tested on the host).

namespace fit {

// Random access to the samples of a ride.
class RideSource {
 public:
  virtual ~RideSource() = default;
  virtual const RideFileHeader& header() const = 0;
  virtual size_t count() const = 0;
  virtual bool sample(size_t index, RideSample& out) = 0;
};

class ByteSink {
 public:
  virtual ~ByteSink() = default;
  virtual bool write(const uint8_t* data, size_t len) = 0;
};

struct Summary {
  uint32_t duration = 0;  // s (wall clock)
  uint32_t moving = 0;    // s (number of samples)
  double distance = 0;    // m
  uint16_t avgPower = 0, maxPower = 0;
  uint8_t avgCad = 0, avgHr = 0, maxHr = 0;
  double ascent = 0;      // m
  double kj = 0;
  double avgSpeed = 0, maxSpeed = 0;  // m/s
};

Summary summarize(RideSource& src);

// fallbackStart: unix time used when the ride has no start time.
// Returns the number of bytes written, 0 on error.
size_t encode(RideSource& src, ByteSink& out, uint32_t fallbackStart);

}  // namespace fit
