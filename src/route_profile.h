#pragma once
#include <Arduino.h>
#include <vector>

// Elevation profile of a route, loaded from a route JSON file on LittleFS.
// File format (written by the web UI, "pts" must be the last key):
//   {"v":1,"name":"...","src":"osm","len":12345,"asc":321,"pts":[[x,y,e],...]}
// x/y are local metres (east/north), e is the elevation in metres.
class RouteProfile {
 public:
  static constexpr size_t MAX_POINTS = 4000;

  bool load(const String& path, String& err);
  void clear();

  float length() const { return length_; }
  float elevationAt(float distance) const;
  float gradeAt(float distance) const;  // percent, smoothed over ~30 m
  const String& name() const { return name_; }

 private:
  String name_;
  std::vector<float> dist_;
  std::vector<float> elev_;
  float length_ = 0;
};
