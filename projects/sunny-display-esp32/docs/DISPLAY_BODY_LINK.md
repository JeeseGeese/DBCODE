# Sunny Touchscreen ↔ Body Controller Link

**Status: physically validated.** Transport (PING/PONG, `GET_STATUS`) and the
first real hardware control (Body Lights) were confirmed on real hardware
2026-08-17, in the final wiring configuration. The link has since grown to
carry the full user-facing control set — LED Mode (9 canonical effects), Body
Brightness, Audio Reactive, Audio Motor, Mic Sensitivity, Mic Level telemetry,
and Body hardware-readiness state — each shipped as a paired Body/Display
milestone (see `git log`: `486481d`/`96fff34` LED modes, `342b4e1`/`73ff5c8`
brightness, `0391e29`/`0eb31a0` mic sensitivity + level, `7af3b56`/`6fd5234`
hardware status, `e653115`/`933fbfa` short boot + event-driven loading).

This document is the authoritative **protocol/wiring** record for both projects
— the body project's docs should point here rather than duplicate it. For the
architectural reasoning behind these choices in plain English, see the body
project's `docs/current/ENGINEERING_LESSONS.md` §11.

## Final hardware architecture

The touchscreen's physical 4-pin "Serial Port" connector (P2) carries BOTH
power and data — one harness, no separate power wiring needed.

| Touchscreen P2 pin | Signal | Wired to |
|---|---|---|
| 1 | +5V (external input, via onboard FET Q5) | Sunny's regulated 5V rail |
| 2 | GND | Sunny GND |
| 3 | TXD0 / GPIO1 | Sunny body **GPIO12 / RX** (`Serial1`) |
| 4 | RXD0 / GPIO3 | Sunny body **GPIO13 / TX** (`Serial1`) |

**Touchscreen USB-C is disconnected during normal operation.** The pin-level
tracing and the reasoning behind every fact below is recorded in
`V1.2.5_TOUCHSCREEN_VALIDATION.md`'s revision history and this project's
session logs; summarized here as the operating rules:

- Per the manufacturer's own schematic ("2.8inch ESP32-32E E32R28T&E32N28T
  User Manual", Figure 3.12), P2 **is** UART0 — "connected to the same
  serial port as the onboard USB-to-serial port module." It is not an
  independent second UART.
- P2 pin 1's power path (Q5 → raw `+5V` node → D1 → `VCC5V` → LDO →
  `VCC3V3`) feeds the *same* rail as USB-C's VBUS, and that rail is what
  powers the CH340 itself — so CH340 stays powered whenever the board is
  powered via P2, not just via USB.
- Despite that, **physical testing proved the link works cleanly with USB-C
  fully disconnected**: 32/32 PING/PONG and 8/8 GET_STATUS round trips,
  zero desyncs, powered only from Sunny's 5V rail through P2 pin 1, over a
  continuous ~95s test with the full animation family (RAILRIDER auto-cycle,
  RAGE, HEADBANG) running throughout at 98–100% timing accuracy. Whatever
  about CH340's behavior differs between "USB host actively enumerated" and
  "powered but no host present" is what actually matters, and only the
  physical test — not the schematic alone — could settle it.
- **With USB-C connected** (development/flashing), the CH340's continuously-
  driven TXD output contends with the body's TX on the shared RXD0 net —
  physically measured as a hard, total block (0/20 replies received) during
  active USB monitoring. Do not expect the link to work in that
  configuration.

**CRITICAL POWER RULE: never connect touchscreen USB-C and Sunny's external
5V simultaneously.** Proven unsafe directly from the schematic — P2 pin 1's
raw `+5V` node is wired with zero diode isolation to the Type-C connector's
own VBUS pins. Two independently-driven 5V sources on that node risks
backfeeding the USB host.

## Development workflow

1. Disconnect the P2 harness from the touchscreen (leave the Sunny-side end
   wired if convenient — just unplug the touchscreen end).
