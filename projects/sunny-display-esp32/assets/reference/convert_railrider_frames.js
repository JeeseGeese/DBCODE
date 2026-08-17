// Converts the approved RAIL RIDER / IDLIN' animation (SunnyUI
// src/animations/sunnyRailRiderAnimation.js + SunnyRailRiderAnimation.jsx +
// src/assets/sunny/railrider/{plain,full,body,rail}.png) into SD-backed
// LVGL9 I8 .bin frames at the physical 173x173 Sunny presentation box.
//
// The desktop implementation is PROCEDURAL (no PNG sequence exists):
//   phase 1 -- spin transform: opens already mid-spin (startAtSpin 0.34),
//     Y-axis turn as scaleX(cos), art swap plain->full at the first cos
//     sign-flip past p>0.45 with a ring flash, speed streaks + blur +
//     pink glow driven by angular velocity, 0.1s decaying settle.
//   phase 2 -- wave idle loop: body.png sliced into 34 upper + 17 lower
//     bands, each swayed/rotated per the authored per-height curves, with
//     rail.png over the top; loops every 24/14 s (authored fps 14).
// Per the SD-first rule the approved motion is PRE-RENDERED here with the
// reference's own math: the intro sampled at 45ms (the SD engine's real
// frame capability), the wave loop at its authored 14fps exactly.
//
// One shared I8 palette (alpha included) across intro+wave so the
// spin->wave handoff can't color-shift (stage power-on lesson).
//
// Outputs: <outDir>/i01..iNN.bin, w01..w24.bin -> SD /sunny/animations/rail_rider/
//          ../../include/sunny_railrider_frames.h
// Reproduce: NODE_PATH=<pngjs dir> node convert_railrider_frames.js <outDir>

const fs = require("fs");
const path = require("path");
const { PNG } = require("pngjs");
const Q = require("./lib_i8_quant");

const SRC = "/home/jeese/ UI Dev Sunny/SunnyUI/src/assets/sunny/railrider/";
const BOX = 173;
const DEV = 173 / 390;  // approved character box 390 -> physical 173 (absolute CSS px)

// ---- verbatim config/math (sunnyRailRiderAnimation.js) ----
const TIMING = { turns: 6, spinSeconds: 1.05, windUpSeconds: 0, settleSeconds: 0.1, startAtSpin: 0.34, fps: 14 };
const WAVE = { amplitude: 5.2, waveLag: 0.6, compression: 0.34, headFollow: 0.22, potSway: 1.6 };
const FRAMES = 24, Y0 = 76.8, RAIL_Y = 57, G0 = 0.26, G1 = 0.42;
const SHAPE = [[0, 0], [0.26, 0], [0.34, 0.34], [0.45, 0.84], [0.55, 1.00], [0.68, 0.82], [0.80, 0.60], [0.90, 0.44], [1, 0.36]];
function lerpTable(table, h) {
  if (h <= table[0][0]) return table[0][1];
  for (let i = 1; i < table.length; i++) if (h <= table[i][0]) {
    const [x0, y0] = table[i - 1], [x1, y1] = table[i];
    const u = (h - x0) / (x1 - x0);
    return y0 + (y1 - y0) * (u * u * (3 - 2 * u));
  }
  return table[table.length - 1][1];
}
const gauss = (h, c, w) => { const d = (h - c) / w; return Math.exp(-d * d); };
const smoothstep = (a, b, h) => { const u = Math.max(0, Math.min(1, (h - a) / (b - a))); return u * u * (3 - 2 * u); };
const clamp01 = (v) => Math.max(0, Math.min(1, v));
const clamp = (lo, hi, v) => Math.max(lo, Math.min(hi, v));
function xAt(h, t) {
  let sh = lerpTable(SHAPE, h) * smoothstep(G0, G1, h);
  if (h > 0.62) sh *= WAVE.headFollow / 0.22;
  const extra = 0.55 * gauss(h, 0.55, 0.16) + 0.35 * gauss(h, 0.95, 0.10);
  return WAVE.amplitude * sh * Math.sin(2 * Math.PI * t - WAVE.waveLag * h - extra);
}
function xLowAt(u, t) {
  const e = u * u * (3 - 2 * u);
  return WAVE.potSway * e * Math.sin(2 * Math.PI * t + 0.35 + 0.5 * u);
}
const sqAt = (t) => WAVE.compression * (1 - Math.cos(4 * Math.PI * t)) / 2;
const bobAt = (t) => 0.16 * (1 - Math.cos(4 * Math.PI * t + 1.1)) / 2;
function angleAt(e) {
  const { windUpSeconds: wind, spinSeconds: spin, turns } = TIMING;
  if (e <= wind) { const p = clamp01(wind > 0 ? e / wind : 1); return -0.30 * (p * p * (3 - 2 * p)); }
  const p = clamp01((e - wind) / spin);
  const u = p * p * (3 - 2 * p);
  return -0.30 + (2 * Math.PI * turns + 0.30) * u;
}
function buildBandMeta() {
  const n = 34, m = Math.max(8, Math.round(n * 0.5));
  const bands = [];
  for (let i = 0; i < n; i++) {
    const y0 = Math.max(0, (i * RAIL_Y) / n - 0.14), y1 = ((i + 1) * RAIL_Y) / n + 0.14, yc = ((i + 0.5) * RAIL_Y) / n;
    bands.push({ y0, y1, yc, low: false, h: (Y0 - yc) / Y0 });
  }
  const span = 100 - RAIL_Y;
  for (let i = 0; i < m; i++) {
    const y0 = RAIL_Y + (i * span) / m - 0.14, y1 = RAIL_Y + ((i + 1) * span) / m + 0.14, yc = RAIL_Y + ((i + 0.5) * span) / m;
    bands.push({ y0, y1, yc, low: true, u: (yc - RAIL_Y) / span });
  }
  return bands;
}
const BANDS = buildBandMeta();

