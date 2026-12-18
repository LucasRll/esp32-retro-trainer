#pragma once
#include <Arduino.h>
#include <vector>

// Elevation profile of a route, loaded from a route JSON file on LittleFS.
// File format (written by the web UI, "pts" must be the last key):
//   {"v":1,"name":"...","src":"osm","len":12345,"asc":321,"lat0":52.1,"lon0":11.6,"pts":[[x,y,e],...]}
// x/y are local metres (east/north) relative to lat0/lon0, e is the elevation
// in metres. lat0/lon0 are optional (missing for made-up routes).
class RouteProfile {
 public:
  static constexpr size_t MAX_POINTS = 4000;

  bool load(const String& path, String& err);
  void clear();

  float length() const { return length_; }
  float elevationAt(float distance) const;
  float gradeAt(float distance) const;  // percent, smoothed over ~30 m
  const String& name() const { return name_; }

  // Real-world position (only for routes built from GPS data).
  bool hasGeo() const { return hasGeo_; }
  bool positionAt(float distance, double& lat, double& lon) const;

 private:
  String name_;
  std::vector<float> dist_;
  std::vector<float> elev_;
  std::vector<float> xs_;
  std::vector<float> ys_;
  float length_ = 0;
  bool hasGeo_ = false;
  double lat0_ = 0, lon0_ = 0;

  size_t segmentAt(float d, float& t) const;
};
