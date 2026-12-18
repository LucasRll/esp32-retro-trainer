#include "route_profile.h"
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <math.h>

void RouteProfile::clear() {
  name_ = "";
  dist_.clear();
  elev_.clear();
  xs_.clear();
  ys_.clear();
  length_ = 0;
  hasGeo_ = false;
}

bool RouteProfile::load(const String& path, String& err) {
  clear();
  File f = LittleFS.open(path, "r");
  if (!f) { err = "route not found"; return false; }

  // 1) Metadata via ArduinoJson with a filter (skips the big "pts" array).
  {
    JsonDocument filter;
    filter["name"] = true;
    filter["lat0"] = true;
    filter["lon0"] = true;
    JsonDocument meta;
    DeserializationError e = deserializeJson(meta, f, DeserializationOption::Filter(filter));
    if (e) { err = String("invalid route json: ") + e.c_str(); f.close(); return false; }
    name_ = meta["name"] | "Route";
    if (meta["lat0"].is<double>() && meta["lon0"].is<double>()) {
      lat0_ = meta["lat0"].as<double>();
      lon0_ = meta["lon0"].as<double>();
      hasGeo_ = true;
    }
  }

  // 2) Stream-parse the "pts" array: numbers come in triples x,y,e.
  f.seek(0);
  const char* key = "\"pts\"";
  size_t matched = 0;
  while (f.available()) {
    char c = (char)f.read();
    matched = (c == key[matched]) ? matched + 1 : (c == key[0] ? 1 : 0);
    if (key[matched] == '\0') break;
  }
  if (key[matched] != '\0') { err = "route has no pts"; f.close(); return false; }

  dist_.reserve(1024);
  elev_.reserve(1024);
  xs_.reserve(1024);
  ys_.reserve(1024);
  char num[24];
  size_t nl = 0;
  int depth = 0;
  bool started = false;
  float triple[3];
  int ti = 0;
  float lastX = 0, lastY = 0, total = 0;

  auto flushNumber = [&]() {
    if (nl == 0) return;
    num[nl] = '\0';
    nl = 0;
    triple[ti++] = strtof(num, nullptr);
    if (ti < 3) return;
    ti = 0;
    if (dist_.size() >= MAX_POINTS) return;
    const float x = triple[0], y = triple[1], e = triple[2];
    if (!dist_.empty()) {
      const float step = sqrtf((x - lastX) * (x - lastX) + (y - lastY) * (y - lastY));
      if (step < 0.5f) return;  // drop duplicate points
      total += step;
    }
    lastX = x; lastY = y;
    dist_.push_back(total);
    elev_.push_back(e);
    xs_.push_back(x);
    ys_.push_back(y);
  };

  while (f.available()) {
    char c = (char)f.read();
    if (c == '[') { depth++; started = true; continue; }
    if (c == ']') {
      flushNumber();
      depth--;
      if (started && depth == 0) break;
      continue;
    }
    if ((c >= '0' && c <= '9') || c == '-' || c == '.' || c == 'e' || c == 'E' || c == '+') {
      if (nl < sizeof(num) - 1) num[nl++] = c;
    } else {
      flushNumber();
    }
  }
  f.close();

  if (dist_.size() < 2) { err = "route too short"; clear(); return false; }
  length_ = dist_.back();
  return true;
}

// Index of the segment [i, i+1] that contains distance d, t = position in it.
size_t RouteProfile::segmentAt(float d, float& t) const {
  if (d <= 0) { t = 0; return 0; }
  if (d >= length_) { t = 1; return dist_.size() - 2; }
  size_t lo = 0, hi = dist_.size() - 1;
  while (hi - lo > 1) {
    size_t mid = (lo + hi) / 2;
    if (dist_[mid] <= d) lo = mid; else hi = mid;
  }
  const float span = dist_[hi] - dist_[lo];
  t = span > 0 ? (d - dist_[lo]) / span : 0;
  return lo;
}

float RouteProfile::elevationAt(float d) const {
  if (dist_.size() < 2) return 0;
  float t;
  const size_t i = segmentAt(d, t);
  return elev_[i] + (elev_[i + 1] - elev_[i]) * t;
}

bool RouteProfile::positionAt(float d, double& lat, double& lon) const {
  if (!hasGeo_ || dist_.size() < 2) return false;
  float t;
  const size_t i = segmentAt(d, t);
  const double x = xs_[i] + (xs_[i + 1] - xs_[i]) * t;
  const double y = ys_[i] + (ys_[i + 1] - ys_[i]) * t;
  // inverse of the equirectangular projection used by the web app
  constexpr double R = 6371000.0;
  const double ky = M_PI / 180.0 * R;
  const double kx = cos(lat0_ * M_PI / 180.0) * ky;
  lat = lat0_ + y / ky;
  lon = lon0_ + x / kx;
  return true;
}

float RouteProfile::gradeAt(float d) const {
  if (dist_.size() < 2) return 0;
  constexpr float half = 15.0f;
  float a = d - half, b = d + half;
  if (a < 0) { a = 0; b = 2 * half; }
  if (b > length_) { b = length_; a = max(0.0f, length_ - 2 * half); }
  if (b - a < 1.0f) return 0;
  const float g = (elevationAt(b) - elevationAt(a)) / (b - a) * 100.0f;
  return constrain(g, -30.0f, 30.0f);
}
