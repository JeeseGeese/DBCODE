# sunny-display-esp32

Sunny's V1.2 **UI controller** firmware — a separate PlatformIO project
from `projects/sunflower-esp32-s3/` (Sunny's V1.1 body controller). See
[`docs/DISPLAY_HARDWARE.md`](docs/DISPLAY_HARDWARE.md) for the full
hardware identity, pin map, driver stack, LVGL configuration, memory
plan, architecture, and bring-up status — this file is just a map.

## Hardware

ELEGOO ESP32 2.8" Touch Display (ESP32-WROOM-32E, ILI9341, XPT2046
resistive touch, LCDWIKI model E32R28T). No PSRAM, 4MB flash.

## Status

**Current: full three-screen UI (HOME / STATUS / DIAG) running on real
hardware, integrated with the Sunny body controller over the P2 UART
link.** LED modes, brightness, Audio Reactive/Motor, mic sensitivity and
level, hardware readiness, and an event-driven Loading screen are all live
and Body-authoritative. Canonical records:

- [`docs/DISPLAY_BODY_LINK.md`](docs/DISPLAY_BODY_LINK.md) — wiring,
  protocol, timing (**read this before touching the link or the harness**)
- [`docs/DISPLAY_HARDWARE.md`](docs/DISPLAY_HARDWARE.md) — pins, drivers,
  memory budget, architecture
- [`docs/V1.2.5_TOUCHSCREEN_VALIDATION.md`](docs/V1.2.5_TOUCHSCREEN_VALIDATION.md)
  — the animation/stage-power-on milestone record
- [`docs/SECURITY_SECRETS.md`](docs/SECURITY_SECRETS.md) — **secrets handling.**
  Real credentials live in gitignored `include/secrets.h`; only
  `include/secrets.h.example` is committed. Sunny's implementation of the
  global NETWORKED CODE SECURITY RULE
- [`docs/OTA_WORKFLOW.md`](docs/OTA_WORKFLOW.md) — local secrets setup, USB
  flash and (once implemented) Wi-Fi OTA upload commands
- [`docs/ANIMATION_RENDERING_LESSONS.md`](docs/ANIMATION_RENDERING_LESSONS.md)
  — **the Rage hard-freeze incident (2026-08-22) and the 10 Sunny Display
  rendering rules.** Read this before adding ANY runtime rotation/scale,
  background decoration, or memory-sensitive rendering change
- The body project's `docs/current/ENGINEERING_LESSONS.md` §11 — the *why*
  behind the UI/state architecture

**Flash: `app0` is 53.7% full (1,090,497 / 2,031,616 bytes, 941,119 free)**
since the Phase 2 dual-OTA partition migration. New visual assets still go on
the microSD card, not into firmware — the microSD-first rule is about redraw
cost and boot time, not just space.

> Flash was the binding constraint at **93.3% of a 1,310,720-byte `app0`**
> before the migration. That statement remains historically accurate at tag
> `sunny-display-animation-stable-v1` and is no longer true after it.

### Known gaps / deferred work

Recorded so they are not mistaken for regressions. **None of these is
implementation work today.**

**Audio Library backend — NOT IMPLEMENTED.** The DIAG -> AUDIO screen renders
an honest empty library today. This is by design, not a fault:

- SD file enumeration: **not implemented** — `refreshLibrary()`
  (`src/AudioUiState.cpp`) is an intentionally empty seam; it is the single
  place that changes when the backend lands
- Display-SD -> Body song playback: **not implemented** — `playSelected()`
  only sets a transport flag. The Body's `BenchAudio` reads from `Serial`
  (USB console) while the Display link is `Serial1`, so this needs a real
  bridge, not a wiring change
- mock library rows were deliberately removed: a row that cannot do what it
  appears to do is worse than an empty list

Known test-media state:

    host   /home/jeese/Downloads/sunny_soaring_test.wav
           2,880,044 B  MD5 c842379fa3342fa1c9b1c513cb8ceb18   VALID
    microSD /sunny/audio/songs/Sunny_Bench_Test.wav
           913,408 B                                        TRUNCATED (31.7%)

The microSD copy is **not valid test media** — a previous transfer died part
way. The verified host source must never be overwritten or resampled.

Future Audio Library milestone, in order: re-transfer the verified WAV
(`assets/reference/upload_sd_files.py` uses the firmware's `SFX PUT`
protocol) -> verify destination size/hash -> implement SD enumeration in
`refreshLibrary()` -> implement Display-SD -> Body playback transport -> wire
the library PLAY controls to it -> physically validate. Items 3 and 4 are
feature work.

**Wi-Fi / ArduinoOTA — DEFERRED** (2026-08-23), on measured evidence: not Flash
capacity (solved by the dual-OTA partitions) but **contiguous internal RAM**.
Compiling networking alone costs ~27,348 B static and drops the post-screen
largest block from 69,620 B to 42,996 B — below the 52,224 B display buffer.
`SUNNY_ENABLE_OTA 0`; the code is retained behind the flag. USB flashing remains
the known-good update path; a Raspberry Pi / UART flashing bridge is the
preferred future direction. Full analysis in
[`docs/OTA_WORKFLOW.md`](docs/OTA_WORKFLOW.md).

