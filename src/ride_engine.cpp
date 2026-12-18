#include "ride_engine.h"
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <math.h>
#include "ftms_client.h"
#include "settings.h"
#include "zwift_click.h"
#include "ride_recorder.h"
#include <time.h>

RideEngine ride;

// 24 virtual gears (chainring/cog ratio), similar spread to Zwift's.
const float GEAR_RATIOS[RideEngine::GEAR_COUNT] = {
    0.75f, 0.87f, 0.99f, 1.11f, 1.23f, 1.38f, 1.53f, 1.68f, 1.86f, 2.04f, 2.22f, 2.40f,
    2.61f, 2.82f, 3.03f, 3.24f, 3.49f, 3.74f, 3.99f, 4.24f, 4.54f, 4.84f, 5.14f, 5.49f};

namespace {
constexpr float G = 9.81f;
constexpr float RHO = 1.2f;       // air density kg/m^3
constexpr float MAX_TARGET = 1500;

void appendEscaped(String& out, const String& s) {
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((uint8_t)c < 0x20) out += ' ';
    else out += c;
  }
}

const char* trainerStateName(TrainerState s) {
  switch (s) {
    case TrainerState::Scanning: return "scan";
    case TrainerState::Connecting: return "conn";
    case TrainerState::Ready: return "ready";
    default: return "idle";
  }
}

const char* modeName(RideMode m) {
  switch (m) {
    case RideMode::Free: return "free";
    case RideMode::Route: return "route";
    case RideMode::Workout: return "workout";
    default: return "idle";
  }
}
}  // namespace

void RideEngine::begin() {
  gear_ = settings.startGear;
  lastTickMs_ = millis();
}

float RideEngine::totalMass() const { return settings.riderKg + settings.bikeKg; }

float RideEngine::resistanceForce(float v, float gradePercent) const {
  const float th = atanf(gradePercent / 100.0f);
  const float m = totalMass();
  return m * G * (sinf(th) + settings.crr * cosf(th)) + 0.5f * RHO * settings.cda * v * v;
}

// Speed on flat road for a given power (used in ERG workouts for distance).
float RideEngine::speedFromPower(float watts) const {
  if (watts <= 1) return 0;
  const float a = 0.5f * RHO * settings.cda;
  const float b = totalMass() * G * settings.crr;
  float v = 8.0f;
  for (int i = 0; i < 12; i++) {  // Newton: a v^3 + b v - P = 0
    const float f = a * v * v * v + b * v - watts;
    const float df = 3 * a * v * v + b;
    v -= f / df;
    if (v < 0.1f) v = 0.1f;
  }
  return v;
}

void RideEngine::resetCounters() {
  paused_ = false;
  finished_ = false;
  speed_ = distance_ = elapsed_ = energyJ_ = ascent_ = 0;
  lastElev_ = NAN;
  grade_ = 0;
  target_ = targetSmooth_ = 0;
  lastSentTarget_ = -1;
  stepIndex_ = 0;
  stepElapsed_ = 0;
  bias_ = 0;
  gear_ = settings.startGear;
  lastTickMs_ = millis();
  recAcc_ = 0;
  virtualElev_ = 0;
}

void RideEngine::startRecording(uint8_t mode, bool hasGps) {
  uint32_t ts = startUnix_;
  if (ts < 1600000000UL) {
    time_t now = time(nullptr);
    ts = now > 1600000000 ? (uint32_t)now : 0;
  }
  startUnix_ = 0;
  String name = mode == 3 ? workoutName_ : (mode == 2 ? route_.name() : String("FREIE FAHRT"));
  recorder.start(name, mode, hasGps, ts);
}

void RideEngine::recordSample(float dt) {
  recAcc_ += dt;
  if (recAcc_ < 1.0f) return;
  recAcc_ -= 1.0f;
  if (recAcc_ > 1.0f) recAcc_ = 0;

  RideSample s;
  s.t = recorder.secondsSinceStart();
  s.lat = s.lon = RideRecorder::NO_POS;
  double lat, lon;
  if (mode_ == RideMode::Route && route_.positionAt(distance_, lat, lon)) {
    s.lat = (int32_t)llround(lat * (2147483648.0 / 180.0));
    s.lon = (int32_t)llround(lon * (2147483648.0 / 180.0));
  }
  s.distCm = (uint32_t)(distance_ * 100.0f);
  s.power = (uint16_t)max<int>(0, power_);
  s.speedMmS = (uint16_t)min(65000.0f, speed_ * 1000.0f);
  float alt = mode_ == RideMode::Route ? route_.elevationAt(distance_) : (mode_ == RideMode::Free ? virtualElev_ : 0);
  s.altDm = (int16_t)constrain(lroundf(alt * 10.0f), -32000L, 32000L);
  s.cadence = (uint8_t)min(255.0f, cadence_);
  s.heartRate = heartRate_;
  recorder.add(s);
}

