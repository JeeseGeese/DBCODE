# Sunny — Engineering Lessons (cross-cutting, durable)

Lessons that span subsystems and would otherwise be rediscovered. Subsystem
detail belongs in its canonical doc (`SPEAKER.md`, `I2S_ARCHITECTURE.md`,
`MOTOR.md`, `TESTING.md`); this file holds the cross-cutting rules and the
negative results.

Each item is tagged so hypotheses are never mistaken for facts:
**[PHYS]** physically validated · **[SRC]** source-verified · **[ARCH]**
architectural decision · **[RULE]** workflow rule · **[NEG]** failed approach ·
**[OPEN]** unresolved.

---

## 1. Real-time firmware rules

### [RULE] High-rate diagnostics must NEVER be unconditional in a real-time path
The single most expensive bug of the speaker investigation. `MusicMotorController::
maybePrintDiagnostic()` gated only on motor **state**, not on `debugLoggingEnabled`
— so ~810 bytes every 150ms (~5.4KB/s) streamed whenever the motor was active.

UART0 at 115200 carries only ~11.5KB/s. Once total output exceeds line rate,
`Serial.printf` → `uart_write_bytes()` **blocks** waiting for TX ring space.
Measured consequence: `maxLoopUs = 7,987,260` (~8 seconds for one `loop()`).

Verbose diagnostics must be opt-in, gated behind a debug/service flag, and
preferably **queried on demand rather than continuously streamed**.

### [RULE] UART TX backpressure can break things that look unrelated
A blocked `loop()` breaks every cooperatively-serviced task at once:
- speaker TX feeding (playback slows — position advances only when serviced)
- serial **RX** draining (inbound bytes lost to FIFO overflow)
- motor/LED responsiveness

Symptoms appear in subsystems that are themselves blameless. **Measure loop
timing before blaming a peripheral.**

### [RULE] TX backpressure and RX overflow are different failures
Do not conflate them.
- **TX backpressure** — we produce output faster than the line drains; the
  writer blocks.
- **RX overflow** — inbound bytes arrive faster than we read; bytes are dropped.

Both were present here, and the second was *caused* by the first.

### [RULE] Rollover-safe is not the same as stale-caller-safe
The Arduino idiom `if (now - lastEventMs >= TIMEOUT)` is unsigned specifically so
it survives the 49-day `millis()` rollover. That property is real, and an audit
that checks only for it will pronounce the code correct. It says nothing about a
second, much more common failure:

```c
loop() {
    unsigned long now = millis();   // sampled at the TOP
    pollSerialDispatcher();         // ...stamps lastByteMs = millis()  <-- LATER
    updateBenchAudio(now);          // compares a STALE now to a FRESH stamp
}
```

If the millisecond tick advances between those two points, the stamp is **1ms
newer than `now`**, the subtraction underflows to ~4,294,967,295, and the timeout
fires **instantly**. This cost roughly a week of misdirected investigation on the
WAV loader: it presented as random stalls at unrelated byte offsets (0/120/240/
480/600), which read convincingly as UART RX overflow, so buffer sizes and host
transport were blamed and repeatedly "fixed" with no effect. **No bytes were ever
being lost.**

- **[RULE]** Any `now` threaded down from the top of `loop()` and compared
  against a timestamp written later in that same iteration is suspect.
- **[FIX]** Either re-read `millis()` at the point of comparison, or compare via
  a signed cast — `(long)(now - since) >= (long)threshold` — which reads a
  slightly-ahead stamp as "no time has passed" while still handling rollover.
  See `elapsedAtLeast()` in `BenchAudio.cpp`.
- **[RULE]** When a symptom looks like data loss, prove bytes were actually lost
  before designing around it. Here the receiver was aborting itself, and the
  abort *caused* the apparent loss.

### [SRC] Console serial architecture
`Serial` = `HardwareSerial` on **UART0** (`ARDUINO_USB_MODE=0`), reaching the host
through an external **CH343** bridge. Buffering is **128-byte hardware FIFO +
software ring** (core default **256 bytes**, `HardwareSerial.cpp`).
`setRxBufferSize()` works only **before** `begin()` — it is a silent no-op after,
and it *returns* the size actually in force, so read that value rather than
assuming the request was honoured. At 115200 the hardware FIFO fills in
**~11.1ms**, so a blind, unacknowledged sender will eventually outrun any finite
buffer during a loop stall.

**But note:** this was *not* what broke the WAV loader — see the stale-caller
rule above. The buffer analysis was sound in the abstract and still wrong about
this specific bug. Flow control (one bounded chunk in flight, advanced only by an
ACK carrying the exact byte offset) is what makes a stall cost latency instead of
data; buffer size alone never can.

