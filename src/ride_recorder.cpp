#include "ride_recorder.h"
#include <LittleFS.h>
#include <vector>
#include <algorithm>
#include "strava.h"

RideRecorder recorder;

// Deletes the oldest rides until there is enough free space and at most
// MAX_RIDE_FILES - 1 rides are left.
void RideRecorder::makeRoom() {
  std::vector<String> files;
  File dir = LittleFS.open("/rides");
  if (dir && dir.isDirectory()) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      String n = f.name();
      n = n.substring(n.lastIndexOf('/') + 1);
      if (n.endsWith(".bin")) files.push_back(n);
    }
  }
  // ids are start timestamps -> lexical order == chronological order
  std::sort(files.begin(), files.end(), [](const String& a, const String& b) { return a < b; });
  size_t i = 0;
  while (i < files.size() &&
         (files.size() - i >= MAX_RIDE_FILES || LittleFS.totalBytes() - LittleFS.usedBytes() < MIN_FREE_BYTES)) {
    LittleFS.remove("/rides/" + files[i]);
    LittleFS.remove("/rides/" + files[i].substring(0, files[i].length() - 4) + ".st");
    Serial.printf("[Rec] deleted old ride %s\n", files[i].c_str());
    i++;
  }
}

bool RideRecorder::start(const String& name, uint8_t mode, bool hasGps, uint32_t startUnix) {
  if (active_) finish();
  if (!LittleFS.exists("/rides")) LittleFS.mkdir("/rides");
  makeRoom();

  if (startUnix > 1600000000UL) {
    id_ = String(startUnix);
  } else {
    char tmp[16];
    snprintf(tmp, sizeof(tmp), "x%08lx", (unsigned long)esp_random());
    id_ = tmp;
  }
  path_ = "/rides/" + id_ + ".bin";

  RideFileHeader h;
  memset(&h, 0, sizeof(h));
  memcpy(h.magic, "RTR1", 4);
  h.version = 1;
  h.mode = mode;
  h.hasGps = hasGps ? 1 : 0;
  h.startUnix = startUnix;
  strlcpy(h.name, name.c_str(), sizeof(h.name));

  File f = LittleFS.open(path_, "w");
  if (!f) {
    Serial.println("[Rec] cannot create ride file");
    active_ = false;
    return false;
  }
  f.write(reinterpret_cast<const uint8_t*>(&h), sizeof(h));
  f.close();

  startMs_ = millis();
  startUnix_ = startUnix;
  count_ = 0;
  active_ = true;
  Serial.printf("[Rec] recording %s\n", path_.c_str());
  return true;
}

void RideRecorder::add(const RideSample& s) {
  if (!active_) return;
  buf_[count_++] = s;
  if (count_ >= sizeof(buf_) / sizeof(buf_[0])) flush();  // every ~32 s
}

void RideRecorder::flush() {
  if (!count_) return;
  File f = LittleFS.open(path_, "a");
  if (f) {
    f.write(reinterpret_cast<const uint8_t*>(buf_), count_ * sizeof(RideSample));
    f.close();
  }
  count_ = 0;
}

void RideRecorder::finish() {
  if (!active_) return;
  flush();
  active_ = false;
  // Drop rides that are too short to be useful (< 30 samples).
  File f = LittleFS.open(path_, "r");
  const size_t size = f ? f.size() : 0;
  if (f) f.close();
  if (size < sizeof(RideFileHeader) + 30 * sizeof(RideSample)) {
    LittleFS.remove(path_);
    Serial.println("[Rec] ride too short, discarded");
  } else {
    Serial.printf("[Rec] saved %s (%u samples)\n", path_.c_str(),
                  (unsigned)((size - sizeof(RideFileHeader)) / sizeof(RideSample)));
    strava::onRideSaved(id_, startUnix_);
  }
}