2. Connect touchscreen USB-C, flash normally.
3. Disconnect touchscreen USB-C completely.
4. Reconnect the P2 harness (GND first, then +5V, matching the pin table
   above — pins 3/4 aren't power-sequence-sensitive).
5. Power Sunny's 5V rail. The touchscreen boots and links automatically.

The body's own USB-C may stay connected throughout — it has no equivalent
sharing problem (`Serial1`/GPIO12+13 is fully independent of the body's
console UART).

## Protocol

Newline-delimited ASCII, 115200 baud. Either side may originate a `PING`.
Every command is **additive** — new fields and new commands only, never a
redefinition of an existing one, so a temporarily-mismatched Body/Display
pair still interoperates (an unknown line is simply logged and ignored).

### Display -> Body (commands)

```
PING                          -> PONG
GET_STATUS                    -> STATUS <field>=<value> ...   (see below)
BODY_LIGHTS ON | OFF          -> STATE BODY_LIGHTS ON|OFF
LED_MODE <NAME>               -> STATE LED_MODE <NAME>   | ERR LED_MODE UNKNOWN
BODY_BRIGHTNESS <3-100>       -> STATE BRIGHTNESS <pct>  | ERR BRIGHTNESS INVALID
AUDIO_LED ON | OFF            -> STATE AUDIO_LED ON|OFF
AUDIO_MOTOR ON | OFF          -> STATE AUDIO_MOTOR ON|OFF | ERR AUDIO_MOTOR BLOCKED
MIC_SENSITIVITY <1-100>       -> STATE MIC_SENSITIVITY <pct> | ERR MIC_SENSITIVITY INVALID
(unrecognized argument)       -> ERR unrecognized <COMMAND> argument
```

`<NAME>` for `LED_MODE` is one of the Body's **9 canonical `BaseEffect`
names, verbatim**: `PETAL_BREATHE`, `COLOR_WAVE`, `SUNSET_SPIN`,
`RAINBOW_FLOW`, `SPARKLE_BLOOM`, `FIREFLY_GARDEN`, `AURORA`, `SOLAR_FLARE`,
`AUTO_SHOWCASE`. The Body matches against `LedEffects.h`'s own
`BASE_EFFECT_NAMES[]` table directly — not a second hand-maintained copy —
so the list stays correct automatically if effects are ever added or
renamed. The touchscreen's 3x3 grid uses the same 9 wire names.

`BODY_BRIGHTNESS` accepts **any** integer in range, not just the physical
button's 9 presets (`{3,7,12,20,32,48,68,85,100}`). Both interfaces write
the one canonical `currentBrightnessPercent`; the button then advances to
the smallest preset strictly greater than whatever that value currently is.
See `ENGINEERING_LESSONS.md` §11 "The slider gets to be better than the
button".

`MIC_SENSITIVITY` is a **software** mapping from measured mic RMS into
Sunny's normalized audio-reactive level — not analog microphone gain (the
INMP441 is digital). It rescales the normalization ceiling only; the
adaptive noise floor and the absolute clap threshold are untouched. One
value, shared coherently by the Audio Reactive LED overlay and
`MusicMotorController`, because both already read the same normalized
level it affects.

`AUDIO_LED` and `AUDIO_MOTOR` are the two **independently addressable**
components. `AUDIO_MOTOR ON` may be rejected if motor ownership can't be
secured; `OFF` always succeeds. There is deliberately **no** unified-mode
command: physical Button 4's long hold enables/disables both halves in one
gesture, and the touchscreen simply receives two `STATE` pushes from it.

### Body -> Display (state and telemetry)

```
STATUS BODY_LIGHTS=<0|1> LED_MODE=<name> MUTED=<0|1> AUDIO_LED=<0|1>
       AUDIO_MOTOR=<0|1> AUDIO_MODE=<0|1> BRIGHTNESS=<3-100>
       MIC_SENSITIVITY=<1-100> LEDS_READY=<0|1> MIC_READY=<0|1>
       SPEAKER_READY=<0|1> MOTOR_READY=<0|1> BOOT_COMPLETE=<0|1>

STATE BODY_LIGHTS ON|OFF          STATE AUDIO_LED ON|OFF
STATE LED_MODE <NAME>             STATE AUDIO_MOTOR ON|OFF
STATE BRIGHTNESS <pct>            STATE MIC_SENSITIVITY <pct>
STATE LEDS_READY 1|0              STATE MOTOR_READY 1|0
STATE MIC_READY 1|0               STATE BOOT_COMPLETE 1|0
STATE SPEAKER_READY 1|0

MIC_LEVEL <0-100>                 (telemetry — not a STATE line)
```

Note the readiness lines use `1`/`0`, while the user-facing toggles use
`ON`/`OFF`. Worst-case rendered `STATUS` line measures 198 chars (buffer
256 on the Body, 224 for the stripped payload on the Display) — both
verified by measurement, not estimate.

**`AUDIO_MODE` is a DERIVED convenience field** (`AUDIO_LED && AUDIO_MOTOR`),
never a third stored state. `MUTED` is the inverse of `BODY_LIGHTS`, from
the same one flag.

**`MIC_LEVEL` is read-only telemetry, deliberately not a `STATE` line and
not part of `STATUS`** — it changes far faster than any configuration
field. The Body reports `AudioFeatures.envelope` (the same
attack/release-smoothed value the LED overlay and `MusicMotorController`
derive from, so the touchscreen shows the level Sunny actually uses, not a
second one), rate-capped at ~12.5Hz **and** change-thresholded, so silence
sends nothing at all. No display->Body command exists for this field.

**Hardware-readiness fields are Body-only** — no display->Body command
exists for any of them. Each proves a deliberately narrow thing; see the
Body's `HardwareState.h` / `AudioAnalyzer.h` / `SpeakerTest.h` for exactly
what, and `ENGINEERING_LESSONS.md` §11 "The UI should ask the hardware, not
guess" for why the wording matters.

### The one reply path rule

Commands do **not** reply inline. The Body's `updateLinkManager()` runs a
change-detection pass every tick and pushes exactly one `STATE` line per
real change, from whatever caused it — a command just applied, a physical
button, `AUTO_SHOWCASE`'s own rotation, or `MotorPowerGuard` saving/forcing/
restoring mute around motor engagement.

