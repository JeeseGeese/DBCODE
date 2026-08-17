// Shared-palette I8 quantizer for SD-backed Sunny animation frames.
// Same family of techniques the physically-approved stage power-on frames
// use (one palette shared across every frame of an animation so nothing
// flickers between frames, Floyd-Steinberg dithering), extended with an
// ALPHA channel in the palette: LVGL9's bin decoder expands I8 palette
// entries (BGRA) to ARGB8888 per line, so per-entry alpha gives us soft
// sprite edges at 1 byte/pixel -- frames small enough for the frozen
// dual-core prefetch buffer.
//
// Palette layout: entry 0 is reserved fully-transparent; 255 entries come
// from RGBA median-cut over pixels pooled from EVERY frame of the family,
// refined with 2 Lloyd iterations. Dithering diffuses RGB error only
// (diffusing alpha error makes sprite edges sparkle frame to frame).

function buildSharedPalette(frames) {  // frames: [{data,w,h}] RGBA buffers
  const samples = [];
  for (const f of frames) {
    for (let i = 0; i < f.w * f.h; i++) {
      const a = f.data[i * 4 + 3];
      if (a <= 8) continue;
      samples.push([f.data[i * 4], f.data[i * 4 + 1], f.data[i * 4 + 2], a]);
    }
  }
  // median cut to 255 boxes over RGBA
  let boxes = [{ pts: samples }];
  while (boxes.length < 255) {
    let bi = -1, brange = -1, bch = 0;
    for (let b = 0; b < boxes.length; b++) {
      if (boxes[b].pts.length < 2) continue;
      for (let c = 0; c < 4; c++) {
        let mn = 255, mx = 0;
        for (const p of boxes[b].pts) { if (p[c] < mn) mn = p[c]; if (p[c] > mx) mx = p[c]; }
        const r = (mx - mn) * Math.sqrt(boxes[b].pts.length);  // popularity-weighted
        if (r > brange) { brange = r; bi = b; bch = c; }
      }
    }
    if (bi < 0) break;
    const box = boxes[bi];
    box.pts.sort((p, q) => p[bch] - q[bch]);
    const mid = box.pts.length >> 1;
    boxes.splice(bi, 1, { pts: box.pts.slice(0, mid) }, { pts: box.pts.slice(mid) });
  }
  let pal = boxes.map((b) => {
    let r = 0, g = 0, bl = 0, a = 0;
    for (const p of b.pts) { r += p[0]; g += p[1]; bl += p[2]; a += p[3]; }
    const n = Math.max(1, b.pts.length);
    return [Math.round(r / n), Math.round(g / n), Math.round(bl / n), Math.round(a / n)];
  });
  // 2 Lloyd iterations over a subsample
  const sub = samples.filter((_, i) => i % 7 === 0);
  for (let it = 0; it < 2; it++) {
    const acc = pal.map(() => [0, 0, 0, 0, 0]);
    for (const p of sub) {
      let best = 0, bd = 1e18;
      for (let k = 0; k < pal.length; k++) {
        const d = (p[0] - pal[k][0]) ** 2 + (p[1] - pal[k][1]) ** 2 + (p[2] - pal[k][2]) ** 2 + (p[3] - pal[k][3]) ** 2;
        if (d < bd) { bd = d; best = k; }
      }
      const A = acc[best];
      A[0] += p[0]; A[1] += p[1]; A[2] += p[2]; A[3] += p[3]; A[4]++;
    }
    pal = pal.map((c, k) => acc[k][4] ? [Math.round(acc[k][0] / acc[k][4]), Math.round(acc[k][1] / acc[k][4]),
                                          Math.round(acc[k][2] / acc[k][4]), Math.round(acc[k][3] / acc[k][4])] : c);
  }
  return [[0, 0, 0, 0]].concat(pal);  // entry 0 = transparent
}

function nearestEntry(pal, r, g, b, a) {
  let best = 1, bd = 1e18;
  for (let k = 1; k < pal.length; k++) {
    const d = (r - pal[k][0]) ** 2 + (g - pal[k][1]) ** 2 + (b - pal[k][2]) ** 2 + (a - pal[k][3]) ** 2;
    if (d < bd) { bd = d; best = k; }
  }
  return best;
}

// Frame -> I8 .bin (LVGL9: 12B header, 1024B BGRA palette, w*h indices),
// Floyd-Steinberg dithered against the shared palette (RGB error only).
function writeI8Frame(rgba, w, h, pal) {
  const buf = Buffer.alloc(12 + 1024 + w * h);
  buf[0] = 0x19; buf[1] = 0x07;      // magic, LV_COLOR_FORMAT_I8
  buf.writeUInt16LE(0, 2);
  buf.writeUInt16LE(w, 4); buf.writeUInt16LE(h, 6);
  buf.writeUInt16LE(w, 8); buf.writeUInt16LE(0, 10);  // stride = w
  for (let k = 0; k < 256; k++) {
    const c = pal[k] || [0, 0, 0, 0];
    buf[12 + k * 4] = c[2]; buf[12 + k * 4 + 1] = c[1]; buf[12 + k * 4 + 2] = c[0]; buf[12 + k * 4 + 3] = c[3];  // BGRA
  }
  const err = new Float32Array(w * h * 3);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const i = y * w + x;
    const a = rgba[i * 4 + 3];
    if (a <= 8) { buf[12 + 1024 + i] = 0; continue; }
    const r = Math.max(0, Math.min(255, rgba[i * 4] + err[i * 3]));
    const g = Math.max(0, Math.min(255, rgba[i * 4 + 1] + err[i * 3 + 1]));
    const b = Math.max(0, Math.min(255, rgba[i * 4 + 2] + err[i * 3 + 2]));
    const k = nearestEntry(pal, r, g, b, a);
    buf[12 + 1024 + i] = k;
    const er = r - pal[k][0], eg = g - pal[k][1], eb = b - pal[k][2];
    const push = (xx, yy, f) => {
      if (xx < 0 || xx >= w || yy >= h) return;
      const j = (yy * w + xx) * 3;
      err[j] += er * f; err[j + 1] += eg * f; err[j + 2] += eb * f;
    };
    push(x + 1, y, 7 / 16); push(x - 1, y + 1, 3 / 16); push(x, y + 1, 5 / 16); push(x + 1, y + 1, 1 / 16);
  }
  return buf;
}