### [ARCH] Single `Serial.read()` owner invariant
`pollSerialDispatcher()` in `main.cpp` is the **only** reader of the console.
This exists because two independent readers previously raced and stole bytes.
Anything needing console input must be routed through that one owner, never by
adding a second reader.

---

## 2. State authority: Body vs Touchscreen

### [PHYS] The touchscreen re-asserts state and wins
Observed directly: `musicmotor off` issued from the debug console was overridden
moments later because the connected display re-asserted `AUDIO_MOTOR ON` over the
link. A test "baseline" was silently contaminated — the motor kept running while
the condition was believed to be motor-off.

### [RULE] For touchscreen-synchronized state, drive it from the touchscreen
For any user-facing state mirrored to the display (`AUDIO_LED`, `AUDIO_MOTOR`,
LED mode, brightness, mute, mic sensitivity), use the canonical Body↔Display
state path. Do not fight it from the debug console. Console commands remain
correct for engineering-only concerns the display doesn't mirror.

### [RULE] Verify the condition before judging a test
Confirm from Body logs that state actually took effect — and for motor tests,
that the motor is **physically moving or physically still** as intended — before
accepting any listening result.

### [PHYS] "Feature enabled" ≠ "output visible"
`MotorPowerGuard` in `FULL_MUTE` mode calls `setMuted(true)` when the motor
requests power, so **LEDs go dark while the Audio Reactive flag stays ON**. This
looked exactly like Audio Reactive disabling itself and nearly produced a false
diagnosis. Always distinguish *feature state* from *temporarily suppressed
physical output*.

---

## 3. Audio architecture — current validated truth

Canonical detail lives in `SPEAKER.md` / `I2S_ARCHITECTURE.md`. Summary:

- 16kHz, **32-bit shared slots**, single I2S controller serving INMP441 RX +
  MAX98357A TX **[ARCH]**
- Production speaker TX chunk = **256 frames** (~16ms) **[PHYS]**
- MAX98357A `GAIN`→GND = **12dB**, approved **[PHYS]**
- BTL output on SPK+/SPK− — **never** ground SPK− **[ARCH]**
- `musicmotor` diagnostics **OFF by default** **[PHYS]**

### [SRC] Speaker producer is loop-serviced
`feedSpeakerChunk()` runs **at most once per `loop()`**, and the PCM read position
advances **only by frames the DMA actually accepted**. Therefore playback rate is
coupled to loop rate: at 256 frames, `loop()` must sustain **≥62.5 Hz** to play in
real time. Below that the song genuinely *slows* (silence fills the shortfall) —
it does not merely glitch.

### [PHYS] Two confirmed production root causes
1. **64-frame feed (~4ms runway)** → underwater/glitchy playback. Fixed by 256
   frames (~16ms). Proven by a live mid-playback 64→256 A/B that cleared the
   audio instantly.
2. **Unconditional MusicMotor diagnostics** → UART TX backpressure → blocked
   `loop()` → playback slowed under Audio Motor. Fixed by gating
   `maybePrintDiagnostic()` behind `debugLoggingEnabled`.

Validated A/B/C/D (speaker only / +Reactive / +Motor / +Motor+Reactive): **all
PASS**, D being the full production workload with touchscreen connected.

### [ARCH] Speaker scheduler redesign is NOT required
Current physical evidence does not justify 512-frame chunks, multi-chunk refill,
a FreeRTOS audio task, or a second I2S controller. Revisit only with new evidence.

---

## 4. Failed approaches — do not repeat without new evidence

| Tried | Why | Result | Revisit when |
|---|---|---|---|
| Replacing the speaker | Suspected transducer | **[NEG]** Same distortion on two speakers | New transducer-specific evidence |
| Isolated clean 5V to the amp | Suspected shared-rail noise | **[NEG]** No meaningful change | Measured rail sag correlates with a symptom |
| PCM packing / channel A/B | Suspected 16→32-bit packing | **[NEG]** Bit-level trace proved packing correct | Never — verified below |
| Larger software UART RX buffer (8192) | Suspected ring overflow | **[NEG]** No change; loss is in the 128-byte **hardware** FIFO | Only alongside a fix for loop stalls |
| Host chunk size / pacing / `flush()` / DTR / timeout variants | Suspected host transport | **[NEG]** None fixed the loader — correctly so: the fault was the device's own stale-timestamp abort (§1), not transport | Resolved; do not re-run |
| Removing device progress ACKs | Suspected added TX cost | **[NEG]** No change | — |
| Blaming motor choreography for the slowdown | Motor correlated with symptom | **[NEG]** Choreography is non-blocking (state+timestamp, incl. the 40ms reversal coast) | — |

