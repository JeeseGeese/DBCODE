// Converts the approved GYRATE dance (SunnyUI src/animations/sunnyGyrateDance.js
// + SunnyGyrateAnimation.jsx + src/assets/sunny/gyrate/pose01..20.png) into
// SD-backed LVGL9 I8 .bin frames at the physical 173x173 Sunny presentation box.
//
// The desktop animation is 20 poses on a warped 2.35s playback timeline
// (authored 2.3s choreography space) with three nested pot-anchored CSS
// transforms (hips sway / squash / soft-body follow-through). None of that
// decomposes into LVGL's single image transform (composing rotations about
// two different pivots plus non-uniform scale produces shear), so -- exactly
// like the approved Headbang conversion -- the transforms are BAKED: the
// wall-clock playback loop is sampled at 40 uniform points (58.75ms, at the
// measured capability of the SD streaming engine) and each sample composites
// pose + all three transforms with the reference's own math.
//
// I8 shared palette (per-family, alpha in palette, F-S dithered) keeps every
// frame ~15KB so the dual-core prefetch pipeline can stay ahead.
//
// Outputs: <outDir>/g01..g40.bin  -> SD /sunny/animations/gyrate/
//          ../../include/sunny_gyrate_frames.h (metadata only, no pixels)
// Reproduce: NODE_PATH=<pngjs dir> node convert_gyrate_frames.js <outDir>

const fs = require("fs");
const path = require("path");
const { PNG } = require("pngjs");
const Q = require("./lib_i8_quant");

const SRC = "/home/jeese/ UI Dev Sunny/SunnyUI/src/assets/sunny/gyrate/";
const BOX = 173;
const SPRITE_W = 340, SPRITE_H = 320;
const N_SAMPLES = 40;
const outDir = process.argv[2] || "/tmp/gyrate-frames";
fs.mkdirSync(outDir, { recursive: true });

// ---- verbatim timing model from sunnyGyrateDance.js ----
const SCENES = [
  { name: "Front Bounce", dur: 0.6, nat: 0.6 },
  { name: "Turn Around", dur: 0.6, nat: 0.55 },
  { name: "Booty Clap", dur: 0.6, nat: 0.6 },
  { name: "Front Return", dur: 0.55, nat: 0.55 }
];
function deriveCues(scenes) {
  let playStart = 0, authStart = 0;
  const sections = [], table = {};
  for (const s of scenes) {
    const nat = typeof s.nat === "number" && isFinite(s.nat) && s.nat > 0 ? s.nat : s.dur;
    sections.push({ name: s.name, playStart, dur: s.dur, authStart, nat });
    if (!(s.name in table)) table[s.name] = Math.round(authStart * 1000) / 1000;
    playStart += s.dur; authStart += nat;
  }
  return { sections, table, total: Math.round(playStart * 1000) / 1000,
           authoredTotal: Math.round(authStart * 1000) / 1000 };
}
function warpToAuthored(d, t) {
  const ss = d.sections;
  let idx = ss.length - 1;
  for (let i = 0; i < ss.length; i++) if (t < ss[i].playStart + ss[i].dur) { idx = i; break; }
  const s = ss[idx];
  const local = Math.min(Math.max(t - s.playStart, 0), s.dur);
  return Math.min(s.authStart + (s.dur > 0 ? local * (s.nat / s.dur) : 0), d.authoredTotal);
}
const Easing = {
  easeInOutQuad: (t) => (t < 0.5 ? 2 * t * t : -1 + (4 - 2 * t) * t),
  easeOutQuart: (t) => 1 - (--t) * t * t * t
};
const CUE_DATA = deriveCues(SCENES);
const CUES = CUE_DATA.table;
const LOOP = CUE_DATA.authoredTotal;  // 2.3
const BEATS = 4, BEAT = LOOP / BEATS;
const TRACK = [
  ["Front Bounce", [[1, 1.35], [2, 1], [3, 1], [4, 1], [5, 1.2]]],
  ["Turn Around", [[6, 1.1], [7, 1], [8, 1.35], [9, 1]]],
  ["Booty Clap", [[10, 1.3], [11, 1], [12, 1.25], [13, 1], [14, 1.1]]],
  ["Front Return", [[15, 1], [16, 1], [17, 1], [18, 1.15], [19, 1], [20, 1.3]]]
];
function poseTimeline(cues, authoredTotal) {
  const starts = TRACK.map(([name]) => (Number.isFinite(cues[name]) ? cues[name] : 0));
  const out = [];
  TRACK.forEach(([, items], si) => {
    const start = starts[si];
    const end = si + 1 < starts.length ? starts[si + 1] : authoredTotal;
    const total = items.reduce((a, [, w]) => a + w, 0);
    let t = start;
    items.forEach(([pose, w]) => {
      const dur = ((end - start) * w) / total;
      out.push({ pose, start: t, end: t + dur });
      t += dur;
    });
  });
  return out;
}
const TRACK_TIMELINE = poseTimeline(CUES, CUE_DATA.authoredTotal);
const MOTION = {
  compress(t) {
    const b = ((t % BEAT) + BEAT) % BEAT / BEAT;
    return b < 0.42 ? Easing.easeInOutQuad(b / 0.42) : 1 - Easing.easeOutQuart((b - 0.42) / 0.58);
  },
  sway(t) { return Math.sin((2 * Math.PI * t) / LOOP); },
  spring(t, lag, lag2) { return MOTION.compress(t - lag) - 0.45 * MOTION.compress(t - lag2); }
};

