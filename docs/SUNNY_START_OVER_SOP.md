# Sunny — Start-Over SOP (Emergency Playbook)

**Read this first if Sunny is broken, damaged, or gone.**

Plain English. No electronics expertise assumed. This document is a **map**,
not a manual — it tells you what to do next and which detailed document to
open. It does not repeat the engineering detail.

> **Status of this document (2026-08-27):** DRAFT. Sections marked
> **[GAP]** point at information that does **not yet exist** in the
> repository. They are listed honestly rather than filled in with guesses.
> See the Rebuildability Gap Plan for when each gap closes.

---

## 0. The 30-second version

1. **Stop powering Sunny** if anything smells burnt, is hot, or is smoking.
2. Work out whether this is a **repair** or a **rebuild** (Section 1).
3. Do **not** rebuild wiring from memory. Use the wiring documents (Section 7).
4. Bring subsystems back **one at a time**, testing each (Section 5).
5. The **repository is the source of truth**, never a surviving SD card.

---

## 1. First decision — repair or rebuild?

Find the line that matches what you are seeing.

| What you observe | What to do |
|---|---|
| Sunny powers up normally, one thing is broken (lights, motor, sound, screen) | **Repair that subsystem only** → Section 5 |
| Power is intermittent, anything is hot, burnt smell, melted insulation, visible smoke | **STOP. Do not re-power.** → Section 2 |
| Body board seems dead, wiring looks fine | **Replace/reflash the Body** → Section 6 |
| Screen is dead or blank, everything else works | **Replace/reflash Display + reprovision SD** → Section 6 |
| Several boards or much of the wiring is destroyed | **Full rebuild** → Section 4 |
| Sunny is completely gone | **Start from the BOM and rebuild package** → Section 3, then Section 4 |

If you cannot tell, treat it as the more serious case.

---

## 2. Safety first — before you power anything

Do these **in order**. Do not skip to plugging in a new board.

1. **Disconnect all power.** Unplug the 5V supply and every USB cable.
2. **Do not keep re-powering a system that failed.** If it browned out,
   smoked, or got hot, repeated attempts can turn a small fault into a
   destroyed board.
3. **Look before you test.** Check for: melted or discoloured insulation,
   loose bare wire strands, wires pulled off pads, bent or crushed
   connectors, anything metal resting across the board.
4. **Check polarity** on the power input and the speaker before reconnecting.
5. **Multimeter check required before power is restored** if any of the
   following are true:
   - anything overheated, smoked, or smells burnt
   - a wire came loose and you are not certain where it went
   - you replaced or resoldered anything on the power path
   - Sunny was browning out or resetting on its own

   With power **off**, measure resistance between **5V and GND**, and
   between **3.3V and GND**. A near-zero reading (a short) means **do not
   power on** — find the short first.

6. **Only after those pass**, reconnect power with nothing else attached.

> **Critical rule that has already caused problems:** never connect the
> touchscreen's USB-C **and** Sunny's external 5V at the same time. The
> touchscreen's P2 pin 1 is wired to its USB VBUS with no isolation diode.
> See `projects/sunny-display-esp32/docs/DISPLAY_BODY_LINK.md`.

---

## 3. Gather checklist

Before starting a rebuild, collect:

**Tools**
- Multimeter (not optional — see Section 2)
- Soldering iron, solder, flux
- Wire cutters/strippers
- Small screwdrivers
- USB cables: USB-C for the Body board, and the correct cable for the Display board
- microSD card reader for your computer

**Parts**
- Replacement boards and components — **exact specifications are in the
  canonical BOM** **[GAP: the canonical BOM does not exist yet]**.
  Until it exists, the verified part identities are in
  `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md` and
  `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md`.
- Spare wire and connectors
- Passive components (resistors/capacitors) — see Section 7

**Known-good software**
- A computer with the repository cloned
- PlatformIO installed
- A blank microSD card
- A known-good 5V power source

---

## 4. Rebuild order — and why

Rebuild in this order. **Do not wire everything and switch it all on at once.**

