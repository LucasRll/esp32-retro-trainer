#include "fit_encoder.h"
#include <math.h>
#include <string.h>

namespace fit {
namespace {

constexpr uint32_t FIT_EPOCH = 631065600;  // 1989-12-31T00:00:00Z
constexpr int32_t NO_POS = 0x7FFFFFFF;
constexpr uint8_t SPORT_CYCLING = 2;
constexpr uint8_t SUB_SPORT_VIRTUAL = 58;

// FIT base types
constexpr uint8_t ENUM = 0x00, UINT8 = 0x02, UINT16 = 0x84, SINT32 = 0x85, UINT32 = 0x86, UINT32Z = 0x8C;

struct Field {
  uint8_t num;
  uint8_t base;
};

uint8_t sizeOf(uint8_t base) {
  switch (base) {
    case UINT16: return 2;
    case SINT32: case UINT32: case UINT32Z: return 4;
    default: return 1;
  }
}

uint32_t invalidOf(uint8_t base) {
  switch (base) {
    case UINT16: return 0xFFFF;
    case SINT32: return 0x7FFFFFFF;
    case UINT32: return 0xFFFFFFFF;
    case UINT32Z: return 0;
    default: return 0xFF;
  }
}

const uint16_t CRC_TABLE[16] = {0x0000, 0xCC01, 0xD801, 0x1400, 0xF001, 0x3C00, 0x2800, 0xE401,
                                0xA001, 0x6C00, 0x7800, 0xB401, 0x5000, 0x9C01, 0x8801, 0x4400};

uint16_t crcByte(uint16_t crc, uint8_t b) {
  uint16_t tmp = CRC_TABLE[crc & 0xF];
  crc = (crc >> 4) & 0x0FFF;
  crc = crc ^ tmp ^ CRC_TABLE[b & 0xF];
  tmp = CRC_TABLE[crc & 0xF];
  crc = (crc >> 4) & 0x0FFF;
  crc = crc ^ tmp ^ CRC_TABLE[(b >> 4) & 0xF];
  return crc;
}

// Writes FIT messages; in counting mode it only measures the size.
class Writer {
 public:
  Writer(ByteSink* sink) : sink_(sink) {}

  void byte(uint8_t b) {
    size_++;
    crc_ = crcByte(crc_, b);
    if (!sink_) return;
    buf_[n_++] = b;
    if (n_ == sizeof(buf_)) flush();
  }
  void num(uint32_t v, uint8_t size) {
    for (uint8_t i = 0; i < size; i++) byte((v >> (8 * i)) & 0xFF);
  }
  void flush() {
    if (sink_ && n_) ok_ = sink_->write(buf_, n_) && ok_;
    n_ = 0;
  }

  void define(uint8_t local, uint16_t global, const Field* fields, uint8_t count) {
    byte(0x40 | local);
    byte(0);  // reserved
    byte(0);  // little endian
    num(global, 2);
    byte(count);
    for (uint8_t i = 0; i < count; i++) {
      byte(fields[i].num);
      byte(sizeOf(fields[i].base));
      byte(fields[i].base);
    }
    defs_[local] = fields;
    counts_[local] = count;
  }

  // values: one per field; use invalid() for "no value"
  void data(uint8_t local, const uint32_t* values) {
    byte(local);
    for (uint8_t i = 0; i < counts_[local]; i++) num(values[i], sizeOf(defs_[local][i].base));
  }

  uint32_t size() const { return size_; }
  uint16_t crc() const { return crc_; }
  void setCrc(uint16_t c) { crc_ = c; }
  bool ok() const { return ok_; }

