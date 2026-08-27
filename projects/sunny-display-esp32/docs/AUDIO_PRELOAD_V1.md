# Sunny Audio Preload V1 — Display SD → P2 → Body PSRAM

**Status: V1 FALLBACK / BENCH PATH. Not Sunny's canonical Audio Library.**

    Display B microSD
      -> WAV enumeration + validation (16 kHz / 16-bit / mono PCM)
      -> AUDIO_LOAD over P2
      -> existing Body BenchAudio framed loader (BW / ACK / BE)
      -> Body PSRAM
      -> existing Body PCM playback -> MAX98357A -> speaker

This is **preload-then-play**, deliberately NOT live streaming. Live PCM would
need ~32,000 B/s sustained (~320,000 baud floor before framing) on a UART that
is also the debug console; that was audited and rejected. See "Rejected
alternatives" below.

## Roadmap decision — the Pi owns the Audio Library

The future Raspberry Pi is planned to become the canonical owner of **song
storage, the Audio Library, metadata, networking/import, and any future
remix/effects services**. The touchscreen stays a **UI/controller**; the Body
ESP32 stays authoritative for **real-time speaker/I2S/hardware control**.

This preload path is therefore preserved as a **fallback / bench / Pi-absent
playback route**, not extended into library infrastructure. Do not grow it.

## Hard requirements discovered the hard way

### 1. P2 Serial1 RX ring MUST be 2048 B

    Serial1.setRxBufferSize(2048);   // MUST precede Serial1.begin() -- silent no-op after
    Serial1.begin(LINK_BAUD, SERIAL_8N1, LINK_PIN_RX, LINK_PIN_TX);
    noteBenchAudioP2Ring((uint32_t)p2Ring);   // report the REAL size, not the request

The loader derives its chunk bound as **a quarter of the receive ring**. That
bound was originally computed from UART0's 8192 B ring while payload actually
arrived on Serial1's **256 B default** -- i.e. 512-byte chunks into a 256-byte
buffer. At 115200 that ring holds ~22 ms, so any Body loop stall (LED show,
`i2s_read` up to 20 ms, motor work) destroyed payload bytes.

Symptom: `rx-timeout` mid-transfer at a NON-chunk-aligned offset (observed at
854,399 of 2,880,000 = 29.67%), because the Body received part of a chunk,
never reached `expectedChunkBytes`, never ACKed, and hit its 15 s stall timeout.

`benchAudioMaxChunkBytes()` now selects the ring **per active transport**, so
USB keeps its 8192 B ring and P2 uses its own. Confirmed on boot:

    [LINK] UART1 ready (RX=GPIO12 TX=GPIO13 @ 115200 baud, RX ring 2048 B, P2 maxChunk 512 B)

### 2. The Display MUST be comprehensively silent during a preload

**The Display's P2 link IS UART0** -- the same wire as every `Serial.printf`.
Any ordinary log line emitted between `AUDIO_LOAD` and `COMPLETE` is injected
straight into the Body's framed stream.

The Body's HEADER accumulator overflows at **48 non-newline bytes**. A single
39-character `[UI] status sync LED_MODE=PETAL_BREATHE` landing in the arming
window is enough. Symptom: `header-overflow at 0 bytes` on the **first** load
attempt, succeeding on immediate retry -- because the state-sync functions only
print when Body state has *changed*, which is true right after navigating to
the AUDIO screen and false by the retry.

`linkQuiet()` therefore gates **all** loop-reachable UART0 output, not just the
heartbeat: link diagnostics (`linkLogf`/`linkLogln`), link protocol TX
(`linkSend` -- PING/PONG/GET_STATUS/BODY_LIGHTS/AUDIO_LED/AUDIO_MOTOR),
`[UI] status sync`, `syncLedModeGrid()`, `logNavTouch()`, and the loop's
`unrecognized line` print. Animations are stopped before the transfer, so the
animation logger is unreachable.

**Ungated by design** -- the transfer protocol itself: `AUDIO_LOAD`,
`BW <offset> <size>`, the raw payload, `BE`, `AUDIO_ABORT`.

> Note the Body keeps transmitting telemetry while its RX is in loader mode, so
> the Display must not *answer* either -- an un-gated `PONG` mid-payload
> corrupts the transfer just as effectively as a debug line.

### 3. Failure must stay quiet past the Body's DRAIN window

The Body leaves DRAIN only after **400 ms of silence**. Resuming Display
diagnostics immediately would keep resetting that timer and hold it in DRAIN.
On failure the Display defers un-quiet by **800 ms**; a clean `COMPLETE`
un-quiets at once because the Body is already IDLE.

## Body is authoritative for playback and cache

The Body owns I2S, speaker volume, playback state and the PSRAM clip. The
Display never claims PLAYING because it sent `AUDIO_PLAY` -- it waits to be told:

    STATE PLAYBACK PLAYING  -> Display shows playing,  cache retained
    STATE PLAYBACK STOPPED  -> Display shows stopped,  cache RETAINED
    STATE PLAYBACK ERROR    -> Display CLEARS songLoadedName, shows "(Reload required)"

**PSRAM does not survive a Body reset.** Any Body reboot, reflash or power-cycle
destroys the cached clip while the Display stays powered and still believing it
is cached -- so it sends `AUDIO_PLAY` forever and the Body correctly answers
`Refused -- nothing loaded yet`. Honouring `STATE PLAYBACK ERROR` is what makes
the pair self-healing: the next PLAY performs a fresh preload.

Ordinary STOP and natural end-of-song **must not** clear the cache; only a
failed transfer or a Body-reported ERROR does.

## Characteristics at 115200 (unchanged, and adequate)

    payload            2,880,000 B PCM (44-byte WAV header stripped by the Display)
    chunk              512 B, ACK-paced, exactly one in flight
    measured duration  ~4 min 40 s   (~11.3 KB/s)
    Display RAM cost   512 B static chunk buffer -- no large allocation,
                       no impact on the 52,224 / 45,044 animation buffers
    Body storage       PSRAM, one song cached at a time, 4 MB loader ceiling

**Do not optimise this without a concrete requirement.** 460800/921600 were
audited and deferred: the proven path meets the fallback requirement.

## Rejected alternatives (audited, do not revisit without new evidence)

- **Live PCM streaming over P2** -- needs ~320,000 baud before framing on a UART
  shared with the console and the `SFX` parser; would require strict binary
  framing, parser isolation, logging suppression, TX ring changes, a Body ring
  buffer, backpressure and new failure recovery. Too many simultaneous changes
  on a link with real command/debug duties.
- **Body-local microSD** -- the Body has no SD hardware; adding it is a
  hardware change, not a firmware one.

## Known limitations

- One song cached at a time; selecting another replaces it.
- No partial-transfer resume -- a retry restarts from byte zero.
- Verification is size-only; there is no read-back/hash command for SD assets.
- Bounded failure/retry UX (one automatic retry, visible reason, Retry/Cancel)
  is **not yet implemented**; failures currently surface only as the loading
  state ending.
- The Display cannot be observed over USB while P2 is connected, so preload
  diagnostics are watched on the **Body's** USB console (`[AUDIO P2]` lines,
  which are deliberately USB-only and never sent over Serial1).

See also: [`ANIMATION_RENDERING_LESSONS.md`](ANIMATION_RENDERING_LESSONS.md)
(contiguous-memory rules), [`DISPLAY_BODY_LINK.md`](DISPLAY_BODY_LINK.md)
(P2 wiring and the USB-C/5V safety rule).
