// Development mock of the ESP32 firmware: serves web/ and emulates the REST
// API + WebSocket with a simulated rider, so the UI can be developed in a
// desktop browser without hardware.
//
//   cd tools && npm install && node mock_server.mjs  ->  http://localhost:8080
//
// The ride physics mirror src/ride_engine.cpp.

import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { WebSocketServer } from "ws";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const WEB = path.join(ROOT, "web");
const DATA = path.join(ROOT, "tools", ".mockdata");
fs.mkdirSync(path.join(DATA, "routes"), { recursive: true });
fs.mkdirSync(path.join(DATA, "rides"), { recursive: true });
const PORT = Number(process.env.PORT || 8080);

const GEARS = [0.75, 0.87, 0.99, 1.11, 1.23, 1.38, 1.53, 1.68, 1.86, 2.04, 2.22, 2.40,
  2.61, 2.82, 3.03, 3.24, 3.49, 3.74, 3.99, 4.24, 4.54, 4.84, 5.14, 5.49];

const settings = { riderKg: 75, bikeKg: 9, ftp: 200, wheelMm: 2105, difficulty: 100, startGear: 12, cda: 0.32, crr: 0.004, trainerName: "VAN RYSEL D500", trainerAddr: "aa:bb:cc:dd:ee:ff|1", hostname: "trainer" };

const ride = {
  mode: "idle", paused: false, fin: false, v: 0, d: 0, el: 0, kj: 0, asc: 0, lastE: null,
  grade: 0, freeGrade: 0, gear: 12, target: 0, smooth: 0, routeId: "", routeName: "", route: null,
  steps: [], wi: 0, ws: 0, bias: 0, en: 0, err: "",
};
const rider = { cad: 0, power: 0, hr: 0 };
const click = { c: 0, k: 0, pairUntil: 0 };
const stravaMock = { avail: 1, cfg: 0, con: 0, cid: "", ath: "", auto: 1, busy: "", msg: "" };
const stravaRides = {};

function loadRoute(id) {
  const txt = fs.readFileSync(path.join(DATA, "routes", `${id}.json`), "utf8");
  const j = JSON.parse(txt);
  const d = [0], e = [j.pts[0][2]], x = [j.pts[0][0]], y = [j.pts[0][1]];
  for (let i = 1; i < j.pts.length; i++) {
    d.push(d[i - 1] + Math.hypot(j.pts[i][0] - j.pts[i - 1][0], j.pts[i][1] - j.pts[i - 1][1]));
    e.push(j.pts[i][2]); x.push(j.pts[i][0]); y.push(j.pts[i][1]);
  }
  const geo = Number.isFinite(j.lat0) && Number.isFinite(j.lon0);
  return { name: j.name, d, e, x, y, len: d[d.length - 1], geo, lat0: j.lat0, lon0: j.lon0 };
}
function elevAt(r, s) {
  if (s <= 0) return r.e[0];
  if (s >= r.len) return r.e[r.e.length - 1];
  let lo = 0, hi = r.d.length - 1;
  while (hi - lo > 1) { const m = (lo + hi) >> 1; if (r.d[m] <= s) lo = m; else hi = m; }
  const t = (s - r.d[lo]) / (r.d[hi] - r.d[lo] || 1);
  return r.e[lo] + (r.e[hi] - r.e[lo]) * t;
}
function posAt(r, s) {
  if (!r.geo) return null;
  s = Math.max(0, Math.min(r.len, s));
  let lo = 0, hi = r.d.length - 1;
  while (hi - lo > 1) { const m = (lo + hi) >> 1; if (r.d[m] <= s) lo = m; else hi = m; }
  const t = (s - r.d[lo]) / (r.d[hi] - r.d[lo] || 1);
  const x = r.x[lo] + (r.x[hi] - r.x[lo]) * t, y = r.y[lo] + (r.y[hi] - r.y[lo]) * t;
  const ky = Math.PI / 180 * 6371000, kx = Math.cos(r.lat0 * Math.PI / 180) * ky;
  return [r.lat0 + y / ky, r.lon0 + x / kx];
}

