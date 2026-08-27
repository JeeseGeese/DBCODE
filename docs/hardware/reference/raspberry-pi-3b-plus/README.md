# Raspberry Pi 3 Model B+ — Hardware Visual Reference

**These are unmodified preservation copies. Nothing here was resized,
recompressed, cropped, annotated, or edited in any way.**

Canonical Sunny visual references for the Raspberry Pi 3 Model B+.
**Reference images only** — no Pi wiring, firmware, or integration work has
started, and nothing here has been verified against the physical board.

Added 2026-08-27.

## Files

| File | Role | SHA-256 |
|---|---|---|
| `sunny_raspberry_pi_3b_plus_front_top_reference.jpg` | Top / front PCB view (component side) | `0e9846c1c6a75f95d2f23eeb0b269dac42624e3521b028a7730b591ea1da07f9` |
| `sunny_raspberry_pi_3b_plus_rear_bottom_reference.jpg` | Rear / bottom PCB view (microSD side) | `8a74cecd08d43d5770e83f83ccf4ab85bad0934b80264f6fe84078737c6d0316` |
| `sunny_raspberry_pi_3b_plus_labeled_component_layout.webp` | Labeled connector / component layout | `f8b60b5db3ace34f4143d1facd211f8288e5201e2c80d6fde85b6a7574823b3f` |

Verified byte-for-byte identical to the supplied originals after copying
(`sha256sum` and `cmp`).

## Board identification

**Raspberry Pi 3 Model B+**, 2017 generation (silkscreen reads
`Raspberry Pi 3 Model B+` / `(c) Raspberry Pi 2017`).

Interfaces visible in the images:

- 40-pin GPIO header (J8)
- 4 × USB
- Ethernet
- microSD (underside)
- HDMI
- CSI camera connector
- DSI display connector
- 2.4 / 5 GHz Wi-Fi
- Bluetooth
- 5 V micro-USB power input

## Authority — read before citing anything here

Per this milestone's technical-authority order:

1. **Official Raspberry Pi documentation**
2. **Verification against the actual physical Sunny Pi 3B+ board**
3. **The third-party annotated image — for locating connectors and
   components ONLY**

The labeled `.webp` is a third-party annotated diagram carrying its own
watermark. **Text printed in that image is not authoritative electrical or
specification data** for this project. Use it to find where a connector
sits; do not use it to justify a voltage, current, clock speed, or part
number.

The interface list above is read off the images and is **not** a verified
inventory of the physical board. Anything beyond it — SoC part number, RAM,
clock speed, PoE header behavior, USB current limits, exact power
requirements — is unconfirmed here and must be checked against source 1 or
2 before any design decision depends on it.

## Related

- [`docs/RASPBERRY_PI_ARCHITECTURE.md`](../../../RASPBERRY_PI_ARCHITECTURE.md)
  — Pi integration architecture planning (PLANNING ONLY, not integrated)

---

## Preservation note (2026-08-27, Phase 0A)

**The three image files this README describes are deliberately NOT stored
in this repository.** The approved canonical location for the Sunny Pi
reference images is in the **SunnyUI** repository:

```
SunnyUI: docs/hardware/reference/raspberry-pi-3b-plus/
```

The copies that appeared in this repo's working tree were verified
**byte-identical** (SHA-256) to the approved set, so duplicating them here
would have created a second canonical source. The hashes listed above are
the correct ones and can be used to verify the SunnyUI copies.

Only this README text is preserved here, because it differs from the
SunnyUI version and therefore contains unique content.
