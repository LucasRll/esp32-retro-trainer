import { getJson, postJson, postRaw, del, Live } from "./api.js";
import { WORKOUTS, totalSeconds, intensity, fmtDuration } from "./workouts.js";
import { BUILTIN, prepare, routeFromPlaces, routeFromLatLon, parseGpx, serialize, slug, loopTrack, pointAt } from "./routes.js";
import { drawProfile, drawWorkout, drawMinimap } from "./charts.js";
import { View3D } from "./render3d.js";
import { parseRide, buildFit, fitFileName } from "./fit.js";

const $ = (id) => document.getElementById(id);
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

const state = {
  screen: "home",
  status: null,
  settings: null,
  info: null,
  routes: [],
  editRoute: null,
  ride: null,        // { kind: 'route'|'workout'|'free', route, steps, name }
  shownS: 0,         // smoothed distance for the 3D view
  lastStatusAt: 0,
  lastErrCount: null,
  summaryShown: false,
};

// ------------------------------------------------------------ UI helpers
function show(name) {
  document.querySelectorAll(".screen").forEach((s) => s.classList.add("hidden"));
  $(`scr-${name}`).classList.remove("hidden");
  state.screen = name;
  window.scrollTo(0, 0);
  if (name === "routes") loadRoutes();
  if (name === "workouts") renderWorkouts();
  if (name === "setup") loadSetup();
  if (name === "rides") loadRides();
  if (name === "home") renderHome();
}

let toastTimer = null;
function toast(msg, ms = 2600) {
  const t = $("toast");
  t.textContent = msg;
  t.classList.remove("hidden");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.add("hidden"), ms);
}

function confirmBox(text) {
  return new Promise((resolve) => {
    $("modal-text").textContent = text;
    $("modal").classList.remove("hidden");
    const done = (v) => { $("modal").classList.add("hidden"); $("modal-yes").onclick = $("modal-no").onclick = null; resolve(v); };
    $("modal-yes").onclick = () => done(true);
    $("modal-no").onclick = () => done(false);
  });
}

document.querySelectorAll("[data-go]").forEach((b) => b.addEventListener("click", () => show(b.dataset.go)));

// ------------------------------------------------------------ live status
const live = new Live(onStatus, (ok) => {
  if (!ok) $("home-status").textContent = "VERBINDUNG ZUM ESP32 ... ";
});

function trainerText(tr) {
  if (!tr) return "---";
  const map = { idle: "NICHT VERBUNDEN", scan: "SUCHE ...", conn: "VERBINDE ...", ready: "BEREIT" };
  let t = `TRAINER: ${map[tr.s] || tr.s}`;
  if (tr.s === "ready") t += ` · ${tr.n}` + (tr.pw ? "" : " (KEIN ERG!)");
  return t;
}

function clickText(ck) {
  if (!ck) return "CLICK: ---";
  if (ck.p) return "CLICK: SUCHE ... JETZT KNOPF AM CLICK DRÜCKEN";
  if (!ck.k) return "CLICK: NICHT GEKOPPELT";
  let t = `CLICK: ${ck.c}/${ck.k} VERBUNDEN`;
  if (ck.b >= 0) t += ` · AKKU ${ck.b}%`;
  if (ck.c < ck.k) t += " (KNOPF DRÜCKEN ZUM AUFWECKEN)";
  return t;
}

function onStatus(st) {
  const prev = state.status;
  state.status = st;
  state.lastStatusAt = performance.now();

  if (state.lastErrCount == null) state.lastErrCount = st.en;
  if (st.en !== state.lastErrCount) {
    state.lastErrCount = st.en;
    if (st.err) toast(`FEHLER: ${st.err}`, 4000);
  }

  if (state.screen === "home") renderHome();
  if (state.screen === "setup") {
    $("setup-trainer").textContent = trainerText(st.tr);
    $("setup-click").textContent = clickText(st.ck);
  }
  if (state.screen === "ride") updateHud(st, prev);

  // Ride started from another device or after reload -> offer resume.
  if (st.m !== "idle" && state.screen !== "ride" && !state.ride) restoreRide(st);
}

function renderHome() {
  const st = state.status;
  $("home-status").textContent = trainerText(st && st.tr) + (st && st.ck && st.ck.k ? `  ·  CLICK ${st.ck.c}/${st.ck.k}` : "");
  $("btn-resume").classList.toggle("hidden", !(st && st.m !== "idle"));
  const i = state.info;
  $("home-foot").textContent = i ? `V${i.version} · ${i.ap ? "HOTSPOT " + i.ip : i.host + ".local · " + i.ip}` : "";
}

$("btn-resume").addEventListener("click", () => {
  if (state.ride) enterRide();
  else if (state.status) restoreRide(state.status, true);
});

async function restoreRide(st, force = false) {
  if (state._restoring) return;
  state._restoring = true;
  try {
    if (st.m === "route" && st.rid) {
      const r = await getJson(`/routes/${st.rid}.json`);
      state.ride = { kind: "route", route: prepare(r), name: r.name };
    } else if (st.m === "workout") {
      let w = null;
      try { w = await getJson("/workout.json"); } catch { /* none */ }
      state.ride = { kind: "workout", route: loopTrack(), steps: w ? w.steps : [], name: st.rn };
    } else if (st.m === "free") {
      state.ride = { kind: "free", route: loopTrack(), name: "FREIE FAHRT" };
    }
    state.shownS = st.d;
    if (force || state.screen === "home") enterRide();
  } catch (e) {
    toast(`Fahrt konnte nicht geladen werden: ${e.message}`);
  } finally {
    state._restoring = false;
  }
}

