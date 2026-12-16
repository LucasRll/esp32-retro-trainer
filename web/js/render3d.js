// Retro vector 3D view: wireframe terrain, glowing route, rider dot.
// Chase camera behind and above the rider. Pure canvas 2D, no libraries.

import { pointAt } from "./routes.js";
import { C, fitCanvas } from "./charts.js";

const EXAG = 1.6;          // vertical exaggeration
const GRID = 50;           // terrain grid spacing (m)
const HALF = 22;           // grid half extent in cells
const CAM_BACK = 55;       // camera distance behind rider (m)
const CAM_UP = 20;         // camera height above rider (m)
const LOOK_AHEAD = 60;     // look-at point ahead of the rider (m)
const NEAR = 2;
const FAR = 1500;

// deterministic pseudo noise in [0,1]
function hills(x, y) {
  const v =
    Math.sin(x * 0.0021 + 1.3) * Math.cos(y * 0.0017 - 0.4) * 0.5 +
    Math.sin(x * 0.0063 - y * 0.0041 + 2.1) * 0.3 +
    Math.sin(y * 0.011 + x * 0.002) * 0.2;
  return 0.5 + 0.5 * v;
}

export class View3D {
  constructor(canvas) {
    this.cv = canvas;
    this.route = null;
    this.yaw = null;
    this.gridKey = "";
    this.grid = null;
    this.stars = Array.from({ length: 70 }, (_, i) => {
      const a = Math.sin(i * 91.7) * 43758.5453;
      const b = Math.sin(i * 12.9) * 24634.6345;
      return [a - Math.floor(a), b - Math.floor(b), (i % 3) + 1];
    });
    this.lastT = 0;
  }

  setRoute(route) {
    this.route = route;
    this.gridKey = "";
    this.yaw = null;
  }

  // distance -> point, honouring loop tracks
  at(s) {
    const r = this.route;
    if (r.loop) s = ((s % r.len) + r.len) % r.len;
    else s = Math.max(0, Math.min(r.len, s));
    const p = pointAt(r, s);
    p.z = (p.e - r.minE) * EXAG;
    return p;
  }

  buildGrid(ox, oy) {
    // route samples near the rider for the terrain height lookup
    const r = this.route;
    const near = [];
    for (let s = this.s - 1500; s <= this.s + 3000; s += 30) {
      if (!r.loop && (s < 0 || s > r.len)) continue;
      const p = this.at(s);
      near.push(p.x, p.y, p.z);
    }
    const n = 2 * HALF + 1;
    const v = new Float32Array(n * n * 3);
    for (let j = 0; j < n; j++) {
      for (let i = 0; i < n; i++) {
        const x = ox + (i - HALF) * GRID;
        const y = oy + (j - HALF) * GRID;
        let best = Infinity, bz = 0;
        for (let k = 0; k < near.length; k += 3) {
          const dx = near[k] - x, dy = near[k + 1] - y;
          const d2 = dx * dx + dy * dy;
          if (d2 < best) { best = d2; bz = near[k + 2]; }
        }
        const dist = Math.sqrt(best);
        const t = Math.min(1, Math.max(0, (dist - 30) / 300));
        const z = bz - 3 + t * t * (hills(x, y) * 90 + 10) * EXAG;
        const o = (j * n + i) * 3;
        v[o] = x; v[o + 1] = y; v[o + 2] = z;
      }
    }
    this.grid = { v, n };
  }

