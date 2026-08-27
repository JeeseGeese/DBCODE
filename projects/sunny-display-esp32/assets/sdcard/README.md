# Canonical Sunny microSD runtime assets

**This directory is the ONLY source from which a Sunny Display microSD can be
provisioned.** The cards are deployment targets, not masters — never copy card
→ card, and never treat a card as the source of truth.

    scripts/provision_sunny_sd.sh /media/you/SUNNYSD

Verify any copy with `md5sum -c MANIFEST.md5` from this directory.

## Contents

| path | files | provenance |
|---|---:|---|
| `sunny/animations/headbang/` | 27 | **regenerable** — `assets/reference/convert_headbang_frames.js` |
| `sunny/animations/gyrate/` | 40 | **regenerable** — `convert_gyrate_frames.js` |
| `sunny/animations/rage/` | 24 | **regenerable** — `convert_rage_frames.js` |
| `sunny/animations/rail_rider/` | 43 | **regenerable** — `convert_railrider_frames.js` |
| `sunny/ui/stage_power/` | 55 | **PRESERVED OUTPUTS — generator still missing** |
| `sunny/audio/songs/Sunny_Bench_Test.wav` | 1 | 2,880,044 B, MD5 `c842379fa3342fa1c9b1c513cb8ceb18` |

Source art for the animation converters lives in the SunnyUI project
(`src/assets/sunny/`). Each converter also rewrites its metadata header into
`include/sunny_*_frames.h`; those headers regenerate **byte-identically** to the
committed ones, which is how the frame sets here are proven current rather than
an older iteration.

## stage_power — preserved, NOT yet reproducible

The 55 `s01.bin … s55.bin` states are the authentic original provisioning
outputs. **No generator for them exists in any repo.** They were recovered from
a prior development scratchpad after an audit found they existed *only* on the
two microSD cards — a single-copy dependency.

Verified: 55 files, no gaps, every file exactly **47,756 B** =
`12 B header + 1024 B palette + 320×146 I8 pixels`, header `19 07 … 0140 0092`,
matching `loadStageState()` and the 55 entries in `include/sunny_stage_cues.h`.

**Outstanding work:** write `convert_stage_frames.js` from
`SunnyUI/src/animations/sunnyStagePowerOn.js` (cue/motion math), the four source
PNGs (`bannerLeft`, `bannerRight`, `darkBase`, `litBase`) and the timings in
`sunny_stage_cues.h`. Do not replace the binaries here until generated output is
proven equivalent.

## Rule

Any runtime asset, generator, or tool required to recreate Sunny must have a
canonical preserved source in this repo. `.gitignore` carries an explicit
negation for this directory — the blanket `*.bin` rule would otherwise silently
drop all 189 files, which is how the stage-power dependency arose.

---

## Preservation note (added 2026-08-27, Phase 0A)

This directory was snapshotted from an active concurrent workstream during
disaster-recovery preservation, while it was untracked and existed only on
the development laptop.

**Two files present in the working tree were deliberately NOT duplicated
into this preservation commit**, to avoid establishing a second canonical
copy of bytes already preserved elsewhere in this repository:

| Not committed here | Already preserved at | SHA-256 |
|---|---|---|
| `sunny/audio/songs/Sunny_Bench_Test.wav` | `assets/audio/sunny_soaring_test.wav` | `468c5bfe…8040a` — **byte-identical**, verified |

To restore it for provisioning:

```
cp assets/audio/sunny_soaring_test.wav \
   projects/sunny-display-esp32/assets/sdcard/sunny/audio/songs/Sunny_Bench_Test.wav
```

`MANIFEST.md5` and `provision_sunny_sd.sh` still expect that file, so a
provisioning run will fail its integrity check until the copy above is made
or the two locations are reconciled. That reconciliation — source assets vs
SD deployment mirror — is a deliberate follow-up decision, not a Phase 0
one.

**`provision_sunny_sd.sh` is preserved as in-progress source and was not
fixed during preservation.**
