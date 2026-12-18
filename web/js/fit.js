// Ride files from the ESP32 -> Garmin FIT activity files.
//
// Every ride is written as sport "cycling" / sub sport "virtual_activity",
// so Strava, Garmin Connect & co. list it as a virtual (indoor) ride - also
// when the samples carry real GPS coordinates (then a map is shown).

const HEADER_SIZE = 64;
const SAMPLE_SIZE = 24;
const NO_POS = 0x7fffffff;
const FIT_EPOCH = 631065600; // 1989-12-31T00:00:00Z in unix seconds

// ------------------------------------------------------------ ride file
export function parseRide(buffer) {
  const dv = new DataView(buffer);
  if (buffer.byteLength < HEADER_SIZE) throw new Error("Datei zu kurz");
  const magic = String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2), dv.getUint8(3));
  if (magic !== "RTR1") throw new Error("Unbekanntes Dateiformat");
  const nameBytes = new Uint8Array(buffer, 12, 48);
  const end = nameBytes.indexOf(0);
  const name = new TextDecoder().decode(end >= 0 ? nameBytes.subarray(0, end) : nameBytes);
  const header = {
    mode: dv.getUint8(5),
    gps: dv.getUint8(6) === 1,
    start: dv.getUint32(8, true),
    name,
  };
  const n = Math.floor((buffer.byteLength - HEADER_SIZE) / SAMPLE_SIZE);
  const samples = new Array(n);
  for (let i = 0; i < n; i++) {
    const o = HEADER_SIZE + i * SAMPLE_SIZE;
    samples[i] = {
      t: dv.getUint32(o, true),
      lat: dv.getInt32(o + 4, true),
      lon: dv.getInt32(o + 8, true),
      dist: dv.getUint32(o + 12, true) / 100,
      power: dv.getUint16(o + 16, true),
      speed: dv.getUint16(o + 18, true) / 1000,
      alt: dv.getInt16(o + 20, true) / 10,
      cad: dv.getUint8(o + 22),
      hr: dv.getUint8(o + 23),
    };
  }
  return { header, samples };
}

export function summarize(ride) {
  const s = ride.samples;
  const sum = { duration: 0, moving: s.length, distance: 0, avgPower: 0, maxPower: 0, avgCad: 0, avgHr: 0, maxHr: 0, ascent: 0, kj: 0, avgSpeed: 0, maxSpeed: 0 };
  if (!s.length) return sum;
  let p = 0, cad = 0, cadN = 0, hr = 0, hrN = 0;
  for (let i = 0; i < s.length; i++) {
    const x = s[i];
    p += x.power;
    sum.maxPower = Math.max(sum.maxPower, x.power);
    sum.maxSpeed = Math.max(sum.maxSpeed, x.speed);
    if (x.cad > 0) { cad += x.cad; cadN++; }
    if (x.hr > 0) { hr += x.hr; hrN++; sum.maxHr = Math.max(sum.maxHr, x.hr); }
    if (i > 0 && x.alt > s[i - 1].alt) sum.ascent += x.alt - s[i - 1].alt;
  }
  sum.duration = s[s.length - 1].t + 1;
  sum.distance = s[s.length - 1].dist;
  sum.avgPower = Math.round(p / s.length);
  sum.kj = p / 1000; // 1 sample per second
  sum.avgCad = cadN ? Math.round(cad / cadN) : 0;
  sum.avgHr = hrN ? Math.round(hr / hrN) : 0;
  sum.avgSpeed = sum.moving ? sum.distance / sum.moving : 0;
  return sum;
}

// ------------------------------------------------------------ FIT writer
const T = {
  enum: [0x00, 1], uint8: [0x02, 1], uint16: [0x84, 2], sint32: [0x85, 4], uint32: [0x86, 4], uint32z: [0x8c, 4],
};
const INVALID = { 0x00: 0xff, 0x02: 0xff, 0x84: 0xffff, 0x85: 0x7fffffff, 0x86: 0xffffffff, 0x8c: 0 };