// --- recorder (same binary format as src/ride_recorder.h)
const rec = { id: "", file: null, start: 0, acc: 0, buf: [] };
function recStart(name, mode, gps, ts) {
  rec.id = String(ts || Math.floor(Date.now() / 1000));
  rec.file = path.join(DATA, "rides", `${rec.id}.bin`);
  rec.start = Date.now(); rec.acc = 0;
  const h = Buffer.alloc(64);
  h.write("RTR1", 0, "ascii"); h[4] = 1; h[5] = mode; h[6] = gps ? 1 : 0;
  h.writeUInt32LE(ts >>> 0, 8);
  h.write(name.slice(0, 47), 12, "utf8");
  fs.writeFileSync(rec.file, h);
}
function recSample(dt) {
  if (!rec.file) return;
  rec.acc += dt;
  if (rec.acc < 1) return;
  rec.acc -= 1;
  const b = Buffer.alloc(24);
  const speedup = process.env.FAST ? 10 : 1;
  b.writeUInt32LE(Math.floor((Date.now() - rec.start) / 1000 * speedup), 0);
  const pos = ride.mode === "route" ? posAt(ride.route, ride.d) : null;
  const semi = (deg) => Math.round(deg * 2147483648 / 180);
  b.writeInt32LE(pos ? semi(pos[0]) : 0x7fffffff, 4);
  b.writeInt32LE(pos ? semi(pos[1]) : 0x7fffffff, 8);
  b.writeUInt32LE(Math.round(ride.d * 100), 12);
  b.writeUInt16LE(Math.max(0, rider.power), 16);
  b.writeUInt16LE(Math.round(ride.v * 1000), 18);
  const alt = ride.mode === "route" ? elevAt(ride.route, ride.d) : 0;
  b.writeInt16LE(Math.round(alt * 10), 20);
  b[22] = Math.round(rider.cad); b[23] = rider.hr;
  fs.appendFileSync(rec.file, b);
}
function recFinish() { rec.file = null; }

function gradeAt(r, s) {
  let a = s - 15, b = s + 15;
  if (a < 0) { a = 0; b = 30; }
  if (b > r.len) { b = r.len; a = Math.max(0, r.len - 30); }
  return Math.max(-30, Math.min(30, (elevAt(r, b) - elevAt(r, a)) / (b - a) * 100));
}
const mass = () => settings.riderKg + settings.bikeKg;
function resist(v, g) {
  const th = Math.atan(g / 100);
  return mass() * 9.81 * (Math.sin(th) + settings.crr * Math.cos(th)) + 0.5 * 1.2 * settings.cda * v * v;
}
function speedFromPower(p) {
  if (p <= 1) return 0;
  const a = 0.5 * 1.2 * settings.cda, b = mass() * 9.81 * settings.crr;
  let v = 8;
  for (let i = 0; i < 12; i++) { v -= (a * v ** 3 + b * v - p) / (3 * a * v * v + b); v = Math.max(0.1, v); }
  return v;
}

function reset() {
  Object.assign(ride, { paused: false, fin: false, v: 0, d: 0, el: 0, kj: 0, asc: 0, lastE: null, grade: 0, target: 0, smooth: 0, wi: 0, ws: 0, bias: 0, gear: settings.startGear });
}