// CSS cubic-bezier(.2,.8,.3,1) for the ring flash
function bezierY(progress) {
  const bx = (t) => 3 * (1 - t) * (1 - t) * t * 0.2 + 3 * (1 - t) * t * t * 0.3 + t * t * t;
  const by = (t) => 3 * (1 - t) * (1 - t) * t * 0.8 + 3 * (1 - t) * t * t * 1.0 + t * t * t;
  let lo = 0, hi = 1;
  for (let i = 0; i < 40; i++) { const mid = (lo + hi) / 2; if (bx(mid) < progress) lo = mid; else hi = mid; }
  return by((lo + hi) / 2);
}

// ---- art ----
const SPIN_W = 768, SPIN_H = 1210, RIG_W = 768, RIG_H = 1152;
const plain = PNG.sync.read(fs.readFileSync(SRC + "plain.png"));
const full = PNG.sync.read(fs.readFileSync(SRC + "full.png"));
const body = PNG.sync.read(fs.readFileSync(SRC + "body.png"));
const rail = PNG.sync.read(fs.readFileSync(SRC + "rail.png"));

const spinScale = BOX / SPIN_H;                       // 0.14298
const cardW = Math.round(SPIN_W * spinScale);         // 110
const cardH = BOX;                                    // 173
const rigScale = BOX / RIG_H;
const rigW = Math.round(RIG_W * rigScale);            // 115
const rigX = Math.round((BOX - RIG_W * rigScale) / 2);// 29
const plainCard = Q.downscale(plain.data, SPIN_W, SPIN_H, cardW, cardH);
const fullCard = Q.downscale(full.data, SPIN_W, SPIN_H, cardW, cardH);

const outDir = process.argv[2] || "/tmp/railrider-frames";
fs.mkdirSync(outDir, { recursive: true });