### [SRC] TX packing is provably correct — do not reopen
`0x1234` → word `0x12340000` (memory `00 00 34 12`); `-12345` → `0xCFC70000`
(memory `00 00 C7 CF`). The amp reads the top 16 bits and recovers the exact
value in both cases. No byte swap, no sign-extension error, no slot-ordering
error. **[PHYS]** The MAX98357A consumes the **LEFT** slot (RIGHT-only produced
silence).

### [PHYS] Hardware capability was proven independently
A standalone ESP32-S3 + fresh MAX98357A + speaker, using a simple **16-bit** TX-only
I2S path, played the test WAV perfectly. That isolated the fault to Sunny's
software/scheduling rather than the amp or speaker. (Bench project is
`projects/speaker-bench-test/` — reference only, **never** production.)

### [PHYS] Speaker → mic → Audio Motor feedback is real
During bench playback the mic hears the speaker and drives MusicMotor. Expected;
account for it when interpreting motor behavior during audio tests.

---

## 5. Testing methodology that worked

- **[RULE]** Preserve a known-good baseline; change **one variable at a time**.
- **[RULE]** Separate *physically validated* from *source-reasoned*. Never
  present a hypothesis as a fact.
- **[RULE]** Prefer **live runtime A/B** over reflash-per-variant — the 64→256
  switch mid-playback was the single most convincing piece of evidence produced.
- **[RULE]** Never report success without explicit **device** confirmation. A host
  script reaching its final line proves nothing; an earlier loader printed a
  success/hold message after a fixed wait and produced a completely false
  "playing" report.
- **[RULE]** Keep the real production workload (touchscreen, LEDs, motor)
  connected when validating; a quiet bench state hides load-dependent bugs.
- **[RULE]** Use standalone hardware isolation when a fault won't localize.
- **[RULE]** Once something physically works, stop redesigning it.

---

## 6. Tooling lessons

- **[RULE]** Serial port ownership is exclusive — one process at a time. A
  forgotten background bridge silently blocks flashing and testing.
- **[RULE]** Opening a serial port toggles DTR/RTS and **resets the ESP32**,
  wiping PSRAM. To keep a loaded buffer alive, hold one connection open rather
  than reconnecting.
- **[RULE]** Never `pkill -f <pattern>` where the pattern matches the invoking
  shell's own command line — it kills the shell and produces confusing exit
  codes and phantom "still running" readings. Scope the pattern or kill by PID.
- **[RULE]** Stage explicitly. Never `git add .` / `git add -A`. Exclude WAV/song
  assets, the standalone bench project, scratchpad logs, and `node_modules/`.
- **[RULE]** Other sessions may have working-tree changes — check before any
  destructive git operation.
- **[RULE]** Untracked files are not recoverable from git. `BenchAudio.cpp` was
  overwritten while untracked and its original form is permanently lost.

---

## 7. Protected baseline — preserve in future work

Do not alter without concrete justification and physical re-validation:

- Body as the **real-time hardware controller** (LEDs, effects, buttons, motor
  and choreography, mic, Audio Reactive, Audio Motor, speaker, mute, brightness,
  power guarding, hardware-readiness state)
- Body↔Display link protocol: PING/PONG, `GET_STATUS`, unsolicited `STATE` pushes
  on real change, reconnect resynchronization
- Touchscreen state synchronization and its authority for user-facing state
- Physical button integration and its parity with touchscreen control
- **`SPEAKER_CHUNK_FRAMES = 256`** and the **`maybePrintDiagnostic` debug gate**
- Shared INMP441 + MAX98357A I2S (32-bit slots, 16kHz)
- Motor choreography and `MotorPowerGuard` behavior
- Short boot; deep service diagnostics available but **never auto-running**
- Single `Serial.read()` owner invariant

---

## 8. Constraints for future Raspberry Pi / LLM work

Constraints only — the Pi architecture is **not** designed yet, and no transport
(UART/Wi-Fi/I2C/etc.) has been chosen.

- Body should remain the real-time hardware controller unless there is a
  concrete reason otherwise.
- A Pi must **coexist with** the existing touchscreen state architecture — adding
  a third control source requires an explicit authority/state-sync model, since
  two sources already conflict today (§2).
- Pi communication must **not** introduce blocking or high-volume traffic into
  critical Body paths. This session proved a single chatty diagnostic stream can
  stall the main loop for seconds.
- Audio transport must respect the existing shared I2S architecture and the
  loop-serviced speaker producer (§3).

---

## 9. Open issues

- **[CLOSED 2026-08-21] BenchAudio / WAV loader.** Now a framed, acknowledged
  protocol; two full 2,880,000-byte loads completed in ~292s each with identical
  `peak=29490 rms=12573.7`. Root cause was the stale-caller timestamp bug (§1),
  **not** UART data loss. See `SPEAKER.md` for the protocol and measurements.
