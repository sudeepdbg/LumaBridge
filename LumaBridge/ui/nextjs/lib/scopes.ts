// SPDX-License-Identifier: MIT
// Canvas scope renderers for the LumaBridge UI (mirrors the embedded UI logic).
import type { Scopes } from "./api";

export const fire = (t: number): [number, number, number] => [
  Math.min(255, 640 * t),
  Math.min(255, 380 * t * t),
  Math.min(255, 90 * t * t * t),
];
export const greenScope = (t: number): [number, number, number] => [
  Math.min(255, 30 + 160 * t),
  Math.min(255, 40 + 215 * t),
  Math.min(255, 30 + 120 * t),
];

// Waveform: horizontal = image column, vertical = level (bright at the top).
// Engine layout is column-major: index = x * wf_y + level, level 0 = darkest.
// kind "sdr": 0..100% signal.  kind "pq": log nits between lo and hi.
export function drawWaveform(canvas: HTMLCanvasElement, sc: Scopes, kind: "sdr" | "pq", lo = 0.005, hi = 10000) {
  const w = sc.wf_x, h = sc.wf_y, S = 4, G = 46;
  canvas.width = G + w * S;
  canvas.height = h * S;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#06080c";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  const grid = sc.waveform;
  let max = 1;
  for (const v of grid) if (v > max) max = v;
  const img = ctx.createImageData(w * S, h * S);
  for (let i = 3; i < img.data.length; i += 4) img.data[i] = 255;
  for (let x = 0; x < w; ++x) for (let y = 0; y < h; ++y) {
    const v = grid[x * h + y];
    if (!v) continue;
    const [r, g, b] = fire(Math.pow(v / max, 0.45));
    for (let dy = 0; dy < S; ++dy) for (let dx = 0; dx < S; ++dx) {
      const o = (((h - 1 - y) * S + dy) * w * S + x * S + dx) * 4;
      img.data[o] = r; img.data[o + 1] = g; img.data[o + 2] = b;
    }
  }
  ctx.putImageData(img, G, 0);
  const ticks: [number, string][] = kind === "pq"
    ? [0.01, 0.1, 1, 10, 100, 1000, 10000].map((v) => [Math.log10(v / lo) / Math.log10(hi / lo), v >= 1000 ? `${v / 1000}k` : String(v)])
    : [[0, "0%"], [0.25, "25"], [0.5, "50"], [0.75, "75"], [1, "100%"]];
  ctx.font = "13px monospace";
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  for (const [f, label] of ticks) {
    if (f < 0 || f > 1) continue;
    const y = Math.min(h * S - 1, Math.max(0, (1 - f) * h * S));
    ctx.fillStyle = "rgba(139,147,167,.28)";
    ctx.fillRect(G, y, w * S, 1);
    ctx.fillStyle = "#8b93a7";
    ctx.fillText(label, G - 5, Math.min(h * S - 8, Math.max(8, y)));
  }
  ctx.textAlign = "start";
  ctx.textBaseline = "alphabetic";
}

