// ESP32 Retro Trainer
// Bridges a FTMS smart trainer (Van Rysel D500 + Zwift Cog) to a retro web UI
// and adds virtual shifting, route simulation and structured workouts.

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <LittleFS.h>
#include "commands.h"
#include "ftms_client.h"
#include "ride_engine.h"
#include "settings.h"
#include "web_server.h"
#include "wifi_setup.h"
#include "zwift_click.h"
#include "strava.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

static void onTrainerConnected(const String& address, const String& name) {
  if (address != settings.trainerAddr || name != settings.trainerName) settings.saveTrainer(address, name);
}

static void handleCommand(const Command& c) {
  String err;
  switch (c.type) {
    case CmdType::Shift: ride.shift(c.i); break;
    case CmdType::SetGear: ride.setGear(c.i); break;
    case CmdType::FreeGrade: ride.adjustFreeGrade(c.f); break;
    case CmdType::Bias: ride.adjustBias(c.i); break;
    case CmdType::Pause: ride.togglePause(); break;
    case CmdType::Stop: ride.stop(); break;
    case CmdType::StartFree:
      ride.setStartTime((uint32_t)c.i);
      if (!ride.startFree(err)) ride.setError(err);
      break;
    case CmdType::StartRoute:
      ride.setStartTime((uint32_t)c.i);
      if (!ride.startRoute(String(c.s), err)) ride.setError(err);
      break;
    case CmdType::StartWorkout:
      ride.setStartTime((uint32_t)c.i);
      if (!ride.startWorkout("/workout.json", err)) ride.setError(err);
      break;
    case CmdType::TrainerScan: trainer.startScan(8); break;
    case CmdType::TrainerConnect: trainer.requestConnect(String(c.s)); break;
    case CmdType::TrainerForget:
      trainer.forget();
      settings.saveTrainer("", "");
      break;
    case CmdType::ClickPair: zclick::startPairing(12); break;
    case CmdType::ClickForget: zclick::forget(); break;
    case CmdType::ReloadSettings: {
      // keep runtime-only fields, reload the rest from NVS
      settings.load();
      break;
    }
    case CmdType::Reboot:
      delay(500);
      ESP.restart();
      break;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n=== ESP32 Retro Trainer %s ===\n", FW_VERSION);

  settings.load();
  if (!LittleFS.begin(true)) Serial.println("[FS] LittleFS mount failed");
  if (!LittleFS.exists("/routes")) LittleFS.mkdir("/routes");
  if (!LittleFS.exists("/rides")) LittleFS.mkdir("/rides");

  commandsBegin();
  wifi_setup::begin();
  strava::begin();

  ArduinoOTA.setHostname(settings.hostname.c_str());
  ArduinoOTA.begin();

  trainer.begin(settings.trainerAddr, settings.trainerName, onTrainerConnected);
  zclick::begin(settings.clickAddrs);
  ride.begin();
  web::begin();
}

void loop() {
  static uint32_t lastTick = 0;

  wifi_setup::loop();
  ArduinoOTA.handle();
  trainer.loop();
  zclick::loop();
  web::loop();

  Command c;
  while (takeCommand(c)) handleCommand(c);

  const uint32_t now = millis();
  if (now - lastTick >= 250) {
    lastTick = now;
    ride.tick();
    web::publishStatus(ride.statusJson());
  }
  delay(2);
}