**Headbang frame pacing** — known pre-existing performance debt, unchanged by
the dual-OTA migration (identical p50/p95/p99 before and after). Cause is the
serialized render-then-prefetch pipeline; see
`docs/ANIMATION_RENDERING_LESSONS.md` §8-9. Deferred until after the OTA
baseline.

### Historical milestones

**Sunny V1.2 Beta 1 checkpoint** — see
[`docs/V1_2_BETA1_STATUS.md`](docs/V1_2_BETA1_STATUS.md) for the full
checkpoint record (both controllers, test/build results, physical
validation evidence, and known limitations). Beta 1, not V1.2 final.

**V1.2.1 (display/touch standalone bring-up) — PHYSICALLY VALIDATED**
(2026-08-08): display initializes, renders correctly, right-side-up in
landscape at `rotation=3` (rotation=1 was tried first and found upside
down), colors/text correct, touch initializes and TAP TEST responds
correctly. See `docs/DISPLAY_HARDWARE.md`'s "First bring-up target"
table for the full itemized record.

**V1.2.2 (touch calibration) — COMPLETE, physically validated.**
Physical validation found the original calibration model had a real
~30-42px corner mapping error (it treated an inset target's raw
reading as if measured at the true screen edge — the center stayed
accidentally accurate, which is why this wasn't obvious at first). An
earlier "enlarging the hitbox fixed it" conclusion in this project's
docs was premature and has been corrected. The fix: a per-axis linear
(scale+offset) fit against the measured targets' actual screen
positions, chosen after comparing three models on the real dataset —
see `docs/DISPLAY_HARDWARE.md`'s "Touch calibration procedure" section
for the full bug/fix record and model comparison. The corrected
model's spatial accuracy across all 5 targets + TAP TEST has since been
physically retested and confirmed.
`test_host/final_touch_calibration.cpp` locks in both the
new model's accuracy and the old model's failure as a permanent
regression guard. Minimal screen-navigation
infrastructure (`HOME`/`AUDIO`/`MOTION`/`LEDS`/`DIAGNOSTICS`/`SETTINGS`
enum values + a placeholder-routing dispatcher) was also added for the
next UI-design sprint to build on — none of those six screens have real
content yet. The calibration screen remains reachable as a
diagnostic/manual mode for future recalibration.

> **SUPERSEDED:** this section previously ended "This board currently runs
> **completely standalone** — its own USB-C for power and programming, no
> electrical connection to the Sunny body controller yet." That is no
> longer true. The board runs from Sunny's 5V rail through the P2
> connector, which also carries the UART link.
>
> **Standalone operation is still fully supported** (P2 absent → the UI
> boots and runs normally, `isBodyLinked()` stays false, nothing is gated
> on the link) — it is simply no longer the *only* mode.
>
> **[PHYS] Never connect the touchscreen's USB-C and Sunny's 5V rail at
> the same time** — P2 pin 1's raw +5V node has no diode isolation from
> the Type-C VBUS pins. To flash: unplug P2 → connect USB-C → flash →
> disconnect USB-C → reconnect P2. See
> [`docs/DISPLAY_BODY_LINK.md`](docs/DISPLAY_BODY_LINK.md).

## Build

```bash
cd projects/sunny-display-esp32
export PATH="$HOME/.platformio/penv/bin:$PATH"
pio run
```

## Host tests

```bash
cd projects/sunny-display-esp32/test_host
for f in *.cpp; do n="${f%.cpp}"; g++ -std=c++17 -Wall -Wextra -o "/tmp/$n" "$f" && "/tmp/$n"; done
```

Covers the UI state model (`ui_state_model.cpp`), the generic touch
calibration coordinate transform (`touch_calibration.cpp`), the
calibration target geometry/sample-filtering/derivation math
(`calibration_math.cpp`), and the FINAL applied physical calibration
dataset (`final_touch_calibration.cpp`, locks in the actual measured
corner/center values) — pure logic, no hardware/LVGL dependency. Driver
code itself is not host-tested (not meaningful off real hardware).

## Upload

Standalone uploads to this board (its own USB-C only) are cleared as of
V1.2.1's physical validation. Still **do not** connect Sunny's body
ESP32-S3 to this board — see `docs/DISPLAY_HARDWARE.md`'s
"Standalone-first safety rule".

```bash
pio device list   # confirm the port -- do not assume; this board and
                   # the Sunny body controller may both be connected
pio run -t upload --upload-port <confirmed-port>
pio device monitor -p <confirmed-port> -b 115200
```

## Project layout

```
include/    Config.h (pin map), LGFXDevice.h, DisplayManager.h,
            TouchManager.h, UIState.h, Screens.h, Calibration.h,
            CalibrationManager.h, lv_conf.h
src/        matching .cpp files + main.cpp (init + service only)
test_host/  host-testable pure logic (UI state, touch calibration,
            calibration math)
docs/       DISPLAY_HARDWARE.md (the full reference)
```
