#pragma once
#include <Arduino.h>

namespace web {
void begin();
// Called from the main loop: stores the latest status and pushes it to all
// WebSocket clients.
void publishStatus(const String& json);
void loop();
}  // namespace web
