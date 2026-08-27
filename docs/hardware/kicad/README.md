# Sunny Electrical Design V1 — KiCad preservation copy

**These are unmodified preservation copies. Nothing here was cleaned,
converted, re-footprinted, or edited in any way.**

## Provenance

Rescued 2026-08-27 from `/home/jeese/Downloads/`, where they were the only
copy and were not under version control. Original file timestamps
(2026-08-06) are preserved.

| File | SHA-256 |
|---|---|
| `Sunny Electrical Design V1.kicad_pcb` | `e27a929abdb1a4583d689ac631a3b28b7603c4d90bfcfb5e7b16105d7bdc935e` |
| `Sunny Electrical Design V1.kicad_pro` | `8af2557f6ef7c7e097f3b4615780188b4f6bc26c0531b77d63a80b97b1d192df` |
| `Sunny Electrical Design V1.kicad_prl` | `194b715e67dd1af41200da6a9cc5715e6d4fdba871fec7a7f2ff7f27d6504940` |
| `Sunny Electrical Design V1.kicad_sch` | `f03539195ed9f249ac0d86c4c446737c8ac5dc7534afc84e5813f4e28c042bc5` |
| `fp-lib-table` | `4ee056c4e67754607ef5ceed1c7f18d1f3dc68aa5dbde35194390a71bd400eac` |

Verified byte-for-byte identical to the originals after copying
(`sha256sum -c` and `cmp`). KiCad 10.0.

## Honest state of this design — read before relying on it

This is an **early-stage layout scratch, not a completed electrical
design**. Observed directly from the files:

- The schematic (`.kicad_sch`) is **empty** — no symbols, no components.
- The PCB contains **5 footprints**: four tactile switches
  (`Button_Switch_THT:SW_CW_GPTS203211B`) and one clipboard-pasted item.
  All carry the placeholder reference `REF**`.
- There are **0 nets, 0 track segments and 0 vias**. No connectivity has
  been captured.
- The 2 MB file size comes from 8 embedded files (graphics), not from
  design content.

**It is therefore not a source of truth for Sunny's wiring.** The
authoritative electrical information remains:

- `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md`
- `projects/sunflower-esp32-s3/docs/current/POWER.md`
- `projects/sunflower-esp32-s3/docs/current/GPIO_MAP.md`
- `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md`

## Known missing dependency

`fp-lib-table` declares a project footprint library:

```
(lib (name "Sunny") (type "KiCad") (uri "${KIPRJMOD}/Sunny.pretty") ...)
```

**`Sunny.pretty` does not exist anywhere on the development machine** and
was not recoverable. KiCad will report a missing library when this project
is opened. This is recorded as a gap, not repaired by guesswork.

The four button footprints come from KiCad's standard
`Button_Switch_THT` library, so they resolve normally.