let t0 = Date.now();
function tick() {
  const now = Date.now();
  const dt = Math.min(1, (now - t0) / 1000);
  t0 = now;
  // simulated rider: steady ~88 rpm with noise; power follows the ERG target
  const active = ride.mode !== "idle" && !ride.paused && !ride.fin;
  rider.cad = active ? 86 + 4 * Math.sin(now / 3000) + Math.random() * 2 : 0;
  rider.power = active ? Math.round(ride.smooth * (0.97 + Math.random() * 0.06)) : 0;
  rider.hr = active ? Math.round(110 + rider.power / 6) : 0;
  if (!active) return;

  let target = 0;
  if (ride.mode === "workout") {
    ride.grade = 0;
    ride.v = speedFromPower(rider.power);
    ride.ws += dt * (process.env.FAST ? 20 : 1);
    while (ride.wi < ride.steps.length && ride.ws >= ride.steps[ride.wi][0]) { ride.ws -= ride.steps[ride.wi][0]; ride.wi++; }
    if (ride.wi >= ride.steps.length) { ride.fin = true; recFinish(); return; }
    const [sec, a, b] = ride.steps[ride.wi];
    target = settings.ftp * (a + (b - a) * (ride.ws / sec)) / 100 * (1 + ride.bias * 0.05);
    // mock: power responds immediately to target
    rider.power = Math.round(target);
  } else {
    const real = ride.mode === "route" ? gradeAt(ride.route, ride.d) : ride.freeGrade;
    ride.grade = real * settings.difficulty / 100;
    const ped = rider.cad / 60 * GEARS[ride.gear - 1] * settings.wheelMm / 1000;
    if (rider.cad > 5 && ped >= ride.v - 0.3) { ride.v = ped; target = Math.max(0, resist(ride.v, ride.grade) * ride.v); }
    else { ride.v = Math.max(0, ride.v - resist(ride.v, ride.grade) / mass() * dt); }
  }
  const speedup = process.env.FAST ? 10 : 1;
  ride.d += ride.v * dt * speedup;
  ride.el += dt * speedup;
  ride.kj += rider.power * dt / 1000;
  if (ride.mode === "route") {
    if (ride.d >= ride.route.len) { ride.d = ride.route.len; ride.fin = true; ride.v = 0; recFinish(); return; }
    const e = elevAt(ride.route, ride.d);
    if (ride.lastE != null && e > ride.lastE) ride.asc += e - ride.lastE;
    ride.lastE = e;
  }
  recSample(dt * (process.env.FAST ? 10 : 1));
  ride.target = Math.min(1500, target);
  ride.smooth += (ride.target - ride.smooth) * Math.min(1, dt / 0.5);
}

function status() {
  const st = {
    t: "st", tr: { s: "ready", n: settings.trainerName, pw: 1, sim: 1 },
    ck: { c: click.c, k: click.k, p: Date.now() < click.pairUntil ? 1 : 0, b: click.c ? 84 : -1 },
    m: ride.mode, pa: ride.paused ? 1 : 0, fin: ride.fin ? 1 : 0,
    el: +ride.el.toFixed(1), d: +ride.d.toFixed(1), v: +(ride.v * 3.6).toFixed(2),
    p: rider.power, c: Math.round(rider.cad), hr: rider.hr, g: ride.gear, gr: +ride.grade.toFixed(1),
    tp: Math.round(ride.smooth), kj: +ride.kj.toFixed(1), ap: ride.el > 1 ? Math.round(ride.kj * 1000 / ride.el) : 0,
    asc: Math.round(ride.asc), fg: ride.freeGrade, rid: ride.routeId, ri: rec.id,
    rn: ride.mode === "workout" ? ride.routeName : (ride.route ? ride.route.name : ""),
    rl: ride.route ? Math.round(ride.route.len) : 0, en: ride.en, err: ride.err,
  };
  if (ride.mode === "workout") {
    const rem = ride.steps.slice(ride.wi).reduce((a, s) => a + s[0], 0) - ride.ws;
    Object.assign(st, { wi: ride.wi, wc: ride.steps.length, ws: Math.round(ride.ws), wr: ride.wi < ride.steps.length ? Math.round(ride.steps[ride.wi][0] - ride.ws) : 0, wt: Math.max(0, Math.round(rem)), b: ride.bias * 5 });
  }
  return st;
}

function command(c) {
  switch (c.c) {
    case "shift":
      if (ride.mode === "workout") ride.bias = Math.max(-6, Math.min(6, ride.bias + (c.d > 0 ? 1 : -1)));
      else ride.gear = Math.max(1, Math.min(24, ride.gear + (c.d > 0 ? 1 : -1)));
      break;
    case "gear": ride.gear = Math.max(1, Math.min(24, c.v)); break;
    case "grade": ride.freeGrade = Math.max(-10, Math.min(20, Math.round((ride.freeGrade + c.d) * 2) / 2)); break;
    case "bias": ride.bias = Math.max(-6, Math.min(6, ride.bias + (c.d > 0 ? 1 : -1))); break;
    case "pause": if (ride.mode !== "idle" && !ride.fin) ride.paused = !ride.paused; break;
    case "stop": ride.mode = "idle"; ride.paused = false; recFinish(); break;
  }
}