// ------------------------------------------------------------ routes
async function loadRoutes() {
  const list = $("route-list");
  try {
    state.routes = await getJson("/api/routes");
  } catch {
    state.routes = [];
  }
  const mine = state.routes.filter((r) => r.src !== "std");
  list.innerHTML = mine.length ? "" : '<div class="dim">NOCH KEINE ROUTEN. LEG EINE ÜBER START/ZIEL ODER GPX AN.</div>';
  for (const r of mine.sort((a, b) => a.name.localeCompare(b.name))) {
    const el = document.createElement("div");
    el.className = "item";
    el.innerHTML = `<div class="t">${esc(r.name)}</div>
      <div class="acts"><button class="btn" data-a="ride">&gt; FAHREN</button><button class="btn danger" data-a="del">X</button></div>
      <div class="s">${(r.len / 1000).toFixed(1)} KM · ↑${r.asc} HM · ${r.src === "gpx" ? "GPX" : "OSM"}</div>`;
    el.querySelector('[data-a="ride"]').onclick = () => startRouteById(r.id, r.name);
    el.querySelector('[data-a="del"]').onclick = async () => {
      if (!(await confirmBox(`ROUTE "${r.name}" LÖSCHEN?`))) return;
      await del(`/api/routes?id=${encodeURIComponent(r.id)}`);
      loadRoutes();
    };
    list.appendChild(el);
  }

  const bl = $("builtin-list");
  if (!bl.childElementCount) {
    for (const b of BUILTIN) {
      const route = b.build();
      const el = document.createElement("div");
      el.className = "item";
      el.innerHTML = `<div class="t">${esc(b.name)}</div>
        <div class="acts"><button class="btn">&gt; FAHREN</button></div>
        <div class="s">${esc(b.desc)} · ↑${Math.round(route.asc)} HM</div><canvas></canvas>`;
      el.querySelector("button").onclick = () => startBuiltin(b);
      bl.appendChild(el);
      requestAnimationFrame(() => drawProfile(el.querySelector("canvas"), route, null, { labels: false, minRange: 250 }));
    }
  }
}

async function uploadRoute(route, id) {
  await postRaw(`/api/routes?id=${encodeURIComponent(id)}`, serialize(route));
}

