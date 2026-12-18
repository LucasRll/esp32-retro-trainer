#pragma once
#include <Arduino.h>
#include <vector>
#include "route_profile.h"

// Virtual shifting + ride simulation.
//
// How virtual shifting works here: the D500 runs in ERG mode (FTMS
// "Set Target Power"). Every tick we compute the virtual bike speed from the
// cadence and the selected virtual gear, then the power a real rider would
// need at that speed on the current gradient (rolling + climbing + air
// resistance). That power is sent to the trainer as the target, so a higher
// gear or a steeper road feels heavier - just like real gears.

enum class RideMode : uint8_t { Idle = 0, Free, Route, Workout };

struct WorkoutStep {
  uint16_t seconds;
  float from;  // fraction of FTP at the start of the step
  float to;    // fraction of FTP at the end (ramps)
};

class RideEngine {
 public:
  static constexpr int GEAR_COUNT = 24;

  void begin();
  void tick();  // call every ~250 ms

  bool startFree(String& err);
  bool startRoute(const String& routeId, String& err);
  bool startWorkout(const String& path, String& err);
  void stop();
  void togglePause();

  void shift(int direction);       // +1 harder, -1 easier
  void setGear(int gear);          // 1..24
  void adjustFreeGrade(float delta);
  void adjustBias(int direction);  // workout intensity +-5 %

  bool active() const { return mode_ != RideMode::Idle; }
  void setError(const String& e) { lastError_ = e; errorCount_++; }
  // UTC start time for the recording (sent by the browser; 0 = use NTP time)
  void setStartTime(uint32_t unixSeconds) { startUnix_ = unixSeconds; }
  String statusJson();

 private:
  float totalMass() const;
  float resistanceForce(float v, float gradePercent) const;
  float speedFromPower(float watts) const;
  void sendTarget(float watts, float dt);
  void resetCounters();
  void startRecording(uint8_t mode, bool hasGps);
  void recordSample(float dt);

  RideMode mode_ = RideMode::Idle;
  bool paused_ = false;
  bool finished_ = false;
  uint32_t lastTickMs_ = 0;

  // live values
  float cadence_ = 0;
  int16_t power_ = 0;
  uint8_t heartRate_ = 0;
  float speed_ = 0;     // virtual speed m/s
  float distance_ = 0;  // m
  float elapsed_ = 0;   // s (moving time)
  float energyJ_ = 0;
  float ascent_ = 0;
  float lastElev_ = NAN;
  float grade_ = 0;     // effective gradient shown to the rider (%)
  float freeGrade_ = 0;
  int gear_ = 12;

  // trainer target
  float target_ = 0;
  float targetSmooth_ = 0;
  int lastSentTarget_ = -1;
  uint32_t lastSendMs_ = 0;

  // route
  RouteProfile route_;
  String routeId_;

  // workout
  String workoutName_;
  std::vector<WorkoutStep> steps_;
  size_t stepIndex_ = 0;
  float stepElapsed_ = 0;
  int bias_ = 0;  // in 5 % steps

  // recording
  uint32_t startUnix_ = 0;
  float recAcc_ = 0;
  float virtualElev_ = 0;  // free ride: elevation from the chosen gradient
  uint16_t lastPowerShown_ = 0;

  String lastError_;
  uint16_t errorCount_ = 0;
};

extern RideEngine ride;
extern const float GEAR_RATIOS[RideEngine::GEAR_COUNT];
