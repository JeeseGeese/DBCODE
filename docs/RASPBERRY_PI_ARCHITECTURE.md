# Sunny — Raspberry Pi 3B+ Architecture (PLANNING)

> ## STATUS: PLANNING / NOT YET PHYSICALLY INTEGRATED
>
> No Pi hardware is wired, no firmware has been changed, no controller has
> been flashed from a Pi, and no topology below is a frozen electrical
> design. This document records the intended ownership model, the
> evaluated topologies, the preferred update architecture, and the open
> questions that must be answered **before** hardware work begins.
>
> Started 2026-08-27. Cross-project by nature (it spans both controllers),
> so it lives in `docs/` per `AGENTS.md` §9.

Canonical board reference:
[`docs/hardware/reference/raspberry-pi-3b-plus/README.md`](hardware/reference/raspberry-pi-3b-plus/README.md)

## 1. Technical authority

For claims about the Pi itself, in this order:

1. **Official Raspberry Pi documentation**
2. **Verification against the actual physical Sunny Pi 3B+ board**
3. **The third-party annotated image — for locating connectors and
   components ONLY.** Text printed in that image is not authoritative
   electrical or specification data.

For claims about Sunny's existing two controllers, the authoritative
sources are this repository's own living documents:

| Fact | Source |
|---|---|
| Body GPIO assignments, reserved pins | `projects/sunflower-esp32-s3/docs/current/GPIO_MAP.md` |
| Rail layout, brownout investigation | `projects/sunflower-esp32-s3/docs/current/POWER.md` |
| Peripheral wiring detail | `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md` |
| Display pin map, free-pin audit | `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md` |
| P2 link, power hazard, dev workflow | `projects/sunny-display-esp32/docs/DISPLAY_BODY_LINK.md` |
| Why Wi-Fi OTA was deferred | `projects/sunny-display-esp32/docs/OTA_WORKFLOW.md` |

Per `AGENTS.md` §3, evidence level is stated explicitly throughout:

- **[CONFIRMED]** — sourced from the documents above, which record their
  own physical validation.
- **[PROPOSED]** — this document's reasoning. Not validated. Not measured.
- **[OPEN]** — an unanswered question.

Nothing in this document is claimed as physically validated.

## 2. Ownership model — PLANNING, NOT YET INTEGRATED

### Raspberry Pi 3B+

- canonical Audio Library / storage
- networking
- future LLM / AI services
- future camera services
- possible centralized firmware/update orchestration
- heavier non-real-time processing

### Body ESP32-S3

- authoritative real-time hardware state
- LEDs
- motor
- speaker / I2S
- microphone / reactive behavior
- physical buttons
- deterministic hardware control

### Display ESP32

- touchscreen UI / controller
- status / diagnostics
- lightweight local runtime assets

### The governing rule

**Linux is never in the mandatory real-time control path, and the Pi is
never a boot dependency.**

This extends an existing, physically validated doctrine rather than
inventing one. Per `DISPLAY_BODY_LINK.md` **[CONFIRMED]**: with the P2
link absent, the Display boots and runs its full standalone UI,
`isBodyLinked()` reports false, and no UI or animation path is gated on
link state; the Body keeps running its buttons, LEDs, motor and audio
unchanged.

Sunny's core hardware and touchscreen behavior must therefore remain as
independent of Pi boot state, Pi failure, and Pi update state as
practical. A Pi that is unplugged, mid-reboot, or mid-update must not
degrade motor, LED, audio, or touchscreen behavior.

## 3. Current physical baseline

All **[CONFIRMED]**.

```
        Sunny 5V rail ──┬── WS2812B LEDs (36)
                        ├── MAX98357A amplifier
                        ├── DRV8833 motor driver
                        └── Display P2 pin 1 (via onboard FET Q5)

  Body ESP32-S3 ── Serial1 GPIO12(RX)/13(TX) ──┐
   │                                            │  P2, 115200 8N1
   │  CH343 USB (1a86:55d3, /dev/ttyACM*)       │  newline-delimited ASCII
   │  console UART0 = GPIO43/44                 │
   │                                            ▼
   │                              Display ESP32-WROOM-32E
   │                               P2 pin 3 = TXD0/GPIO1
   │                               P2 pin 4 = RXD0/GPIO3
   │                               CH340C USB-C (1a86:7523, /dev/ttyUSB*)
```

Constraints that shape every option in §4:

- **The Display's P2 link *is* UART0** — the same physical UART as its
  USB-C console, not an independent second port.
