// 2D canvas charts in phosphor green: elevation profile, workout, minimap.

export const C = {
  g: "#39ff6a",
  g2: "#22b24a",
  g3: "#11602a",
  g4: "#062a12",
  font: '"VT323", "Courier New", monospace',
};

export function fitCanvas(cv) {
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  const w = Math.max(1, Math.round(cv.clientWidth * dpr));
  const h = Math.max(1, Math.round(cv.clientHeight * dpr));
  if (cv.width !== w || cv.height !== h) { cv.width = w; cv.height = h; }
  return { ctx: cv.getContext("2d"), w, h, dpr };
}

// Elevation profile with the rider position marker.
export function drawProfile(cv, route, pos = null, opts = {}) {
  const { ctx, w, h, dpr } = fitCanvas(cv);
  ctx.clearRect(0, 0, w, h);
  if (!route || route.pts.length < 2) return;
  const pad = 4 * dpr;
  const lbl = opts.labels !== false;
  const top = pad + (lbl ? 14 * dpr : 0);
  const bot = h - pad;
  const range = Math.max(opts.minRange || 20, route.maxE - route.minE);
  const minE = route.minE - range * 0.05;
  const maxE = route.maxE + range * 0.1;
  const X = (s) => pad + (s / route.len) * (w - 2 * pad);
  const Y = (e) => bot - ((e - minE) / (maxE - minE)) * (bot - top);

  const step = Math.max(1, Math.floor(route.pts.length / (w / 2)));
  ctx.beginPath();
  ctx.moveTo(X(0), bot);
  for (let i = 0; i < route.pts.length; i += step) ctx.lineTo(X(route.d[i]), Y(route.pts[i][2]));
  ctx.lineTo(X(route.len), Y(route.pts[route.pts.length - 1][2]));
  ctx.lineTo(X(route.len), bot);
  ctx.closePath();
  ctx.fillStyle = C.g4;
  ctx.fill();

  // ridden part brighter
  if (pos != null) {
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, X(pos), h);
    ctx.clip();
    ctx.fillStyle = C.g3;
    ctx.fill();
    ctx.restore();
  }

  ctx.beginPath();
  for (let i = 0; i < route.pts.length; i += step) {
    const x = X(route.d[i]), y = Y(route.pts[i][2]);
    i ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
  }
  ctx.strokeStyle = C.g;
  ctx.lineWidth = 1.5 * dpr;
  ctx.shadowColor = C.g;
  ctx.shadowBlur = 4 * dpr;
  ctx.stroke();
  ctx.shadowBlur = 0;

  if (lbl) {
    ctx.fillStyle = C.g2;
    ctx.font = `${14 * dpr}px ${C.font}`;
    ctx.textBaseline = "top";
    ctx.fillText(`${Math.round(route.maxE)} M`, pad, pad);
    const t = `${(route.len / 1000).toFixed(1)} KM  ↑${Math.round(route.asc)} HM`;
    ctx.fillText(t, w - pad - ctx.measureText(t).width, pad);
  }

  if (pos != null) {
    const x = X(Math.min(pos, route.len));
    let e = route.pts[0][2];
    for (let i = 1; i < route.pts.length; i++) {
      if (route.d[i] >= pos) {
        const t = (pos - route.d[i - 1]) / (route.d[i] - route.d[i - 1] || 1);
        e = route.pts[i - 1][2] + (route.pts[i][2] - route.pts[i - 1][2]) * t;
        break;
      }
    }
    ctx.strokeStyle = C.g;
    ctx.lineWidth = 1 * dpr;
    ctx.setLineDash([3 * dpr, 3 * dpr]);
    ctx.beginPath(); ctx.moveTo(x, top); ctx.lineTo(x, bot); ctx.stroke();
    ctx.setLineDash([]);
    ctx.fillStyle = C.g;
    ctx.shadowColor = C.g; ctx.shadowBlur = 8 * dpr;
    ctx.beginPath(); ctx.arc(x, Y(e), 4 * dpr, 0, Math.PI * 2); ctx.fill();
    ctx.shadowBlur = 0;
  }
}

