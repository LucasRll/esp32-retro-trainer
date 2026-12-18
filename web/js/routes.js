// Route handling: standard (made-up) routes, routes from start/destination
// via OpenStreetMap services, and GPX import.
//
// Route object: { name, src, pts: [[x, y, e], ...] }   x/y = metres east/north, e = elevation (m)
// prepare() adds: d[] (cumulative distance), len, asc, minE, maxE

const R_EARTH = 6371000;

// ---------------------------------------------------------------- helpers
export function prepare(route) {
  const p = route.pts;
  const d = new Float64Array(p.length);
  let asc = 0, minE = Infinity, maxE = -Infinity;
  for (let i = 0; i < p.length; i++) {
    if (i > 0) {
      d[i] = d[i - 1] + Math.hypot(p[i][0] - p[i - 1][0], p[i][1] - p[i - 1][1]);
      const de = p[i][2] - p[i - 1][2];
      if (de > 0) asc += de;
    }
    minE = Math.min(minE, p[i][2]);
    maxE = Math.max(maxE, p[i][2]);
  }
  route.d = d;
  route.len = d[d.length - 1] || 0;
  route.asc = asc;
  route.minE = minE;
  route.maxE = maxE;
  return route;
}

// Interpolated point at distance s -> {x, y, e, i, hx, hy} (hx/hy = heading unit vector)
export function pointAt(route, s) {
  const d = route.d, p = route.pts, n = p.length;
  if (s <= 0) return seg(0, 0);
  if (s >= route.len) return seg(n - 2, 1);
  let lo = 0, hi = n - 1;
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    if (d[mid] <= s) lo = mid; else hi = mid;
  }
  const span = d[hi] - d[lo];
  return seg(lo, span > 0 ? (s - d[lo]) / span : 0);

  function seg(i, t) {
    const a = p[i], b = p[Math.min(i + 1, n - 1)];
    const dx = b[0] - a[0], dy = b[1] - a[1];
    const l = Math.hypot(dx, dy) || 1;
    return {
      x: a[0] + dx * t, y: a[1] + dy * t, e: a[2] + (b[2] - a[2]) * t,
      i, hx: dx / l, hy: dy / l,
    };
  }
}

export function serialize(route) {
  // "pts" must be the last key (the ESP32 stream-parses it).
  const pts = route.pts.map((q) => `[${q[0].toFixed(1)},${q[1].toFixed(1)},${q[2].toFixed(1)}]`).join(",");
  const meta = { v: 1, name: route.name, src: route.src || "", len: Math.round(route.len), asc: Math.round(route.asc) };
  if (Number.isFinite(route.lat0) && Number.isFinite(route.lon0)) {
    meta.lat0 = +route.lat0.toFixed(7);
    meta.lon0 = +route.lon0.toFixed(7);
  }
  const head = JSON.stringify(meta);
  return `${head.slice(0, -1)},"pts":[${pts}]}`;
}

export function slug(name) {
  const base = name.toLowerCase()
    .replace(/ä/g, "ae").replace(/ö/g, "oe").replace(/ü/g, "ue").replace(/ß/g, "ss")
    .replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 24) || "route";
  return `${base}-${Date.now().toString(36)}`;
}

// Resample a polyline (x,y,e|null) to a fixed spacing.
function resample(pts, spacing) {
  const out = [];
  let carry = 0;
  out.push([pts[0][0], pts[0][1], pts[0][2]]);
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1], b = pts[i];
    const l = Math.hypot(b[0] - a[0], b[1] - a[1]);
    if (l < 1e-6) continue;
    let pos = spacing - carry;
    while (pos <= l) {
      const t = pos / l;
      const e = a[2] == null || b[2] == null ? null : a[2] + (b[2] - a[2]) * t;
      out.push([a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, e]);
      pos += spacing;
    }
    carry = l - (pos - spacing);
  }
  const last = pts[pts.length - 1];
  const tail = out[out.length - 1];
  if (Math.hypot(last[0] - tail[0], last[1] - tail[1]) > spacing * 0.3) out.push([last[0], last[1], last[2]]);
  return out;
}

function smoothElevation(pts, windowMeters, spacing) {
  const k = Math.max(1, Math.round(windowMeters / spacing / 2));
  const e = pts.map((p) => p[2]);
  for (let i = 0; i < pts.length; i++) {
    let s = 0, c = 0;
    for (let j = Math.max(0, i - k); j <= Math.min(pts.length - 1, i + k); j++) { s += e[j]; c++; }
    pts[i][2] = s / c;
  }
}