// ---- helpers ----
function blendPx(canvas, w, x, y, r, g, b, a) {
  if (x < 0 || y < 0 || x >= w || a <= 0) return;
  const o = (y * w + x) * 4, sa = a / 255, da = canvas[o + 3] / 255;
  const oa = sa + da * (1 - sa);
  if (oa <= 0) return;
  canvas[o] = (r * sa + canvas[o] * da * (1 - sa)) / oa;
  canvas[o + 1] = (g * sa + canvas[o + 1] * da * (1 - sa)) / oa;
  canvas[o + 2] = (b * sa + canvas[o + 2] * da * (1 - sa)) / oa;
  canvas[o + 3] = oa * 255;
}
function gaussBlurRGBA(buf, w, h, radius) {  // 3-pass box approx, premultiplied
  if (radius < 0.3) return buf;
  const r = Math.max(1, Math.round(radius));
  let cur = buf;
  for (let pass = 0; pass < 3; pass++) {
    const out = Buffer.alloc(w * h * 4);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
      let R = 0, G = 0, B = 0, A = 0, n = 0;
      for (let dy = -r; dy <= r; dy++) for (let dx = -r; dx <= r; dx++) {
        const xx = x + dx, yy = y + dy;
        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
        const i = (yy * w + xx) * 4, al = cur[i + 3] / 255;
        R += cur[i] * al; G += cur[i + 1] * al; B += cur[i + 2] * al; A += cur[i + 3]; n++;
      }
      const o = (y * w + x) * 4;
      if (A > 0) { const al = A / 255; out[o] = R / al; out[o + 1] = G / al; out[o + 2] = B / al; }
      out[o + 3] = A / n;
    }
    cur = out;
  }
  return cur;
}

// ---- intro timeline ----
const e0 = TIMING.windUpSeconds + TIMING.spinSeconds * TIMING.startAtSpin;  // 0.357
const done = TIMING.windUpSeconds + TIMING.spinSeconds + TIMING.settleSeconds;  // 1.15
// find the art-swap moment exactly as the reference does (cos sign flip past p>0.45)
let swapE = null, prevCos;
for (let e = e0; e <= done; e += 0.001) {
  const sx = Math.cos(angleAt(e));
  const p = (e - TIMING.windUpSeconds) / TIMING.spinSeconds;
  if (swapE === null && p > 0.45 && prevCos !== undefined && (prevCos < 0) !== (sx < 0)) swapE = e;
  prevCos = sx;
}
console.log(`intro: e0=${e0}s done=${done}s art swap at e=${swapE.toFixed(3)}s`);

const INTRO_STEP_MS = 45;
const introTimes = [];
for (let t = 0; e0 + t / 1000 < done - 0.001; t += INTRO_STEP_MS) introTimes.push(t);
introTimes.push(Math.round((done - e0) * 1000));  // final settled state