// Workout blocks (height = % FTP), progress shaded.
export function drawWorkout(cv, steps, elapsed = null, opts = {}) {
  const { ctx, w, h, dpr } = fitCanvas(cv);
  ctx.clearRect(0, 0, w, h);
  const total = steps.reduce((a, s) => a + s[0], 0);
  if (!total) return;
  const maxP = Math.max(120, ...steps.map((s) => Math.max(s[1], s[2]))) * 1.05;
  const pad = 3 * dpr;
  const top = pad + (opts.labels ? 14 * dpr : 0);
  const X = (t) => pad + (t / total) * (w - 2 * pad);
  const Y = (p) => h - pad - (p / maxP) * (h - pad - top);

  let t = 0;
  for (const [sec, a, b] of steps) {
    const done = elapsed != null && t + sec <= elapsed;
    const active = elapsed != null && elapsed >= t && elapsed < t + sec;
    ctx.beginPath();
    ctx.moveTo(X(t), h - pad);
    ctx.lineTo(X(t), Y(a));
    ctx.lineTo(X(t + sec), Y(b));
    ctx.lineTo(X(t + sec), h - pad);
    ctx.closePath();
    ctx.fillStyle = done ? C.g3 : active ? C.g2 : C.g4;
    ctx.fill();
    ctx.strokeStyle = a >= 100 || b >= 100 ? C.g : C.g2;
    ctx.lineWidth = 1 * dpr;
    ctx.stroke();
    t += sec;
  }
  // FTP line
  ctx.strokeStyle = C.g3;
  ctx.setLineDash([4 * dpr, 4 * dpr]);
  ctx.beginPath(); ctx.moveTo(pad, Y(100)); ctx.lineTo(w - pad, Y(100)); ctx.stroke();
  ctx.setLineDash([]);

  if (opts.labels) {
    ctx.fillStyle = C.g2;
    ctx.font = `${14 * dpr}px ${C.font}`;
    ctx.textBaseline = "top";
    ctx.fillText("100% FTP", pad, Math.max(pad, Y(100) - 14 * dpr));
  }
  if (elapsed != null) {
    const x = X(Math.min(elapsed, total));
    ctx.strokeStyle = C.g;
    ctx.lineWidth = 2 * dpr;
    ctx.shadowColor = C.g; ctx.shadowBlur = 6 * dpr;
    ctx.beginPath(); ctx.moveTo(x, top); ctx.lineTo(x, h - pad); ctx.stroke();
    ctx.shadowBlur = 0;
  }
}

// Top-down minimap of the route with the rider dot, rotated so that the
// riding direction points up.
export function drawMinimap(cv, route, pos, heading) {
  const { ctx, w, h, dpr } = fitCanvas(cv);
  ctx.clearRect(0, 0, w, h);
  if (!route) return;
  if (!route._bbox) {
    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    for (const p of route.pts) { x0 = Math.min(x0, p[0]); y0 = Math.min(y0, p[1]); x1 = Math.max(x1, p[0]); y1 = Math.max(y1, p[1]); }
    route._bbox = { x0, y0, x1, y1 };
  }
  const b = route._bbox;
  const size = Math.max(b.x1 - b.x0, b.y1 - b.y0) || 1;
  const sc = (Math.min(w, h) - 16 * dpr) / size;
  const cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2;
  const P = (x, y) => [w / 2 + (x - cx) * sc, h / 2 - (y - cy) * sc];

  const step = Math.max(1, Math.floor(route.pts.length / 400));
  ctx.beginPath();
  for (let i = 0; i < route.pts.length; i += step) {
    const [x, y] = P(route.pts[i][0], route.pts[i][1]);
    i ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
  }
  ctx.strokeStyle = C.g2;
  ctx.lineWidth = 1.5 * dpr;
  ctx.stroke();

  if (pos) {
    const [x, y] = P(pos.x, pos.y);
    ctx.fillStyle = C.g;
    ctx.shadowColor = C.g; ctx.shadowBlur = 8 * dpr;
    ctx.beginPath(); ctx.arc(x, y, 3.5 * dpr, 0, Math.PI * 2); ctx.fill();
    ctx.shadowBlur = 0;
    if (heading) {
      ctx.strokeStyle = C.g;
      ctx.lineWidth = 1.5 * dpr;
      ctx.beginPath();
      ctx.moveTo(x, y);
      ctx.lineTo(x + heading.hx * 10 * dpr, y - heading.hy * 10 * dpr);
      ctx.stroke();
    }
  }
}