bool RideEngine::startFree(String&) {
  resetCounters();
  freeGrade_ = 0;
  routeId_ = "";
  route_.clear();
  mode_ = RideMode::Free;
  startRecording(1, false);
  return true;
}

bool RideEngine::startRoute(const String& routeId, String& err) {
  for (size_t i = 0; i < routeId.length(); i++) {
    char c = routeId[i];
    if (!isalnum((unsigned char)c) && c != '-' && c != '_') { err = "invalid route id"; return false; }
  }
  if (!route_.load("/routes/" + routeId + ".json", err)) return false;
  resetCounters();
  routeId_ = routeId;
  mode_ = RideMode::Route;
  startRecording(2, route_.hasGeo());
  return true;
}

bool RideEngine::startWorkout(const String& path, String& err) {
  File f = LittleFS.open(path, "r");
  if (!f) { err = "workout not found"; return false; }
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  if (e) { err = String("invalid workout: ") + e.c_str(); return false; }

  std::vector<WorkoutStep> steps;
  for (JsonVariantConst s : doc["steps"].as<JsonArrayConst>()) {
    // [seconds, fromPct, toPct]  (percent of FTP)
    const int sec = s[0] | 0;
    const float from = (s[1] | 50.0f) / 100.0f;
    const float to = (s[2] | (s[1] | 50.0f)) / 100.0f;
    if (sec > 0) steps.push_back({(uint16_t)min(sec, 65535), from, to});
  }
  if (steps.empty()) { err = "workout has no steps"; return false; }

  resetCounters();
  route_.clear();
  routeId_ = "";
  steps_ = steps;
  workoutName_ = doc["name"] | "Training";
  mode_ = RideMode::Workout;
  startRecording(3, false);
  return true;
}

void RideEngine::stop() {
  recorder.finish();
  mode_ = RideMode::Idle;
  paused_ = false;
  if (trainer.ready() && trainer.supportsPower()) trainer.setTargetPower(0);
}

void RideEngine::togglePause() {
  if (mode_ == RideMode::Idle || finished_) return;
  paused_ = !paused_;
  if (paused_ && trainer.ready() && trainer.supportsPower()) trainer.setTargetPower(0);
  lastSentTarget_ = -1;
}

void RideEngine::shift(int direction) {
  // In ERG workouts the shifters change the intensity instead.
  if (mode_ == RideMode::Workout) adjustBias(direction);
  else setGear(gear_ + (direction > 0 ? 1 : -1));
}

void RideEngine::setGear(int gear) { gear_ = constrain(gear, 1, GEAR_COUNT); }

void RideEngine::adjustFreeGrade(float delta) {
  freeGrade_ = constrain(roundf((freeGrade_ + delta) * 2.0f) / 2.0f, -10.0f, 20.0f);
}

void RideEngine::adjustBias(int direction) { bias_ = constrain(bias_ + (direction > 0 ? 1 : -1), -6, 6); }

void RideEngine::sendTarget(float watts, float dt) {
  target_ = constrain(watts, 0.0f, MAX_TARGET);
  // Low-pass filter so that cadence noise doesn't make the brake jitter.
  const float k = min(1.0f, dt / 0.5f);
  targetSmooth_ += (target_ - targetSmooth_) * k;
  if (!trainer.ready()) return;

  const uint32_t now = millis();
  if (trainer.supportsPower()) {
    const int t = (int)lroundf(targetSmooth_);
    if (lastSentTarget_ < 0 || abs(t - lastSentTarget_) >= 3 || now - lastSendMs_ > 2000) {
      if (trainer.setTargetPower((int16_t)t)) {
        lastSentTarget_ = t;
        lastSendMs_ = now;
      }
    }
  } else if (trainer.supportsSim() && now - lastSendMs_ > 1000) {
    // Fallback for trainers without ERG: plain simulation, no virtual gears.
    trainer.setSimulation(grade_, settings.crr, 0.5f * RHO * settings.cda);
    lastSendMs_ = now;
  }
}

