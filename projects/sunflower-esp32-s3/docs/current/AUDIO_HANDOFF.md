# Sunny Audio — Session Handoff (SUPERSEDED 2026-08-21 — all items closed)

> **This file is a historical record of the session that fixed the two speaker
> root causes and left the WAV loader unfinished. Everything it lists as open
> was subsequently closed and physically validated. Where it disagrees with
> `SPEAKER.md` or `ENGINEERING_LESSONS.md`, those files are canonical.**
>
> **One conclusion in §3 was wrong and is corrected in place below — see the
> "CORRECTION" note on the timeout-bookkeeping item.**

**Status: committed at `sunny-audio-stable-v1`.** The two speaker fixes, the
framed BenchAudio loader, and the real-WAV A/B/C/D validation are all captured
in that checkpoint.

---

## 1. Physically validated production fixes (FROZEN — do not redesign)

### Speaker fix #1 — TX feed runway
`include/Config.h`: `SPEAKER_CHUNK_FRAMES` **64 → 256**

- 64 frames @16kHz = 4.0ms of audio per `feedSpeakerChunk()` call, and that runs
  **once per `loop()`** — so `loop()` had to sustain ≥250Hz or the TX DMA ran dry
  and `tx_desc_auto_clear` substituted silence (heard as underwater/glitchy).
- 256 frames = 16.0ms → requires only ≥62.5Hz.
- Proven by a **live runtime A/B mid-playback** (no reload, no reflash, same song/
  amp/speaker/volume/packing): switching 64→256 cleared the audio instantly.
- Supporting evidence at 64: `i2s_write` always returned in 7-20us and always
  accepted the full request — it never once blocked for DMA space, the signature
  of a perpetually starving buffer.

### Speaker fix #2 — UART TX backpressure
`src/MusicMotorController.cpp`, `maybePrintDiagnostic()`: now begins with
`if (!debugLoggingEnabled) return;`

- It previously checked only motor **state**, so `musicmotor debug off` never
  silenced it. ~810 bytes every 150ms (~5.4KB/s) streamed unconditionally
  whenever the motor was active.
- UART0 @115200 carries only ~11.5KB/s, so this alone consumed ~47% of console
  bandwidth. Once total output exceeded line rate, `Serial.printf` blocked inside
  `uart_write_bytes()` waiting for TX ring space, stalling `loop()`.
- Measured worst case: `maxLoopUs = 7,987,260` (~8 seconds per iteration).
- That starved the once-per-loop speaker feeder (playback audibly slowed under
  Audio Motor) and left the 128-byte UART **hardware** RX FIFO undrained
  (`uartFifoOvf=111`), which also broke binary loads.
- Motor choreography itself was audited and is genuinely **non-blocking**
  (state + timestamp, including the 40ms reversal coast). The blocking
  `motorForwardMs`/`motorReverseMs` (`MotorDriver.cpp`) are **boot-only**
  (`BootSequence`), never in the Audio Motor path.

### Physical A/B/C/D result (source: `music1`, production path)

| | Reactive | Motor | Result |
|---|---|---|---|
| A | OFF | OFF | PASS |
| B | ON | OFF | PASS |
| C | OFF | **ON** | PASS |
| D | ON | **ON** | PASS |

All four: normal speed, clear, no glitches/dropouts. **D was the full production
workload** — speaker + mic + LEDs + motor + UART link + touchscreen connected.
C and D were previously the failing conditions.

Quantitative confirmation in C: **69 real motor commands** executed with
**0 `rawNormalized` flood lines** — motor work fully exercised, diagnostic flood
absent, playback clean.

### Final hardware state
MAX98357A: `VIN`→5V, `GND`→common, **`GAIN`→GND = 12dB (approved)**, speaker on
SPK+/SPK−. Shared INMP441 RX + MAX98357A TX on one I2S controller, 32-bit slots,
16kHz. **No** second I2S controller, **no** FreeRTOS speaker task, **no** 512-frame
workaround, **no** scheduler redesign — not justified by the physical evidence.

---

## 2. Cleanup — ALREADY DONE this session