- **The CH340 contends with the Body's TX** on the shared RXD0 net
  whenever a USB host is actively enumerated. Physically confirmed.
- **[PHYS] Never connect the Display's USB-C and Sunny's 5V rail at the
  same time.** P2 pin 1's raw +5V node has zero diode isolation from the
  Type-C VBUS pins; two independently-driven sources on that node risks
  backfeeding the USB host. Proven from the schematic.
- **The Body's console UART is fully independent** of the P2 link, and
  the Body's USB may stay connected during normal operation. The *power*
  side of that statement is a separate question — see M10/M12 in §6.
- **The Display has almost no free GPIO** — effectively IO27
  (bidirectional) and IO35 (input-only). BOOT is GPIO0; RESET is a
  hardware EN line via a discrete button/RC circuit, not a GPIO. Neither
  EN nor GPIO0 appears on P2.
- **Wi-Fi OTA on the Display is DEFERRED** on measured evidence:
  contiguous internal DRAM, not Flash capacity. Merely *compiling*
  networking costs ~27,348 B static and drops the post-screen largest
  free block from 69,620 B to 42,996 B — below the 52,224 B display
  buffer. This is exactly why an external, Pi-driven update path is
  attractive.

## 4. Topology evaluation

### C. RECOMMENDED — hybrid: Pi service links to both, Body↔Display UART preserved

```
                      Raspberry Pi 3B+
                      /              \
              direct service      direct service
               / data link          / data link
                  /                    \
        Body ESP32-S3  <----UART(P2)---->  Display ESP32
```

**This is the current recommendation, not a frozen electrical design.**

Intent:

- preserve the direct Body↔Display deterministic runtime/control path
- give the Pi direct service/data access to **both** controllers
- keep Linux out of the mandatory real-time control path
- keep Sunny core hardware and touchscreen behavior independent of Pi
  boot/failure/update state
- do **not** require a Body→Display firmware flashing bridge unless later
  evidence shows a real advantage

The Pi's two legs are **service/data links**, not runtime control paths.
Real-time state stays on P2 where it is already validated.

### A. Chain — `Pi ↔ Body ↔ Display`

The Pi connects only to the Body; everything Pi→Display is relayed.

### B. Star — `Pi ↔ Body` + `Pi ↔ Display`, no direct Body↔Display runtime path

The Pi becomes the hub; the P2 runtime link is removed or repurposed.

### Comparison

| Criterion | A — chain | B — star, no P2 runtime | **C — hybrid (recommended)** |
|---|---|---|---|
| **Wiring complexity** | Lowest: one Pi↔Body cable, no board changes | Two Pi legs; P2 harness removed/repurposed | Two Pi legs **plus** the existing P2 harness retained — the most wiring of the three |
| **UART/USB requirements** | 1 Pi USB port | 2 Pi links | 2 Pi links + P2 unchanged. Investigation order in §5 aims to make both Pi legs plain USB, using **no Pi UART and no Pi GPIO** |
| **Bandwidth** | Worst: all Pi→Display traffic funnels through the Body's 115200 P2 link (~11.5 KB/s) | Best raw: two independent Pi links | Same as B for Pi traffic — each controller has its own Pi link — while P2 carries only its existing low-rate control protocol |
| **Fault isolation** | Worst: Body is a hard SPOF for all Pi↔Display traffic | Pi becomes SPOF for **all** Body↔Display coordination — a Pi crash breaks touchscreen↔body state sync | Best: three links, no single failure removes a validated function. Pi loss costs only services; P2 loss costs only remote UI control; either ESP32 keeps running standalone |
| **Boot independence** | Preserved (both ESPs boot standalone) | **Regression**: Body↔Display state sync would newly depend on Linux being up | Preserved and explicit — P2 is untouched, Pi legs are additive |
| **Debugging** | Poor: no Display console. P2 *is* UART0, so it cannot be monitored while linked | Good: Pi sees both consoles | Good: Pi sees both consoles, **but** the Display leg and P2 contend for UART0 — see the constraint below |
| **Future audio transport** | Poor if audio must reach the Display; workable Pi→Body | Best | Best. Under §2 the Pi owns the library and the Body owns I2S, so the Pi→Body leg is the audio path and needs no Display involvement |
| **Firmware flashing** | Body easy; Display requires a Body-hosted esptool bridge, and a failed Body flash then destroys the only path to the Display | Pi flashes both directly | Pi flashes both directly; no Body→Display bridge required |
| **Field serviceability** | Simplest cabling, worst recovery story | Good, but discards a validated link | Good: each controller independently reachable, P2 preserved, USB recovery retained on both boards |