function project(latlon) {
  const lat0 = latlon[0].lat * Math.PI / 180;
  const lon0 = latlon[0].lon;
  const la0 = latlon[0].lat;
  const kx = Math.cos(lat0) * Math.PI / 180 * R_EARTH;
  const ky = Math.PI / 180 * R_EARTH;
  return {
    lat0: la0,
    lon0,
    toXY: (p) => [(p.lon - lon0) * kx, (p.lat - la0) * ky],
    toLatLon: (x, y) => ({ lat: la0 + y / ky, lon: lon0 + x / kx }),
  };
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function fetchJson(url) {
  const r = await fetch(url);
  if (!r.ok) throw new Error(`HTTP ${r.status}`);
  return r.json();
}

// Elevations via Open-Meteo (max 100 coordinates per request).
async function fetchElevations(latlons, log) {
  const out = [];
  for (let i = 0; i < latlons.length; i += 100) {
    const chunk = latlons.slice(i, i + 100);
    const lat = chunk.map((p) => p.lat.toFixed(5)).join(",");
    const lon = chunk.map((p) => p.lon.toFixed(5)).join(",");
    let data, tries = 0;
    for (;;) {
      try {
        data = await fetchJson(`https://api.open-meteo.com/v1/elevation?latitude=${lat}&longitude=${lon}`);
        break;
      } catch (e) {
        if (++tries >= 3) throw new Error("Höhendaten nicht erreichbar");
        await sleep(1200);
      }
    }
    out.push(...data.elevation);
    log && log(`> HÖHENDATEN ${Math.min(i + 100, latlons.length)}/${latlons.length}`, true);
    await sleep(120);
  }
  return out;
}

// Turn a list of {lat, lon, ele?} into a route.
export async function routeFromLatLon(latlon, name, src, log) {
  if (latlon.length < 2) throw new Error("Zu wenige Punkte");
  const proj = project(latlon);
  const haveEle = latlon.filter((p) => Number.isFinite(p.ele)).length > latlon.length * 0.8;
  let pts = latlon.map((p) => {
    const [x, y] = proj.toXY(p);
    return [x, y, haveEle && Number.isFinite(p.ele) ? p.ele : null];
  });
  // fill single missing elevations
  if (haveEle) {
    let last = pts.find((p) => p[2] != null)[2];
    for (const p of pts) { if (p[2] == null) p[2] = last; else last = p[2]; }
  }
  let len = 0;
  for (let i = 1; i < pts.length; i++) len += Math.hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]);
  if (len < 200) throw new Error("Route ist kürzer als 200 m");
  if (len > 250000) throw new Error("Route ist länger als 250 km");
  const spacing = Math.max(25, len / 3500);
  pts = resample(pts, spacing);

  if (!haveEle) {
    log && log(`> LADE HÖHENDATEN FÜR ${pts.length} PUNKTE ...`);
    const ll = pts.map((p) => proj.toLatLon(p[0], p[1]));
    const ele = await fetchElevations(ll, log);
    pts.forEach((p, i) => { p[2] = ele[i]; });
  }
  smoothElevation(pts, 120, spacing);
  return prepare({ name, src, pts, lat0: proj.lat0, lon0: proj.lon0 });
}

// ---------------------------------------------------------- start / destination
export async function geocode(query) {
  const url = `https://nominatim.openstreetmap.org/search?format=json&limit=1&accept-language=de&q=${encodeURIComponent(query)}`;
  const res = await fetchJson(url);
  if (!res.length) throw new Error(`Ort nicht gefunden: ${query}`);
  return { lat: parseFloat(res[0].lat), lon: parseFloat(res[0].lon), label: res[0].display_name };
}

export async function routeFromPlaces(start, via, end, log) {
  const places = [start, via, end].filter((s) => s && s.trim());
  const coords = [];
  for (const q of places) {
    log(`> SUCHE "${q.toUpperCase()}" ...`);
    const g = await geocode(q.trim());
    log(`  ${g.label.split(",").slice(0, 3).join(",")}`);
    coords.push(g);
    await sleep(1100); // Nominatim: max 1 request/s
  }
  log("> BERECHNE FAHRRADROUTE ...");
  const path = coords.map((c) => `${c.lon.toFixed(6)},${c.lat.toFixed(6)}`).join(";");
  const url = `https://routing.openstreetmap.de/routed-bike/route/v1/driving/${path}?overview=full&geometries=geojson`;
  const res = await fetchJson(url);
  if (res.code !== "Ok" || !res.routes || !res.routes.length) throw new Error("Keine Route gefunden");
  const line = res.routes[0].geometry.coordinates.map(([lon, lat]) => ({ lat, lon }));
  log(`  ${(res.routes[0].distance / 1000).toFixed(1)} KM`);
  const name = `${places[0]} - ${places[places.length - 1]}`.toUpperCase().slice(0, 40);
  return routeFromLatLon(line, name, "osm", log);
}