export function drawHistogram(canvas: HTMLCanvasElement, hist: { r: number[]; g: number[]; b: number[]; y: number[] }) {
  const w = 512, h = 280;
  canvas.width = w; canvas.height = h;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#06080c";
  ctx.fillRect(0, 0, w, h);
  // Scale to the tallest INTERIOR bin: clipped blacks/whites (bins 0 and 255) are
  // often huge and would flatten everything else; they are flagged instead.
  let max = 1;
  for (const k of ["r", "g", "b", "y"] as const)
    for (let i = 1; i < 255; ++i) if (hist[k][i] > max) max = hist[k][i];
  const draw = (arr: number[], color: string, alpha: number) => {
    ctx.globalAlpha = alpha;
    ctx.fillStyle = color;
    ctx.beginPath();
    ctx.moveTo(0, h);
    for (let x = 0; x < w; ++x)
      ctx.lineTo(x, h - Math.min(1, arr[Math.min(255, Math.floor((x / w) * 256))] / max) * (h - 10));
    ctx.lineTo(w, h);
    ctx.closePath();
    ctx.fill();
  };
  draw(hist.y, "#3a4152", 0.85);
  draw(hist.r, "#ff5c5c", 0.55);
  draw(hist.g, "#3ecf8e", 0.55);
  draw(hist.b, "#4f8bff", 0.55);
  ctx.globalAlpha = 1;
  const total = hist.y.reduce((p, q) => p + q, 0) || 1;
  const lo = (hist.y[0] / total) * 100, hi = (hist.y[255] / total) * 100;
  ctx.font = "15px monospace";
  ctx.fillStyle = "#ffb454";
  if (lo >= 0.5) { ctx.textAlign = "left"; ctx.fillText(`◂ ${lo.toFixed(1)}% at 0`, 6, 18); }
  if (hi >= 0.5) { ctx.textAlign = "right"; ctx.fillText(`${hi.toFixed(1)}% at 255 ▸`, w - 6, 18); }
  ctx.textAlign = "start";
}
export function drawParade(canvas: HTMLCanvasElement, sc: Scopes) {
  const w = sc.wf_x, h = sc.wf_y, S = 3;
  canvas.width = (w * 3 + 8) * S;
  canvas.height = h * S;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#06080c";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  const chans: [keyof Scopes, string][] = [
    ["parade_r", "#ff5c5c"], ["parade_g", "#3ecf8e"], ["parade_b", "#4f8bff"],
  ];
  chans.forEach(([k, col], idx) => {
    const grid = sc[k] as number[];
    const ox = idx * (w + 4) * S;
    let max = 1;
    for (const v of grid) if (v > max) max = v;
    for (let x = 0; x < w; ++x)
      for (let y = 0; y < h; ++y) {
        const v = grid[x * h + y];
        if (!v) continue;
        const t = Math.pow(v / max, 0.45);   // same perceptual scaling as the waveform
        ctx.fillStyle = col;
        ctx.globalAlpha = 0.2 + 0.8 * Math.min(1, t);
        ctx.fillRect(ox + x * S, (h - 1 - y) * S, S, S);
      }
  });
  ctx.globalAlpha = 1;
}


// Vectorscope, standard orientation: Cb (B-Y) to the right, Cr (R-Y) up.
// Engine layout: index = cb_bin * n + cr_bin.
const BAR_TARGETS: Record<string, [number, number]> = {   // [Cb, Cr] from the BT.709 matrix
  R: [-0.1146, 0.5], Mg: [0.3854, 0.4542], B: [0.5, -0.0458],
  Cy: [0.1146, -0.5], G: [-0.3854, -0.4542], Yl: [-0.5, 0.0458],
};
export function drawVectorscope(canvas: HTMLCanvasElement, grid: number[], n: number) {
  const S = 3, W = n * S, c = W / 2;
  canvas.width = W;
  canvas.height = W;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#0a120d";
  ctx.fillRect(0, 0, W, W);
  let max = 1;
  for (const v of grid) if (v > max) max = v;
  for (let cb = 0; cb < n; ++cb) for (let cr = 0; cr < n; ++cr) {
    const v = grid[cb * n + cr];
    if (!v) continue;
    const [r, g, b] = greenScope(Math.pow(v / max, 0.45));
    ctx.fillStyle = `rgb(${r},${g},${b})`;
    ctx.fillRect(cb * S, (n - 1 - cr) * S, S, S);
  }
  ctx.strokeStyle = "rgba(120,220,160,.45)";
  ctx.lineWidth = 1;
  for (const rad of [0.25, 0.46]) { ctx.beginPath(); ctx.arc(c, c, rad * W, 0, 7); ctx.stroke(); }
  ctx.beginPath();
  ctx.moveTo(c - 0.46 * W, c); ctx.lineTo(c + 0.46 * W, c);
  ctx.moveTo(c, c - 0.46 * W); ctx.lineTo(c, c + 0.46 * W);
  ctx.stroke();
  ctx.font = "11px monospace";
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  for (const [name, [cb, cr]] of Object.entries(BAR_TARGETS)) {
    const x = c + 0.75 * cb * W, y = c - 0.75 * cr * W;   // 75% bars
    ctx.strokeStyle = "rgba(120,220,160,.6)";
    ctx.strokeRect(x - 6, y - 6, 12, 12);
    ctx.fillStyle = "rgba(180,255,210,.9)";
    ctx.fillText(name, c + 0.93 * cb * W, c - 0.93 * cr * W);
  }
  ctx.textAlign = "start";
  ctx.textBaseline = "alphabetic";
}