// ---- load poses ----
const poses = [];
for (let p = 1; p <= 20; p++) {
  const img = PNG.sync.read(fs.readFileSync(SRC + `pose${String(p).padStart(2, "0")}.png`));
  if (img.width !== SPRITE_W || img.height !== SPRITE_H)
    throw new Error(`pose${p}: unexpected size ${img.width}x${img.height}`);
  poses.push(img);
}

// ---- composite the 40 samples ----
// Fit: contain by width, bottom-anchored -- native 340x320 -> box 173 wide,
// 162.82 high, y offset 10.18. Transforms live in native sprite space
// (they're inside the scale wrapper in the JSX).
const fitH = BOX * (SPRITE_H / SPRITE_W);
const fitM = Q.matMul(Q.matTranslate(0, BOX - fitH), Q.matScale(BOX / SPRITE_W, fitH / SPRITE_H));

const frames = [];
const meta = [];
for (let k = 0; k < N_SAMPLES; k++) {
  const playT = (k * CUE_DATA.total) / N_SAMPLES;
  const T = warpToAuthored(CUE_DATA, playT);
  const loopT = ((T % LOOP) + LOOP) % LOOP;
  let idx = 0;
  for (let i = 0; i < TRACK_TIMELINE.length; i++) if (loopT >= TRACK_TIMELINE[i].start) idx = i;
  const poseImg = poses[TRACK_TIMELINE[idx].pose - 1];

  const c = MOTION.compress(loopT);
  const s = MOTION.sway(loopT);
  const cheek = MOTION.spring(loopT, 0.048, 0.125) * 0.085;

  // verbatim transform stack (origins in native px: 50%/94% and 50%/16%)
  const hips = Q.matAbout(170, 300.8, Q.matMul(Q.matTranslate(s * 2.2, 0), Q.matRotate(s * 2.6)));
  const squash = Q.matAbout(170, 300.8, Q.matMul(Q.matTranslate(0, c * 2.4),
                 Q.matMul(Q.matScale(1 + c * 0.05, 1 - c * 0.06), Q.matRotate(-s * 1.1))));
  const soft = Q.matAbout(170, 51.2, Q.matMul(Q.matTranslate(0, cheek * 250),
               Q.matScale(1 + cheek * 1.25, 1 - cheek)));
  const M = Q.matMul(fitM, Q.matMul(hips, Q.matMul(squash, soft)));
  const inv = Q.matInvert(M);

  const canvas = Buffer.alloc(BOX * BOX * 4);
  for (let y = 0; y < BOX; y++) for (let x = 0; x < BOX; x++) {
    const [sx, sy] = Q.matApply(inv, x + 0.5, y + 0.5);
    if (sx < 0 || sy < 0 || sx >= SPRITE_W || sy >= SPRITE_H) continue;
    const [r, g, b, a] = Q.sampleBilinear(poseImg.data, SPRITE_W, SPRITE_H, sx - 0.5, sy - 0.5);
    const o = (y * BOX + x) * 4;
    canvas[o] = r; canvas[o + 1] = g; canvas[o + 2] = b; canvas[o + 3] = a;
  }
  const crop = Q.tightCrop(canvas, BOX, BOX);
  const startMs = Math.round((k * CUE_DATA.total * 1000) / N_SAMPLES);
  const nextMs = Math.round(((k + 1) * CUE_DATA.total * 1000) / N_SAMPLES);
  frames.push(crop);
  meta.push({ file: `g${String(k + 1).padStart(2, "0")}.bin`, holdMs: nextMs - startMs,
              offX: crop.offX, offY: crop.offY, w: crop.w, h: crop.h,
              pose: TRACK_TIMELINE[idx].pose, loopT: loopT.toFixed(3) });
}