void RideEngine::tick() {
  const uint32_t now = millis();
  float dt = (now - lastTickMs_) / 1000.0f;
  lastTickMs_ = now;
  if (dt <= 0) return;
  if (dt > 1.0f) dt = 1.0f;

  const TrainerData td = trainer.data();
  cadence_ = td.cadence;
  power_ = td.power;
  heartRate_ = td.heartRate;

  if (mode_ == RideMode::Idle || finished_ || paused_) {
    if (paused_ || finished_) speed_ = 0;
    return;
  }

  float target = 0;
  if (mode_ == RideMode::Workout) {
    grade_ = 0;
    speed_ = speedFromPower(power_);
    if (cadence_ > 5) stepElapsed_ += dt;
    while (stepIndex_ < steps_.size() && stepElapsed_ >= steps_[stepIndex_].seconds) {
      stepElapsed_ -= steps_[stepIndex_].seconds;
      stepIndex_++;
    }
    if (stepIndex_ >= steps_.size()) {
      finished_ = true;
      recorder.finish();
      stepIndex_ = steps_.size();
      if (trainer.ready() && trainer.supportsPower()) trainer.setTargetPower(0);
      return;
    }
    const WorkoutStep& s = steps_[stepIndex_];
    const float frac = s.seconds ? stepElapsed_ / s.seconds : 0;
    const float pct = (s.from + (s.to - s.from) * frac) * (1.0f + bias_ * 0.05f);
    target = settings.ftp * pct;
  } else {
    const float realGrade = (mode_ == RideMode::Route) ? route_.gradeAt(distance_) : freeGrade_;
    grade_ = realGrade * settings.difficulty / 100.0f;
    const float m = totalMass();
    const float wheel = settings.wheelMm / 1000.0f;
    const float pedalSpeed = cadence_ / 60.0f * GEAR_RATIOS[gear_ - 1] * wheel;

    if (cadence_ > 5 && pedalSpeed >= speed_ - 0.3f) {
      // Drivetrain engaged: bike speed follows the cranks.
      speed_ = pedalSpeed;
      target = max(0.0f, resistanceForce(speed_, grade_) * speed_);
    } else {
      // Freewheeling: coast with gravity, rolling and air resistance.
      speed_ += -resistanceForce(speed_, grade_) / m * dt;
      if (speed_ < 0) speed_ = 0;
      target = 0;
    }
  }

  distance_ += speed_ * dt;
  if (mode_ == RideMode::Free) virtualElev_ += speed_ * dt * grade_ / 100.0f;
  const bool moving = speed_ > 0.3f || cadence_ > 5;
  if (moving) {
    elapsed_ += dt;
    energyJ_ += power_ * dt;
  }

  if (mode_ == RideMode::Route) {
    if (distance_ >= route_.length()) {
      distance_ = route_.length();
      finished_ = true;
      recordSample(1.0f);
      recorder.finish();
      speed_ = 0;
      if (trainer.ready() && trainer.supportsPower()) trainer.setTargetPower(0);
      return;
    }
    const float e = route_.elevationAt(distance_);
    if (!isnan(lastElev_) && e > lastElev_) ascent_ += e - lastElev_;
    lastElev_ = e;
  }

  sendTarget(target, dt);
  recordSample(dt);
}

String RideEngine::statusJson() {
  const float avgPower = elapsed_ > 1 ? energyJ_ / elapsed_ : 0;
  char buf[200];
  String s;
  s.reserve(640);
  s += "{\"t\":\"st\",\"tr\":{\"s\":\"";
  s += trainerStateName(trainer.state());
  s += "\",\"n\":\"";
  appendEscaped(s, trainer.name());
  snprintf(buf, sizeof(buf), "\",\"pw\":%d,\"sim\":%d},", trainer.supportsPower(), trainer.supportsSim());
  s += buf;
  s += "\"ck\":";
  s += zclick::statusJson();
  s += ",";
  snprintf(buf, sizeof(buf),
           "\"m\":\"%s\",\"pa\":%d,\"fin\":%d,\"el\":%.1f,\"d\":%.1f,\"v\":%.2f,\"p\":%d,\"c\":%.0f,\"hr\":%u,",
           modeName(mode_), paused_, finished_, elapsed_, distance_, speed_ * 3.6f, power_, cadence_, heartRate_);
  s += buf;
  snprintf(buf, sizeof(buf), "\"g\":%d,\"gr\":%.1f,\"tp\":%.0f,\"kj\":%.1f,\"ap\":%.0f,\"asc\":%.0f,\"fg\":%.1f,",
           gear_, grade_, targetSmooth_, energyJ_ / 1000.0f, avgPower, ascent_, freeGrade_);
  s += buf;
  s += "\"rid\":\"";
  s += routeId_;
  s += "\",\"ri\":\"";
  s += recorder.id();
  s += "\",\"rn\":\"";
  appendEscaped(s, mode_ == RideMode::Workout ? workoutName_ : route_.name());
  snprintf(buf, sizeof(buf), "\",\"rl\":%.0f,\"en\":%u,\"err\":\"", route_.length(), errorCount_);
  s += buf;
  appendEscaped(s, lastError_);
  s += "\"";
  if (mode_ == RideMode::Workout) {
    float remaining = 0;
    for (size_t i = stepIndex_; i < steps_.size(); i++) remaining += steps_[i].seconds;
    remaining -= stepElapsed_;
    float stepLeft = stepIndex_ < steps_.size() ? steps_[stepIndex_].seconds - stepElapsed_ : 0;
    snprintf(buf, sizeof(buf), ",\"wi\":%u,\"wc\":%u,\"ws\":%.0f,\"wr\":%.0f,\"wt\":%.0f,\"b\":%d",
             (unsigned)stepIndex_, (unsigned)steps_.size(), stepElapsed_, stepLeft, max(0.0f, remaining),
             bias_ * 5);
    s += buf;
  }
  s += "}";
  return s;
}