- **[CLOSED 2026-08-21] Parser safety.** The invariant below is now structural:
  `isBenchAudioReceiving()` stays true across BenchAudio's entire ownership
  window, including between chunks and through the whole post-abort `DRAIN`,
  which discards residual bytes until the line is provably quiet. Physically
  re-tested by cutting a chunk short and then blasting 6,000 further bytes of PCM
  containing 16x `k`, 35x `6`, 31x `2`, 22x `3`, 23x `5`, 15x `f`, 32x `?` and
  17x `\n`: **none** were interpreted, and the parser was usable afterwards.
  > **PERMANENT INVARIANT: raw binary audio must NEVER be interpreted as Sunny
  > commands.** Binary mode requires exclusive byte ownership, explicit framing,
  > and a safe abort that quarantines residual bytes.
- **[OPEN] `music1` bypasses the speaker volume ladder** — `songSample()` uses
  `note.amplitudeFraction` directly, so `speaker volume` has no effect on it.
  Cosmetic; deliberately not bundled into the speaker fix.
- **[OPEN] Residual speaker buzz/hiss** — pre-existing, separate from the two
  fixed root causes. See `SPEAKER.md`.

---

## 10. Repository & cross-project conventions (evidence-based)

### [SRC] "DBCODE" is the repository name, not a separate codebase
Git history: `2a41d77 refactor: rename repository from MICROCONTROLLERS to DBCODE`.
There is **no** separate "SUNNYCODE" codebase and no distinct
"DBCODE/SUNNYCODE integration" workstream — the name refers to this repo after a
rename. Future sessions should not go looking for a merge/compatibility layer
that does not exist.

### [ARCH] Project boundaries
- **Body:** `projects/sunflower-esp32-s3` (ESP32-S3) — real-time hardware owner
- **Display:** `projects/sunny-display-esp32` (ESP32-WROOM-32E) — UI/rendering

Separately buildable, separately flashed. They function as one Sunny system but
the separation is deliberate — preserve it.

### [RULE] Shared-protocol changes ship as PAIRED commits
The history shows this convention explicitly:
```
7af3b56 checkpoint: add real Sunny hardware status (body)
6fd5234 checkpoint: add real Sunny hardware status (display)
0391e29 checkpoint: calibrate Sunny mic sensitivity and live level (body)
0eb31a0 checkpoint: calibrate Sunny mic sensitivity and live level (display)
```
When a change touches the Body↔Display protocol (a new `STATE` field, a new
command, changed control semantics), **both sides are updated in the same
milestone**, as two focused commits named for the same feature with a
`(body)`/`(display)` suffix. Protocol changes should be **additive** so a
temporarily-mismatched pair still interoperates.

### [SRC] Commit & tag conventions
- Commits: `checkpoint: <lowercase imperative description>` for validated
  milestones; `feat:`/`docs:`/`refactor:`/`chore:` otherwise.
- Existing tags: `sunny-v1-baseline`, `sunny-v1.1`, `sunny-v1.2-beta1`,
  `sunny-touchscreen-v1.2.5`, `sunny-audio-mode-v1-physical-validation`,
  `sunny-rev10.1-checkpoint`, `v1.0.0`.
- **Follow this convention** for any new tag rather than inventing a new scheme.

### [RULE] Checkpoint philosophy — save points before the next dungeon
The pattern the history actually follows:
```
working-tree experiment -> physical validation -> focused commit -> tag when a
milestone is genuinely safe to return to
```
Experimental work stays **uncommitted** until physically approved. A checkpoint
is a state you can confidently return to — so don't mix unrelated feature work
into one, and don't tag something as safe on the strength of a build passing.

### [RULE] Multi-controller state (future constraint)
Sunny must never end up with button state, touchscreen state, and Pi state as
three independent truths. Future control sources enter the **same canonical Body
state architecture** — see §2 for why (two sources already conflict today).

---

## 11. The touchscreen chapters — what Sunny's UI taught us

Sunny grew a face: a 2.8" ELEGOO/LCDWIKI E32R28T touchscreen on its own ESP32,
talking to the Body over one 4-wire harness. Exact protocol lines, pin tables and
calibration constants live in the Display project's canonical docs
(`projects/sunny-display-esp32/docs/DISPLAY_BODY_LINK.md` for the protocol,
`DISPLAY_HARDWARE.md` for hardware, `V1.2.5_TOUCHSCREEN_VALIDATION.md` for the
animation/stage-power-on milestone record). This section is the *why*.

### The touchscreen isn't a second brain

