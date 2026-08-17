// Converts the approved Headbang frame set (SunnyUI
// src/assets/sunny/poses27-clean/, 27 frames, 324x263) into SD-backed
// LVGL 9 .bin files (RGB565A8) at the physical Sunny presentation box.
//
// Faithful to the approved desktop rendering (SunnyPoseAnimation +
// sunnyAnimations.js, SunnyUI commit ed279a7):
//   - each frame contain-fits the 173x173 square presentation box
//     (fit-by-width: 173x140), bottom-center anchored
//   - per-frame baseScale zooms bottom-anchored, clipped to the box
//   - per-frame `scale` (squash accents) applied center-origin
//   - per-frame blur baked in (approx gaussian via 3x box blur)
//   - frames are tight-cropped after compositing; per-frame offsets go
//     into the generated firmware metadata table so registration is
//     preserved exactly (the pot never jumps)
//
// Outputs:
//   <outDir>/f01.bin .. f27.bin   (SD payload -> /sunny/animations/headbang/)
//   ../../include/sunny_headbang_frames.h  (tiny metadata table, flash-OK)
//
// Reproduce with:
//   NODE_PATH=<pngjs dir> node convert_headbang_frames.js <outDir>

const fs = require("fs");
const path = require("path");
const { PNG } = require("pngjs");

const SRC = "/home/jeese/ UI Dev Sunny/SunnyUI/src/assets/sunny/poses27-clean/";
const BOX = 173;  // physical Sunny presentation box (square, bottom-anchored)
const outDir = process.argv[2] || "/tmp/headbang-frames";
fs.mkdirSync(outDir, { recursive: true });

// Approved frame table (sunnyAnimations.js, verbatim)
const FRAMES = [
  ["01_neutral", 70, 1.5, 1, 0], ["02_antic_back1", 60, 1.29, 1, 0], ["03_antic_back2", 60, 1.28, 1, 0],
  ["04_antic_back3", 70, 1.05, 1, 0], ["05_stretch_up1", 60, 1.12, 1, 0], ["06_stretch_up2", 95, 1.06, 1, 0],
  ["07_drive1", 40, 1.18, 1, 0], ["08_drive2", 35, 1.23, 1, 0], ["09_drive3", 35, 1.29, 1, 0],
  ["10_drive4", 32, 1.2, 1, 1.2], ["11_drive5", 32, 1.46, 1, 1.2], ["12_impact1", 30, 1.5, 1, 1.2],
  ["13_impact2", 30, 1.5, 1, 1.2], ["14_squash1", 55, 1.48, 1.04, 0], ["15_squash2", 45, 1.5, 1.04, 0],
  ["16_lowest", 60, 1.5, 1.04, 0], ["17_rebound_start1", 38, 1.21, 1, 0], ["18_rebound_start2", 38, 1.44, 1, 0],
  ["19_rebound_up1", 40, 1.18, 1, 0], ["20_rebound_up2", 45, 1.22, 1, 0], ["21_peak_rebound", 70, 1.42, 1, 0],
  ["22_overshoot1", 60, 1.18, 1, 0], ["23_overshoot2", 70, 1.06, 1, 0], ["24_settle1", 60, 1.37, 1, 0],
  ["25_settle2", 60, 1.48, 1, 0], ["26_return", 75, 1.5, 1, 0], ["27_ready", 90, 1.5, 1, 0],
];

function sampleBilinear(src, x, y) {
  const x0 = Math.floor(x), y0 = Math.floor(y);
  const fx = x - x0, fy = y - y0;
  const px = (xx, yy, c) => {
    if (xx < 0 || yy < 0 || xx >= src.width || yy >= src.height) return 0;
    return src.data[(yy * src.width + xx) * 4 + c];
  };
  const out = [0, 0, 0, 0];
  for (let c = 0; c < 4; c++) {
    out[c] = px(x0, y0, c) * (1 - fx) * (1 - fy) + px(x0 + 1, y0, c) * fx * (1 - fy) +
             px(x0, y0 + 1, c) * (1 - fx) * fy + px(x0 + 1, y0 + 1, c) * fx * fy;
  }
  return out;
}

function boxBlur(img, radius) {
  const passes = 3;  // 3x box blur ~ gaussian
  let cur = img;
  for (let p = 0; p < passes; p++) {
    const out = new PNG({ width: cur.width, height: cur.height });
    for (let y = 0; y < cur.height; y++) for (let x = 0; x < cur.width; x++) {
      let r = 0, g = 0, b = 0, a = 0, n = 0;
      for (let dy = -radius; dy <= radius; dy++) for (let dx = -radius; dx <= radius; dx++) {
        const xx = x + dx, yy = y + dy;
        if (xx < 0 || yy < 0 || xx >= cur.width || yy >= cur.height) continue;
        const i = (yy * cur.width + xx) * 4, al = cur.data[i + 3] / 255;
        r += cur.data[i] * al; g += cur.data[i + 1] * al; b += cur.data[i + 2] * al; a += cur.data[i + 3]; n++;
      }
      const o = (y * cur.width + x) * 4;
      if (a > 0) { out.data[o] = r / (a / 255); out.data[o+1] = g / (a / 255); out.data[o+2] = b / (a / 255); }
      out.data[o + 3] = a / n;
    }
    cur = out;
  }
  return cur;
}

