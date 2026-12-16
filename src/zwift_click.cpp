#include "zwift_click.h"
#include <NimBLEDevice.h>
#include "commands.h"
#include "ftms_client.h"
#include "settings.h"

namespace zclick {
namespace {

constexpr uint16_t ZWIFT_COMPANY_ID = 0x094A;

// Device types from the manufacturer data
constexpr uint8_t TYPE_CLICK_V1 = 0x09;
constexpr uint8_t TYPE_RIDE_RIGHT = 0x07;
constexpr uint8_t TYPE_RIDE_LEFT = 0x08;
constexpr uint8_t TYPE_CLICK_V2_RIGHT = 0x0A;
constexpr uint8_t TYPE_CLICK_V2_LEFT = 0x0B;

// Message types (first byte of a notification)
constexpr uint8_t MSG_CLICK_V1 = 0x37;
constexpr uint8_t MSG_RIDE = 0x23;
constexpr uint8_t MSG_BATTERY = 0x19;

// Button bits for Zwift Ride / Click v2 (bit = 0 means pressed)
constexpr uint32_t BTN_A = 0x00010;
constexpr uint32_t BTN_Y = 0x00040;
constexpr uint32_t BTN_Z = 0x00080;
constexpr uint32_t BTN_SHIFT_UP_L = 0x00100;
constexpr uint32_t BTN_SHIFT_DN_L = 0x00200;
constexpr uint32_t BTN_SHIFT_UP_R = 0x01000;
constexpr uint32_t BTN_SHIFT_DN_R = 0x02000;

const NimBLEUUID SVC_LEGACY("00000001-19CA-4651-86E5-FA29DCDD09D1");
const NimBLEUUID SVC_RIDE((uint16_t)0xFC82);
const NimBLEUUID CHR_ASYNC("00000002-19CA-4651-86E5-FA29DCDD09D1");
const NimBLEUUID CHR_SYNC_RX("00000003-19CA-4651-86E5-FA29DCDD09D1");
const NimBLEUUID CHR_SYNC_TX("00000004-19CA-4651-86E5-FA29DCDD09D1");

const uint8_t RIDE_ON[] = {'R', 'i', 'd', 'e', 'O', 'n'};

constexpr int MAX_PUCKS = 2;
constexpr uint32_t REPEAT_DELAY_MS = 450;
constexpr uint32_t REPEAT_EVERY_MS = 180;
constexpr uint32_t HOLD_TIMEOUT_MS = 1200;  // no report for this long -> treat as released

struct Puck {
  String address;
  uint8_t type = 0;
  NimBLEClient* client = nullptr;
  NimBLERemoteCharacteristic* rx = nullptr;
  volatile bool connected = false;
  volatile int8_t held = 0;          // +1 / -1 while a shift button is held
  volatile uint32_t heldSinceMs = 0;
  volatile uint32_t lastReportMs = 0;
  volatile uint32_t lastRepeatMs = 0;
  volatile bool wasPause = false;
  volatile int battery = -1;
  volatile bool needHandshake = false;
};

Puck pucks[MAX_PUCKS];

// Saved controller addresses. Plain char arrays guarded by a spinlock because
// the scan callback (BLE task) reads them.
portMUX_TYPE knownMux = portMUX_INITIALIZER_UNLOCKED;
char known[MAX_PUCKS][24];
int knownCount = 0;

struct Candidate { char address[24]; uint8_t type; };
portMUX_TYPE candMux = portMUX_INITIALIZER_UNLOCKED;
Candidate candidates[4];
volatile int candidateCount = 0;

uint32_t pairingUntilMs = 0;
uint32_t lastBackgroundScanMs = 0;

bool isSupportedType(uint8_t t) {
  return t == TYPE_CLICK_V1 || t == TYPE_RIDE_RIGHT || t == TYPE_RIDE_LEFT || t == TYPE_CLICK_V2_RIGHT ||
         t == TYPE_CLICK_V2_LEFT;
}

bool isKnown(const char* a) {
  bool found = false;
  portENTER_CRITICAL(&knownMux);
  for (int i = 0; i < knownCount; i++) if (!strcmp(known[i], a)) found = true;
  portEXIT_CRITICAL(&knownMux);
  return found;
}

void addKnown(const char* a) {
  portENTER_CRITICAL(&knownMux);
  if (knownCount == MAX_PUCKS) {  // drop the oldest
    memmove(known[0], known[1], sizeof(known[0]) * (MAX_PUCKS - 1));
    knownCount--;
  }
  strlcpy(known[knownCount++], a, sizeof(known[0]));
  portEXIT_CRITICAL(&knownMux);
}

void saveKnown() {
  String s;
  for (int i = 0; i < knownCount; i++) {
    if (i) s += ';';
    s += known[i];
  }
  settings.saveClicks(s);
}

Puck* puckFor(NimBLEClient* c) {
  for (auto& p : pucks) if (p.client == c) return &p;
  return nullptr;
}

Puck* puckFor(const String& addr) {
  for (auto& p : pucks) if (p.connected && p.address == addr) return &p;
  return nullptr;
}

// Reads a protobuf varint. Returns false at the end of the buffer.
bool readVarint(const uint8_t* d, size_t n, size_t& i, uint32_t& out) {
  out = 0;
  for (int shift = 0; i < n && shift < 35; shift += 7) {
    const uint8_t b = d[i++];
    out |= (uint32_t)(b & 0x7F) << shift;
    if (!(b & 0x80)) return true;
  }
  return false;
}

void applyButtons(Puck& p, bool up, bool down, bool pause) {
  const int8_t dir = up && !down ? 1 : (down && !up ? -1 : 0);
  const uint32_t now = millis();
  if (dir != 0 && dir != p.held) {
    postCommand(CmdType::Shift, dir);  // press edge
    p.heldSinceMs = now;
    p.lastRepeatMs = now;
  }
  p.held = dir;
  if (pause && !p.wasPause) postCommand(CmdType::Pause);
  p.wasPause = pause;
  p.lastReportMs = now;
}

void onNotify(NimBLERemoteCharacteristic* chr, uint8_t* d, size_t n, bool) {
  Puck* p = puckFor(chr->getRemoteService()->getClient());
  if (!p || n < 1) return;

  // "Stopped" message of the Click v2 -> say RideOn again.
  if (n >= 2 && d[0] == 0xFF && d[1] == 0x05) {
    p->needHandshake = true;
    return;
  }
  // Handshake reply "RideOn..." - nothing to do.
  if (n >= 6 && memcmp(d, RIDE_ON, 6) == 0) return;

  const uint8_t type = d[0];
  const uint8_t* m = d + 1;
  const size_t len = n - 1;
  size_t i = 0;
  uint32_t tag, v;

  if (type == MSG_CLICK_V1) {
    // fields 1 (plus) and 2 (minus), enum ON = 0 (default when absent)
    uint32_t plus = 0, minus = 0;
    while (i < len && readVarint(m, len, i, tag)) {
      if ((tag & 7) != 0 || !readVarint(m, len, i, v)) break;
      if ((tag >> 3) == 1) plus = v;
      else if ((tag >> 3) == 2) minus = v;
    }
    applyButtons(*p, plus == 0, minus == 0, false);
  } else if (type == MSG_RIDE) {
    // field 1 = button bitmap (bit cleared = pressed)
    if (!readVarint(m, len, i, tag) || tag != 0x08 || !readVarint(m, len, i, v)) return;
    auto pressed = [v](uint32_t mask) { return (v & mask) == 0; };
    const bool up = pressed(BTN_SHIFT_UP_R) || pressed(BTN_SHIFT_DN_R) || pressed(BTN_A);
    const bool down = pressed(BTN_SHIFT_UP_L) || pressed(BTN_SHIFT_DN_L) || pressed(BTN_Z);
    applyButtons(*p, up, down, pressed(BTN_Y));
  } else if (type == MSG_BATTERY) {
    if (readVarint(m, len, i, tag) && tag == 0x08 && readVarint(m, len, i, v) && v <= 100) p->battery = (int)v;
  }
}

class PuckCallbacks : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient* c) override {
    if (Puck* p = puckFor(c)) {
      p->connected = false;
      p->held = 0;
      p->rx = nullptr;
      Serial.printf("[Click] %s disconnected\n", p->address.c_str());
    }
  }
} puckCallbacks;