**Temptation:** it has a CPU, a screen, and a nice toggle widget. Let it hold the
state and tell the Body about it afterwards.

**What actually happened:** every real control on the Status screen refuses to
move on its own. Tap "Body Lights" and the display sends `BODY_LIGHTS ON`, then
*immediately undoes LVGL's own built-in toggle animation* and waits. The switch
only moves when a `STATE BODY_LIGHTS ON` line comes back from the Body. Same for
the 9-card LED mode grid, the brightness slider, the mic sensitivity slider, and
both audio toggles. **[SRC]** `main.cpp`'s `bodyLightsToggleEvent()` /
`syncBodyLightsToggle()` and its five siblings, called every `loop()` tick.

**Why:** if the display can show a state that the Body doesn't have, then Sunny
has two states, and the user is looking at the wrong one. Waiting one round trip
costs milliseconds. Being wrong costs trust.

**[RULE]** A display control may *request*. Only the Body may *confirm*. No
optimistic UI on anything the Body owns.

### Unified doesn't mean identical

**Temptation:** the physical Brightness button cycles 9 presets, so the
touchscreen slider should snap to those same 9 stops. Symmetry! Consistency!

**What actually happened:** the slider stayed smooth, `BODY_BRIGHTNESS <3-100>`
accepts *any* integer in range, and the Body's `currentBrightnessPercent` was
generalized from a preset **index** to a **percentage** so both interfaces write
the same single number. **[SRC]** `Controls.cpp`'s
`currentBrightnessPercent` comment says it outright: "no separate preset-index
state exists anywhere anymore."

**Why:** the two interfaces have genuinely different ergonomics. A physical
button can only mean "next"; presets are what makes that usable. A touchscreen
can mean "that much, exactly." Downgrading the slider to match the button would
throw away capability to buy a symmetry nobody asked for.

**[RULE]** Unified state ≠ unified interface. Every control surface may expose
the *best* interaction it can, as long as all of them end at one canonical value.

### The slider gets to be better than the button

The obvious follow-up question: if the touchscreen sets 63%, what does the
physical button do next?

**[SRC]** `brightnessUp()` advances to *the smallest canonical preset strictly
greater than the current actual value* — so from a touchscreen-set 63%, the next
physical press lands on **68%**, not on "wherever the button's own counter was."
`brightnessDown()` mirrors it. There is no button-side cursor to go stale,
because there is no button-side cursor at all.

That is the whole trick, and it generalizes: **[ARCH]** if a preset control is
implemented as *"find the next preset above wherever we actually are"* instead of
*"increment my private index"*, then a fine-grained control and a coarse control
can share one value forever without either surprising the user.

(`getBrightnessIndex()` survives only as a best-effort nearest-preset lookup for
status printing, and says so in its own comment. It is not authority.)

### One robot, one real state

Both directions run through the same door, and the display cannot tell them
apart — which is the point:

```
physical button ─┐                                  ┌─> hardware changes
                 ├─> canonical Body setter ──────────┤
touchscreen ─────┘   (setMuted / requestBaseEffect / └─> STATE push ─> display
                      setBrightnessPercent / …)                        redraws
```

**[SRC]** Verified control by control:

| Control | Body-canonical setter | Physical counterpart | Body authoritative? |
|---|---|---|---|
| Body Lights | `setMuted()` | Mute button (GPIO11), `MotorPowerGuard` | Yes |
| LED Mode (9) | `requestBaseEffect()` | Mode button single/double press, `AUTO_SHOWCASE` rotation | Yes |
| Body Brightness | `setBrightnessPercent()` | Brightness button (GPIO17) | Yes |
| Audio Reactive (LED) | `setAudioReactiveLedsEnabled()` | Button 4 short press | Yes |
| Audio Motor | `setAudioReactiveMotorEnabled()` | Button 4 long hold (both halves) | Yes |
| Mic Sensitivity | `setMicSensitivityPercent()` | *(none — touchscreen only)* | Yes |
| Mic Level | *(telemetry, read-only)* | — | Yes |
| Hardware readiness | `HardwareState.h` / `isMicReady()` / `isSpeakerReady()` | — | Yes |
| **Display brightness / theme** | *display-local, GPIO21 backlight PWM* | — | **No — display owns it** |

The last row is the only exception, and it's the right one: the panel's own
backlight and its Light/Dark/Party theme are properties of the *screen*, not of
Sunny. Everything Sunny-shaped is the Body's.

**[ARCH]** `AUDIO_MODE` in `STATUS` is a **derived** field
(`isUserAudioModeEnabled()` = `AUDIO_LED && AUDIO_MOTOR`), never a third stored
flag — so "unified audio mode" can't drift out of sync with the two things it
claims to summarize. The Status screen shows it as a small "AUDIO MODE ACTIVE"
label that appears only when both confirmed components are on. There is no third
toggle, because there is no third state.

