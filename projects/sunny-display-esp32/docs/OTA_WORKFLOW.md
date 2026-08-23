# Sunny Display — Local Secrets & OTA Workflow

> Status: **secrets convention established. OTA not yet implemented.**
> The upload-command sections are filled in when OTA lands, after the
> dual-OTA partition migration.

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
