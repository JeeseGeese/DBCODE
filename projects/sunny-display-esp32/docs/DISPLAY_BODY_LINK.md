# Sunny Touchscreen ↔ Body Controller Link

**Status: physically validated 2026-08-17.** Transport (PING/PONG, GET_STATUS)
and the first real hardware control (Body Lights) are both confirmed working
on real hardware, in the final wiring configuration. This document is the
authoritative record for both projects — the body project's docs should
point here rather than duplicate it.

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

```
PING                    -> PONG
GET_STATUS              -> STATUS BODY_LIGHTS=<0|1> LED_MODE=<name> MUTED=<0|1>
                            AUDIO_MODE=<0|1> BRIGHTNESS=<0-100>
BODY_LIGHTS ON|OFF      -> (no direct reply; see below)
(unrecognized BODY_LIGHTS arg) -> ERR unrecognized BODY_LIGHTS argument
```

The body also sends `STATE BODY_LIGHTS ON` / `STATE BODY_LIGHTS OFF`
**unsolicited**, any time the real state changes for any reason (a
`BODY_LIGHTS` command just applied, the physical Mute button, or
`MotorPowerGuard` saving/forcing/restoring mute around motor engagement) —
this is deliberately the *only* reply path for that command, so a physical
button change and a touchscreen-requested change both flow through the
exact same notification, and the touchscreen can never distinguish (or
need to) which one caused an update.

The touchscreen never optimistically shows a requested state as applied —
its Body Lights toggle only ever moves once a `STATUS`/`STATE` line
confirms it. The body is authoritative.

Heartbeat: the touchscreen sends `PING` every 3s (needed because an idle-
but-healthy link would otherwise emit no traffic at all to prove it's
alive); `isBodyLinked()` returns false after 8s of total silence.
`GET_STATUS` is requested once at boot and again every time the Status
screen is opened — not polled continuously.

## Body Lights (first real control, validated)

Reuses the **existing** mute state exactly — `Controls.h`'s
`setMuted()`/`isMuted()`, the same functions the physical Mute button
(GPIO11) and `MotorPowerGuard` already use. `BODY_LIGHTS ON` = `!isMuted()`.
No second LED-enable state was created; `LinkManager.cpp` on the body side
never touches the `muted` flag directly, only through `setMuted()`.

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