  render(s, now = performance.now()) {
    const { ctx, w, h, dpr } = fitCanvas(this.cv);
    const dt = this.lastT ? Math.min(0.1, (now - this.lastT) / 1000) : 0.016;
    this.lastT = now;
    ctx.fillStyle = "#000";
    ctx.fillRect(0, 0, w, h);
    this.drawStars(ctx, w, h, dpr);
    if (!this.route) return;
    this.s = s;

    // --- camera ---
    const p = this.at(s);
    const a = this.at(s - 20), b = this.at(s + 50);
    const targetYaw = Math.atan2(b.y - a.y, b.x - a.x);
    if (this.yaw == null) this.yaw = targetYaw;
    const dy = Math.atan2(Math.sin(targetYaw - this.yaw), Math.cos(targetYaw - this.yaw));
    this.yaw += dy * Math.min(1, dt * 2.5);
    const fx = Math.cos(this.yaw), fy = Math.sin(this.yaw);
    const look = this.at(s + LOOK_AHEAD);
    const cam = [p.x - fx * CAM_BACK, p.y - fy * CAM_BACK, p.z + CAM_UP];
    let f = [look.x - cam[0], look.y - cam[1], look.z + 2 - cam[2]];
    let fl = Math.hypot(f[0], f[1], f[2]);
    f = [f[0] / fl, f[1] / fl, f[2] / fl];
    let rgt = [f[1], -f[0], 0];
    const rl = Math.hypot(rgt[0], rgt[1]) || 1;
    rgt = [rgt[0] / rl, rgt[1] / rl, 0];
    const up = [rgt[1] * f[2] - rgt[2] * f[1], rgt[2] * f[0] - rgt[0] * f[2], rgt[0] * f[1] - rgt[1] * f[0]];
    const focal = h * 0.95;
    const cx = w / 2, cy = h * 0.42;

    const toCam = (x, y, z, out, o) => {
      const X = x - cam[0], Y = y - cam[1], Z = z - cam[2];
      out[o] = X * rgt[0] + Y * rgt[1] + Z * rgt[2];
      out[o + 1] = X * up[0] + Y * up[1] + Z * up[2];
      out[o + 2] = X * f[0] + Y * f[1] + Z * f[2];
    };
    const tmp = new Float32Array(6);
    // returns [x1,y1,x2,y2,depth] in screen space or null
    const seg = (ax, ay, az, bx, by, bz) => {
      let x1 = ax, y1 = ay, z1 = az, x2 = bx, y2 = by, z2 = bz;
      if (z1 < NEAR && z2 < NEAR) return null;
      if (z1 < NEAR) { const t = (NEAR - z1) / (z2 - z1); x1 += (x2 - x1) * t; y1 += (y2 - y1) * t; z1 = NEAR; }
      else if (z2 < NEAR) { const t = (NEAR - z2) / (z1 - z2); x2 += (x1 - x2) * t; y2 += (y1 - y2) * t; z2 = NEAR; }
      return [cx + (x1 / z1) * focal, cy - (y1 / z1) * focal, cx + (x2 / z2) * focal, cy - (y2 / z2) * focal, (z1 + z2) / 2];
    };

    // --- terrain grid (snapped so lines don't swim) ---
    const ox = Math.round((p.x + fx * 650) / GRID) * GRID;
    const oy = Math.round((p.y + fy * 650) / GRID) * GRID;
    const key = `${ox},${oy}`;
    if (key !== this.gridKey) { this.gridKey = key; this.buildGrid(ox, oy); }
    const { v, n } = this.grid;
    const cv = new Float32Array(v.length);
    for (let k = 0; k < v.length; k += 3) toCam(v[k], v[k + 1], v[k + 2], cv, k);

    const buckets = [[], [], [], []];
    const pushSeg = (k1, k2) => {
      const sgm = seg(cv[k1], cv[k1 + 1], cv[k1 + 2], cv[k2], cv[k2 + 1], cv[k2 + 2]);
      if (!sgm || sgm[4] > FAR) return;
      const bi = Math.min(3, Math.floor(sgm[4] / (FAR / 4)));
      buckets[bi].push(sgm);
    };
    for (let j = 0; j < n; j++) {
      for (let i = 0; i < n; i++) {
        const k = (j * n + i) * 3;
        if (i < n - 1) pushSeg(k, k + 3);
        if (j < n - 1) pushSeg(k, k + n * 3);
      }
    }
    ctx.lineWidth = 1 * dpr;
    const alphas = [0.75, 0.5, 0.3, 0.14];
    for (let bi = 3; bi >= 0; bi--) {
      ctx.strokeStyle = `rgba(34,178,74,${alphas[bi]})`;
      ctx.beginPath();
      for (const q of buckets[bi]) { ctx.moveTo(q[0], q[1]); ctx.lineTo(q[2], q[3]); }
      ctx.stroke();
    }

    // --- road: edges + cross ticks + centre line ---
    const r = this.route;
    const from = s - 200, to = s + 2400;
    const pts = [];
    for (let d = Math.floor(from / 20) * 20; d <= to; d += 20) {
      if (!r.loop && (d < 0 || d > r.len)) continue;
      const q = this.at(d);
      const c = new Float32Array(9);
      toCam(q.x, q.y, q.z + 0.5, c, 0);
      toCam(q.x - q.hy * 5, q.y + q.hx * 5, q.z + 0.5, c, 3);
      toCam(q.x + q.hy * 5, q.y - q.hx * 5, q.z + 0.5, c, 6);
      pts.push({ d, c });
    }
    const strokeSegs = (list, style, width, blur) => {
      ctx.strokeStyle = style;
      ctx.lineWidth = width * dpr;
      ctx.shadowColor = C.g;
      ctx.shadowBlur = blur * dpr;
      ctx.beginPath();
      for (const q of list) { ctx.moveTo(q[0], q[1]); ctx.lineTo(q[2], q[3]); }
      ctx.stroke();
      ctx.shadowBlur = 0;
    };
    const edges = [], ticks = [], centreAhead = [], centreBehind = [];
    for (let i = 1; i < pts.length; i++) {
      const A = pts[i - 1].c, B = pts[i].c;
      const ahead = pts[i].d > s;
      const c1 = seg(A[0], A[1], A[2], B[0], B[1], B[2]);
      if (c1 && c1[4] < FAR * 1.6) (ahead ? centreAhead : centreBehind).push(c1);
      if (pts[i].d - s < 700) {
        const l = seg(A[3], A[4], A[5], B[3], B[4], B[5]);
        const rr = seg(A[6], A[7], A[8], B[6], B[7], B[8]);
        if (l) edges.push(l);
        if (rr) edges.push(rr);
        if (pts[i].d % 60 === 0) {
          const t = seg(B[3], B[4], B[5], B[6], B[7], B[8]);
          if (t) ticks.push(t);
        }
      }
    }
    strokeSegs(ticks, "rgba(57,255,106,0.35)", 1, 0);
    strokeSegs(edges, "rgba(57,255,106,0.7)", 1, 0);
    strokeSegs(centreBehind, "rgba(57,255,106,0.35)", 2, 0);
    strokeSegs(centreAhead, C.g, 2.5, 6);

    // --- km posts ---
    ctx.font = `${16 * dpr}px ${C.font}`;
    ctx.fillStyle = C.g;
    const tmpA = new Float32Array(3), tmpB = new Float32Array(3);
    const firstKm = Math.ceil(Math.max(0, s - 100) / 1000) * 1000;
    for (let d = firstKm; d < s + 1400; d += 1000) {
      if (!r.loop && d > r.len) break;
      if (d === 0) continue;
      const q = this.at(d);
      const bx = q.x - q.hy * 9, by = q.y + q.hx * 9;
      toCam(bx, by, q.z, tmpA, 0);
      toCam(bx, by, q.z + 16, tmpB, 0);
      const sg = seg(tmpA[0], tmpA[1], tmpA[2], tmpB[0], tmpB[1], tmpB[2]);
      if (!sg) continue;
      strokeSegs([sg], C.g, 2, 4);
      const km = r.loop ? Math.round(d / 1000) : Math.round(d / 1000);
      ctx.fillText(`${km} KM`, sg[2] + 4 * dpr, sg[3]);
    }

    // --- finish gate ---
    if (!r.loop && r.len - s < 1500) {
      const q = this.at(r.len);
      const L = [q.x - q.hy * 10, q.y + q.hx * 10], R = [q.x + q.hy * 10, q.y - q.hx * 10];
      const H = 14;
      const c = new Float32Array(12);
      toCam(L[0], L[1], q.z, c, 0);
      toCam(L[0], L[1], q.z + H, c, 3);
      toCam(R[0], R[1], q.z + H, c, 6);
      toCam(R[0], R[1], q.z, c, 9);
      const gate = [seg(c[0], c[1], c[2], c[3], c[4], c[5]), seg(c[3], c[4], c[5], c[6], c[7], c[8]), seg(c[6], c[7], c[8], c[9], c[10], c[11])].filter(Boolean);
      strokeSegs(gate, C.g, 3, 8);
      if (gate[1]) {
        ctx.font = `${22 * dpr}px ${C.font}`;
        const gx = (gate[1][0] + gate[1][2]) / 2;
        ctx.fillText("ZIEL", gx - ctx.measureText("ZIEL").width / 2, gate[1][1] - 6 * dpr);
      }
    }

    // --- rider dot ---
    toCam(p.x, p.y, p.z + 1.5, tmp, 0);
    if (tmp[2] > NEAR) {
      const sx = cx + (tmp[0] / tmp[2]) * focal;
      const sy = cy - (tmp[1] / tmp[2]) * focal;
      const rad = Math.max(4, Math.min(14, 260 / tmp[2])) * dpr;
      ctx.fillStyle = C.g;
      ctx.shadowColor = C.g;
      ctx.shadowBlur = 18 * dpr;
      ctx.beginPath(); ctx.arc(sx, sy, rad, 0, Math.PI * 2); ctx.fill();
      ctx.shadowBlur = 0;
      ctx.strokeStyle = C.g;
      ctx.lineWidth = 1.5 * dpr;
      ctx.beginPath(); ctx.arc(sx, sy, rad * 2.2, 0, Math.PI * 2); ctx.stroke();
    }
  }

  drawStars(ctx, w, h, dpr) {
    for (const [x, y, s] of this.stars) {
      ctx.fillStyle = s === 3 ? "rgba(57,255,106,0.6)" : "rgba(57,255,106,0.3)";
      ctx.fillRect(x * w, y * h * 0.35, s * dpr * 0.8, s * dpr * 0.8);
    }
  }
}