async function startRouteById(id, name) {
  try {
    const r = prepare(await getJson(`/routes/${id}.json`));
    await beginRide({ type: "route", id }, { kind: "route", route: r, name: name || r.name });
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
}

async function startBuiltin(b) {
  try {
    const route = b.build();
    await uploadRoute(route, b.id);
    await beginRide({ type: "route", id: b.id }, { kind: "route", route, name: b.name });
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
}

// --- route editor
const logEl = $("edit-log");
function log(line, replaceLast = false) {
  const lines = logEl.textContent ? logEl.textContent.split("\n") : [];
  if (replaceLast && lines.length && lines[lines.length - 1].startsWith(line.slice(0, 12))) lines.pop();
  lines.push(line);
  logEl.textContent = lines.slice(-12).join("\n");
}

function openEditor(title) {
  $("edit-title").textContent = title;
  $("edit-preview").classList.add("hidden");
  logEl.textContent = "";
  state.editRoute = null;
  show("route-edit");
}

$("btn-route-new").addEventListener("click", () => {
  $("edit-form").classList.remove("hidden");
  openEditor("NEUE ROUTE");
  if (state.info && state.info.ap) log("! HOTSPOT-MODUS: KEIN INTERNET. BITTE ERST WLAN EINRICHTEN.");
});

$("btn-route-calc").addEventListener("click", async () => {
  const start = $("in-start").value, via = $("in-via").value, end = $("in-end").value;
  if (!start.trim() || !end.trim()) { toast("START UND ZIEL EINGEBEN"); return; }
  const btn = $("btn-route-calc");
  btn.disabled = true;
  logEl.textContent = "";
  try {
    const r = await routeFromPlaces(start, via, end, log);
    showPreview(r);
  } catch (e) {
    log(`! FEHLER: ${e.message}`);
    if (e instanceof TypeError) log("! KEIN INTERNET? DAS IPAD BRAUCHT EINE ONLINE-VERBINDUNG.");
  } finally {
    btn.disabled = false;
  }
});

$("btn-route-gpx").addEventListener("click", () => $("gpx-file").click());
$("gpx-file").addEventListener("change", async (ev) => {
  const file = ev.target.files[0];
  ev.target.value = "";
  if (!file) return;
  $("edit-form").classList.add("hidden");
  openEditor("GPX-IMPORT");
  try {
    log(`> LESE ${file.name.toUpperCase()} ...`);
    const gpx = parseGpx(await file.text());
    log(`  ${gpx.pts.length} PUNKTE`);
    const name = (gpx.name || file.name.replace(/\.gpx$/i, "")).toUpperCase().slice(0, 40);
    const r = await routeFromLatLon(gpx.pts, name, "gpx", log);
    showPreview(r);
  } catch (e) {
    log(`! FEHLER: ${e.message}`);
  }
});

function showPreview(r) {
  state.editRoute = r;
  log(`> FERTIG: ${(r.len / 1000).toFixed(1)} KM, ↑${Math.round(r.asc)} HM`);
  $("edit-preview").classList.remove("hidden");
  $("in-name").value = r.name;
  let maxG = 0;
  for (let s = 0; s < r.len - 100; s += 50) {
    const a = pointAt(r, s), b = pointAt(r, s + 100);
    maxG = Math.max(maxG, ((b.e - a.e) / 100) * 100);
  }
  $("edit-stats").textContent = `DISTANZ ${(r.len / 1000).toFixed(1)} KM · ANSTIEG ${Math.round(r.asc)} HM · MAX ${maxG.toFixed(0)} %`;
  requestAnimationFrame(() => drawProfile($("edit-profile"), r));
}

async function saveEdited(andRide) {
  const r = state.editRoute;
  if (!r) return;
  r.name = ($("in-name").value.trim() || r.name).toUpperCase().slice(0, 40);
  const id = slug(r.name);
  try {
    await uploadRoute(r, id);
    toast("ROUTE GESPEICHERT");
    if (andRide) await beginRide({ type: "route", id }, { kind: "route", route: r, name: r.name });
    else show("routes");
  } catch (e) {
    toast(`SPEICHERN FEHLGESCHLAGEN: ${e.message}`);
  }
}
$("btn-route-save").addEventListener("click", () => saveEdited(false));
$("btn-route-save-ride").addEventListener("click", () => saveEdited(true));

// ------------------------------------------------------------ workouts
function renderWorkouts() {
  const ftp = state.settings ? state.settings.ftp : 200;
  $("ftp-note").textContent = `FTP: ${ftp} W (ÄNDERN IM SETUP)`;
  const list = $("workout-list");
  if (list.childElementCount) return;
  for (const w of WORKOUTS) {
    const el = document.createElement("div");
    el.className = "item";
    el.innerHTML = `<div class="t">${esc(w.name)}</div>
      <div class="acts"><button class="btn">&gt; START</button></div>
      <div class="s">${fmtDuration(totalSeconds(w.steps))} · IF ${intensity(w.steps).toFixed(2)} · ${esc(w.desc)}</div><canvas></canvas>`;
    el.querySelector("button").onclick = () => startWorkout(w);
    list.appendChild(el);
    requestAnimationFrame(() => drawWorkout(el.querySelector("canvas"), w.steps));
  }
}

async function startWorkout(w) {
  try {
    await beginRide({ type: "workout", name: w.name, steps: w.steps }, { kind: "workout", route: loopTrack(), steps: w.steps, name: w.name });
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
}

$("btn-free").addEventListener("click", async () => {
  try {
    await beginRide({ type: "free" }, { kind: "free", route: loopTrack(), name: "FREIE FAHRT" });
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

// ------------------------------------------------------------ ride
const view = new View3D($("view3d"));

async function beginRide(startBody, ride) {
  const st = state.status;
  if (st && st.tr && st.tr.s !== "ready") {
    const go = await confirmBox("TRAINER IST NICHT VERBUNDEN. TROTZDEM STARTEN?");
    if (!go) return;
  }
  if (st && st.m !== "idle") {
    if (!(await confirmBox("ES LÄUFT SCHON EINE FAHRT. BEENDEN UND NEU STARTEN?"))) return;
    await postJson("/api/ride/stop");
  }
  await postJson("/api/ride/start", { ...startBody, ts: Math.floor(Date.now() / 1000) });
  state.ride = ride;
  state.shownS = 0;
  state.summaryShown = false;
  enterRide();
}

function enterRide() {
  const r = state.ride;
  view.setRoute(r.route);
  $("ride-name").textContent = r.name;
  const workout = r.kind === "workout";
  $("gear-lbl").textContent = workout ? "INTENSITÄT" : "GANG";
  $("c-grade-down").classList.toggle("hidden", r.kind !== "free");
  $("c-grade-up").classList.toggle("hidden", r.kind !== "free");
  $("gearbar").classList.toggle("hidden", workout);
  if (!$("gearbar").childElementCount) for (let i = 0; i < 24; i++) $("gearbar").appendChild(document.createElement("i"));
  show("ride");
  keepAwake(true);
  requestAnimationFrame(frame);
}

function leaveRide() {
  state.ride = null;
  keepAwake(false);
  show("home");
}

function fmtTime(sec) {
  sec = Math.floor(sec);
  return `${Math.floor(sec / 3600)}:${String(Math.floor((sec % 3600) / 60)).padStart(2, "0")}:${String(sec % 60).padStart(2, "0")}`;
}

function updateHud(st) {
  const r = state.ride;
  if (!r) return;
  $("h-power").textContent = st.p;
  $("h-cad").textContent = st.c;
  $("h-hr").textContent = st.hr || "--";
  $("h-speed").textContent = st.v.toFixed(1);
  $("h-time").textContent = fmtTime(st.el);
  $("h-dist").textContent = (st.d / 1000).toFixed(2);
  $("h-click").textContent = st.ck && st.ck.k ? (st.ck.c ? "CLICK OK" : "CLICK SCHLÄFT") : "";
  $("c-pause").textContent = st.pa ? "WEITER" : "PAUSE";
  $("c-pause").classList.toggle("on", !!st.pa);

  if (r.kind === "workout") {
    $("h-gear").textContent = `${st.b > 0 ? "+" : ""}${st.b || 0}%`;
    $("h-grade").textContent = "0.0";
    $("h-target").textContent = `ZIEL ${Math.round(st.tp)} W`;
    $("h-left").textContent = st.wt != null ? `REST ${fmtDuration(st.wt)}` : "";
  } else {
    $("h-gear").textContent = st.g;
    $("gearbar").querySelectorAll("i").forEach((el, i) => el.classList.toggle("on", i < st.g));
    $("h-grade").textContent = (st.gr >= 0 ? "+" : "") + st.gr.toFixed(1);
    $("h-target").textContent = st.tr.s === "ready" ? `WIDERSTAND ${Math.round(st.tp)} W` : "TRAINER OFFLINE";
    $("h-left").textContent = r.kind === "route" ? `NOCH ${Math.max(0, (r.route.len - st.d) / 1000).toFixed(2)} KM` : "";
  }

  let msg = "";
  if (st.m === "idle" && !st.fin) msg = "FAHRT BEENDET";
  else if (st.fin) msg = r.kind === "workout" ? "TRAINING\nGESCHAFFT!" : "ZIEL\nERREICHT!";
  else if (st.pa) msg = "PAUSE";
  else if (st.tr.s !== "ready") msg = "TRAINER\nNICHT VERBUNDEN";
  $("h-msg").textContent = msg;
  $("h-msg").classList.toggle("hidden", !msg);

  if (st.fin && !state.summaryShown) {
    state.summaryShown = true;
    setTimeout(() => finishRide(true), 3500);
  }
}

function frame(now) {
  if (state.screen !== "ride" || !state.ride) return;
  const st = state.status;
  const r = state.ride;
  if (st) {
    // dead reckoning between status updates for a smooth view
    const dt = Math.min(0.1, (now - (state._lastFrame || now)) / 1000);
    const age = (now - state.lastStatusAt) / 1000;
    const predicted = st.d + (st.v / 3.6) * Math.min(age, 0.5);
    state.shownS += (st.v / 3.6) * dt;
    const err = predicted - state.shownS;
    state.shownS = Math.abs(err) > 40 ? predicted : state.shownS + err * Math.min(1, dt * 3);
  }
  state._lastFrame = now;

  view.render(state.shownS, now);

  const s = r.route.loop ? ((state.shownS % r.route.len) + r.route.len) % r.route.len : Math.min(state.shownS, r.route.len);
  const pos = pointAt(r.route, s);
  if (!state._lastSmall || now - state._lastSmall > 200) {
    state._lastSmall = now;
    drawMinimap($("minimap"), r.route, pos, pos);
    if (r.kind === "route") drawProfile($("profile"), r.route, s);
    else if (r.kind === "workout") {
      const done = st && st.wc ? r.steps.slice(0, st.wi).reduce((a, q) => a + q[0], 0) + st.ws : 0;
      drawWorkout($("profile"), r.steps, done, { labels: true });
    } else drawFreeInfo();
  }
  requestAnimationFrame(frame);
}

function drawFreeInfo() {
  const cv = $("profile");
  const ctx = cv.getContext("2d");
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  cv.width = cv.clientWidth * dpr; cv.height = cv.clientHeight * dpr;
  const st = state.status;
  const g = st ? st.fg : 0;
  ctx.fillStyle = "#39ff6a";
  ctx.font = `${30 * dpr}px "VT323", monospace`;
  ctx.textBaseline = "middle";
  const t = `STEIGUNG ${g >= 0 ? "+" : ""}${g.toFixed(1)} %`;
  ctx.fillText(t, (cv.width - ctx.measureText(t).width) / 2, cv.height / 2);
  // slope symbol
  ctx.strokeStyle = "#22b24a";
  ctx.lineWidth = 2 * dpr;
  ctx.beginPath();
  const w = cv.width, h = cv.height;
  ctx.moveTo(10 * dpr, h - 10 * dpr);
  ctx.lineTo(w - 10 * dpr, h - 10 * dpr - Math.max(-0.4, Math.min(0.4, g / 25)) * h);
  ctx.stroke();
}

// controls
function shift(dir) {
  const r = state.ride;
  if (!r) return;
  if (r.kind === "workout") live.send({ c: "bias", d: dir });
  else live.send({ c: "shift", d: dir });
  // optimistic UI
  const st = state.status;
  if (st && r.kind !== "workout") {
    st.g = Math.max(1, Math.min(24, st.g + dir));
    updateHud(st);
  }
}
const tap = (el, fn) => el.addEventListener("pointerdown", (e) => { e.preventDefault(); fn(); });
tap($("c-plus"), () => shift(1));
tap($("c-minus"), () => shift(-1));
tap($("c-grade-up"), () => live.send({ c: "grade", d: 0.5 }));
tap($("c-grade-down"), () => live.send({ c: "grade", d: -0.5 }));
$("c-pause").addEventListener("click", () => live.send({ c: "pause" }) || postJson("/api/ride/pause"));
$("c-stop").addEventListener("click", async () => {
  if (await confirmBox("FAHRT BEENDEN?")) finishRide(false);
});

document.addEventListener("keydown", (e) => {
  if (state.screen !== "ride") return;
  if (e.key === "ArrowUp" || e.key === "ArrowRight") { shift(1); e.preventDefault(); }
  if (e.key === "ArrowDown" || e.key === "ArrowLeft") { shift(-1); e.preventDefault(); }
  if (e.key === " ") { live.send({ c: "pause" }); e.preventDefault(); }
});

async function finishRide() {
  const st = state.status;
  state.lastRideId = st ? st.ri : null;
  try { await postJson("/api/ride/stop"); } catch { /* ignore */ }
  const r = state.ride;
  state.ride = null;
  keepAwake(false);
  if (st) {
    const lines = [
      `${r ? r.name : ""}`,
      "",
      `ZEIT        ${fmtTime(st.el)}`,
      `DISTANZ     ${(st.d / 1000).toFixed(2)} KM`,
      `Ø TEMPO     ${st.el > 0 ? ((st.d / st.el) * 3.6).toFixed(1) : "0.0"} KM/H`,
      `Ø LEISTUNG  ${st.ap} W`,
      `ENERGIE     ${Math.round(st.kj)} KJ (~${Math.round(st.kj)} KCAL)`,
    ];
    if (r && r.kind === "route") lines.push(`ANSTIEG     ${st.asc} HM`);
    $("sum-text").textContent = lines.join("\n");
  }
  $("sum-strava").textContent = "";
  show("summary");
  const sv = await loadStrava();
  if (sv && sv.con && sv.auto) {
    $("sum-strava").textContent = "STRAVA: WIRD AUTOMATISCH HOCHGELADEN ...";
    setTimeout(async () => {
      const s2 = await loadStrava();
      if (state.screen === "summary" && s2) $("sum-strava").textContent = stravaText(s2);
    }, 15000);
  }
}
$("btn-sum-home").addEventListener("click", () => show("home"));
$("btn-sum-fit").addEventListener("click", () => {
  if (state.lastRideId) exportRide(state.lastRideId);
  else toast("KEINE AUFZEICHNUNG");
});

// ------------------------------------------------------------ strava
let stravaState = null;

function stravaText(s) {
  if (!s) return "STRAVA: ---";
  if (!s.cfg) return "STRAVA: NICHT EINGERICHTET";
  if (!s.con) return "STRAVA: NICHT VERBUNDEN" + (s.msg ? ` · ${s.msg.toUpperCase()}` : "");
  let t = `STRAVA: VERBUNDEN${s.ath ? " ALS " + s.ath.toUpperCase() : ""}`;
  if (s.busy) t += " · LÄDT HOCH ...";
  else if (s.msg && !/^verbunden/i.test(s.msg)) t += ` · ${s.msg.toUpperCase()}`;
  return t;
}

async function loadStrava() {
  try { stravaState = await getJson("/api/strava"); } catch { stravaState = null; }
  return stravaState;
}

function stravaAuthUrl(redirectHost) {
  const s = stravaState;
  const redirect = `http://${redirectHost}/strava/callback`;
  return `https://www.strava.com/oauth/authorize?client_id=${encodeURIComponent(s.cid)}&response_type=code` +
    `&redirect_uri=${encodeURIComponent(redirect)}&approval_prompt=auto&scope=activity:write`;
}

async function renderStravaSetup() {
  const s = await loadStrava();
  const avail = !(s && s.avail === 0);
  document.querySelectorAll(".strava-only").forEach((el) => el.classList.toggle("hidden", !avail));
  $("strava-status").textContent = stravaText(s);
  $("strava-domain").textContent = location.hostname;
  if (s) {
    if (document.activeElement !== $("strava-cid")) $("strava-cid").value = s.cid || "";
    $("strava-auto").checked = !!s.auto;
    $("btn-strava-connect").disabled = !s.cfg;
    $("btn-strava-disconnect").disabled = !s.con;
  }
}

$("btn-strava-save").addEventListener("click", async () => {
  try {
    await postJson("/api/strava/config", {
      clientId: $("strava-cid").value.trim(),
      clientSecret: $("strava-secret").value.trim(),
      auto: $("strava-auto").checked,
    });
    $("strava-secret").value = "";
    toast("STRAVA-DATEN GESPEICHERT");
    renderStravaSetup();
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

$("btn-strava-connect").addEventListener("click", async () => {
  await loadStrava();
  if (!stravaState || !stravaState.cfg) { toast("ERST CLIENT-ID UND SECRET SPEICHERN"); return; }
  location.href = stravaAuthUrl(location.host);
});

$("btn-strava-connect-lh").addEventListener("click", async () => {
  await loadStrava();
  if (!stravaState || !stravaState.cfg) { toast("ERST CLIENT-ID UND SECRET SPEICHERN"); return; }
  window.open(stravaAuthUrl("localhost"), "_blank");
});

$("btn-strava-code").addEventListener("click", async () => {
  try {
    await postJson("/api/strava/code", { code: $("strava-code").value.trim() });
    $("strava-code").value = "";
    toast("CODE WIRD EINGELÖST ...");
    pollStrava();
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

$("btn-strava-disconnect").addEventListener("click", async () => {
  if (!(await confirmBox("STRAVA TRENNEN? (ZUGRIFF AUCH AUF STRAVA.COM/SETTINGS/APPS ENTZIEHEN)"))) return;
  await postJson("/api/strava/disconnect").catch(() => {});
  renderStravaSetup();
});

// Poll the connection state for a while after the OAuth redirect.
async function pollStrava() {
  for (let i = 0; i < 15; i++) {
    await new Promise((r) => setTimeout(r, 1500));
    const s = await loadStrava();
    if (state.screen === "setup") $("strava-status").textContent = stravaText(s);
    if (s && s.con && s.ath) { toast(`STRAVA VERBUNDEN: ${s.ath.toUpperCase()}`, 4000); return; }
  }
}

async function uploadToStrava(id) {
  try {
    await postJson(`/api/strava/upload?id=${encodeURIComponent(id)}`);
    toast("WIRD ZU STRAVA HOCHGELADEN ...");
    setTimeout(() => { if (state.screen === "rides") loadRides(); }, 6000);
    setTimeout(() => { if (state.screen === "rides") loadRides(); }, 20000);
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
}

function stravaRideText(r) {
  const s = r.strava;
  if (!s) return "";
  if (s.s === "ok") return " · STRAVA ✓";
  if (s.s === "dup") return " · SCHON AUF STRAVA";
  return ` · STRAVA FEHLER: ${(s.m || "").toUpperCase()}`;
}

// ------------------------------------------------------------ recorded rides
async function exportRide(id) {
  try {
    const r = await fetch(`/rides/${id}.bin`, { cache: "no-store" });
    if (r.status === 404) throw new Error("FAHRT NICHT GEFUNDEN (KÜRZER ALS 30 S?)");
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    const ride = parseRide(await r.arrayBuffer());
    const fit = buildFit(ride, { tzOffsetSec: -new Date().getTimezoneOffset() * 60 });
    const blob = new Blob([fit], { type: "application/vnd.ant.fit" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = fitFileName(ride);
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 30000);
    toast(`${a.download} GESPEICHERT`);
  } catch (e) {
    toast(`EXPORT FEHLGESCHLAGEN: ${e.message}`, 4000);
  }
}

async function loadRides() {
  const list = $("ride-list");
  let rides = [];
  try { rides = await getJson("/api/rides"); } catch { /* offline */ }
  if (!rides.length) {
    list.innerHTML = '<div class="dim">NOCH KEINE FAHRTEN AUFGEZEICHNET.</div>';
    return;
  }
  list.innerHTML = "";
  const live = state.status && state.status.m !== "idle" ? state.status.ri : null;
  const sv = await loadStrava();
  $("rides-strava").textContent = stravaText(sv);
  const stravaOn = sv && sv.con;
  for (const r of rides.sort((a, b) => (b.start || 0) - (a.start || 0) || (a.id < b.id ? 1 : -1))) {
    const d = r.start > 1600000000 ? new Date(r.start * 1000) : null;
    const when = d ? d.toLocaleString("de-DE", { day: "2-digit", month: "2-digit", year: "2-digit", hour: "2-digit", minute: "2-digit" }) : "DATUM UNBEKANNT";
    const kind = ["", "FREI", "ROUTE", "TRAINING"][r.mode] || "";
    const el = document.createElement("div");
    el.className = "item";
    const recording = r.id === live;
    el.innerHTML = `<div class="t">${esc(r.name || kind)}</div>
      <div class="acts">${recording ? '<span class="dim">LÄUFT</span>' : `${stravaOn ? '<button class="btn" data-a="strava">STRAVA</button>' : ""}<button class="btn" data-a="fit">FIT</button><button class="btn danger" data-a="del">X</button>`}</div>
      <div class="s">${when} · ${fmtTime(r.dur)} · ${(r.dist / 1000).toFixed(1)} KM · ${kind}${r.gps ? " · MIT KARTE" : ""}${sv && sv.busy === r.id ? " · LÄDT HOCH ..." : esc(stravaRideText(r))}</div>`;
    if (!recording) {
      const sb = el.querySelector('[data-a="strava"]');
      if (sb) sb.onclick = async () => {
        if (r.strava && r.strava.s === "ok" && !(await confirmBox("SCHON HOCHGELADEN. NOCHMAL HOCHLADEN?"))) return;
        uploadToStrava(r.id);
      };
      el.querySelector('[data-a="fit"]').onclick = () => exportRide(r.id);
      el.querySelector('[data-a="del"]').onclick = async () => {
        if (!(await confirmBox(`FAHRT VOM ${when} LÖSCHEN?`))) return;
        try { await del(`/api/rides?id=${encodeURIComponent(r.id)}`); } catch (e) { toast(e.message); }
        loadRides();
      };
    }
    list.appendChild(el);
  }
}

// Keep the iPad screen on while riding. Wake Lock needs HTTPS, so fall
// back to a tiny looping muted video (works over plain http on iOS).
const BLANK_MP4 = "data:video/mp4;base64,AAAAIGZ0eXBpc29tAAACAGlzb21pc28yYXZjMW1wNDEAAAMzbW9vdgAAAGxtdmhkAAAAAAAAAAAAAAAAAAAD6AAAB9AAAQAAAQAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAgAAAl10cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAABAAAAAAAAB9AAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAABAAAAAQAAAAAAAkZWR0cwAAABxlbHN0AAAAAAAAAAEAAAfQAAAAAAABAAAAAAHVbWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAABAAAAAgABVxAAAAAAALWhkbHIAAAAAAAAAAHZpZGUAAAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAABgG1pbmYAAAAUdm1oZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYAAAAAAAAAAQAAAAx1cmwgAAAAAQAAAUBzdGJsAAAAwHN0c2QAAAAAAAAAAQAAALBhdmMxAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAABAAEABIAAAASAAAAAAAAAABFUxhdmM2MC4zMS4xMDIgbGlieDI2NAAAAAAAAAAAAAAAGP//AAAANmF2Y0MBZAAK/+EAGWdkAAqscgRewEQAAAMABAAAAwAIPEiWEYABAAZo6EOxMhP9+PgAAAAAEHBhc3AAAAABAAAAAQAAABRidHJ0AAAAAAAAC5QAAAuUAAAAGHN0dHMAAAAAAAAAAQAAAAIAAEAAAAAAFHN0c3MAAAAAAAAAAQAAAAEAAAAcc3RzYwAAAAAAAAABAAAAAQAAAAIAAAABAAAAHHN0c3oAAAAAAAAAAAAAAAIAAALXAAAADgAAABRzdGNvAAAAAAAAAAEAAANjAAAAYnVkdGEAAABabWV0YQAAAAAAAAAhaGRscgAAAAAAAAAAbWRpcmFwcGwAAAAAAAAAAAAAAAAtaWxzdAAAACWpdG9vAAAAHWRhdGEAAAABAAAAAExhdmY2MC4xNi4xMDAAAAAIZnJlZQAAAu1tZGF0AAACvgYF//+63EXpvebZSLeWLNgg2SPu73gyNjQgLSBjb3JlIDE2NCByMzEwOCAzMWUxOWY5IC0gSC4yNjQvTVBFRy00IEFWQyBjb2RlYyAtIENvcHlsZWZ0IDIwMDMtMjAyMyAtIGh0dHA6Ly93d3cudmlkZW9sYW4ub3JnL3gyNjQuaHRtbCAtIG9wdGlvbnM6IGNhYmFjPTEgcmVmPTE2IGRlYmxvY2s9MTotMzotMyBhbmFseXNlPTB4MzoweDEzMyBtZT11bWggc3VibWU9MTAgcHN5PTEgcHN5X3JkPTIuMDA6MC43MCBtaXhlZF9yZWY9MSBtZV9yYW5nZT0yNCBjaHJvbWFfbWU9MSB0cmVsbGlzPTIgOHg4ZGN0PTEgY3FtPTAgZGVhZHpvbmU9MjEsMTEgZmFzdF9wc2tpcD0xIGNocm9tYV9xcF9vZmZzZXQ9LTQgdGhyZWFkcz0xIGxvb2thaGVhZF90aHJlYWRzPTEgc2xpY2VkX3RocmVhZHM9MCBucj0wIGRlY2ltYXRlPTEgaW50ZXJsYWNlZD0wIGJsdXJheV9jb21wYXQ9MCBzdGl0Y2hhYmxlPTEgY29uc3RyYWluZWRfaW50cmE9MCBiZnJhbWVzPTggYl9weXJhbWlkPTIgYl9hZGFwdD0yIGJfYmlhcz0wIGRpcmVjdD0zIHdlaWdodGI9MSBvcGVuX2dvcD0wIHdlaWdodHA9MiBrZXlpbnQ9MjUwIGtleWludF9taW49MSBzY2VuZWN1dD00MCBpbnRyYV9yZWZyZXNoPTAgcmNfbG9va2FoZWFkPTYwIHJjPWNyZiBtYnRyZWU9MSBjcmY9MjMuMCBxY29tcD0wLjYwIHFwbWluPTAgcXBtYXg9NjkgcXBzdGVwPTQgaXBfcmF0aW89MS40MCBhcT0xOjEuMjAAgAAAABFliIEAA1nP/vfUt8yy7gcjgQAAAApBmggtiDWc//7w";
let wakeLock = null, wakeVideo = null;
async function keepAwake(on) {
  try {
    if (on && "wakeLock" in navigator && window.isSecureContext) {
      wakeLock = await navigator.wakeLock.request("screen");
      return;
    }
  } catch { /* fall through */ }
  if (on) {
    if (!wakeVideo) {
      wakeVideo = document.createElement("video");
      wakeVideo.setAttribute("playsinline", "");
      wakeVideo.muted = true;
      wakeVideo.loop = true;
      wakeVideo.style.cssText = "position:fixed;width:1px;height:1px;opacity:0;pointer-events:none";
      wakeVideo.src = BLANK_MP4;
      document.body.appendChild(wakeVideo);
    }
    wakeVideo.play().catch(() => {});
  } else {
    if (wakeLock) { wakeLock.release().catch(() => {}); wakeLock = null; }
    if (wakeVideo) wakeVideo.pause();
  }
}

// ------------------------------------------------------------ setup
async function loadSettings() {
  try { state.settings = await getJson("/api/settings"); } catch { /* offline */ }
}

async function loadSetup() {
  await loadSettings();
  const s = state.settings;
  if (s) {
    $("set-rider").value = s.riderKg;
    $("set-bike").value = s.bikeKg;
    $("set-ftp").value = s.ftp;
    $("set-wheel").value = s.wheelMm;
    $("set-diff").value = s.difficulty;
    $("set-gear").value = s.startGear;
  }
  $("setup-trainer").textContent = trainerText(state.status && state.status.tr);
  $("setup-click").textContent = clickText(state.status && state.status.ck);
  renderStravaSetup();
  try { state.info = await getJson("/api/info"); } catch { /* offline */ }
  const i = state.info;
  if (i) {
    $("wifi-status").textContent = i.ap
      ? (i.ssid ? `HOTSPOT AKTIV (${i.ip}) - VERBINDUNG MIT "${i.ssid}" FEHLGESCHLAGEN` : `HOTSPOT AKTIV (${i.ip}) - BITTE HEIMNETZ EINTRAGEN`)
      : `VERBUNDEN MIT ${i.ssid} · ${i.ip} · ${i.rssi} DBM`;
    $("wifi-error").textContent = i.wifiErr ? `GRUND: ${i.wifiErr.toUpperCase()}` : "";
    $("wifi-error").classList.toggle("hidden", !(i.ap && i.wifiErr));
    $("btn-wifi-retry").classList.toggle("hidden", !(i.ap && i.ssid));
    const mb = (b) => Math.round((b || 0) / 1048576);
    $("fw-info").textContent = `VERSION ${i.version} · FLASH ${mb(i.flash)} MB · PSRAM ${mb(i.psram)} MB · SPEICHER ${Math.round(i.fsUsed / 1024)}/${Math.round(i.fsTotal / 1024)} KB`;
    if (i.ssid) $("in-ssid").value = i.ssid;
  }
}

$("btn-save-settings").addEventListener("click", async () => {
  const num = (id) => parseFloat($(id).value);
  try {
    await postJson("/api/settings", {
      riderKg: num("set-rider"), bikeKg: num("set-bike"), ftp: num("set-ftp"),
      wheelMm: num("set-wheel"), difficulty: num("set-diff"), startGear: num("set-gear"),
    });
    toast("GESPEICHERT");
    await loadSettings();
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

$("btn-scan").addEventListener("click", async () => {
  await postJson("/api/trainer/scan");
  const list = $("device-list");
  list.innerHTML = '<div class="dim">SUCHE 8 SEKUNDEN ... (ZWIFT-APP VORHER SCHLIESSEN)</div>';
  for (let i = 0; i < 9; i++) {
    await new Promise((r) => setTimeout(r, 1000));
    const devs = await getJson("/api/trainer/devices").catch(() => []);
    if (!devs.length) continue;
    list.innerHTML = "";
    for (const d of devs.sort((a, b) => b.rssi - a.rssi)) {
      const el = document.createElement("div");
      el.className = "item";
      el.innerHTML = `<div class="t">${esc(d.name)}</div><div class="acts"><button class="btn">VERBINDEN</button></div><div class="s">${esc(d.address.split("|")[0])} · ${d.rssi} DBM</div>`;
      el.querySelector("button").onclick = async () => {
        await postJson("/api/trainer/connect", { address: d.address });
        toast("VERBINDE ...");
      };
      list.appendChild(el);
    }
  }
  if (!list.querySelector(".item")) list.innerHTML = '<div class="dim">KEIN FTMS-TRAINER GEFUNDEN. TRETEN, DAMIT ER AUFWACHT, UND NOCHMAL SUCHEN.</div>';
});

$("btn-click-pair").addEventListener("click", async () => {
  try {
    await postJson("/api/click/pair");
    $("setup-click").textContent = "CLICK: SUCHE ... JETZT KNOPF AM CLICK DRÜCKEN";
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

$("btn-click-forget").addEventListener("click", async () => {
  if (await confirmBox("GEKOPPELTE ZWIFT CLICKS VERGESSEN?")) {
    await postJson("/api/click/forget");
    toast("CLICK VERGESSEN");
  }
});

$("btn-forget").addEventListener("click", async () => {
  if (await confirmBox("GESPEICHERTEN TRAINER VERGESSEN?")) {
    await postJson("/api/trainer/forget");
    toast("TRAINER VERGESSEN");
  }
});

$("btn-wifi-scan").addEventListener("click", async () => {
  const list = $("wifi-list");
  list.innerHTML = '<div class="dim">SUCHE ...</div>';
  for (let i = 0; i < 10; i++) {
    const r = await getJson("/api/wifi/scan").catch(() => null);
    if (r && !r.scanning) {
      list.innerHTML = "";
      const seen = new Set();
      for (const n of (r.networks || []).sort((a, b) => b.rssi - a.rssi)) {
        if (!n.ssid || seen.has(n.ssid)) continue;
        seen.add(n.ssid);
        const b = document.createElement("button");
        b.className = "btn";
        b.textContent = `${n.ssid} (${n.rssi} DBM)${n.open ? " OFFEN" : ""}`;
        b.onclick = () => { $("in-ssid").value = n.ssid; $("in-pass").focus(); };
        list.appendChild(b);
      }
      return;
    }
    await new Promise((res) => setTimeout(res, 1200));
  }
  list.innerHTML = '<div class="dim">KEINE NETZE GEFUNDEN</div>';
});

$("btn-wifi-retry").addEventListener("click", async () => {
  await postJson("/api/reboot").catch(() => {});
  toast("NEUSTART - VERBINDET SICH NEU. KLAPPT ES NICHT, ERSCHEINT DER HOTSPOT IN CA. 30 S WIEDER.", 8000);
});

$("btn-wifi-save").addEventListener("click", async () => {
  const ssid = $("in-ssid").value.trim();
  if (!ssid.trim()) { toast("SSID EINGEBEN"); return; }
  const pl = $("in-pass").value.length;
  if (pl > 0 && pl < 8) { toast("WLAN-PASSWÖRTER HABEN MINDESTENS 8 ZEICHEN"); return; }
  if (!(await confirmBox(`MIT "${ssid}" VERBINDEN UND NEU STARTEN? DANACH ERREICHBAR UNTER http://trainer.local`))) return;
  try {
    await postJson("/api/wifi", { ssid, pass: $("in-pass").value });
    toast("NEUSTART ... GLEICH UNTER trainer.local ÖFFNEN", 8000);
  } catch (e) {
    toast(`FEHLER: ${e.message}`);
  }
});

$("btn-reboot").addEventListener("click", async () => {
  if (await confirmBox("ESP32 NEU STARTEN?")) { await postJson("/api/reboot").catch(() => {}); toast("NEUSTART ...", 6000); }
});

$("btn-fw").addEventListener("click", () => $("fw-file").click());
$("fw-file").addEventListener("change", (ev) => {
  const file = ev.target.files[0];
  ev.target.value = "";
  if (!file) return;
  const fd = new FormData();
  fd.append("firmware", file, file.name);
  const xhr = new XMLHttpRequest();
  xhr.open("POST", "/update");
  xhr.upload.onprogress = (e) => {
    if (e.lengthComputable) $("fw-progress").textContent = `UPLOAD ${Math.round((e.loaded / e.total) * 100)} %`;
  };
  xhr.onload = () => {
    $("fw-progress").textContent = xhr.status === 200 ? "OK - NEUSTART, SEITE IN 15 S NEU LADEN" : "UPDATE FEHLGESCHLAGEN";
  };
  xhr.onerror = () => { $("fw-progress").textContent = "UPDATE FEHLGESCHLAGEN"; };
  xhr.send(fd);
});

// ------------------------------------------------------------ boot
(async function boot() {
  live.start();
  try { state.info = await getJson("/api/info"); } catch { /* offline */ }
  await loadSettings();
  renderHome();
  if (state.info && state.info.ap) {
    if (state.info.ssid && state.info.wifiErr) {
      show("setup");
      toast("WLAN-VERBINDUNG FEHLGESCHLAGEN - GRUND SIEHE UNTEN", 5000);
      setTimeout(() => $("wifi-box").scrollIntoView({ behavior: "smooth" }), 600);
    } else {
      toast("HOTSPOT-MODUS: BITTE IM SETUP DAS WLAN EINTRAGEN", 6000);
    }
  }
  // back from the Strava authorization page
  const sp = new URLSearchParams(location.search).get("strava");
  if (sp) {
    history.replaceState(null, "", "/");
    show("setup");
    if (sp === "ok") { toast("STRAVA: VERBINDE ...", 3000); pollStrava(); }
    else if (sp === "scope") toast("BITTE BEIM VERBINDEN DAS HOCHLADEN VON AKTIVITÄTEN ERLAUBEN", 6000);
    else toast("STRAVA-ZUGRIFF ABGELEHNT", 4000);
  }
})();