// alpha-threshold tight crop of an RGBA buffer; returns {data,w,h,offX,offY}
function tightCrop(rgba, w, h) {
  let mnx = w, mxx = -1, mny = h, mxy = -1;
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++)
    if (rgba[(y * w + x) * 4 + 3] > 8) {
      if (x < mnx) mnx = x; if (x > mxx) mxx = x;
      if (y < mny) mny = y; if (y > mxy) mxy = y;
    }
  if (mxx < 0) return { data: Buffer.alloc(4), w: 1, h: 1, offX: 0, offY: 0 };
  const cw = mxx - mnx + 1, ch = mxy - mny + 1;
  const out = Buffer.alloc(cw * ch * 4);
  for (let y = 0; y < ch; y++)
    rgba.copy(out, y * cw * 4, ((y + mny) * w + mnx) * 4, ((y + mny) * w + mxx + 1) * 4);
  return { data: out, w: cw, h: ch, offX: mnx, offY: mny };
}

// 2x3 affine helpers (CSS convention: M = [a c e; b d f])
const matIdentity = () => [1, 0, 0, 1, 0, 0];
function matMul(m, n) {  // m then-applied-after n?  p' = m(n(p))
  return [m[0] * n[0] + m[2] * n[1], m[1] * n[0] + m[3] * n[1],
          m[0] * n[2] + m[2] * n[3], m[1] * n[2] + m[3] * n[3],
          m[0] * n[4] + m[2] * n[5] + m[4], m[1] * n[4] + m[3] * n[5] + m[5]];
}
const matTranslate = (tx, ty) => [1, 0, 0, 1, tx, ty];
const matScale = (sx, sy) => [sx, 0, 0, sy, 0, 0];
function matRotate(deg) {
  const r = (deg * Math.PI) / 180, c = Math.cos(r), s = Math.sin(r);
  return [c, s, -s, c, 0, 0];
}
function matAbout(ox, oy, m) {  // apply m about origin (ox,oy)
  return matMul(matTranslate(ox, oy), matMul(m, matTranslate(-ox, -oy)));
}
function matInvert(m) {
  const det = m[0] * m[3] - m[1] * m[2];
  const ia = m[3] / det, ib = -m[1] / det, ic = -m[2] / det, id = m[0] / det;
  return [ia, ib, ic, id, -(ia * m[4] + ic * m[5]), -(ib * m[4] + id * m[5])];
}
const matApply = (m, x, y) => [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]];

function sampleBilinear(src, w, h, x, y) {  // src RGBA buffer
  const x0 = Math.floor(x), y0 = Math.floor(y);
  const fx = x - x0, fy = y - y0;
  const px = (xx, yy, c) => (xx < 0 || yy < 0 || xx >= w || yy >= h) ? 0 : src[(yy * w + xx) * 4 + c];
  const out = [0, 0, 0, 0];
  for (let c = 0; c < 4; c++)
    out[c] = px(x0, y0, c) * (1 - fx) * (1 - fy) + px(x0 + 1, y0, c) * fx * (1 - fy) +
             px(x0, y0 + 1, c) * (1 - fx) * fy + px(x0 + 1, y0 + 1, c) * fx * fy;
  return out;
}

// area-average downscale (box filter) for large ratios
function downscale(src, sw, sh, dw, dh) {
  const out = Buffer.alloc(dw * dh * 4);
  const rx = sw / dw, ry = sh / dh;
  for (let y = 0; y < dh; y++) for (let x = 0; x < dw; x++) {
    const x0 = x * rx, x1 = (x + 1) * rx, y0 = y * ry, y1 = (y + 1) * ry;
    let r = 0, g = 0, b = 0, a = 0, n = 0;
    for (let yy = Math.floor(y0); yy < Math.ceil(y1); yy++) for (let xx = Math.floor(x0); xx < Math.ceil(x1); xx++) {
      if (xx >= sw || yy >= sh) continue;
      const wx = Math.min(x1, xx + 1) - Math.max(x0, xx), wy = Math.min(y1, yy + 1) - Math.max(y0, yy);
      const wgt = wx * wy, i = (yy * sw + xx) * 4, al = src[i + 3] / 255;
      r += src[i] * al * wgt; g += src[i + 1] * al * wgt; b += src[i + 2] * al * wgt; a += src[i + 3] * wgt; n += wgt;
    }
    const o = (y * dw + x) * 4;
    if (a > 0.001) { const al = a / 255; out[o] = r / al; out[o + 1] = g / al; out[o + 2] = b / al; }
    out[o + 3] = Math.min(255, a / n);
  }
  return out;
}

module.exports = { buildSharedPalette, writeI8Frame, tightCrop, matIdentity, matMul, matTranslate, matScale,
                   matRotate, matAbout, matInvert, matApply, sampleBilinear, downscale };