| Step | What | Why this order |
|---|---|---|
| 1 | **Power distribution** | Nothing else is safe to connect until the rails and ground are correct and measured. A wrong rail destroys everything downstream at once. |
| 2 | **Body ESP32** | The brain. Get it booting on its own, with nothing attached, so any later fault is clearly caused by the thing you just added. |
| 3 | **LEDs** | First real load. Draws significant current, so it tests the 5V rail before the motor does. |
| 4 | **Motor / DRV8833** | Highest-noise, highest-inrush load. Add only after the Body is proven stable — motor and LEDs together have already caused brownouts on this system. |
| 5 | **Microphone** | Low-power input; confirms the shared audio bus works before the amplifier is added. |
| 6 | **Speaker / amplifier** | Shares the audio bus with the mic and the 5V rail with everything else. Added last on the Body for that reason. |
| 7 | **Display ESP32** | Independent board. Prove it on its own before linking it. |
| 8 | **Display microSD assets** | The screen needs its picture files before it behaves correctly. |
| 9 | **Raspberry Pi** | **[GAP: not implemented — no Pi hardware, wiring, or software exists yet.]** |
| 10 | **Full integration** | Only now connect Body ↔ Display and run the full check in Section 12. |

The principle: **get the Body stable before reconnecting motors and other
high-current peripherals.** Sunny's known weak point is the shared 5V rail.

---

## 5. One subsystem at a time

After each step, test before moving on. If a step fails, fix it before adding
anything else.

```
Body boots            → test LEDs
LEDs pass             → test motor
motor passes          → test mic
mic passes            → test speaker
speaker passes        → add Display
Display passes        → connect P2 link
link passes           → add Pi   [GAP: future]
```

Deeper test procedures live in
`projects/sunflower-esp32-s3/docs/playbooks/` — including
`WS2812_BRINGUP.md`, `DRV8833_MOTOR_BRINGUP.md`, `INMP441_BRINGUP.md`,
`MAX98357A_BRINGUP.md`, `BUTTON_BRINGUP.md`, and
`POWER_BROWNOUT_DEBUGGING.md`.

---

## 6. Replacing a controller

### Body ESP32

1. Get the correct replacement board: **ESP32-S3-DevKitC-1, N16R8 variant**
   (16 MB flash, 8 MB octal PSRAM). The wrong flash/PSRAM variant will not
   run this firmware correctly.
2. Connect **only** USB. Nothing else attached.
3. Flash the known-good firmware:
   ```
   cd projects/sunflower-esp32-s3
   pio run -e esp32-s3-devkitc-1 -t upload
   ```
4. Verify it boots — open the serial monitor at 115200 baud
   (`pio device monitor`) and confirm Sunny's startup messages appear.
5. Only then reconnect power and peripherals, **one at a time**, following
   Sections 4 and 5.

### Display ESP32

1. Get the correct replacement: **LCDWIKI E32R28T** 2.8" ESP32 touch display
   (ESP32-WROOM-32E, ILI9341 screen, XPT2046 resistive touch). Sold by
   ELEGOO as "ELEGOO ESP32 2.8-inch Touch Display".
2. **Disconnect the P2 harness** from the touchscreen first. Never have P2
   power and USB connected together (Section 2).
3. Flash:
   ```
   cd projects/sunny-display-esp32
   pio run -e esp32-wroom-32e -t upload
   ```
   Note: this board uses a custom partition table
   (`partitions_sunny_ota.csv`). Changing partitions **requires a USB
   flash** — it cannot be done over the air.
4. Provision the microSD — Section 8.
5. Boot-test the screen on USB alone.
6. Disconnect USB completely, **then** reconnect P2 (GND first, then +5V).

**Touch calibration:** the calibration values for the validated panel are
already in the firmware source (`src/TouchManager.cpp`). A replacement panel
is likely to need recalibrating — the on-device calibration screen prints new
values over serial, which you paste back into that file. Procedure:
`projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md`.

### Raspberry Pi

**[GAP: no Pi provisioning procedure exists yet.]** The Pi is planned, not
built. Design intent only:
`projects/sunflower-esp32-s3/docs/architecture/PI_INTERFACE.md`.

---

## 7. If wiring is damaged

> **Do not recreate Sunny's wiring from memory, and do not guess a pin.**

Open these instead:

| You need | Document |
|---|---|
| Which GPIO does what (Body) | `projects/sunflower-esp32-s3/docs/current/GPIO_MAP.md` |
| Which GPIO does what (Display) | `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md` |
| What connects to what, per component | `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md` |
| Power rails and grounding | `projects/sunflower-esp32-s3/docs/current/POWER.md` |
| P2 link between Body and Display | `projects/sunny-display-esp32/docs/DISPLAY_BODY_LINK.md` |
| Single point-to-point wiring map | **[GAP: does not exist yet]** |
| Passive component placement map | **[GAP: partial — capacitor and resistor values are in ELECTRICAL.md, but there is no single placement table]** |
| Connector/harness pinouts | **[GAP: only the P2 connector is documented]** |