bool sendHandshake(Puck& p) {
  if (!p.rx) return false;
  // Click v2 pucks expect "RideOn" + 0x02 0x03, the others plain "RideOn".
  uint8_t buf[8];
  memcpy(buf, RIDE_ON, 6);
  size_t len = 6;
  if (p.type == TYPE_CLICK_V2_RIGHT || p.type == TYPE_CLICK_V2_LEFT) {
    buf[6] = 0x02;
    buf[7] = 0x03;
    len = 8;
  }
  return p.rx->writeValue(buf, len, false);
}

bool connectPuck(const String& address, uint8_t type) {
  Puck* slot = nullptr;
  for (auto& p : pucks) if (!p.connected) { slot = &p; break; }
  if (!slot) return false;

  int sep = address.indexOf('|');
  NimBLEAddress addr(std::string(address.substring(0, sep).c_str()),
                     sep > 0 ? (uint8_t)address.substring(sep + 1).toInt() : BLE_ADDR_RANDOM);
  if (!slot->client) {
    slot->client = NimBLEDevice::createClient();
    slot->client->setClientCallbacks(&puckCallbacks, false);
    slot->client->setConnectionParams(12, 24, 0, 400);
    slot->client->setConnectTimeout(5);
  }
  slot->address = address;
  slot->type = type;
  slot->battery = -1;
  slot->held = 0;
  Serial.printf("[Click] connecting %s (type 0x%02X)\n", address.c_str(), type);
  if (!slot->client->connect(addr)) {
    Serial.println("[Click] connect failed");
    return false;
  }

  NimBLERemoteService* svc = slot->client->getService(SVC_RIDE);
  if (!svc) svc = slot->client->getService(SVC_LEGACY);
  NimBLERemoteCharacteristic *async = nullptr, *tx = nullptr, *rx = nullptr;
  if (svc) {
    async = svc->getCharacteristic(CHR_ASYNC);
    tx = svc->getCharacteristic(CHR_SYNC_TX);
    rx = svc->getCharacteristic(CHR_SYNC_RX);
  }
  if (!async || !rx) {
    // Newer locked firmware (e.g. left Click v2 puck) hides the service.
    Serial.println("[Click] Zwift service not available (locked firmware?)");
    slot->client->disconnect();
    return false;
  }
  if (async->canNotify()) async->subscribe(true, onNotify);
  if (tx && tx->canIndicate()) tx->subscribe(false, onNotify);
  slot->rx = rx;
  slot->connected = true;
  slot->lastReportMs = millis();
  sendHandshake(*slot);
  Serial.printf("[Click] %s ready\n", address.c_str());
  return true;
}

}  // namespace