### Why C is recommended

Option B's cost is the decisive one. The Body↔Display `LinkManager`
protocol is already physically validated (32/32 PING/PONG, 8/8
GET_STATUS, zero desyncs **[CONFIRMED]**) and carries *real-time* state —
unsolicited `STATE` pushes when a physical button changes body lights,
`MIC_LEVEL` telemetry, record state. Proxying that through Linux adds
jitter and a boot dependency to a path that currently has neither.
Option A's cost is a single point of failure plus a Display flashing
story that this milestone explicitly does not want to assume.

C keeps the validated guarantee and adds Pi capability alongside it. Its
honest price is **more wiring than either alternative** and one unsolved
contention problem, stated next.

### The unsolved constraint in C **[OPEN]**

The Display has exactly one UART, and P2 already uses it. A Pi↔Display
service leg therefore **cannot be simultaneously active with P2** on the
current hardware: the CH340 contends with the Body's TX whenever a USB
host is enumerated **[CONFIRMED]**, and the USB-C/rail power hazard
forbids the obvious cabling.

C is therefore recommended **with its Pi↔Display leg treated as
mutually exclusive with P2** — a maintenance/service leg brought up
deliberately, not a second always-on runtime channel. Making it
concurrent would require hardware not present today. Resolving this
cleanly is the main open design question for the Display side, and it is
the reason §5 sequences the Body leg first.

### Audio transport consequence

Today the Audio Library lives on the **Display's** microSD, with a
planned Display-SD → Body playback transport **[CONFIRMED]**. The
ownership model in §2 makes the **Pi** the canonical library owner —
a genuine re-architecture, and one that favors C:

    16-bit 22.05 kHz mono   ≈ 44 KB/s required
    P2 UART @ 115200        ≈ 11.5 KB/s     -- insufficient   [PROPOSED]
    USB CDC @ 921600        ≈ 92 KB/s       -- feasible       [PROPOSED]

Under C, audio flows **Pi → Body** over the Pi's own link: the
higher-bandwidth path, and the one that reaches the processor that
actually owns the I2S amplifier. The Display's SD then keeps animation
and UI assets only. The rates above are arithmetic, not measurements —
real format, buffering, and transport design are future work.

## 5. Centralized update architecture

Goal: the Pi becomes Sunny's update orchestrator for Body firmware,
Display firmware, Pi software, Display SD assets, and future Sunny
controllers.

### Preferred investigation order

1. **Direct Pi USB → each ESP32's existing programming interface, using
   stock `esptool`.** Both boards already expose a USB-UART bridge with an
   auto-download circuit; if this works, nothing needs to be built.
2. **Standard USB-UART with DTR/RTS automatic BOOT/EN handling** — the
   same mechanism, via an external adapter, if a board's own bridge is
   unusable in situ.
3. **Direct Pi UART with explicit BOOT/GPIO0 and EN/reset control —
   only if 1 and 2 prove insufficient.**

**Direct Pi GPIO control of BOOT/EN is not assumed to be necessary.** It
is the fallback, not the plan. **No Pi GPIO numbers are allocated in this
document** — pin allocation waits until a path is actually chosen and the
`GPIO_VALIDATION.md` playbook has been run.

### Recovery foundation

**The ESP32 ROM bootloader with `esptool` is the preferred recovery
foundation wherever it is supported.** It lives in mask ROM, so neither
controller can be bricked by a bad application image as long as the
board can be placed in download mode. Consequences that must hold:

- **Physical USB recovery flashing is preserved permanently on both
  boards.** The Pi must never become the only way in. This is already the
  Display project's stated rule.
- Any orchestrated update must hash-verify images before and after
  writing — the project already hash-verifies its four USB-flashed images.
- A failed update must leave the board recoverable by the documented
  physical path without disassembly wherever possible. **[OPEN]** whether
  that holds once the Pi is physically mounted — see M-USB below.

### Body ESP32-S3 — preferred method

**Direct Pi USB → Body's CH343 bridge, stock `esptool`** (investigation
order step 1). The Body exposes a standard auto-download circuit on
`/dev/ttyACM*`, its console UART is independent of P2, and its USB may
remain connected during normal operation **[CONFIRMED]**. No GPIO
control, no adapter, no board modification, no firmware change.

