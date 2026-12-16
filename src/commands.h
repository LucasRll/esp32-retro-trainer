#pragma once
#include <Arduino.h>

// Commands from the web server (async_tcp task) to the main loop.
// Everything that touches BLE or the ride state runs in the main loop.
enum class CmdType : uint8_t {
  Shift,           // i = +1 / -1
  SetGear,         // i = gear
  FreeGrade,       // f = delta %
  Bias,            // i = +1 / -1
  Pause,
  Stop,
  StartFree,
  StartRoute,      // s = route id
  StartWorkout,    // workout stored in /workout.json
  TrainerScan,
  TrainerConnect,  // s = address
  TrainerForget,
  ClickPair,
  ClickForget,
  ReloadSettings,
  Reboot,
};

struct Command {
  CmdType type;
  int32_t i = 0;
  float f = 0;
  char s[48] = {0};
};

bool postCommand(CmdType type, int32_t i = 0, float f = 0, const char* s = nullptr);
bool takeCommand(Command& out);
void commandsBegin();