**[ARCH]** Audio Reactive (mic-driven LEDs) and Audio Motor (mic-driven movement)
stay **independently addressable** from the touchscreen on purpose. Button 4's
long hold still moves both together as one gesture — and the display simply
receives two `STATE` pushes from it. One gesture, two truths, no special case.

### Don't let the debug console fight the touchscreen

**[PHYS]** During speaker testing, `musicmotor off` was typed at the Body console
to establish a motor-off baseline. The A/B was contaminated: the motor kept
running while the condition was believed to be off, and `AUDIO_MOTOR ON` was
observed asserted from the display side.

**[SRC]** What the source does establish: `musicmotor off` calls
`musicMotorDisable()` — a *mechanism-level* entry point that bypasses the
user-facing `setAudioReactiveMotorEnabled()` setter the touchscreen and Button 4
both use. Because `isAudioReactiveMotorEnabled()` is derived live from
`isMusicMotorControllerActive()`, the Body's change-detection notices and pushes
`STATE AUDIO_MOTOR OFF` — so the console action *is* mirrored. The state then
returns to ON only when something re-enables it through a real path: a
touchscreen tap, Button 4's long hold, `audiomode on`, or `musicmotor on`.

**[OPEN]** The display firmware has **no** unsolicited re-assert path — every
display→Body command in `LinkManager.cpp` originates from a touch event. So the
exact trigger that re-enabled `AUDIO_MOTOR` during that session is not
established from source; an operator tap on a visibly-toggling switch is the
most likely candidate, and from the Body's side it is indistinguishable from any
other legitimate request.

**[RULE]** The durable lesson survives either way: when you are testing state
that a live UI mirrors, **drive it from the UI**. Two control surfaces on one
value is a feature everywhere except inside an A/B test, where it is a variable
you forgot to hold still. Console commands remain correct for engineering-only
concerns the display doesn't mirror — and prefer the user-facing command
(`audiomode`) over the mechanism-level one (`musicmotor`) when both exist.

### "Enabled" and "currently visible" are different things

**[PHYS]** `MotorPowerGuard` in `FULL_MUTE` calls `setMuted(true)` before the
motor energizes and restores afterwards. LEDs go dark for the duration. The
Audio Reactive *flag* never moves.

The UI consequence is worth stating precisely, because it is not the same for
every control:

- **Audio Reactive toggle: stays ON.** It reflects `isAudioOverlayEnabled()`, the
  logical feature flag. Correct — the feature is still enabled.
- **Body Lights toggle: genuinely flicks OFF and back.** `BODY_LIGHTS` *is*
  `!isMuted()` by design (no second LED-enable state was ever created), and
  `MotorPowerGuard` moves exactly that flag. So the display faithfully reports a
  real, temporary mute. **[SRC]**

That is not a bug in either one. It's the difference between *"is this feature
turned on"* and *"is anything lit right now,"* rendered honestly.

**[RULE]** A UI reflects authoritative feature state. It must never infer state
by looking at whether the hardware happens to be producing output at that
instant.

### Loading screens should tell the truth

**Temptation:** Sunny's boot really did take ~56-59 seconds, almost entirely two
blocking bring-up diagnostics. A 60-second progress animation matched it, so the
first Loading screen was exactly that — a local timer walking a keyframe table.

**What actually happened (two paired commits, `e653115` body / `933fbfa`
display):** the *boot* got fixed first, then the screen stopped lying about it.

- `setup()` now does only always-fast essential init and returns, so
  `updateLinkManager()` services UART immediately instead of the link being dark
  for a minute. A small `BootSequence.cpp` state machine advances the two
  remaining short self-checks — mic sample verification (~350ms) and the motor
  bring-up (~750ms) — **one stage per `loop()` tick**, so each readiness flag
  becomes observable *as it flips* rather than all arriving in one batch. **[SRC]**
- The Loading screen's stages are now gated on `isBodyLedsReady()` /
  `isBodyMicReady()` / `isBodyMotorReady()` / `isBodyBootComplete()`. **[PHYS]**
  Real cold boot: full progression in ~5s.
- The stage table has **four** stages, not eight, because only three genuinely
  distinct real moments exist after "waiting for Body" — `LEDS_READY` and
  `SPEAKER_READY` resolve together, `MOTOR_READY` and `BOOT_COMPLETE` resolve
  together. Speaker readiness is folded into the LEDs stage's secondary text
  rather than inventing a stage nothing drives. **[SRC]**
- A 400ms per-stage **legibility floor** keeps each claim readable. It is a
  presentation floor, not a stall: the claim is already true for the whole dwell.
