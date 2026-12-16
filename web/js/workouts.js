// Standard workouts. Steps: [seconds, fromPercentFTP, toPercentFTP]
// (from == to: steady block, otherwise a linear ramp).

const min = (m) => Math.round(m * 60);

function repeat(n, block) {
  const out = [];
  for (let i = 0; i < n; i++) out.push(...block);
  return out;
}

export const WORKOUTS = [
  {
    id: "einrollen",
    name: "EINROLLEN",
    desc: "Lockeres Aufwärmen oder Regeneration",
    steps: [[min(5), 40, 60], [min(10), 62, 62], [min(5), 60, 40]],
  },
  {
    id: "grundlage45",
    name: "GRUNDLAGE 45",
    desc: "Ruhige Ausdauer im Grundlagenbereich",
    steps: [[min(5), 45, 65], [min(35), 68, 68], [min(5), 62, 45]],
  },
  {
    id: "sweetspot",
    name: "SWEET SPOT 3x10",
    desc: "3 x 10 min knapp unter der Schwelle",
    steps: [
      [min(10), 45, 75],
      ...repeat(3, [[min(10), 90, 90], [min(5), 55, 55]]),
      [min(5), 55, 40],
    ],
  },
  {
    id: "schwelle",
    name: "SCHWELLE 2x20",
    desc: "2 x 20 min an der FTP",
    steps: [
      [min(10), 45, 80],
      [min(20), 97, 97],
      [min(8), 55, 55],
      [min(20), 97, 97],
      [min(7), 55, 40],
    ],
  },
  {
    id: "vo2",
    name: "VO2MAX 5x3",
    desc: "5 x 3 min hart, 3 min locker",
    steps: [
      [min(10), 45, 75], [min(2), 85, 85],
      ...repeat(5, [[min(3), 118, 118], [min(3), 50, 50]]),
      [min(6), 55, 40],
    ],
  },
  {
    id: "pyramide",
    name: "PYRAMIDE",
    desc: "2-min-Stufen hoch bis 115 % und wieder runter",
    steps: [
      [min(10), 45, 75],
      ...[85, 95, 105, 115, 105, 95, 85].flatMap((p) => [[min(2), p, p], [min(1), 55, 55]]),
      [min(6), 55, 40],
    ],
  },
  {
    id: "sprints",
    name: "SPRINTS 8x30S",
    desc: "8 kurze Sprints mit langer Pause",
    steps: [
      [min(12), 45, 75],
      ...repeat(8, [[30, 150, 150], [150, 50, 50]]),
      [min(8), 55, 40],
    ],
  },
  {
    id: "rampe",
    name: "RAMPENTEST",
    desc: "Steigt jede Minute um 6 % FTP - fahren bis nichts mehr geht",
    steps: [[min(5), 45, 50], ...Array.from({ length: 20 }, (_, i) => [60, 50 + i * 6, 50 + i * 6])],
  },
];

export function totalSeconds(steps) {
  return steps.reduce((a, s) => a + s[0], 0);
}

// Intensity factor estimate (normalised power / FTP), rough.
export function intensity(steps) {
  let sum4 = 0, t = 0;
  for (const [sec, a, b] of steps) {
    const p = (a + b) / 200;
    sum4 += Math.pow(p, 4) * sec;
    t += sec;
  }
  return t ? Math.pow(sum4 / t, 0.25) : 0;
}

export function fmtDuration(sec) {
  sec = Math.max(0, Math.round(sec));
  const h = Math.floor(sec / 3600), m = Math.floor((sec % 3600) / 60), s = sec % 60;
  return h > 0 ? `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}` : `${m}:${String(s).padStart(2, "0")}`;
}