These were completed, not left pending (verify with `git diff` before trusting
any older note):

- `MUSIC_AMPLITUDE_FRACTION` **reverted 0.70 → 0.10**. Git history confirms 0.10
  was the pre-test production value. 0.70 was only so `music1` was audible enough
  to judge tempo. It is **not** part of the speaker bugfix.
- `Serial.setRxBufferSize(8192)` — **removed** (restored plain `Serial.begin`).
  The larger software ring did not fix the loader; the loss was in the 128-byte
  hardware FIFO, one layer below it.
- UART overflow counters (`g_uartBufferFull`/`g_uartFifoOvf`/`g_uartOtherErr`)
  and their debug print — **removed**.
- Per-section loop timing / `loopstats` / speaker rate counters — **removed**.
- Experimental PCM packing/channel A/B modes — **removed** (packing was proven
  correct by bit-level trace; see §4).

Body builds clean after cleanup: **RAM 23,264 (7.1%) · Flash 576,693 (8.8%)**.

### Separate, non-blocking observation
`music1` **bypasses the speaker volume ladder entirely** — `songSample()` uses
`note.amplitudeFraction` (= `MUSIC_AMPLITUDE_FRACTION`) directly, so
`speaker volume` has no effect on it. Worth a future cleanup; deliberately **not**
bundled into this checkpoint.

---

## 3. BenchAudio / WAV loader — RESOLVED 2026-08-21

> **RESOLVED.** The section below is preserved as the historical investigation
> record. The loader is now a framed, acknowledged protocol and is physically
> validated: two full 2,880,000-byte loads at ~292s each, identical
> `peak=29490 rms=12573.7`, parser usable afterwards, and zero binary bytes
> interpreted as commands during abort recovery. See `SPEAKER.md`.

Full 2,880,000-byte WAV load currently fails. Stall points across seven attempts:
**0 / 120 / 240 / 240 / 480 / 480 / 600 bytes**.

Individually ruled out by test (not assumption):
- post-`final.log` firmware instrumentation (removed → still failed)
- host-loader transport (chunk size, pacing, `flush()`, DTR, 5s vs 0.05s timeout)
- larger software RX buffer (8192 → still failed)
- device-side progress ACKs (removed → still failed)
- ~~timeout bookkeeping (audited: `millis()`-based, unsigned-wrap-safe, reset on
  every byte, correctly initialized — **not** firing spuriously)~~
  > **CORRECTION — this was the actual root cause.** The audit verified
  > *rollover* safety, which the unsigned form genuinely does provide, and
  > concluded from that the bookkeeping was sound. It did not test the
  > **stale-caller** case: `loop()` samples `now = millis()` before
  > `pollSerialDispatcher()` runs, so a byte consumed in that same iteration
  > stamps `lastByteMs` up to 1ms **ahead** of `now`. `now - lastByteMs` then
  > underflows to ~4.29 billion and fires the 15s timeout **immediately**. The
  > timeout *was* firing spuriously, on a race against the millisecond tick —
  > which is exactly why the stall offsets looked random. Rollover-safe and
  > stale-caller-safe are different properties. Fixed by `elapsedAtLeast()`.

Root mechanism is understood: `pollSerialDispatcher()` drains the FIFO once per
`loop()`; the 128-byte hardware FIFO fills in **11.1ms** at 115200. Loop stalls
far exceed that, so bytes are dropped before `Serial.read()` ever sees them.
Whether fix #2 alone is sufficient is **untested** — Audio Motor is OFF during a
load, so the gate could not have affected those runs.

> **CORRECTION.** This mechanism is real in general but was **not** what broke
> the loader. No bytes were being lost: the device was aborting itself via the
> stale-timestamp bug above, and the abort is what dumped residual PCM into the
> command parser. Both symptoms had the same single cause.

### MOST SERIOUS BUG — parser safety
After a binary abort, residual PCM reaches the normal command dispatcher. Observed
raw PCM triggering **emergency stop** (byte `0x6B` = `'k'`), **LED MAP**,
**MOTOR PRIORITY TEST**, and 7,375 `[CMD]` lines in one run (16,204 device lines
total) — the resulting print storm itself saturates TX.