void begin(const String& saved) {
  knownCount = 0;
  int start = 0;
  while (start < (int)saved.length()) {
    int end = saved.indexOf(';', start);
    if (end < 0) end = saved.length();
    String a = saved.substring(start, end);
    a.trim();
    if (a.length() > 10) addKnown(a.c_str());
    start = end + 1;
  }
  lastBackgroundScanMs = millis();
}

void onAdvertised(NimBLEAdvertisedDevice* dev) {
  if (!dev->haveManufacturerData()) return;
  std::string mfr = dev->getManufacturerData();
  if (mfr.size() < 3) return;
  const uint16_t company = (uint8_t)mfr[0] | ((uint16_t)(uint8_t)mfr[1] << 8);
  const uint8_t type = (uint8_t)mfr[2];
  if (company != ZWIFT_COMPANY_ID || !isSupportedType(type)) return;

  String addr = String(dev->getAddress().toString().c_str()) + "|" + String(dev->getAddress().getType());
  const bool pairing = (int32_t)(pairingUntilMs - millis()) > 0;
  if (!pairing && !isKnown(addr.c_str())) return;

  portENTER_CRITICAL(&candMux);
  bool dup = false;
  for (int i = 0; i < candidateCount; i++) if (!strcmp(candidates[i].address, addr.c_str())) dup = true;
  if (!dup && candidateCount < 4) {
    strlcpy(candidates[candidateCount].address, addr.c_str(), sizeof(candidates[0].address));
    candidates[candidateCount].type = type;
    candidateCount++;
  }
  portEXIT_CRITICAL(&candMux);
}