export function drawCie(canvas: HTMLCanvasElement, sc: Scopes, gamutName: string | null) {
  const n = sc.cie_xy, S = 3;
  canvas.width = n * S;
  canvas.height = n * S;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#06080c";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  let max = 1;
  for (const v of sc.cie) if (v > max) max = v;
  for (let x = 0; x < n; ++x)
    for (let y = 0; y < n; ++y) {
      const t = (sc.cie[x * n + y] || 0) / max;
      if (t <= 0.03) continue;
      ctx.fillStyle = `rgba(${Math.min(255, 100 + 500 * t)},${Math.min(255, 120 + 380 * t)},255,${0.25 + 0.75 * Math.min(1, t)})`;
      ctx.fillRect(x * S, (n - 1 - y) * S, S, S);
    }
  const srgb: [number, number][] = [[0.640, 0.330], [0.300, 0.600], [0.150, 0.060]];
  const p3: [number, number][] = [[0.680, 0.320], [0.265, 0.690], [0.150, 0.060]];
  const bt2020: [number, number][] = [[0.708, 0.292], [0.170, 0.797], [0.131, 0.046]];
  const map = ([x, y]: [number, number]): [number, number] =>
    [(x / 0.8) * n * S, (1 - y / 0.8) * n * S];
  const tri = (pts: [number, number][], color: string, label: string) => {
    ctx.strokeStyle = color;
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    pts.forEach(([x, y], i) => {
      const [a, b] = map([x, y]);
      if (i === 0) ctx.moveTo(a, b); else ctx.lineTo(a, b);
    });
    ctx.closePath();
    ctx.stroke();
    ctx.fillStyle = color;
    ctx.font = "10px monospace";
    const [lx, ly] = map([pts[0][0], pts[0][1]]);
    ctx.fillText(label, lx + 4, ly - 4);
  };
  tri(srgb, "rgba(139,147,167,.9)", "sRGB");
  if (gamutName === "BT.2020") tri(bt2020, "rgba(255,180,84,.95)", "BT.2020");
  else if (gamutName) tri(p3, "rgba(255,180,84,.95)", "P3-D65");
  const [wx, wy] = map([0.3127, 0.3290]);
  ctx.fillStyle = "#fff";
  ctx.beginPath();
  ctx.arc(wx, wy, 3, 0, 7);
  ctx.fill();
  ctx.fillStyle = "#8b93a7";
  ctx.fillText("D65", wx + 5, wy + 3);
}

export function drawPqHist(canvas: HTMLCanvasElement, hist: number[], lo: number, hi: number) {
  const w = 640, h = 300;
  canvas.width = w; canvas.height = h;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#06080c";
  ctx.fillRect(0, 0, w, h);
  let max = 1;
  for (const v of hist) if (v > max) max = v;
  const n = hist.length, base = h - 26;
  for (let x = 0; x < w; ++x) {
    const v = hist[Math.min(n - 1, Math.floor((x / w) * n))] / max;
    const bh = v * (base - 8);
    if (bh <= 0) continue;
    const g = ctx.createLinearGradient(0, base, 0, base - bh);
    g.addColorStop(0, "#4fc1ff");
    g.addColorStop(1, "#ffb454");
    ctx.fillStyle = g;
    ctx.fillRect(x, base - bh, 1, bh);
  }
  ctx.font = "15px monospace";
  const lg = Math.log10(hi / lo);
  const marks: [number, string][] = [[0.01, "0.01"], [0.1, "0.1"], [1, "1"], [10, "10"], [100, "100"], [1000, "1k"], [10000, "10k nits"]];
  marks.forEach(([v, t], i) => {
    const x = (Math.log10(v / lo) / lg) * w;
    ctx.fillStyle = "rgba(139,147,167,.5)";
    ctx.fillRect(Math.min(w - 1, x), base, 1, 7);
    ctx.fillStyle = "#8b93a7";
    const last = i === marks.length - 1;
    ctx.textAlign = last ? "right" : "center";
    ctx.fillText(t, last ? w - 3 : x, h - 5);
  });
  ctx.textAlign = "start";
}