> **PERMANENT SAFETY INVARIANT:**
> RAW BINARY AUDIO MUST NEVER BE INTERPRETED AS SUNNY COMMANDS.

### Next-session goal — small framed protocol
```
HOST: begin transfer + total byte count
BODY: READY
HOST: chunk with offset/size + binary bytes
BODY: ACK exact next offset          (repeat)
BODY: verify received == expected → COMPLETE
```
On abort: invalidate buffer, **discard/quarantine residual binary**, never feed
stale PCM to the parser, recover cleanly to console mode. Bounded chunks
(128–512 bytes) with acknowledgement — reliability over speed; a 2–5 minute load
is acceptable. **Do not overbuild a generic file-transfer system.**

---

## 4. Findings NOT to reopen

- TX packing is **correct** — bit-level trace verified: `0x1234` → `0x12340000`
  (mem `00 00 34 12`), `-12345` → `0xCFC70000` (mem `00 00 C7 CF`); amp reads the
  top 16 bits and recovers the exact value in both cases. No byte swap, no
  sign-extension error, no slot-ordering error.
- Speaker producer is **one-chunk-per-loop**; PCM position advances only by
  `framesWritten`; ≥62.5 iterations/sec required at 256 frames.
- **MotorPowerGuard FULL_MUTE** calls `setMuted(true)` when the motor requests
  power. LEDs go dark; the Audio Reactive **flag never changes**. Expected
  behavior, not a bug — do not confuse "LEDs dark" with "Reactive OFF".
- Console commands and **touchscreen state can fight**: the display re-asserts
  `AUDIO_MOTOR`/`AUDIO_LED` and wins. Use the **touchscreen as authoritative** for
  those states during testing.
- Standalone reference bench (`projects/speaker-bench-test/`, spare ESP32-S3
  `5C4C065917`) proved the amp + speaker + simple 16-bit I2S path produce clean
  audio — **not for production**, do not stage.

---

## 5. Remaining plan (in order)

1. Framed loader protocol + parser-safety fix (§3)
2. Load the real WAV: `/home/jeese/Downloads/sunny_soaring_test.wav`
   (16kHz / 16-bit signed PCM / mono / 90s / **2,880,000 bytes**)
3. Real-WAV A/B/C/D — touchscreen authoritative for Reactive/Motor
4. Full regression: mic level/sensitivity, Reactive, Motor, Unified Audio Mode,
   9 LED modes, Auto Showcase, brightness, buttons, motor, Loading/Home/Status/
   Diag, PING/PONG + GET_STATUS + STATE + reconnect, service diagnostics
   preserved and **not** auto-running
5. Build both projects; final source/diff audit
6. Commit — stage explicitly, **never** `git add .` / `-A`. Exclude: WAV/song
   assets, `projects/speaker-bench-test/`, scratchpad logs, `node_modules/`
7. Safe tag (check repo convention first; else propose `sunny-audio-stable-v1`).
   **The tag must not imply the WAV loader is finished.**
8. Do not push unless explicitly told

**After the audio safe version:** permanent mic record→playback, then DIAG
speaker controls (Play Test Tone / Play Audio Sample / Record Test Clip / Play
Last Recording), checkpoint again, then Raspberry Pi + LLM.

---

## 6. Session caveat worth knowing

An accidental over-deletion (~230 lines) occurred in `SpeakerTest.cpp` during
cleanup and was recovered from git. Verified afterward: function inventory vs
HEAD shows **nothing missing** (60 → 67, the 7 being intended additions), and all
protected subsystems (`AudioAnalyzer`, `LedEffects`, `MotorDriver`,
`MusicMotorController`, `AudioOverlays`, `BootSequence`, `HardwareState`,
`HardwareTest`, `MicRetest`, `AutoShowcase`) are untouched at source level.
`BenchAudio.cpp` is **untracked** and was overwritten, so its original form is not
recoverable from git — re-verify that area deliberately in the next session.
