#include "commands.h"

static QueueHandle_t g_queue = nullptr;

void commandsBegin() { g_queue = xQueueCreate(24, sizeof(Command)); }

bool postCommand(CmdType type, int32_t i, float f, const char* s) {
  if (!g_queue) return false;
  Command c;
  c.type = type;
  c.i = i;
  c.f = f;
  if (s) strlcpy(c.s, s, sizeof(c.s));
  return xQueueSend(g_queue, &c, 0) == pdTRUE;
}

bool takeCommand(Command& out) {
  if (!g_queue) return false;
  return xQueueReceive(g_queue, &out, 0) == pdTRUE;
}