 private:
  ByteSink* sink_;
  uint8_t buf_[256];
  size_t n_ = 0;
  uint32_t size_ = 0;
  uint16_t crc_ = 0;
  bool ok_ = true;
  const Field* defs_[16] = {};
  uint8_t counts_[16] = {};
};

inline uint32_t u(double v) { return v < 0 ? 0 : (uint32_t)llround(v); }
inline uint32_t orInvalid(uint32_t v, uint8_t base) { return v ? v : invalidOf(base); }

const Field FILE_ID[] = {{0, ENUM}, {1, UINT16}, {2, UINT16}, {3, UINT32Z}, {4, UINT32}};
const Field EVENT[] = {{253, UINT32}, {0, ENUM}, {1, ENUM}};
const Field RECORD_GPS[] = {{253, UINT32}, {0, SINT32}, {1, SINT32}, {2, UINT16}, {3, UINT8},
                            {4, UINT8},    {5, UINT32}, {6, UINT16}, {7, UINT16}};
const Field RECORD[] = {{253, UINT32}, {2, UINT16}, {3, UINT8}, {4, UINT8}, {5, UINT32}, {6, UINT16}, {7, UINT16}};
// lap and session share the order of the totals block
const Field LAP[] = {{253, UINT32}, {0, ENUM},   {1, ENUM},   {2, UINT32},  {7, UINT32},  {8, UINT32},
                     {9, UINT32},   {11, UINT16}, {19, UINT16}, {20, UINT16}, {21, UINT16}, {17, UINT8},
                     {15, UINT8},   {16, UINT8},  {13, UINT16}, {14, UINT16}, {25, ENUM},   {39, ENUM}};
const Field SESSION[] = {{253, UINT32}, {0, ENUM},   {1, ENUM},   {2, UINT32},  {7, UINT32},  {8, UINT32},
                         {9, UINT32},   {11, UINT16}, {20, UINT16}, {21, UINT16}, {22, UINT16}, {18, UINT8},
                         {16, UINT8},   {17, UINT8},  {14, UINT16}, {15, UINT16}, {5, ENUM},    {6, ENUM},
                         {25, UINT16},  {26, UINT16}};
const Field SPORT[] = {{0, ENUM}, {1, ENUM}};
const Field ACTIVITY[] = {{253, UINT32}, {0, UINT32}, {1, UINT16}, {2, ENUM}, {3, ENUM}, {4, ENUM}};

#define COUNT(a) (uint8_t)(sizeof(a) / sizeof(a[0]))

bool writeMessages(Writer& w, RideSource& src, const Summary& sum, uint32_t start) {
  const size_t n = src.count();
  RideSample s;
  if (!src.sample(n - 1, s)) return false;
  const uint32_t startFit = start - FIT_EPOCH;
  const uint32_t endFit = startFit + s.t;

  w.define(0, 0, FILE_ID, COUNT(FILE_ID));
  const uint32_t fileId[] = {4 /* activity */, 255 /* development */, 1, start & 0x7FFFFFFF, startFit};
  w.data(0, fileId);

  w.define(1, 21, EVENT, COUNT(EVENT));
  const uint32_t evStart[] = {startFit, 0 /* timer */, 0 /* start */};
  w.data(1, evStart);

  const bool gps = src.header().hasGps == 1;
  if (gps) w.define(2, 20, RECORD_GPS, COUNT(RECORD_GPS));
  else w.define(2, 20, RECORD, COUNT(RECORD));
  for (size_t i = 0; i < n; i++) {
    if (!src.sample(i, s)) return false;
    const uint32_t alt = u((s.altDm / 10.0 + 500.0) * 5.0);
    const uint32_t hr = s.heartRate ? s.heartRate : 0xFF;
    if (gps) {
      const bool ok = s.lat != NO_POS && s.lon != NO_POS;
      const uint32_t v[] = {startFit + s.t, ok ? (uint32_t)s.lat : 0x7FFFFFFF, ok ? (uint32_t)s.lon : 0x7FFFFFFF,
                            alt, hr, s.cadence, s.distCm, s.speedMmS, s.power};
      w.data(2, v);
    } else {
      const uint32_t v[] = {startFit + s.t, alt, hr, s.cadence, s.distCm, s.speedMmS, s.power};
      w.data(2, v);
    }
  }

  const uint32_t evStop[] = {endFit, 0 /* timer */, 4 /* stop_all */};
  w.data(1, evStop);

  const uint32_t totals[] = {
      sum.duration * 1000, sum.moving * 1000, u(sum.distance * 100), u(sum.kj), sum.avgPower, sum.maxPower,
      u(sum.ascent), orInvalid(sum.avgCad, UINT8), orInvalid(sum.avgHr, UINT8), orInvalid(sum.maxHr, UINT8),
      u(sum.avgSpeed * 1000), u(sum.maxSpeed * 1000)};

  w.define(3, 19, LAP, COUNT(LAP));
  uint32_t lap[COUNT(LAP)] = {endFit, 9 /* lap */, 1 /* stop */, startFit};
  memcpy(lap + 4, totals, sizeof(totals));
  lap[16] = SPORT_CYCLING;
  lap[17] = SUB_SPORT_VIRTUAL;
  w.data(3, lap);

  w.define(4, 18, SESSION, COUNT(SESSION));
  uint32_t ses[COUNT(SESSION)] = {endFit, 8 /* session */, 1 /* stop */, startFit};
  memcpy(ses + 4, totals, sizeof(totals));
  ses[16] = SPORT_CYCLING;
  ses[17] = SUB_SPORT_VIRTUAL;
  ses[18] = 0;  // first lap index
  ses[19] = 1;  // number of laps
  w.data(4, ses);

  w.define(5, 12, SPORT, COUNT(SPORT));
  const uint32_t sport[] = {SPORT_CYCLING, SUB_SPORT_VIRTUAL};
  w.data(5, sport);

  w.define(6, 34, ACTIVITY, COUNT(ACTIVITY));
  const uint32_t act[] = {endFit, sum.moving * 1000, 1, 0 /* manual */, 26 /* activity */, 1 /* stop */};
  w.data(6, act);
  return true;
}

}  // namespace

Summary summarize(RideSource& src) {
  Summary sum;
  const size_t n = src.count();
  if (!n) return sum;
  double p = 0, cad = 0, hr = 0;
  size_t cadN = 0, hrN = 0;
  RideSample s, prev;
  for (size_t i = 0; i < n; i++) {
    if (!src.sample(i, s)) break;
    p += s.power;
    if (s.power > sum.maxPower) sum.maxPower = s.power;
    if (s.speedMmS / 1000.0 > sum.maxSpeed) sum.maxSpeed = s.speedMmS / 1000.0;
    if (s.cadence) { cad += s.cadence; cadN++; }
    if (s.heartRate) { hr += s.heartRate; hrN++; if (s.heartRate > sum.maxHr) sum.maxHr = s.heartRate; }
    if (i > 0 && s.altDm > prev.altDm) sum.ascent += (s.altDm - prev.altDm) / 10.0;
    prev = s;
  }
  sum.duration = prev.t + 1;
  sum.moving = (uint32_t)n;
  sum.distance = prev.distCm / 100.0;
  sum.avgPower = (uint16_t)llround(p / n);
  sum.kj = p / 1000.0;
  sum.avgCad = cadN ? (uint8_t)llround(cad / cadN) : 0;
  sum.avgHr = hrN ? (uint8_t)llround(hr / hrN) : 0;
  sum.avgSpeed = sum.moving ? sum.distance / sum.moving : 0;
  return sum;
}

size_t encode(RideSource& src, ByteSink& out, uint32_t fallbackStart) {
  if (!src.count()) return 0;
  const Summary sum = summarize(src);
  uint32_t start = src.header().startUnix;
  if (start < 1600000000UL) start = fallbackStart - sum.duration;

  // pass 1: measure the data size
  Writer counter(nullptr);
  if (!writeMessages(counter, src, sum, start)) return 0;
  const uint32_t dataSize = counter.size();

  // file header
  uint8_t h[14] = {14, 0x20, 2132 & 0xFF, 2132 >> 8,
                   (uint8_t)dataSize, (uint8_t)(dataSize >> 8), (uint8_t)(dataSize >> 16), (uint8_t)(dataSize >> 24),
                   '.', 'F', 'I', 'T', 0, 0};
  uint16_t hc = 0;
  for (int i = 0; i < 12; i++) hc = crcByte(hc, h[i]);
  h[12] = hc & 0xFF;
  h[13] = hc >> 8;
  if (!out.write(h, sizeof(h))) return 0;
  uint16_t fileCrc = 0;
  for (int i = 0; i < 14; i++) fileCrc = crcByte(fileCrc, h[i]);

  // pass 2: write the data, CRC continues over the header
  Writer w(&out);
  w.setCrc(fileCrc);
  if (!writeMessages(w, src, sum, start)) return 0;
  w.flush();
  if (!w.ok()) return 0;
  const uint16_t c = w.crc();
  const uint8_t tail[2] = {(uint8_t)(c & 0xFF), (uint8_t)(c >> 8)};
  if (!out.write(tail, 2)) return 0;
  return 14 + dataSize + 2;
}

}  // namespace fit