// -------------------------------------------------------------------- GPX
export function parseGpx(text) {
  const doc = new DOMParser().parseFromString(text, "application/xml");
  if (doc.querySelector("parsererror")) throw new Error("GPX-Datei ist ungültig");
  let nodes = [...doc.getElementsByTagName("trkpt")];
  if (nodes.length < 2) nodes = [...doc.getElementsByTagName("rtept")];
  if (nodes.length < 2) throw new Error("Keine Track-Punkte in der GPX-Datei");
  const pts = nodes.map((n) => {
    const ele = n.getElementsByTagName("ele")[0];
    return {
      lat: parseFloat(n.getAttribute("lat")),
      lon: parseFloat(n.getAttribute("lon")),
      ele: ele ? parseFloat(ele.textContent) : NaN,
    };
  }).filter((p) => Number.isFinite(p.lat) && Number.isFinite(p.lon));
  const nameNode = doc.querySelector("trk > name") || doc.querySelector("metadata > name") || doc.querySelector("rte > name");
  return { pts, name: nameNode ? nameNode.textContent.trim() : "" };
}

// ------------------------------------------------------ made-up standard routes
// Path = integrated heading, elevation = function of distance.
function synth({ name, id, desc, length, heading, elevation, maxTurn = Math.PI / 70 }) {
  const step = 20;
  const pts = [];
  let x = 0, y = 0, h = heading(0);
  for (let s = 0; s <= length; s += step) {
    pts.push([x, y, elevation(s)]);
    let target = heading(s);
    let diff = Math.atan2(Math.sin(target - h), Math.cos(target - h));
    diff = Math.max(-maxTurn * step, Math.min(maxTurn * step, diff));
    h += diff;
    x += Math.cos(h) * step;
    y += Math.sin(h) * step;
  }
  return { id, name, desc, build: () => prepare({ name, src: "std", pts: pts.map((p) => p.slice()) }) };
}

const smoothstep = (a, b, x) => {
  const t = Math.min(1, Math.max(0, (x - a) / (b - a)));
  return t * t * (3 - 2 * t);
};

export const BUILTIN = [
  synth({
    id: "std-flach", name: "FLACHLAND-RUNDE", desc: "20 km, fast flach, ideal zum Einrollen",
    length: 20000,
    heading: (s) => (s / 20000) * Math.PI * 2 + 0.35 * Math.sin(s / 900),
    elevation: (s) => 40 + 3 * Math.sin(s / 700) + 1.5 * Math.sin(s / 190),
  }),
  synth({
    id: "std-huegel", name: "HÜGELLAND", desc: "25 km, wellig mit 2-6 % Rampen",
    length: 25000,
    heading: (s) => 0.9 * Math.sin(s / 2300) + 0.5 * Math.sin(s / 610 + 1),
    elevation: (s) => 220 + 32 * Math.sin(s / 1500) + 12 * Math.sin(s / 520 + 1) + 3 * Math.sin(s / 170),
  }),
  synth({
    id: "std-alpen", name: "ALPENPASS", desc: "16 km, 12 km Anstieg mit Serpentinen, Ø 7 %",
    length: 16000,
    maxTurn: Math.PI / 45,
    heading: (s) => {
      if (s < 2000 || s > 14000) return 0.3 * Math.sin(s / 800);
      const k = Math.floor((s - 2000) / 550);
      return Math.PI / 2 + (k % 2 ? Math.PI * 0.92 : 0) + 0.15 * Math.sin(s / 140);
    },
    elevation: (s) => {
      const climb = 870 * smoothstep(2000, 14000, s);
      return 640 + climb + 6 * Math.sin(s / 400) * smoothstep(1500, 2500, s) * (1 - smoothstep(13500, 14500, s));
    },
  }),
  synth({
    id: "std-mauer", name: "MAUER-SPRINT", desc: "8 km flach mit zwei steilen Mauern (bis 15 %)",
    length: 8000,
    heading: (s) => 0.6 * Math.sin(s / 1200) + 0.2 * Math.sin(s / 300),
    elevation: (s) => {
      const wall1 = 72 * smoothstep(2500, 3300, s) * (1 - smoothstep(3500, 4300, s));
      const wall2 = 50 * smoothstep(5500, 6000, s) * (1 - smoothstep(6200, 7000, s));
      return 120 + wall1 + wall2 + 2 * Math.sin(s / 260);
    },
  }),
];

// Endless visual track for workouts and free ride (flat loop).
export function loopTrack() {
  const r = synth({
    id: "loop", name: "LOOP", desc: "", length: 6000,
    heading: (s) => (s / 6000) * Math.PI * 2 + 0.4 * Math.sin((s / 6000) * Math.PI * 6),
    elevation: () => 0,
  }).build();
  r.loop = true;
  return r;
}