const CRC_TABLE = [0x0000, 0xcc01, 0xd801, 0x1400, 0xf001, 0x3c00, 0x2800, 0xe401, 0xa001, 0x6c00, 0x7800, 0xb401, 0x5000, 0x9c01, 0x8801, 0x4400];
function crc16(bytes, start = 0, end = bytes.length) {
  let crc = 0;
  for (let i = start; i < end; i++) {
    const b = bytes[i];
    let tmp = CRC_TABLE[crc & 0xf];
    crc = (crc >> 4) & 0x0fff;
    crc = crc ^ tmp ^ CRC_TABLE[b & 0xf];
    tmp = CRC_TABLE[crc & 0xf];
    crc = (crc >> 4) & 0x0fff;
    crc = crc ^ tmp ^ CRC_TABLE[(b >> 4) & 0xf];
  }
  return crc;
}

class FitWriter {
  constructor() {
    this.buf = new Uint8Array(64 * 1024);
    this.len = 0;
    this.defs = {};
  }
  ensure(n) {
    if (this.len + n <= this.buf.length) return;
    const nb = new Uint8Array(Math.max(this.buf.length * 2, this.len + n));
    nb.set(this.buf.subarray(0, this.len));
    this.buf = nb;
  }
  u8(v) { this.ensure(1); this.buf[this.len++] = v & 0xff; }
  num(v, size) {
    this.ensure(size);
    for (let i = 0; i < size; i++) this.buf[this.len++] = (v / 2 ** (8 * i)) & 0xff;
  }
  // fields: [[fieldNumber, typeName], ...]
  define(local, globalNum, fields) {
    this.u8(0x40 | local);
    this.u8(0); // reserved
    this.u8(0); // little endian
    this.num(globalNum, 2);
    this.u8(fields.length);
    for (const [num, type] of fields) {
      this.u8(num);
      this.u8(T[type][1]);
      this.u8(T[type][0]);
    }
    this.defs[local] = fields;
  }
  // values in the same order as the definition (null/undefined = invalid)
  data(local, values) {
    this.u8(local);
    const fields = this.defs[local];
    fields.forEach(([, type], i) => {
      const [base, size] = T[type];
      let v = values[i];
      if (v == null || Number.isNaN(v)) v = INVALID[base];
      v = Math.round(v);
      if (v < 0) v += 2 ** (8 * size); // two's complement for signed types
      this.num(v, size);
    });
  }
  finish() {
    const data = this.buf.subarray(0, this.len);
    const out = new Uint8Array(14 + data.length + 2);
    const dv = new DataView(out.buffer);
    out[0] = 14;
    out[1] = 0x20;                    // protocol 2.0
    dv.setUint16(2, 2132, true);      // profile 21.32
    dv.setUint32(4, data.length, true);
    out.set([0x2e, 0x46, 0x49, 0x54], 8); // ".FIT"
    dv.setUint16(12, crc16(out, 0, 12), true);
    out.set(data, 14);
    dv.setUint16(14 + data.length, crc16(out, 0, 14 + data.length), true);
    return out;
  }
}

// Global message numbers / enums from the FIT profile
const MSG = { file_id: 0, sport: 12, session: 18, lap: 19, record: 20, event: 21, activity: 34 };
const SPORT_CYCLING = 2;
const SUB_SPORT_VIRTUAL = 58;