- A 10s timeout shows "Body Offline / Standalone mode" and continues into Home,
  because Loading must never hang on a link that may not physically exist.

**[RULE]** A progress bar is a claim about reality. Either drive it from real
events or don't draw it. And if reality only has three moments, don't draw eight.

### Service mode is Sunny's BIOS

The ~25s `runHardwareTestSequence()` and ~30s `runMicRetest()` were not deleted —
they were **unhooked from normal boot** and are now invoked on demand via
`hardwaretest run` / `micretest run`. **[PHYS]** Validated: both run their full
original sequence and return to clean normal operation, and a follow-up reboot
confirms neither auto-runs.

**[RULE]** Normal boot = use the robot. Diagnostics = intentionally inspect the
robot. Deep tests are valuable *and* they are not a startup cost every user pays
every time. Keep them intact, keep them callable, keep them out of the way.

### The UI should ask the hardware, not guess

The Status screen's Hardware panel shows five rows, and every one of them is the
Body's answer, not the display's opinion. **[SRC]** `syncHardwareStatus()`:

- The **ESP32-S3 row is itself the connectivity indicator** (ONLINE/OFFLINE from
  `isBodyLinked()`). There is deliberately no separate "Body Link" row — on a
  320×240 panel, a row that duplicates what another row already implies is worse
  than no row.
- The other four rows show **`--`, not `READY`**, whenever the link is down *or*
  that specific field hasn't been confirmed yet. A grey dash is a true statement.
  A green READY nobody verified is a lie with good manners.
- Mic Level shows **OFFLINE** rather than freezing on its last value when the
  link times out.

**[ARCH]** Each readiness field is documented for what it *genuinely* proves, and
the claims are deliberately narrow: `LEDS_READY` means `NeoPixel::begin()`
returned true (WS2812 has no feedback line — nothing proves an LED lit).
`MOTOR_READY` means the DRV8833 bring-up commands were issued without a
firmware-level error (open-loop — no encoder, no current sense, nothing proves
the motor moved). `MIC_READY` was *upgraded* by the boot rework from "I2S
initialized" to "real non-zero samples observed." `SPEAKER_READY` means its I2S
path initialized, not that sound was heard.

**[RULE]** Write down what a green light actually proves, next to the code that
lights it. Otherwise the UI quietly inflates every claim by one level.

### Once the picture is approved, stop improving the pieces

**[ARCH]** The UI was designed in SunnyUI at desktop scale and brought to
320×240 as **one uniform master-scale of the whole approved composition** — not
by re-laying-out each element to taste. Even the touch targets came through that
transform: `main.cpp` records nav hitboxes derived from SunnyNavBar's measured
percentage hotspots mapped through the master-scale transform (scale 240/759,
x-offset 17.71) and then *overlay-verified against the rendered reference PNG* —
not eyeballed.

**[RULE]** Approved composition is the visual source of truth. Implementation
reproduces it; it does not renegotiate it one widget at a time because the
layout engine made another arrangement easier.

**The honest exception:** *visual fidelity* and *interactive implementation* are
different jobs.

- **HOME** is a layered composition of approved rendered art — baked background,
  the shared header image, one Sunny sprite layer — because it's a picture.
- **STATUS and DIAG** could not be pictures. They needed real switches, a 3×3
  card grid, live sliders and a scrolling viewport, so they are LVGL re-flows
  that *preserve the approved styling language* (panel radius, palette, type
  hierarchy, control shapes) rather than the approved pixel positions.
- The **shared header/nav is identical on all three screens** — same art, same
  position, same 3 hitboxes at the same coordinates. Muscle memory is a feature.

**[PHYS]** And physical judgment overrides both: 320×240 is brutally constrained,
several layouts that read fine in a browser preview were rejected on first look
at the real panel, nothing renders below the measured y=235 safe line, and
hitboxes are padded 2-8px past their visible bounds for resistive-finger
forgiveness. Judge UI on the panel, not the monitor.

### Layers are a design decision, not an accident

**[ARCH]** STATUS/DIAG stack back-to-front: cream screen → hanging potato-banner
tails → the white settings panel → the stage beam/truss/nav art → nav hitboxes.
So the banners hang *behind* the panel and get cropped wherever it's opaque, the
beam and nav stay in the foreground and tappable, and the panel scrolls
underneath all of it. Both header bands are **clipped windows onto the one
existing header image**, not a second asset — zero extra flash.

**[PHYS]** This was learned the hard way. During stage power-on, a newly created
LVGL child stacks above every earlier sibling by default, so the stage frame was
created after Sunny's sprite and silently covered his head — a "rendering bug"
that was purely z-order. Fixed structurally with `lv_obj_move_to_index()`.

