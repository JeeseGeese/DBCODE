const fs = require("fs");
const { PNG } = require("pngjs");

const png = PNG.sync.read(fs.readFileSync(process.argv[2]));
const { width, height, data } = png;
console.log(`size: ${width}x${height}`);

function alpha(x, y) {
  return data[(y * width + x) * 4 + 3];
}

// Column opacity count restricted to the lower band (y>=100, the reclaimed
// panel viewport) -- this is where "banner still covers panel" matters.
const LOWER_Y0 = 100;
const colCountLower = new Array(width).fill(0);
for (let x = 0; x < width; x++) {
  let c = 0;
  for (let y = LOWER_Y0; y < height; y++) if (alpha(x, y) > 10) c++;
  colCountLower[x] = c;
}

// Find contiguous runs of "opaque enough" columns in the lower band.
const THRESH = 3;
let runs = [];
let runStart = -1;
for (let x = 0; x < width; x++) {
  const opaque = colCountLower[x] >= THRESH;
  if (opaque && runStart === -1) runStart = x;
  if (!opaque && runStart !== -1) { runs.push([runStart, x - 1]); runStart = -1; }
}
if (runStart !== -1) runs.push([runStart, width - 1]);
console.log("lower-band opaque column runs (x0..x1):", runs);

// For each run, find the tight y bounding box (min/max y with alpha>10)
// across that x range, over the FULL image height (0..145) -- gives the
// banner's true vertical extent, not just the part below y=100.
for (const [x0, x1] of runs) {
  let minY = height, maxY = -1;
  for (let x = x0; x <= x1; x++) {
    for (let y = 0; y < height; y++) {
      if (alpha(x, y) > 10) { if (y < minY) minY = y; if (y > maxY) maxY = y; }
    }
  }
  console.log(`  run x=${x0}..${x1} (w=${x1 - x0 + 1}) -> y=${minY}..${maxY} (h=${maxY - minY + 1})`);
}

// Full-image (all rows) opaque column run, for reference (beam/nav/truss
// likely spans nearly full width in the upper rows).
const colCountFull = new Array(width).fill(0);
for (let x = 0; x < width; x++) {
  let c = 0;
  for (let y = 0; y < height; y++) if (alpha(x, y) > 10) c++;
  colCountFull[x] = c;
}
let fruns = [];
runStart = -1;
for (let x = 0; x < width; x++) {
  const opaque = colCountFull[x] >= THRESH;
  if (opaque && runStart === -1) runStart = x;
  if (!opaque && runStart !== -1) { fruns.push([runStart, x - 1]); runStart = -1; }
}
if (runStart !== -1) fruns.push([runStart, width - 1]);
console.log("full-image opaque column runs (x0..x1):", fruns);