function renderIntroFrame(tMs) {
  const e = Math.min(done, e0 + tMs / 1000);
  const canvas = Buffer.alloc(BOX * BOX * 4);
  const spin = TIMING.spinSeconds, wind = TIMING.windUpSeconds, settle = TIMING.settleSeconds;

  let sx, lean, liftPct, blurCss, shadowOp, streakK, art;
  if (e < wind + spin) {
    const a = angleAt(e), a2 = angleAt(e + 0.016);
    const vel = Math.abs(a2 - a) / 0.016;
    sx = Math.cos(a);
    lean = Math.sin(a) * 3.5;
    liftPct = -1.2 * Math.min(1, vel / 26);
    blurCss = Math.min(7, vel * 0.22);
    shadowOp = blurCss > 0.4 ? Math.min(0.65, vel / 44) : 0;
    streakK = Math.min(1, Math.max(0, vel / 30 - 0.25));
    art = e >= swapE ? fullCard : plainCard;
  } else {
    const p = settle > 0 ? (e - wind - spin) / settle : 1;
    const d = Math.exp(-5.5 * p) * Math.cos(11 * p);
    sx = 1 - d * 0.13; lean = d * 2.2; liftPct = 0; blurCss = 0; shadowOp = 0; streakK = 0;
    art = fullCard;
  }

  // 1. streaks (full box width, behind everything)
  const streaks = [{ top: 0.36, hCss: 6, col: [255, 62, 165], op: 0.75 },
                   { top: 0.47, hCss: 4, col: [255, 212, 71], op: 0.5 },
                   { top: 0.58, hCss: 6, col: [255, 62, 165], op: 0.75 }];
  if (streakK > 0.01) for (const s of streaks) {
    const sw = BOX * (0.15 + 0.85 * streakK);
    const x0 = (BOX - sw) / 2, x1 = x0 + sw;
    const yT = s.top * BOX, hDev = s.hCss * DEV;
    const alpha = 255 * s.op * streakK;
    for (let y = Math.floor(yT); y <= Math.ceil(yT + hDev); y++) {
      const cov = Math.max(0, Math.min(y + 1, yT + hDev) - Math.max(y, yT));
      for (let x = Math.floor(x0); x <= Math.ceil(x1); x++) {
        const cx = Math.max(0, Math.min(x + 1, x1) - Math.max(x, x0));
        blendPx(canvas, BOX, x, y, s.col[0], s.col[1], s.col[2], alpha * cov * cx);
      }
    }
  }

  // 2. ring flash (behind the spin card)
  if (swapE !== null && e >= swapE && e < swapE + 0.38) {
    const rp = (e - swapE) / 0.38, ez = bezierY(rp);
    const ringScale = 0.25 + (2.6 - 0.25) * ez;
    const rad = (rigW * 0.9 * ringScale) / 2;
    const stroke = 6 * DEV * ringScale;  // border scales with the element
    const op = 0.95 * (1 - rp);
    const cx = BOX / 2, cy = 0.46 * BOX;
    const mid = rad - stroke / 2;  // centerline of the border stroke
    for (let y = 0; y < BOX; y++) for (let x = 0; x < BOX; x++) {
      const d = Math.hypot(x + 0.5 - cx, y + 0.5 - cy);
      const cov = Math.max(0, Math.min(1, stroke / 2 + 0.5 - Math.abs(d - mid)));
      if (cov > 0) blendPx(canvas, BOX, x, y, 255, 212, 71, 255 * op * cov);
    }
  }

  // 3. spin card: translateY(liftPct%) rotate(lean) scaleX(sx) about 50%/100%
  const M = Q.matAbout(cardW / 2, cardH, Q.matMul(Q.matTranslate(0, (liftPct / 100) * cardH),
            Q.matMul(Q.matRotate(lean), Q.matScale(sx === 0 ? 0.0001 : sx, 1))));
  const inv = Q.matInvert(M);
  let card = Buffer.alloc(cardW * cardH * 4);
  for (let y = 0; y < cardH; y++) for (let x = 0; x < cardW; x++) {
    const [px, py] = Q.matApply(inv, x + 0.5, y + 0.5);
    if (px < 0 || py < 0 || px >= cardW || py >= cardH) continue;
    const [r, g, b, a] = Q.sampleBilinear(art, cardW, cardH, px - 0.5, py - 0.5);
    const o = (y * cardW + x) * 4;
    card[o] = r; card[o + 1] = g; card[o + 2] = b; card[o + 3] = a;
  }
  card = gaussBlurRGBA(card, cardW, cardH, (blurCss * DEV) / 2);  // /2: 3-pass box widens
  const cardX = Math.round((BOX - cardW) / 2);
  if (shadowOp > 0.02) {  // pink glow: blurred silhouette behind the card
    const glow = gaussBlurRGBA(card, cardW, cardH, (26 * DEV) / 2.5);
    for (let y = 0; y < cardH; y++) for (let x = 0; x < cardW; x++)
      blendPx(canvas, BOX, cardX + x, y, 255, 62, 165, glow[(y * cardW + x) * 4 + 3] * shadowOp);
  }
  for (let y = 0; y < cardH; y++) for (let x = 0; x < cardW; x++) {
    const o = (y * cardW + x) * 4;
    blendPx(canvas, BOX, cardX + x, y, card[o], card[o + 1], card[o + 2], card[o + 3]);
  }
  return canvas;
}

