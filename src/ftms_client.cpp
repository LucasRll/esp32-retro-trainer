#include "ftms_client.h"
#include <NimBLEDevice.h>
#include "zwift_click.h"

FtmsClient trainer;

namespace {

const NimBLEUUID UUID_FTMS((uint16_t)0x1826);
const NimBLEUUID UUID_FEATURE((uint16_t)0x2ACC);
const NimBLEUUID UUID_BIKE_DATA((uint16_t)0x2AD2);
const NimBLEUUID UUID_CONTROL((uint16_t)0x2AD9);
const NimBLEUUID UUID_STATUS((uint16_t)0x2ADA);

// FTMS control point op codes
constexpr uint8_t OP_REQUEST_CONTROL = 0x00;
constexpr uint8_t OP_SET_TARGET_POWER = 0x05;
constexpr uint8_t OP_START_RESUME = 0x07;
constexpr uint8_t OP_SET_SIMULATION = 0x11;
constexpr uint8_t OP_RESPONSE = 0x80;

portMUX_TYPE dataMux = portMUX_INITIALIZER_UNLOCKED;
TrainerData g_data;

SemaphoreHandle_t g_foundLock = nullptr;
std::vector<FoundDevice> g_found;
volatile bool g_scanFinished = false;

NimBLEClient* g_client = nullptr;
NimBLERemoteCharacteristic* g_control = nullptr;
volatile uint8_t g_lastCpOp = 0xFF;
volatile uint8_t g_lastCpResult = 0;

inline uint16_t u16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
inline uint32_t u32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Indoor Bike Data (0x2AD2). Fields are present depending on the flags.
// A trainer may split one sample across several notifications, so only the
// fields contained in this packet are updated.
void onBikeData(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  if (n < 2) return;
  const uint16_t f = u16(d);
  size_t i = 2;
  bool hasSpeed = false, hasCad = false, hasPower = false, hasHr = false;
  float speed = 0, cad = 0;
  int16_t power = 0;
  uint8_t hr = 0;

  if (!(f & 0x0001)) {  // "More Data" = 0 -> instantaneous speed present
    if (i + 2 > n) return;
    speed = u16(d + i) / 100.0f; hasSpeed = true; i += 2;
  }
  if (f & 0x0002) i += 2;  // average speed
  if (f & 0x0004) {        // instantaneous cadence (0.5 rpm)
    if (i + 2 > n) return;
    cad = u16(d + i) / 2.0f; hasCad = true; i += 2;
  }
  if (f & 0x0008) i += 2;  // average cadence
  if (f & 0x0010) i += 3;  // total distance
  if (f & 0x0020) i += 2;  // resistance level
  if (f & 0x0040) {        // instantaneous power
    if (i + 2 > n) return;
    power = (int16_t)u16(d + i); hasPower = true; i += 2;
  }
  if (f & 0x0080) i += 2;  // average power
  if (f & 0x0100) i += 5;  // expended energy
  if (f & 0x0200) {        // heart rate
    if (i + 1 > n) return;
    hr = d[i]; hasHr = true; i += 1;
  }

  portENTER_CRITICAL(&dataMux);
  if (hasSpeed) g_data.speedKmh = speed;
  if (hasCad) g_data.cadence = cad;
  if (hasPower) g_data.power = power < 0 ? 0 : power;
  if (hasHr) g_data.heartRate = hr;
  g_data.updatedMs = millis();
  portEXIT_CRITICAL(&dataMux);
}

void onControlPoint(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  if (n >= 3 && d[0] == OP_RESPONSE) {
    g_lastCpOp = d[1];
    g_lastCpResult = d[2];
    if (d[2] != 0x01) {
      Serial.printf("[FTMS] control op 0x%02X failed: result %u\n", d[1], d[2]);
    }
  }
}

void onMachineStatus(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  // 0xFF = control permission lost (e.g. another app took over).
  if (n >= 1 && d[0] == 0xFF) Serial.println("[FTMS] control permission lost");
}

class ScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* dev) override {
    zclick::onAdvertised(dev);
    if (!dev->isAdvertisingService(UUID_FTMS)) return;
    String addr = String(dev->getAddress().toString().c_str()) + "|" + String(dev->getAddress().getType());
    String name = dev->haveName() ? String(dev->getName().c_str()) : String("FTMS Trainer");
    xSemaphoreTake(g_foundLock, portMAX_DELAY);
    bool known = false;
    for (auto& f : g_found) {
      if (f.address == addr) { f.rssi = dev->getRSSI(); if (dev->haveName()) f.name = name; known = true; }
    }
    if (!known) g_found.push_back({name, addr, dev->getRSSI()});
    xSemaphoreGive(g_foundLock);
  }
} scanCallbacks;