Two things that are easy to get wrong and worth checking explicitly:

- **Speaker wires connect only between SPK+ and SPK−.** Never connect either
  speaker wire to ground — the amplifier output is bridge-tied and grounding
  it can destroy the amplifier.
- **The DRV8833, the LEDs, and the amplifier all run from the shared 5V
  rail**, not from the ESP32's 3.3V pin. Only the microphone runs at 3.3V.
  Older archived documents say otherwise; they are historical and wrong.

---

## 8. microSD recovery

The screen needs its image files on a microSD card to display animations and
the stage power-on sequence.

```
blank microSD card
  → format
  → load Sunny asset files
  → insert into Display board
  → boot
  → check animations and audio play
```

**The repository is the source. Do not clone another Sunny's SD card as the
normal procedure.**

The required directory layout and the transfer tool
(`assets/reference/upload_sd_files.py`, which pushes files to the card over
the USB serial link) are documented in
`projects/sunny-display-esp32/docs/V1.2.5_TOUCHSCREEN_VALIDATION.md`.

**Current honest status of SD asset recovery:**

| SD content | Can it be rebuilt from the repo today? |
|---|---|
| Headbang animation | **Yes** — converter script + source frames are committed |
| Gyrate animation | **Yes** — converter + sources committed |
| Rage animation | **Yes** — converter + sources committed |
| Rail Rider animation | **Yes** — converter + sources committed |
| Stage power-on (55 frames) | **[GAP] No converter script.** The four layered source images and the design logic survive, so it can be **reconstructed with effort**, but not regenerated by running a command. |
| Audio / song files | **Partly.** The 48 kHz master and both 16 kHz playback clips are preserved in `assets/audio/`. The exact conversion command that produced the playback clips is not recorded. |

> **Stage power-on frames — preservation status (2026-08-27).** The only
> copies of the 55 generated `.bin` frames live on the microSD **inside the
> assembled Display board**. The card was not mounted and is not reachable
> as a filesystem, so extracting it would have meant opening Sunny or
> running a transfer against live hardware. That was judged riskier than
> the gap it would close, and was deliberately **deferred to a controlled
> follow-up** rather than attempted opportunistically. Until either the
> frames are extracted or a generator is written, this is the single
> largest remaining hole in SD rebuildability.

---

## 9. Firmware recovery table

| Component | What to flash | Where the source lives | How |
|---|---|---|---|
| Body ESP32-S3 | Body firmware | `projects/sunflower-esp32-s3/` | `pio run -e esp32-s3-devkitc-1 -t upload` |
| Display ESP32 | Display firmware | `projects/sunny-display-esp32/` | `pio run -e esp32-wroom-32e -t upload` (USB required if partitions changed) |
| Display, over Wi-Fi | Display firmware | same | See `projects/sunny-display-esp32/docs/OTA_WORKFLOW.md` |
| Raspberry Pi | — | — | **[GAP: does not exist yet]** |

**Recovering from a failed update:** both controllers can always be recovered
by flashing over USB. A failed over-the-air update on the Display is not
fatal — connect USB and flash normally. Always keep a USB cable in the field
kit for exactly this reason.

**Known-good versions** are recorded as Git tags (for example
`sunny-touchscreen-v1.2.5`, `sunny-v1.1`).
**[GAP: these tags currently exist only on the development laptop and have
not been pushed to GitHub — see the gap plan. Until pushed, they are not
disaster-proof.]**

---

## 10. Festival field triage

Fast decisions when there is no bench and no time. **Only the fallbacks
listed here are actually supported.**

| Symptom | What you can do |
|---|---|
| **Display dead, Body fine** | Sunny keeps working. The Body is fully independent of the Display — lights, motion, audio and the four physical buttons all keep running with the screen disconnected. Disconnect P2 and carry on. |
| **Motor failed or seized** | Disconnect the motor at the DRV8833 output terminals. Lights and audio continue normally. Do not leave a stalled motor powered. |
| **Audio failed / bad buzz** | Use the mute button. If the amplifier itself is suspect, disconnect its 5V and input; lights and motion continue. |
| **Brownouts / resets under load** | Reduce LED brightness first, then disconnect the motor. These are the two big current draws sharing one rail. |
| **Raspberry Pi failed** | No impact — nothing depends on the Pi. It is not yet part of the running system. |
| **Body dead** | This one stops the show. Swap in a pre-flashed spare Body board (Section 11). |