const MIME = { ".html": "text/html; charset=utf-8", ".css": "text/css", ".js": "text/javascript", ".svg": "image/svg+xml", ".json": "application/json" };

function body(req) {
  return new Promise((res) => { let b = ""; req.on("data", (c) => (b += c)); req.on("end", () => res(b)); });
}
function json(res, obj, code = 200) {
  res.writeHead(code, { "Content-Type": "application/json" });
  res.end(JSON.stringify(obj));
}

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, "http://x");
  const p = url.pathname;
  try {
    if (p === "/api/info") return json(res, { version: "0.1.0-mock", ip: process.env.MOCK_AP ? "192.168.4.1" : "127.0.0.1", ap: !!process.env.MOCK_AP, wifiErr: process.env.MOCK_AP ? "Anmeldung abgelehnt - Passwort falsch oder Router auf \"nur WPA3\"? · Netz gefunden: Kanal 6, -58 dBm, WPA2/WPA3" : "", host: "trainer", ssid: "Heimnetz", rssi: -55, heap: 180000, fsUsed: 40960, fsTotal: 1441792 });
    if (p === "/api/status") return json(res, status());
    if (p === "/api/settings" && req.method === "GET") return json(res, settings);
    if (p === "/api/settings") { Object.assign(settings, JSON.parse(await body(req))); return json(res, { ok: true }); }
    if (p === "/api/trainer/scan" || p === "/api/trainer/forget" || p === "/api/reboot") return json(res, { ok: true });
    if (p === "/api/click/pair") {
      click.pairUntil = Date.now() + 4000;
      setTimeout(() => { click.c = 2; click.k = 2; }, 3000);
      return json(res, { ok: true });
    }
    if (p === "/api/click/forget") { click.c = 0; click.k = 0; return json(res, { ok: true }); }
    if (p === "/api/trainer/devices") return json(res, [{ name: "VAN RYSEL D500", address: "aa:bb:cc:dd:ee:ff|1", rssi: -61 }]);
    if (p === "/api/trainer/connect") return json(res, { ok: true });
    if (p === "/api/wifi/scan") return json(res, { scanning: false, networks: [{ ssid: "Heimnetz", rssi: -50, open: false }, { ssid: "Nachbar", rssi: -80, open: false }] });
    if (p === "/api/routes" && req.method === "GET") {
      const list = fs.readdirSync(path.join(DATA, "routes")).filter((f) => f.endsWith(".json")).map((f) => {
        const j = JSON.parse(fs.readFileSync(path.join(DATA, "routes", f), "utf8"));
        return { id: f.slice(0, -5), name: j.name, len: j.len, asc: j.asc, src: j.src };
      });
      return json(res, list);
    }
    if (p === "/api/routes" && req.method === "POST") {
      const id = url.searchParams.get("id");
      if (!/^[a-zA-Z0-9_-]{1,40}$/.test(id || "")) return json(res, { ok: false, error: "invalid id" }, 400);
      fs.writeFileSync(path.join(DATA, "routes", `${id}.json`), await body(req));
      return json(res, { ok: true });
    }
    if (p === "/api/routes" && req.method === "DELETE") {
      fs.rmSync(path.join(DATA, "routes", `${url.searchParams.get("id")}.json`), { force: true });
      return json(res, { ok: true });
    }
    if (p.startsWith("/routes/")) {
      const f = path.join(DATA, "routes", path.basename(p));
      if (!fs.existsSync(f)) return json(res, { error: "nf" }, 404);
      res.writeHead(200, { "Content-Type": "application/json" });
      return res.end(fs.readFileSync(f));
    }
    if (p === "/api/strava") return json(res, stravaMock);
    if (p === "/api/strava/config") { const b = JSON.parse(await body(req)); Object.assign(stravaMock, { cid: b.clientId, cfg: 1, auto: b.auto ? 1 : 0 }); return json(res, { ok: true }); }
    if (p === "/strava/callback") { Object.assign(stravaMock, { con: 1, ath: "Lucas Rolle", msg: "Verbunden als Lucas Rolle" }); res.writeHead(302, { Location: "/?strava=ok" }); return res.end(); }
    if (p === "/api/strava/code") { Object.assign(stravaMock, { con: 1, ath: "Lucas Rolle" }); return json(res, { ok: true }); }
    if (p === "/api/strava/disconnect") { Object.assign(stravaMock, { con: 0, ath: "", msg: "Getrennt" }); return json(res, { ok: true }); }
    if (p === "/api/strava/upload") {
      const id = url.searchParams.get("id");
      stravaMock.busy = id;
      setTimeout(() => { stravaMock.busy = ""; stravaRides[id] = { s: "ok", a: "123456" }; stravaMock.msg = "Letzte Fahrt hochgeladen"; }, 3000);
      return json(res, { ok: true });
    }
    if (p === "/api/rides" && req.method === "GET") {
      const list = fs.readdirSync(path.join(DATA, "rides")).filter((f) => f.endsWith(".bin")).map((f) => {
        const buf = fs.readFileSync(path.join(DATA, "rides", f));
        const n = Math.floor((buf.length - 64) / 24);
        const last = n ? 64 + (n - 1) * 24 : -1;
        const nameRaw = buf.subarray(12, 60);
        const z = nameRaw.indexOf(0);
        const sid = f.slice(0, -4);
        return { strava: stravaRides[sid], id: f.slice(0, -4), name: nameRaw.subarray(0, z < 0 ? 48 : z).toString("utf8"), mode: buf[5], gps: buf[6], start: buf.readUInt32LE(8), dur: last >= 0 ? buf.readUInt32LE(last) : 0, dist: last >= 0 ? Math.round(buf.readUInt32LE(last + 12) / 100) : 0, n, size: buf.length };
      });
      return json(res, list);
    }
    if (p === "/api/rides" && req.method === "DELETE") {
      fs.rmSync(path.join(DATA, "rides", `${url.searchParams.get("id")}.bin`), { force: true });
      return json(res, { ok: true });
    }
    if (p.startsWith("/rides/")) {
      const f = path.join(DATA, "rides", path.basename(p));
      if (!fs.existsSync(f)) return json(res, { error: "nf" }, 404);
      res.writeHead(200, { "Content-Type": "application/octet-stream" });
      return res.end(fs.readFileSync(f));
    }
    if (p === "/workout.json") return json(res, { name: ride.routeName, steps: ride.steps });
    if (p === "/api/ride/start") {
      const b = JSON.parse(await body(req));
      reset();
      if (b.type === "free") { ride.mode = "free"; ride.route = null; ride.routeId = ""; ride.freeGrade = 0; recStart("FREIE FAHRT", 1, false, b.ts); }
      else if (b.type === "route") { ride.route = loadRoute(b.id); ride.routeId = b.id; ride.mode = "route"; recStart(ride.route.name, 2, ride.route.geo, b.ts); }
      else if (b.type === "workout") { ride.steps = b.steps; ride.routeName = b.name; ride.route = null; ride.routeId = ""; ride.mode = "workout"; recStart(b.name, 3, false, b.ts); }
      return json(res, { ok: true });
    }
    if (p === "/api/ride/stop") { command({ c: "stop" }); return json(res, { ok: true }); }
    if (p === "/api/ride/pause") { command({ c: "pause" }); return json(res, { ok: true }); }

    const file = path.join(WEB, p === "/" ? "index.html" : p);
    if (file.startsWith(WEB) && fs.existsSync(file) && fs.statSync(file).isFile()) {
      res.writeHead(200, { "Content-Type": MIME[path.extname(file)] || "application/octet-stream", "Cache-Control": "no-cache" });
      return res.end(fs.readFileSync(file));
    }
    res.writeHead(404); res.end("not found");
  } catch (e) {
    json(res, { ok: false, error: String(e.message || e) }, 500);
  }
});

const wss = new WebSocketServer({ server, path: "/ws" });
wss.on("connection", (ws) => {
  ws.send(JSON.stringify(status()));
  ws.on("message", (m) => { try { command(JSON.parse(String(m))); } catch { /* ignore */ } });
});

setInterval(() => {
  tick();
  const s = JSON.stringify(status());
  for (const c of wss.clients) if (c.readyState === 1) c.send(s);
}, 250);

server.listen(PORT, () => console.log(`mock ESP32 on http://localhost:${PORT}`));