void onScanEnded(NimBLEScanResults) { g_scanFinished = true; }

class ClientCallbacks : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient*) override { trainer.onDisconnected(); }
} clientCallbacks;

}  // namespace

void FtmsClient::begin(const String& savedAddress, const String& savedName, ConnectedCallback cb) {
  onConnected_ = cb;
  savedName_ = savedName;
  g_foundLock = xSemaphoreCreateMutex();
  NimBLEDevice::init("RetroTrainer");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&scanCallbacks, false);
  scan->setActiveScan(true);
  scan->setInterval(97);
  scan->setWindow(37);
  wanted_ = savedAddress;
  autoPickFirst_ = savedAddress.isEmpty();
  lastAttemptMs_ = millis() - 6000;  // first attempt ~2 s after boot
}

void FtmsClient::startScan(uint32_t seconds) {
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan->isScanning() || state_ == TrainerState::Connecting) return;
  xSemaphoreTake(g_foundLock, portMAX_DELAY);
  g_found.clear();
  xSemaphoreGive(g_foundLock);
  g_scanFinished = false;
  if (state_ == TrainerState::Idle) state_ = TrainerState::Scanning;
  scan->clearResults();
  scan->start(seconds, onScanEnded, false);
}

void FtmsClient::requestConnect(const String& address) { pending_ = address; }

void FtmsClient::forget() {
  wanted_ = "";
  autoPickFirst_ = false;
  if (g_client && g_client->isConnected()) g_client->disconnect();
  state_ = TrainerState::Idle;
}

void FtmsClient::onDisconnected() {
  g_control = nullptr;
  state_ = TrainerState::Idle;
  portENTER_CRITICAL(&dataMux);
  g_data = TrainerData();
  portEXIT_CRITICAL(&dataMux);
  Serial.println("[FTMS] disconnected");
}

void FtmsClient::loop() {
  NimBLEScan* scan = NimBLEDevice::getScan();
  const uint32_t now = millis();

  // Zero out stale data (no notification for 3 s).
  portENTER_CRITICAL(&dataMux);
  if (g_data.updatedMs && (int32_t)(millis() - g_data.updatedMs) > 3000) {
    g_data.cadence = 0; g_data.power = 0; g_data.speedKmh = 0;
  }
  portEXIT_CRITICAL(&dataMux);

  if (g_scanFinished) {
    g_scanFinished = false;
    if (state_ == TrainerState::Scanning) state_ = TrainerState::Idle;
    // Without a saved trainer, connect to the strongest FTMS device found.
    if (autoPickFirst_ && wanted_.isEmpty()) {
      auto list = scanResults();
      int best = -1;
      for (size_t i = 0; i < list.size(); i++) {
        if (best < 0 || list[i].rssi > list[best].rssi) best = (int)i;
      }
      if (best >= 0) pending_ = list[best].address;
    }
  }

  if (!pending_.isEmpty()) {
    String a = pending_;
    pending_ = "";
    if (scan->isScanning()) scan->stop();
    if (g_client && g_client->isConnected()) g_client->disconnect();
    connectNow(a);
    return;
  }

  if (state_ != TrainerState::Idle || scan->isScanning()) return;

  if (!wanted_.isEmpty() && now - lastAttemptMs_ > 8000) {
    lastAttemptMs_ = now;
    connectNow(wanted_);
  } else if (wanted_.isEmpty() && autoPickFirst_ && now - lastAttemptMs_ > 15000) {
    lastAttemptMs_ = now;
    startScan(6);
  }

}