void startPairing(uint32_t seconds) {
  pairingUntilMs = millis() + seconds * 1000;
  trainer.startScan(seconds);
}

void forget() {
  for (auto& p : pucks) {
    if (p.client && p.client->isConnected()) p.client->disconnect();
    p.connected = false;
  }
  portENTER_CRITICAL(&knownMux);
  knownCount = 0;
  portEXIT_CRITICAL(&knownMux);
  saveKnown();
  pairingUntilMs = 0;
}

void loop() {
  const uint32_t now = millis();

  // Connect to controllers seen in the last scan.
  Candidate local[4];
  int count = 0;
  portENTER_CRITICAL(&candMux);
  count = candidateCount;
  memcpy(local, candidates, sizeof(Candidate) * count);
  candidateCount = 0;
  portEXIT_CRITICAL(&candMux);
  for (int i = 0; i < count; i++) {
    String a(local[i].address);
    if (puckFor(a)) continue;
    NimBLEScan* scan = NimBLEDevice::getScan();
    if (scan->isScanning()) scan->stop();
    if (connectPuck(a, local[i].type) && !isKnown(a.c_str())) {
      addKnown(a.c_str());
      saveKnown();
    }
  }
  // Connecting stopped the scan: continue pairing for the remaining time so
  // that the second puck is found as well.
  const int32_t pairLeft = (int32_t)(pairingUntilMs - millis());
  if (count > 0 && pairLeft > 1500 && !NimBLEDevice::getScan()->isScanning()) trainer.startScan(pairLeft / 1000);

  // Hold-to-repeat and handshake refresh.
  for (auto& p : pucks) {
    if (!p.connected) continue;
    if (p.needHandshake) {
      p.needHandshake = false;
      sendHandshake(p);
    }
    if (p.held != 0) {
      if (now - p.lastReportMs > HOLD_TIMEOUT_MS) {
        p.held = 0;
      } else if (now - p.heldSinceMs > REPEAT_DELAY_MS && now - p.lastRepeatMs > REPEAT_EVERY_MS) {
        p.lastRepeatMs = now;
        postCommand(CmdType::Shift, p.held);
      }
    }
  }

  // Saved controllers missing (asleep/out of range)? Scan for them now and
  // then - they advertise again after a button press.
  int connected = 0;
  for (auto& p : pucks) connected += p.connected;
  if (connected < knownCount && now - lastBackgroundScanMs > 20000 &&
      trainer.state() != TrainerState::Connecting && !NimBLEDevice::getScan()->isScanning()) {
    lastBackgroundScanMs = now;
    trainer.startScan(4);
  }
}

String statusJson() {
  int connected = 0, battery = -1;
  for (auto& p : pucks) {
    if (!p.connected) continue;
    connected++;
    if (p.battery >= 0 && (battery < 0 || p.battery < battery)) battery = p.battery;
  }
  const bool pairing = (int32_t)(pairingUntilMs - millis()) > 0;
  char buf[64];
  snprintf(buf, sizeof(buf), "{\"c\":%d,\"k\":%d,\"p\":%d,\"b\":%d}", connected, knownCount, pairing,
           battery);
  return String(buf);
}

}  // namespace zclick