// ---- wave loop frame (native rig, then downscale) ----
// The rig div doesn't clip its bands -- only the outer character box does --
// so the native render canvas is PADDED horizontally: a band swayed past the
// rig edge (up to ~40 native px at full amplitude) keeps its pixels, exactly
// as in the browser, instead of being cut at the rig boundary.
const PAD = 48;
function renderWaveFrame(t) {
  const NW = RIG_W + 2 * PAD;
  const native = Buffer.alloc(NW * RIG_H * 4);
  const sq = sqAt(t), bob = bobAt(t);
  for (const b of BANDS) {
    let tx, ty = 0, rot;
    if (b.low) {
      const xl = xLowAt(b.u, t);
      const sl = (xLowAt(Math.min(1, b.u + 0.06), t) - xLowAt(Math.max(0, b.u - 0.06), t)) / 0.12;
      rot = clamp(-1.4, 1.4, sl * 0.35);
      tx = (xl / 100) * RIG_W;
    } else {
      const x = xAt(b.h, t);
      const slope = (xAt(Math.min(1, b.h + 0.04), t) - xAt(Math.max(0, b.h - 0.04), t)) / 0.08;
      rot = clamp(-2.5, 2.5, -slope * 0.05);
      const g = smoothstep(G0, G1, b.h);
      const y = g * (sq * (0.12 + 0.88 * b.h) + bob * smoothstep(0.6, 1, b.h));
      tx = (x / 100) * RIG_W; ty = (y / 100) * RIG_H;
    }
    const oy = (b.yc / 100) * RIG_H;
    const M = Q.matAbout(PAD + RIG_W / 2, oy, Q.matMul(Q.matTranslate(tx, ty), Q.matRotate(rot)));
    const inv = Q.matInvert(M);
    const y0px = (b.y0 / 100) * RIG_H, y1px = (b.y1 / 100) * RIG_H;
    const feather = 1.6;  // the reference's 0.14% clip overlap
    const yLo = Math.max(0, Math.floor(y0px - Math.abs(ty) - 20)), yHi = Math.min(RIG_H, Math.ceil(y1px + Math.abs(ty) + 20));
    for (let y = yLo; y < yHi; y++) for (let x = 0; x < NW; x++) {
      const [px, py] = Q.matApply(inv, x + 0.5, y + 0.5);
      const sx = px - PAD;  // body art coordinates
      if (sx < 0 || py < y0px || sx >= RIG_W || py >= y1px) continue;
      let cov = 1;
      if (py < y0px + feather) cov = (py - y0px) / feather;
      if (py > y1px - feather) cov = Math.min(cov, (y1px - py) / feather);
      if (cov <= 0) continue;
      const [r, g, bb, a] = Q.sampleBilinear(body.data, RIG_W, RIG_H, sx - 0.5, py - 0.5);
      blendPx(native, NW, x, y, r, g, bb, a * cov);
    }
  }
  for (let i = 0; i < RIG_W * RIG_H; i++) {  // rail overlay, plain composite
    const a = rail.data[i * 4 + 3];
    if (a > 0) blendPx(native, NW, PAD + (i % RIG_W), Math.floor(i / RIG_W), rail.data[i * 4], rail.data[i * 4 + 1], rail.data[i * 4 + 2], a);
  }
  const devW = Math.round(NW * rigScale);
  const devX = Math.round((BOX - RIG_W * rigScale) / 2 - PAD * rigScale);
  const scaled = Q.downscale(native, NW, RIG_H, devW, BOX);
  const canvas = Buffer.alloc(BOX * BOX * 4);
  for (let y = 0; y < BOX; y++) for (let x = 0; x < devW; x++) {
    const dx = devX + x;
    if (dx < 0 || dx >= BOX) continue;
    scaled.copy(canvas, (y * BOX + dx) * 4, (y * devW + x) * 4, (y * devW + x + 1) * 4);
  }
  return canvas;
}

// ---- render everything, one shared palette ----
console.log("rendering intro frames...");
const introFrames = introTimes.map((t) => Q.tightCrop(renderIntroFrame(t), BOX, BOX));
console.log("rendering wave frames...");
const waveFrames = [];
for (let k = 0; k < FRAMES; k++) waveFrames.push(Q.tightCrop(renderWaveFrame(k / FRAMES), BOX, BOX));