bool FtmsClient::connectNow(const String& address) {
  int sep = address.indexOf('|');
  String mac = sep > 0 ? address.substring(0, sep) : address;
  uint8_t type = sep > 0 ? (uint8_t)address.substring(sep + 1).toInt() : BLE_ADDR_PUBLIC;
  NimBLEAddress addr(std::string(mac.c_str()), type);

  state_ = TrainerState::Connecting;
  Serial.printf("[FTMS] connecting to %s\n", address.c_str());

  if (!g_client) {
    g_client = NimBLEDevice::createClient();
    g_client->setClientCallbacks(&clientCallbacks, false);
    g_client->setConnectionParams(12, 24, 0, 300);
    g_client->setConnectTimeout(6);
  }
  if (!g_client->connect(addr)) {
    Serial.println("[FTMS] connect failed");
    state_ = TrainerState::Idle;
    return false;
  }

  NimBLERemoteService* svc = g_client->getService(UUID_FTMS);
  if (!svc) {
    Serial.println("[FTMS] no FTMS service");
    g_client->disconnect();
    state_ = TrainerState::Idle;
    return false;
  }

  supportsPower_ = supportsSim_ = false;
  if (auto* feat = svc->getCharacteristic(UUID_FEATURE)) {
    if (feat->canRead()) {
      std::string v = feat->readValue();
      if (v.size() >= 8) {
        uint32_t target = u32(reinterpret_cast<const uint8_t*>(v.data()) + 4);
        supportsPower_ = target & (1u << 3);
        supportsSim_ = target & (1u << 13);
      }
    }
  }

  auto* bike = svc->getCharacteristic(UUID_BIKE_DATA);
  if (!bike || !bike->canNotify() || !bike->subscribe(true, onBikeData)) {
    Serial.println("[FTMS] cannot subscribe to indoor bike data");
    g_client->disconnect();
    state_ = TrainerState::Idle;
    return false;
  }
  if (auto* st = svc->getCharacteristic(UUID_STATUS)) {
    if (st->canNotify()) st->subscribe(true, onMachineStatus);
  }
  g_control = svc->getCharacteristic(UUID_CONTROL);
  if (g_control && g_control->canIndicate()) {
    g_control->subscribe(false, onControlPoint);  // indications
  } else {
    g_control = nullptr;
  }

  name_ = (address == wanted_ && !savedName_.isEmpty()) ? savedName_ : String("FTMS Trainer");
  {
    // Prefer the advertised name from the last scan.
    auto list = scanResults();
    for (auto& f : list) if (f.address == address) name_ = f.name;
  }
  address_ = address;
  wanted_ = address;
  savedName_ = name_;
  autoPickFirst_ = false;

  if (g_control) {
    const uint8_t req[] = {OP_REQUEST_CONTROL};
    writeControl(req, sizeof(req));
    const uint8_t start[] = {OP_START_RESUME};
    writeControl(start, sizeof(start));
  }
  state_ = TrainerState::Ready;
  Serial.printf("[FTMS] ready (power target: %d, simulation: %d)\n", supportsPower_, supportsSim_);
  if (onConnected_) onConnected_(address_, name_);
  return true;
}

bool FtmsClient::writeControl(const uint8_t* data, size_t len) {
  if (!g_control || !g_client || !g_client->isConnected()) return false;
  return g_control->writeValue(data, len, true);
}

bool FtmsClient::setTargetPower(int16_t watts) {
  if (state_ != TrainerState::Ready) return false;
  if (watts < 0) watts = 0;
  const uint8_t b[] = {OP_SET_TARGET_POWER, (uint8_t)(watts & 0xFF), (uint8_t)((watts >> 8) & 0xFF)};
  return writeControl(b, sizeof(b));
}

bool FtmsClient::setSimulation(float gradePercent, float crr, float cwKgPerM, float windMs) {
  if (state_ != TrainerState::Ready) return false;
  const int16_t wind = (int16_t)lroundf(windMs * 1000.0f);
  const int16_t grade = (int16_t)lroundf(gradePercent * 100.0f);
  const uint8_t c = (uint8_t)constrain(lroundf(crr * 10000.0f), 0L, 255L);
  const uint8_t cw = (uint8_t)constrain(lroundf(cwKgPerM * 100.0f), 0L, 255L);
  const uint8_t b[] = {OP_SET_SIMULATION, (uint8_t)(wind & 0xFF), (uint8_t)((wind >> 8) & 0xFF),
                       (uint8_t)(grade & 0xFF), (uint8_t)((grade >> 8) & 0xFF), c, cw};
  return writeControl(b, sizeof(b));
}

TrainerData FtmsClient::data() {
  portENTER_CRITICAL(&dataMux);
  TrainerData copy = g_data;
  portEXIT_CRITICAL(&dataMux);
  return copy;
}

std::vector<FoundDevice> FtmsClient::scanResults() {
  xSemaphoreTake(g_foundLock, portMAX_DELAY);
  std::vector<FoundDevice> copy = g_found;
  xSemaphoreGive(g_foundLock);
  return copy;
}