const meta = [];
for (let i = 0; i < FRAMES.length; i++) {
  const [name, holdMs, baseScale, frameScale, blur] = FRAMES[i];
  let src = PNG.sync.read(fs.readFileSync(SRC + name + ".png"));
  if (blur > 0) src = boxBlur(src, 1);

  // Composite into the BOX x BOX canvas exactly as the desktop does:
  // contain fit-by-width (fitW=BOX, fitH=BOX*263/324), bottom-center,
  // then baseScale about bottom-center, then frameScale about the
  // rendered image center; sampled inverse-mapped in one pass.
  const canvas = new PNG({ width: BOX, height: BOX });
  const fitH = BOX * (263 / 324);
  for (let y = 0; y < BOX; y++) for (let x = 0; x < BOX; x++) {
    // inverse baseScale about (BOX/2, BOX)
    let bx = (x - BOX / 2) / baseScale + BOX / 2;
    let by = BOX - (BOX - y) / baseScale;
    // inverse frameScale about the fit-box center (BOX/2, BOX - fitH/2)
    if (frameScale !== 1) {
      bx = (bx - BOX / 2) / frameScale + BOX / 2;
      by = (by - (BOX - fitH / 2)) / frameScale + (BOX - fitH / 2);
    }
    // fit box -> source pixel
    const sxp = (bx / BOX) * 324;
    const syp = ((by - (BOX - fitH)) / fitH) * 263;
    if (sxp < 0 || syp < 0 || sxp >= 324 || syp >= 263) continue;
    const [r, g, b, a] = sampleBilinear(src, sxp, syp);
    const o = (y * BOX + x) * 4;
    canvas.data[o] = r; canvas.data[o+1] = g; canvas.data[o+2] = b; canvas.data[o+3] = a;
  }

  // tight crop
  let minX = BOX, maxX = -1, minY = BOX, maxY = -1;
  for (let y = 0; y < BOX; y++) for (let x = 0; x < BOX; x++)
    if (canvas.data[(y * BOX + x) * 4 + 3] > 8) {
      if (x < minX) minX = x; if (x > maxX) maxX = x;
      if (y < minY) minY = y; if (y > maxY) maxY = y;
    }
  const w = maxX - minX + 1, h = maxY - minY + 1;

  // LVGL9 .bin: 12-byte header (magic 0x19, cf RGB565A8=0x14) + RGB565 plane + A8 plane
  const buf = Buffer.alloc(12 + w * h * 3);
  buf[0] = 0x19; buf[1] = 0x14;
  buf.writeUInt16LE(0, 2);         // flags
  buf.writeUInt16LE(w, 4); buf.writeUInt16LE(h, 6);
  buf.writeUInt16LE(w * 2, 8); buf.writeUInt16LE(0, 10);
  let off = 12;
  for (let y = minY; y <= maxY; y++) for (let x = minX; x <= maxX; x++) {
    const s = (y * BOX + x) * 4;
    const v = ((canvas.data[s] >> 3) << 11) | ((canvas.data[s+1] >> 2) << 5) | (canvas.data[s+2] >> 3);
    buf[off++] = v & 0xff; buf[off++] = v >> 8;
  }
  for (let y = minY; y <= maxY; y++) for (let x = minX; x <= maxX; x++)
    buf[off++] = canvas.data[(y * BOX + x) * 4 + 3];

  const file = `f${String(i + 1).padStart(2, "0")}.bin`;
  fs.writeFileSync(path.join(outDir, file), buf);
  meta.push({ file, holdMs, offX: minX, offY: minY, w, h, bytes: buf.length });
  console.log(`${file}: ${w}x${h} +(${minX},${minY}) hold=${holdMs}ms ${buf.length}B`);
}

// firmware metadata table (tiny -- flash-appropriate data, no pixels)
const hdr = [];
hdr.push("// AUTO-GENERATED by assets/reference/convert_headbang_frames.js -- do not hand-edit.");
hdr.push("// Approved Headbang timing/geometry (SunnyUI sunnyAnimations.js, commit ed279a7);");
hdr.push("// frame PIXELS live on the microSD at /sunny/animations/headbang/ (SD-first rule).");
hdr.push("#pragma once");
hdr.push("");
hdr.push("struct SunnyAnimFrame { const char *path; uint16_t holdMs; uint8_t offX; uint8_t offY; };");
hdr.push("");
hdr.push("// Repeat window (approved): frames 6..20 zero-based, 5-10 random reps.");
hdr.push("constexpr int HEADBANG_FRAME_COUNT = 27;");
hdr.push("constexpr int HEADBANG_REPEAT_FROM = 6, HEADBANG_REPEAT_UNTIL = 20;");
hdr.push("constexpr int HEADBANG_REPEAT_MIN = 5, HEADBANG_REPEAT_MAX = 10;");
hdr.push("constexpr SunnyAnimFrame HEADBANG_FRAMES[HEADBANG_FRAME_COUNT] = {");
for (const m of meta)
  hdr.push(`    {"S:/sunny/animations/headbang/${m.file}", ${m.holdMs}, ${m.offX}, ${m.offY}},`);
hdr.push("};");
hdr.push("");
fs.writeFileSync(path.join(__dirname, "../../include/sunny_headbang_frames.h"), hdr.join("\n"));
const total = meta.reduce((s, m) => s + m.bytes, 0);
console.log(`total SD payload: ${total} bytes (${(total/1024).toFixed(0)}KB); metadata header written`);