This is deliberate: a physical button change and a touchscreen-requested
change flow through the identical notification, and the touchscreen can
never distinguish (or need to) which one caused an update.

**The touchscreen never optimistically shows a requested state as applied.**
Every real control — Body Lights, the 9-mode grid, both brightness and mic
sensitivity sliders, both audio toggles — refuses to move until a
`STATUS`/`STATE` line confirms it, and immediately reverts LVGL's own
built-in toggle-on-click. The Body is authoritative.

Sliders are the one nuance: they live-drag their own thumb locally for
normal feel while **throttling** outbound requests (75ms brightness /
100ms mic sensitivity) so a drag can't flood the UART, always send the
settled value on release regardless of throttle, and their sync pass skips
entirely while the slider is pressed so it never fights an active drag.

### Timing and reconnect

- Heartbeat: the touchscreen sends `PING` every **3s** — needed because an
  idle-but-healthy link would otherwise emit no traffic at all to prove
  it's alive.
- `isBodyLinked()` returns false after **8s** of total silence (2+ missed
  beats, so one dropped byte doesn't flicker the UI). Any recognized
  inbound line — including `ERR` and `MIC_LEVEL` — refreshes it.
- `GET_STATUS` is requested once at boot and again **every time the Status
  screen is opened**, so its controls reflect fresh reality on open. It is
  not polled continuously; everything else arrives by unsolicited push.
- Reconnect resynchronization is inherent rather than special-cased: the
  Body's change-detection state starts deliberately desynced from every
  real boot value, so the first `loop()` tick after a Body reset pushes an
  initial `STATE` line for every field.
- Every `*Known()` getter is false until a real reply arrives. The UI
  renders `--` / `OFFLINE` in that window rather than a plausible default.

### Parsing discipline

Every numeric parse is bounded and digits-only (no `atoi`/`strtol` on link
input), out-of-range values are rejected rather than clamped into a
plausible-looking lie, and an absent field leaves cached state untouched
instead of guessing. `syncLedModeGrid()` validates a confirmed mode name
against the real 9-entry table and, on an unrecognized value, **keeps the
last good highlight** and logs — it never silently resets to mode 0.

> **[SRC] A real bug this discipline caught:** `STATE LED_MODE ` is exactly
> 15 characters. A `substring(16)` chopped the first letter of every mode
> name (`AURORA` -> `URORA`), so nothing ever matched and no card
> highlighted — while the Body-confirmed state itself was perfectly
> correct. Every string offset in both `LinkManager.cpp` files now carries
> a verified-length comment.

### In flight, not yet paired

The Body's working tree currently also accepts `SPEAKER_TEST SAMPLE` and
pushes `STATE SPEAKER READY|PLAYING|ERROR` (uncommitted speaker-session
work). **The Display firmware has no handler for it** and logs the line as
unrecognized. Harmless — additive changes degrade quietly — but the
Display half of that milestone is not written, and this document should be
updated when it is.

## Body Lights (first real control, validated)

Reuses the **existing** mute state exactly — `Controls.h`'s
`setMuted()`/`isMuted()`, the same functions the physical Mute button
(GPIO11) and `MotorPowerGuard` already use. `BODY_LIGHTS ON` = `!isMuted()`.
No second LED-enable state was created; `LinkManager.cpp` on the body side
never touches the `muted` flag directly, only through `setMuted()`.

**Consequence worth knowing:** because `MotorPowerGuard`'s `FULL_MUTE`
moves that same flag around motor engagement, the touchscreen's Body Lights
toggle genuinely flicks OFF and back during motor activity. That is the UI
correctly reporting a real, temporary mute — not a glitch, and not the same
thing as the Audio Reactive toggle, which reflects the logical feature flag
and correctly stays ON throughout. See `ENGINEERING_LESSONS.md` §11
'"Enabled" and "currently visible" are different things'.


## Body-side GPIO note

`Serial1` on **GPIO12 (RX) / GPIO13 (TX)** — selected because both are free
of every claimed pin (LED/buttons/I2S/motor per `docs/current/GPIO_MAP.md`),
free of ESP32-S3 boot-strapping pins (0/3/45/46), free of the native
USB-OTG pins (19/20), free of the CH343-bridged UART0 console (default
43/44), and outside the full N16R8 octal-PSRAM/flash reserved range
(26–37) — see `docs/lessons/n16r8-reserved-flash-psram-pins.md`. `GPIO_MAP.md`
has been updated to reflect this assignment.

## Failure isolation (validated by design, not yet separately re-tested this pass)

Neither board depends on the other. If P2 is disconnected: the touchscreen
boots and runs its full standalone UI (Loading, stage power-on, all
animations, touch) exactly as V1.2.5 established, `isBodyLinked()` reports
false, and no animation/UI code path is gated on link state. The body
keeps running its physical buttons, LEDs, motor, and audio exactly as
before — this module only ever *reads* body state through existing
accessors and calls `setMuted()` through the same path a button already
uses; it adds no new failure mode to standalone body operation.