This is the cleanest available win and should be prototyped first —
**subject to the power verification in §6 (M10/M12) before the cable
stays connected for any length of time.**

### Display ESP32 — preferred method, with an unresolved prerequisite

Also **direct Pi USB → the Display's CH340C bridge with stock `esptool`**
(step 1). The board has a working one-click auto-download circuit
**[CONFIRMED]**, so the *programming* mechanism is already solved.

The prerequisite is not the protocol, it is power and bus ownership:

- USB-C VBUS and P2's +5V must never be live simultaneously **[CONFIRMED
  hazard]**.
- The Body must not be driving P2's TX while a USB host is enumerated on
  the Display **[CONFIRMED contention]**.

So a Pi-driven Display flash requires a defined, interlocked sequence in
which exactly one 5V source and exactly one UART master are active at a
time. Designing that sequence is **[OPEN]** and is the gating item for
the Display leg. It is explicitly *not* a reason to adopt a Body→Display
flashing bridge: that would put an esptool implementation inside
real-time firmware and make a failed Body flash unrecoverable for the
Display without disassembly. **Not recommended** unless later evidence
shows a real advantage.

### Display SD assets — ownership model

Evaluated design, **[PROPOSED]**:

- The **Pi owns the canonical asset repository and the version
  manifest** — the authoritative record of which asset set, at which
  version, belongs on the Display.
- The **Pi transfers assets to the Display** over whichever link §4
  settles on.
- The **Display remains the sole runtime owner and writer of its own
  microSD filesystem.** Every byte lands via the Display's own firmware.

**The Pi and the Display must never be electrically connected to the same
microSD simultaneously.** No shared/muxed/dual-mounted SD topology is
proposed. Two masters on one filesystem is a corruption architecture,
and the Display's SD is on VSPI in active runtime use.

Current transport is `SFX PUT <path> <size>` over the serial link at
115200 **[CONFIRMED]**. At ~2.3 MB of animation assets that is on the
order of minutes. Raising the baud rate, or moving bulk transfer onto the
Pi's own link, is future work **[OPEN]**.

### Pi software and future controllers

Pi software updates come from the repository per §7. The same
manifest-plus-verify pattern should generalize to future Sunny
controllers rather than growing a bespoke path per board.

## 6. Power architecture — PLANNING / UNRESOLVED

> **No supply topology, regulator, or converter is selected or proposed
> here.** The questions and measurements below are the deliverable.
> Answering them requires instrumentation, not reasoning.

### The finding that dominates this section

Sunny has an **open, unclosed brownout investigation** **[CONFIRMED]**.
`BROWNOUT_RST` resets were observed under combined LED + motor load. The
leading hypothesis is incoming source-power capability: brownouts
occurred on computer-USB power and did not reproduce on a battery pack.
Root cause is explicitly **not** formally closed, and the shared 5V rail
has never been characterized under simultaneous peak load.

The project's own `POWER_STANDARD.md` states: *never power a
current-hungry peripheral from the MCU's own logic rail; use a
separately-rated supply.*

A Raspberry Pi 3B+ is a current-hungry peripheral. **Adding it to a rail
with an open brownout defect would be building on a known-unstable
foundation.** That is a reason to measure first, not a supply decision.

### Unresolved questions

| # | Question | Status |
|---|---|---|
| Q1 | How will the Pi 3B+ receive 5V? | **[OPEN]** |
| Q2 | Will the Pi share Sunny's main 5V rail? | **[OPEN]** |
| Q3 | What current headroom is required? | **[OPEN]** |
| Q4 | How will grounds be tied? | **[OPEN]** — note a USB cable already bonds Pi GND to Body GND; ground topology exists the moment the first cable is plugged in |
| Q5 | How do we avoid unsafe dual-power paths? | **[OPEN]** — the Display case is already a proven hazard; the Pi adds a third 5V source |
| Q6 | Will the ESP32 USB ports still be serviceable? | **[OPEN]** — recovery flashing depends on it |

### Measurements and verification required before USB integration

None of these have been taken. All are prerequisites, not follow-ups.