**[RULE]** In LVGL, creation order *is* z-order. Any object inserted after
initial screen construction must have its layer position stated explicitly, not
assumed.

**[RULE]** Related, from the same family: DIAG's theme picker once tracked its
own "which card looks selected" integer alongside the real `currentThemeMode`,
and the two diverged — DIAG showed Light highlighted on a Dark boot. One real
value gets one owner. This is the same lesson as §2, wearing a different hat.

### Flash space is a budget, not a suggestion

**[SRC]** Current Display build (`.pio` artifacts, 2026-08-18):

- Flash: **1,223,184 / 1,310,720 bytes (93.3%)** of the `app0` partition
- Static DRAM: ~115,372 / 327,680 bytes (~35%)
- The module has 4MB flash and **no PSRAM**.

Only four images are baked into firmware (loading logo, idle sprite, home
background, shared header) — each because it must be resident before any SD read
could happen, or is small enough not to matter. **Every animation frame** —
Headbang, Gyrate, Rage, Rail Rider, and all 55 stage power-on lighting states,
~5.8MB total — lives on the microSD card and is streamed at runtime. Firmware
holds only the small per-frame metadata tables: path, hold time, crop offset.
Never pixels.

**[PHYS]** The numbers force it: a single 93KB full-RGB565 stage buffer failed to
allocate (largest contiguous block measured 86,004B after SD init), which is why
the assets are I8/shared-palette; baking one animation family into flash would
have blown the budget outright.

**[RULE]** New Display assets are **microSD-first**. Adding a baked `.c` pixel
array is a deliberate, justified decision — not a default. **[OPEN]** This is
enforced by convention (converters write to an SD output dir + a metadata
header), not by a build check; audit any asset addition by hand.

### The plug that carries power and words still can't flash the chip

**[PHYS]** The touchscreen's 4-pin P2 "Serial Port" connector carries the entire
integration: +5V from Sunny's rail, ground, and TXD0/RXD0 to the Body's
`Serial1`. One harness. Touchscreen USB-C disconnected. 32/32 PING/PONG, 8/8
GET_STATUS, zero desyncs over ~95s with the full animation family running.

Two things that connector still is **not**:

1. **A programming port.** ROM-bootloader flashing needs more than TX/RX — it
   needs the auto-reset dance on EN and GPIO0 that a USB-serial bridge drives via
   DTR/RTS. P2 has four pins and none of them is a boot-mode control. Flashing
   still means: unplug P2, plug in USB-C, flash, unplug USB-C, replug P2. **[SRC]**
2. **An OTA path.** The board's partition table *does* carry `otadata` + `app0` +
   `app1` (1.25MB each), so an application-level self-update is structurally
   possible someday. **[OPEN] Nothing implements it. There is no UART OTA.** Do
   not describe one as existing.

**[RULE]** Keep "ROM bootloader flashing" and "application-level self-update"
separate words. They need different hardware and different code, and conflating
them is how a future session promises a feature that doesn't exist.

**[PHYS] And the safety rule that outranks all of it:** never connect the
touchscreen's USB-C and Sunny's external 5V at the same time. P2 pin 1's raw +5V
node has zero diode isolation from the Type-C VBUS pins — two driven sources on
one node risks backfeeding the USB host. (Separately: with USB-C connected, the
CH340's TXD contends with the Body's TX on the shared RXD0 net — measured as a
total block, 0/20 replies. Only the physical test could settle that; the
schematic alone couldn't.)

### Two projects, one feature milestone

Already covered in §10 — but the touchscreen is where the convention earned its
keep. Every cross-boundary feature shipped as a paired commit named for the same
milestone (`(body)` / `(display)`), and every protocol change was **additive**:
new `STATE` fields and new commands, never a redefinition of an existing one. A
temporarily-mismatched pair still interoperates — a display that doesn't know a
field just ignores the line.

**[OPEN]** There is currently one live asymmetry to be aware of: the Body's
working tree pushes `STATE SPEAKER READY|PLAYING|ERROR` and accepts
`SPEAKER_TEST SAMPLE` (uncommitted speaker-session work), while the Display
firmware has no handler for it and logs it as unrecognized. Harmless by design —
additive changes degrade quietly — but the Display half of that milestone is not
written yet.

### The Pi doesn't get its own imaginary Sunny

See §8 for the full constraint list. The one-line version, now earned rather than
theorized: buttons and touchscreen already converge on one canonical Body state,
and it took real work to keep it that way. A Raspberry Pi joins that architecture
— it *requests* changes and *observes* authoritative state. It does not keep a
private copy of what it thinks Sunny is doing.

Transport is undecided and stays undecided until the Pi architecture session.