> Safety-critical behaviour (emergency stop, motor limits) lives on the Body
> ESP32 and never depends on the Display or the Pi being present.

---

## 11. Festival spare kit

Carry:

- Pre-flashed spare **Body ESP32-S3 (N16R8)**
- Pre-flashed spare **Display board (E32R28T)**
- **Pre-provisioned spare microSD** (already loaded with assets)
- Spare **DRV8833** driver board
- Spare **MAX98357A** amplifier
- Spare **INMP441** microphone
- Spare **speaker** (40 mm, 4 Ω, 3 W)
- Assorted **capacitors** (including 1000 µF and 0.1/1 µF) and **330 Ω** resistors
- Hook-up wire, connectors, heatshrink
- **USB cables for both boards** (essential for firmware recovery)
- microSD card reader
- **Multimeter**
- Small soldering kit
- Known-good 5V supply

Exact quantities and part numbers: **[GAP: pending the canonical BOM]**.

---

## 12. How you know the rebuild is finished

Work down the list. Everything should pass.

- [ ] Power connects with no short, no heat, no smell
- [ ] Measured 5V rail and 3.3V rail are correct
- [ ] Body ESP32 boots and prints startup messages over serial
- [ ] No brownout or reset messages during normal operation
- [ ] LEDs light and animate correctly
- [ ] Motor runs forward, reverse, and stops on command
- [ ] Microphone responds to sound
- [ ] Speaker plays audio at expected volume
- [ ] All four physical buttons respond
- [ ] Display powers on and shows the UI
- [ ] Touch is accurate across the whole screen, including corners
- [ ] Body ↔ Display P2 link passes its status round-trip
- [ ] Animations and stage power-on play from the SD card
- [ ] Raspberry Pi services **[GAP: future]**

---

## 13. Where the deep documents are

| Topic | Document |
|---|---|
| Body GPIO map | `projects/sunflower-esp32-s3/docs/current/GPIO_MAP.md` |
| Body wiring detail | `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md` |
| Power architecture | `projects/sunflower-esp32-s3/docs/current/POWER.md` |
| Motor | `projects/sunflower-esp32-s3/docs/current/MOTOR.md` |
| Speaker | `projects/sunflower-esp32-s3/docs/current/SPEAKER.md` |
| Microphone | `projects/sunflower-esp32-s3/docs/current/MICROPHONE.md` |
| LEDs | `projects/sunflower-esp32-s3/docs/current/LED_ENGINE.md` |
| Buttons | `projects/sunflower-esp32-s3/docs/current/BUTTONS.md` |
| Known limitations | `projects/sunflower-esp32-s3/docs/current/KNOWN_LIMITATIONS.md` |
| Bring-up playbooks | `projects/sunflower-esp32-s3/docs/playbooks/` |
| Display hardware and pin map | `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md` |
| Body↔Display link and P2 | `projects/sunny-display-esp32/docs/DISPLAY_BODY_LINK.md` |
| Display validation and SD layout | `projects/sunny-display-esp32/docs/V1.2.5_TOUCHSCREEN_VALIDATION.md` |
| Over-the-air updates | `projects/sunny-display-esp32/docs/OTA_WORKFLOW.md` |
| Secrets handling | `projects/sunny-display-esp32/docs/SECURITY_SECRETS.md` |
| Canonical BOM | **[GAP: not yet written]** |
| Point-to-point wiring map | **[GAP: not yet written]** |
| Passive placement map | **[GAP: not yet written]** |
| Pi provisioning | **[GAP: not yet written]** |
| Rebuild index | **[GAP: `docs/SUNNY_REBUILD_GUIDE.md` not yet written]** |

---

## 14. Credentials

Wi-Fi and update passwords are **never** stored in this repository.

To provision a replacement Display board, copy
`projects/sunny-display-esp32/include/secrets.h.example` to `secrets.h` and
fill in your own values. That file is ignored by Git and must stay that way.
See `projects/sunny-display-esp32/docs/SECURITY_SECRETS.md`.

A rebuilt Sunny uses **new** credentials. You never need to recover the old
ones.