| # | Measurement | Why it matters |
|---|---|---|
| M1 | Main 5V rail **idle voltage** | Baseline for every other reading |
| M2 | Main 5V rail **loaded voltage** | Establishes normal-operation margin |
| M3 | Dynamic voltage **during motor startup** | Inrush is the known LED-disturbance trigger |
| M4 | Dynamic voltage **during high LED load** | Half of the observed brownout condition |
| M5 | Dynamic voltage **during audio peaks** | Amplifier transients share the rail |
| M6 | **Combined-load** voltage and current | The actual brownout condition |
| M7 | Remaining **PSU/regulator current headroom** | Decides Q2/Q3 |
| M8 | **Harness voltage drop** | Distribution loss may matter more than supply rating |
| M9 | **Pi boot and load current** | Boot inrush differs from steady state |
| M10 | **USB VBUS relationship on the Body board** | Whether Pi USB and the rail can coexist |
| M11 | **USB VBUS relationship on the Display board** | Known hazardous; quantify it |
| M12 | Whether **either ESP32 can be back-powered from Pi USB** | Backfeed risk |
| M13 | Whether **connecting an external PC while Sunny is powered creates a second unsafe 5V source** | Affects the existing dev workflow, not just the Pi |

**M10 and M12 gate §5's Body method.** The firmware docs state the Body's
USB has "no equivalent sharing problem," but the evidence given for that
is *UART independence*, not power isolation. The Body's VBUS-to-rail
isolation has not been established in any document reviewed here.
Verify against the Body board's schematic before permanently cabling
Pi→Body. **[OPEN]**

M13 matters independently of the Pi: it questions whether today's
"the body's own USB-C may stay connected throughout" workflow is safe
once a second powered host is in the system.

### Non-power risk recorded here

The Pi runs from an SD card and **corrupts on hard power removal**. Sunny
is a device that gets switched off. Graceful shutdown, a read-only root
filesystem, or both, must be part of the design. **[OPEN]**

## 7. Rebuildability — disaster-recovery doctrine

**The final Pi system must be reproducible from this repository.** A Pi
that exists only as a hand-configured SD card is an undocumented single
point of failure, and it fails the same doctrine the rest of Sunny is
held to.

Future Pi documentation and configuration must preserve:

- exact OS / version
- install / provisioning procedure
- package dependencies
- services / systemd units
- configuration templates
- startup behavior
- firmware update tooling
- Audio Library structure
- network architecture
- backup process
- **bare-SD recovery / rebuild process** — blank card to working Sunny Pi

Provisioning should be captured as scripts or declarative configuration
that can rebuild the Pi from a blank card, not as prose describing what
someone once typed. The test of this section is simple: *if the SD card
dies, can the repository alone restore a working Pi?*

### Secrets

Per the global NETWORKED CODE SECURITY RULE and this repo's
`projects/sunny-display-esp32/docs/SECURITY_SECRETS.md` — and with added
force, because the Pi is the first genuinely network-attached part of
Sunny, carrying Wi-Fi credentials, likely SSH keys, and future LLM API
keys:

- **Never** place real passwords, Wi-Fi credentials, API keys, tokens, or
  other secrets in Git.
- Committed placeholder templates + gitignored real local config, matching
  the existing `secrets.h` / `secrets.h.example` convention.
- No credentials in logs, docs, reports, prompts, or serial output.
- Verify ignores with `git check-ignore -v <file>` — a `.gitignore` line
  is not by itself proof.

## 8. What must be answered before any wiring

1. **M10 / M12** — Body USB/rail isolation and back-power, from the
   schematic.
2. **M1–M9** — rail characterization and Pi draw; then Q2/Q3.
3. Whether the open brownout investigation must be closed first. **[OPEN]**
4. The Display leg's power-and-bus interlock (§4 constraint, §5 Display).
5. Whether the Audio Library actually moves to the Pi, since that
   reshapes the Display's SD role.

## 9. Simplest prototype plan

Scoped so nothing about Sunny changes and nothing is mounted.

**Stage 0 — bench, isolated, measurement only.**
Pi on its own supply, on the bench. Sunny on its existing supply. Take
M1–M9. Answer M10/M12 from the Body schematic. No cables between them
yet.

**Stage 1 — Body leg only.**
One USB cable Pi → Body, only if Stage 0 cleared it. Verify `esptool`
identifies the Body, a known-good image flashes and boots, and the
console is readable from the Pi.

**Stage 2 — orchestration on the easy target.**
Script the Body update end to end on the Pi: fetch image, verify hash,
flash, confirm boot, report. This exercises the §5 core loop.

**Stage 3 — decide the Display leg.**
On the bench, with Sunny's rail disconnected from the Display, design and
evaluate the power/bus interlock against the real board and schematic.

No mounting, no rail sharing, no camera, no Display wiring, and no
firmware changes until Stages 0–3 are done and §8 is answered.