export function buildFit(ride, { tzOffsetSec = 0, fallbackStart = null } = {}) {
  const s = ride.samples;
  if (!s.length) throw new Error("Fahrt enthält keine Daten");
  const sum = summarize(ride);
  let start = ride.header.start;
  if (!start || start < 1600000000) start = fallbackStart || Math.floor(Date.now() / 1000) - sum.duration;
  const ts = (t) => start + t - FIT_EPOCH;
  const startFit = ts(0);
  const endFit = ts(s[s.length - 1].t);
  const w = new FitWriter();

  w.define(0, MSG.file_id, [[0, "enum"], [1, "uint16"], [2, "uint16"], [3, "uint32z"], [4, "uint32"]]);
  w.data(0, [4 /* activity */, 255 /* development */, 1, start & 0x7fffffff, startFit]);

  w.define(1, MSG.event, [[253, "uint32"], [0, "enum"], [1, "enum"]]);
  w.data(1, [startFit, 0 /* timer */, 0 /* start */]);

  const gps = ride.header.gps;
  const recordFields = [[253, "uint32"], [2, "uint16"], [3, "uint8"], [4, "uint8"], [5, "uint32"], [6, "uint16"], [7, "uint16"]];
  if (gps) recordFields.splice(1, 0, [0, "sint32"], [1, "sint32"]);
  w.define(2, MSG.record, recordFields);
  for (const x of s) {
    const v = [ts(x.t)];
    if (gps) {
      const ok = x.lat !== NO_POS && x.lon !== NO_POS;
      v.push(ok ? x.lat : null, ok ? x.lon : null);
    }
    v.push((x.alt + 500) * 5, x.hr || null, x.cad, x.dist * 100, x.speed * 1000, x.power);
    w.data(2, v);
  }

  w.data(1, [endFit, 0 /* timer */, 4 /* stop_all */]);

  const totals = [
    sum.duration * 1000, sum.moving * 1000, sum.distance * 100, Math.round(sum.kj), sum.avgPower, sum.maxPower,
    Math.round(sum.ascent), sum.avgCad || null, sum.avgHr || null, sum.maxHr || null, sum.avgSpeed * 1000, sum.maxSpeed * 1000,
  ];
  // lap
  w.define(3, MSG.lap, [
    [253, "uint32"], [0, "enum"], [1, "enum"], [2, "uint32"],
    [7, "uint32"], [8, "uint32"], [9, "uint32"], [11, "uint16"], [19, "uint16"], [20, "uint16"],
    [21, "uint16"], [17, "uint8"], [15, "uint8"], [16, "uint8"], [13, "uint16"], [14, "uint16"],
    [25, "enum"], [39, "enum"],
  ]);
  w.data(3, [endFit, 9 /* lap */, 1 /* stop */, startFit, ...totals, SPORT_CYCLING, SUB_SPORT_VIRTUAL]);

  // session
  w.define(4, MSG.session, [
    [253, "uint32"], [0, "enum"], [1, "enum"], [2, "uint32"],
    [7, "uint32"], [8, "uint32"], [9, "uint32"], [11, "uint16"], [20, "uint16"], [21, "uint16"],
    [22, "uint16"], [18, "uint8"], [16, "uint8"], [17, "uint8"], [14, "uint16"], [15, "uint16"],
    [5, "enum"], [6, "enum"], [25, "uint16"], [26, "uint16"],
  ]);
  w.data(4, [endFit, 8 /* session */, 1 /* stop */, startFit, ...totals, SPORT_CYCLING, SUB_SPORT_VIRTUAL, 0, 1]);

  // sport
  w.define(5, MSG.sport, [[0, "enum"], [1, "enum"]]);
  w.data(5, [SPORT_CYCLING, SUB_SPORT_VIRTUAL]);

  // activity
  w.define(6, MSG.activity, [[253, "uint32"], [0, "uint32"], [1, "uint16"], [2, "enum"], [3, "enum"], [4, "enum"], [5, "uint32"]]);
  w.data(6, [endFit, sum.moving * 1000, 1, 0 /* manual */, 26 /* activity */, 1 /* stop */, endFit + tzOffsetSec]);

  return w.finish();
}

export function fitFileName(ride) {
  const start = ride.header.start > 1600000000 ? new Date(ride.header.start * 1000) : new Date();
  const p = (n) => String(n).padStart(2, "0");
  const date = `${start.getFullYear()}-${p(start.getMonth() + 1)}-${p(start.getDate())}_${p(start.getHours())}${p(start.getMinutes())}`;
  const name = (ride.header.name || "fahrt").toLowerCase()
    .replace(/ä/g, "ae").replace(/ö/g, "oe").replace(/ü/g, "ue").replace(/ß/g, "ss")
    .replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 30);
  return `${date}_${name || "fahrt"}.fit`;
}
