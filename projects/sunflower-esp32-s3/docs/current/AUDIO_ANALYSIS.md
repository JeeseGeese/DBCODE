# Sunny — Audio Analysis & Tuning (Current)

**Living document — always reflects the current active development state.** For the frozen snapshot captured at the Sunny V1 baseline (2026-08-07), see the matching file in `docs/V1/`. Update this file, not `docs/V1/`, when things change.

See `MICROPHONE.md` for wiring/I2S format. This file covers the
analysis pipeline and how to tune it.

## Pipeline

```
I2S capture (SharedI2S, 16kHz)
  -> AudioAnalyzer.cpp: DC correction, RMS, adaptive noise floor,
     envelope (attack/release), transient rise-rate, clap/transient
     edge detection, low-pass bass proxy
  -> AudioFeatures (see MICROPHONE.md for every field)
  -> AudioVisualState.cpp: level/bass/transient + derived low/mid/high
     control bands (see AUDIO_OVERLAYS.md — NOT real frequency bands)
  -> consumed by: AudioOverlays.cpp, MusicMotorController.cpp,
     ExpressiveMotion.cpp (AUDIO_REACTIVE mode), BehaviorEngine.cpp
     (LISTENING's clap nudge)
```

All consumers read the same `AudioFeatures`/`AudioVisualState` — there
is exactly one microphone-analysis pipeline in the project; nothing
duplicates raw-sample decisions elsewhere.

## Mic Sensitivity (physically calibrated 2026-08-18)

A runtime-tunable SOFTWARE mapping (`AudioAnalyzer.h`'s
`setMicSensitivityPercent()`/`getMicSensitivityPercent()`, 1-100, default
50) — NOT analog microphone gain; the INMP441 is digital. Rescales the
normalization ceiling (`AUDIO_MAX_RMS`) only, applied BEFORE envelope
smoothing, so it's upstream of both consumers (`AudioVisualState.level`
for LEDs, `AudioFeatures.normalized` for `MusicMotorController` directly)
— one canonical mic-sensitivity value shared coherently by both, never a
separate per-consumer copy. The adaptive noise floor and
`AUDIO_CLAP_THRESHOLD` are both completely unaffected by this setting.

Exposed on the touchscreen Status screen as a continuous slider (never
discrete presets) with a derived FESTIVAL/HOME/QUIET region label; synced
over the UART link via `MIC_SENSITIVITY <1-100>` / `STATE
MIC_SENSITIVITY <pct>` / `GET_STATUS`'s `MIC_SENSITIVITY=` field. Real
Mic Level telemetry (`MIC_LEVEL <0-100>`, throttled ~12.5Hz) reports
`AudioFeatures.envelope` — the same post-sensitivity, already-smoothed
value driving Sunny's actual reaction, not a separate cosmetic number.

Mapping: `effectiveMaxRms = AUDIO_MAX_RMS * scale`, where `scale` is an
**asymmetric** piecewise curve around sensitivity=50 (`scale=1.0` exactly
there, reproducing the pre-sensitivity mapping unchanged):
- Low half (1-50, FESTIVAL): `scale = 2^(MIC_SENSITIVITY_LOW_OCTAVES * t)`
- High half (51-100, QUIET): `scale = 2^(-MIC_SENSITIVITY_HIGH_OCTAVES * t)`

The two halves are calibrated independently (see `Config.h`'s
`MIC_SENSITIVITY_LOW_OCTAVES`/`_HIGH_OCTAVES` comment) because the
real-world swing needed on each side is genuinely different — a single
symmetric range couldn't fit both.

**Physical calibration evidence** (`micdiag on`, this exact device/mic,
2026-08-18):

| Source | RMS range |
|---|---|
| Quiet room ambient (sensitivity=50) | ~5,400 – 22,000 |
| Mixed talking/activity (sensitivity=50) | up to ~208,000 |
| Loud close yell (multiple trials) | ~1,360,000 – 1,795,000 |
| Peak raw sample magnitude during yell | up to ~2,417,000 |
| `MIC_SATURATION_THRESHOLD` (raw-sample clipping ceiling) | ~8,300,000 |

Conclusion: the raw mic path had substantial remaining headroom and was
NOT clipping during yell testing (peak stayed under a third of the
saturation threshold; zero `[MIC] WARN: samples appear saturated` lines
fired).

First-pass tuning (`MIC_SENSITIVITY_LOW_OCTAVES` originally 1.5,
symmetric with the high side) put the low-sensitivity ceiling at only
~554,000 — well under the measured yell RMS, so a yell still pegged the
meter at 100% even at minimum (FESTIVAL) sensitivity. Recalibrated to
4.5 octaves (~22.6x) on the low side only, verified physically: the same
yell now lands at **5-12% normalized** at sensitivity=1, leaving
significant headroom. Sensitivity=50 (default) and the high/QUIET side
(unchanged, `MIC_SENSITIVITY_HIGH_OCTAVES=1.5`) were both independently
confirmed working correctly before and after this change.

**NOT yet physically validated**: true festival-PA/massive-speaker SPL —
cannot be safely reproduced in a normal room. The current low-sensitivity
headroom is sized against a measured close yell (the loudest source
practical to test indoors), not an actual festival measurement. Treat as
a real future calibration pass, not a solved problem.

## Tuning guide (all constants in `include/Config.h`)

- **Too sensitive in a quiet room**: raise `AUDIO_NOISE_FLOOR`, or
  lower `AUDIO_NOISE_FLOOR_ADAPT_MARGIN` / raise
  `AUDIO_NOISE_FLOOR_ADAPT_RATE` so the adaptive floor tracks real room
  noise faster.
- **Not sensitive enough to speech**: lower `AUDIO_NOISE_FLOOR` (or its
  adaptive floor bound `AUDIO_NOISE_FLOOR_MIN`), or lower
  `AUDIO_MAX_RMS` so normal speech reaches further up the 0-1 range.
- **Music response too weak**: lower `AUDIO_MAX_RMS`, or raise
  `AUDIO_PULSE_GAIN` / `BASS_BLOOM_GAIN` for the specific overlay.
- **Constant false clap triggers**: raise `AUDIO_CLAP_THRESHOLD`, or
  raise `AUDIO_CLAP_COOLDOWN_MS` if it's rate rather than sensitivity.
- **Release too slow** (pulse stuck bright after sound ends): raise
  `AUDIO_RELEASE_SMOOTHING` (higher = faster decay).
- **Response too jittery**: lower `AUDIO_ATTACK_SMOOTHING`, or lower
  `AUDIO_RELEASE_SMOOTHING` (slower, steadier fall).
- **Lightning triggering too often**: raise
  `AUDIO_LIGHTNING_COOLDOWN_MS`, or tighten the trigger condition in
  `AudioOverlays.cpp`'s `applyLightning()`.

## Diagnostics

`d` (or `printAudioDiagnostics()`) — full on-demand dump of current
`AudioFeatures` + active tuning constants, always prints when called.
`7` toggles the **continuous** background output (the periodic
`[AUDIO]` heartbeat + mic fault-check WARN/HINT lines) — off by
default, independent of the one-shot dump and independent of sampling/
rendering themselves.

## Known limitation

No true FFT/spectral analysis anywhere in this project — see
`AUDIO_OVERLAYS.md`'s "Signal provenance" section. `MusicMotorController`
(see `MOTOR.md`) reuses this exact same `AudioFeatures.normalized`
signal for its own energy-transient beat detection — also **not** true
frequency-isolated bass detection, an approximation stated explicitly
in that module's own header comment.