const pal = Q.buildSharedPalette(introFrames.concat(waveFrames));
let total = 0;
const introMeta = [], waveMeta = [];
let env = { mnx: 1e9, mxx: -1, mny: 1e9, mxy: -1 };
const track = (m) => {
  env.mnx = Math.min(env.mnx, m.offX); env.mxx = Math.max(env.mxx, m.offX + m.w - 1);
  env.mny = Math.min(env.mny, m.offY); env.mxy = Math.max(env.mxy, m.offY + m.h - 1);
};
introFrames.forEach((f, k) => {
  const buf = Q.writeI8Frame(f.data, f.w, f.h, pal);
  const file = `i${String(k + 1).padStart(2, "0")}.bin`;
  fs.writeFileSync(path.join(outDir, file), buf);
  const hold = (k + 1 < introTimes.length ? introTimes[k + 1] : Math.round((done - e0) * 1000)) - introTimes[k];
  const m = { file, holdMs: Math.max(1, hold), offX: f.offX, offY: f.offY, w: f.w, h: f.h };
  introMeta.push(m); track(m); total += buf.length;
  console.log(`${file}: ${f.w}x${f.h} +(${f.offX},${f.offY}) t=${introTimes[k]}ms ${buf.length}B`);
});
const waveTotalMs = Math.round((FRAMES / TIMING.fps) * 1000);  // 1714
waveFrames.forEach((f, k) => {
  const buf = Q.writeI8Frame(f.data, f.w, f.h, pal);
  const file = `w${String(k + 1).padStart(2, "0")}.bin`;
  fs.writeFileSync(path.join(outDir, file), buf);
  const hold = Math.round(((k + 1) * waveTotalMs) / FRAMES) - Math.round((k * waveTotalMs) / FRAMES);
  const m = { file, holdMs: hold, offX: f.offX, offY: f.offY, w: f.w, h: f.h };
  waveMeta.push(m); track(m); total += buf.length;
  console.log(`${file}: ${f.w}x${f.h} +(${f.offX},${f.offY}) hold=${hold}ms ${buf.length}B`);
});
console.log(`envelope in box: x ${env.mnx}..${env.mxx}, y ${env.mny}..${env.mxy}`);
console.log(`total SD payload: ${total}B (${(total / 1024).toFixed(0)}KB); intro ${Math.round((done - e0) * 1000)}ms, wave loop ${waveTotalMs}ms`);

const hdr = [];
hdr.push("// AUTO-GENERATED by assets/reference/convert_railrider_frames.js -- do not hand-edit.");
hdr.push("// Approved RAIL RIDER / IDLIN' (SunnyUI sunnyRailRiderAnimation.js, procedural");
hdr.push("// spin transform + band-wave idle loop, pre-rendered per the SD-first rule).");
hdr.push(`// Intro sampled every ${INTRO_STEP_MS}ms from the reference's mid-spin start; wave`);
hdr.push("// loop at the authored 14fps. Pixels at /sunny/animations/rail_rider/.");
hdr.push("#pragma once");
hdr.push("");
hdr.push("#include \"sunny_headbang_frames.h\"  // SunnyAnimFrame");
hdr.push("");
hdr.push(`constexpr int RAILRIDER_INTRO_COUNT = ${introMeta.length};`);
hdr.push(`constexpr int RAILRIDER_WAVE_COUNT = ${waveMeta.length};`);
hdr.push(`constexpr uint32_t RAILRIDER_INTRO_MS = ${Math.round((done - e0) * 1000)};`);
hdr.push(`constexpr uint32_t RAILRIDER_WAVE_MS = ${waveTotalMs};`);
hdr.push("constexpr SunnyAnimFrame RAILRIDER_INTRO_FRAMES[RAILRIDER_INTRO_COUNT] = {");
for (const m of introMeta)
  hdr.push(`    {"S:/sunny/animations/rail_rider/${m.file}", ${m.holdMs}, ${m.offX}, ${m.offY}},`);
hdr.push("};");
hdr.push("constexpr SunnyAnimFrame RAILRIDER_WAVE_FRAMES[RAILRIDER_WAVE_COUNT] = {");
for (const m of waveMeta)
  hdr.push(`    {"S:/sunny/animations/rail_rider/${m.file}", ${m.holdMs}, ${m.offX}, ${m.offY}},`);
hdr.push("};");
hdr.push("");
fs.writeFileSync(path.join(__dirname, "../../include/sunny_railrider_frames.h"), hdr.join("\n"));
console.log("metadata header written");