// ---- shared palette + write ----
const pal = Q.buildSharedPalette(frames);
let total = 0;
let env = { mnx: 1e9, mxx: -1, mny: 1e9, mxy: -1 };
meta.forEach((m, k) => {
  const buf = Q.writeI8Frame(frames[k].data, frames[k].w, frames[k].h, pal);
  fs.writeFileSync(path.join(outDir, m.file), buf);
  m.bytes = buf.length; total += buf.length;
  env.mnx = Math.min(env.mnx, m.offX); env.mxx = Math.max(env.mxx, m.offX + m.w - 1);
  env.mny = Math.min(env.mny, m.offY); env.mxy = Math.max(env.mxy, m.offY + m.h - 1);
  console.log(`${m.file}: pose${m.pose} @${m.loopT}s ${m.w}x${m.h} +(${m.offX},${m.offY}) hold=${m.holdMs}ms ${buf.length}B`);
});
console.log(`envelope in box: x ${env.mnx}..${env.mxx}, y ${env.mny}..${env.mxy}`);
console.log(`total SD payload: ${total}B (${(total / 1024).toFixed(0)}KB), loop ${CUE_DATA.total * 1000}ms`);

// ---- firmware metadata header ----
const hdr = [];
hdr.push("// AUTO-GENERATED by assets/reference/convert_gyrate_frames.js -- do not hand-edit.");
hdr.push("// Approved GYRATE dance (SunnyUI sunnyGyrateDance.js/SunnyGyrateAnimation.jsx):");
hdr.push("// 40 baked samples of the warped 2.35s playback loop (2.3s authored choreography),");
hdr.push("// poses + all three nested pot-anchored transforms composited per sample.");
hdr.push("// Frame PIXELS live on the microSD at /sunny/animations/gyrate/ (SD-first rule).");
hdr.push("#pragma once");
hdr.push("");
hdr.push("#include \"sunny_headbang_frames.h\"  // SunnyAnimFrame");
hdr.push("");
hdr.push(`constexpr int GYRATE_FRAME_COUNT = ${N_SAMPLES};`);
hdr.push(`constexpr uint32_t GYRATE_LOOP_MS = ${Math.round(CUE_DATA.total * 1000)};`);
hdr.push("constexpr SunnyAnimFrame GYRATE_FRAMES[GYRATE_FRAME_COUNT] = {");
for (const m of meta)
  hdr.push(`    {"S:/sunny/animations/gyrate/${m.file}", ${m.holdMs}, ${m.offX}, ${m.offY}},`);
hdr.push("};");
hdr.push("");
fs.writeFileSync(path.join(__dirname, "../../include/sunny_gyrate_frames.h"), hdr.join("\n"));
console.log("metadata header written");
