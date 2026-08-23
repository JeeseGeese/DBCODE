# Sunny Display — Local Secrets & OTA Workflow

> ## STATUS: Wi-Fi / ArduinoOTA is **DEFERRED** (2026-08-23)
>
> **Reason: contiguous internal RAM pressure — NOT Flash capacity.**
> Flash was solved by the dual-OTA partition migration and that layout remains
> valid and useful. The blocker is DRAM. USB flashing remains the current
> known-good update method (~23 s, four hash-verified images).
>
> The preferred future direction is a **Raspberry Pi / external UART flashing
> bridge**, recorded here as deferred architecture only — not implemented.

## Why OTA was deferred — measured, not assumed

Three experiments, each ending on the same wall: **largest contiguous free
block**, the metric the Rage incident already taught us to respect (see
[`ANIMATION_RENDERING_LESSONS.md`](ANIMATION_RENDERING_LESSONS.md) Rule 1).

| experiment | outcome |
|---|---|
| always-on Wi-Fi, init before animation buffers | boot loop — LVGL OOM during screen construction |
| Wi-Fi compiled, radio never initialised | display buffer allocation **FAILED** |
| shared stage/display buffer + dormant Wi-Fi | booted, but largest block fell to **820 B** and animations degraded |

Key measured costs:

    compiling WiFi+ArduinoOTA (static .bss/.data)   +27,348 B
    WiFi.mode(WIFI_STA) alone (driver init)         ~49,024 B heap
    ArduinoOTA.begin() + mDNS                        ~5,000 B heap
                                                    ──────────
    always-on total                                 ~76,000 B

**Merely compiling networking is already fatal.** It drops the post-screen
largest block from 69,620 B to 42,996 B, below the 52,224 B display buffer —
so `hbBufDisplay` could not be allocated at all and every animation fell back
to the static sprite. The radio was never even switched on.

Always-on arithmetic, for the record:

    screens 78,520 + Wi-Fi 49,024 + display 52,224 + minimal prefetch 20,000
      = 199,768 B required
      vs 178,900 B available after SD
      short by ~20,900 B  -- even with the stage buffer deleted entirely

## The shared stage/display buffer — technically valid, still insufficient

The startup stage (47,756 B payload) and the animation display buffer
(52,224 B) have strictly non-overlapping lifetimes, so one allocation can
serve both. That was implemented with a clean single-owner handoff and it
**worked**: display buffer preserved, stage animation identical (51 states,
2 skipped, load avg 51 ms), zero faults.

It still failed the gate:

    prefetch      45,044 -> 32,756 B
    runtime free heap    ~17,200 -> 6,008 B
    runtime largest block  7,412 -> 820 B      (9x worse; below LVGL's ~2.5 KB
                                                transform scratch)
    RAIL   p50 72 -> 136 ms, mean 73.9 -> 123.7 ms   (a validated-smooth control)
    HB     p50 110 -> 195 ms, sdev 58.9 -> 142.6 ms
    syncReads 9 -> 51

Degrading a physically-validated control animation fails acceptance regardless
of the memory number. Rolled back.

> **General lesson (do not over-generalise):** large buffers whose lifetimes do
> not overlap should share storage rather than being allocated independently,
> *especially when contiguous internal RAM is the binding resource*. Ownership
> must stay explicit and single — one allocation, one owner, one free path.
> This is not licence for arbitrary buffer aliasing.

## What remains valid

- the dual-OTA partition layout (`app0`/`app1`, 2,031,616 B each) — keep it
- the secrets convention below — keep it
- `SUNNY_ENABLE_OTA 0` with the OTA code retained behind the flag, so the work
  is recoverable if the memory picture ever changes

---

> **Security policy:** see [`SECURITY_SECRETS.md`](SECURITY_SECRETS.md) — Sunny's
> implementation of the global NETWORKED CODE SECURITY RULE in
> `~/.claude/CLAUDE.md`.

## Local credentials convention

Real Wi-Fi (and later OTA) credentials live in **`include/secrets.h`**, which is
**gitignored**. A placeholder template is committed as
**`include/secrets.h.example`**.

### One-time setup per development machine

```bash
cd projects/sunny-display-esp32
cp include/secrets.h.example include/secrets.h
# edit include/secrets.h with your local Wi-Fi values
```

### Hard rules

- `include/secrets.h` is **never** committed, tagged, pasted into documentation,
  included in diagnostic reports, or printed to Serial.
- There are **no fallback credentials** anywhere in the source. An OTA-enabled
  build with no `secrets.h` must fail with a clear compile-time error telling the
  developer to copy the example — it must never silently join a default network.
- If OTA upload authentication is added, it uses this same convention
  (`SUNNY_OTA_PASSWORD` in the same local file), not a hardcoded literal.
- `.gitignore` enforcement is verifiable:
  `git check-ignore -v include/secrets.h` must report a match.

## Why Wi-Fi is optional at runtime

Sunny boots and runs completely without Wi-Fi. OTA is a **development
convenience, not a boot dependency**:

- no long blocking connection loop at startup
- touchscreen, animations, SD and the Body link all work with no network
- USB flashing always remains available as the recovery path

## Partition context

OTA requires the custom dual-OTA 4 MB layout (`app0`/`app1`, 2,031,616 B each,
SPIFFS removed). **That partition change must be applied over USB** — a running
firmware cannot rewrite the partition table it is executing from. This is the one
mandatory USB migration; afterwards OTA becomes the normal upload path, with USB
preserved permanently as fallback.

## Commands

### USB flash (recovery, and required for partition migration)

```bash
cd projects/sunny-display-esp32
pio run -t upload --upload-port /dev/ttyUSB0
```

### Serial monitor (auto-detects the CH340 port)

```bash
cd projects/sunny-display-esp32
pio device monitor --port "$(ls /dev/ttyUSB* | head -1)" --baud 115200
```

> The Display enumerates as a CH340 (`1a86:7523`) on `/dev/ttyUSB*`.
> The Body ESP32-S3 is a CH343 (`1a86:55d3`) on `/dev/ttyACM*` — check with
> `udevadm info -q property -n <dev> | grep ID_MODEL_ID` before flashing so the
> two boards are never confused.

### Wi-Fi OTA upload

*(added once OTA is implemented and proven)*
