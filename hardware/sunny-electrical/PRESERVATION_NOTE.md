# Preservation note — Sunny hierarchical electrical capture

**This is an IN-PROGRESS electrical capture, preserved as-is. Preservation
is not validation.**

## What this is

A hierarchical KiCad schematic capture of Sunny: a root sheet plus eight
sub-sheets (Power, Body_ESP32, Display, Audio, Motor, LEDs_Buttons,
Connectors, Future_Pi), a project symbol library
(`library/sunny_symbols.kicad_sym`), a symbol library table, and generated
exports (ERC report, BOM CSV, schematic PDF, per-sheet SVGs).

## How it came to be preserved

It was discovered on 2026-08-27 during Phase 0 disaster-recovery
preservation, as **untracked files existing only on the development
laptop**. It was being actively produced by a separate concurrent
workstream while the preservation pass ran.

It was captured by forensic snapshot — inventoried, SHA-256 hashed, copied,
re-hashed and verified byte-for-byte — and committed from an isolated Git
worktree so the active working directory was never touched. The source
files were **not modified in any way**.

Nothing here was annotated, re-annotated, ERC-repaired, re-footprinted,
re-referenced, regenerated, or reconciled against anything else.

## Status — read before relying on this

- **NOT electrically validated.** Not bench-tested, not physically
  verified against the assembled Sunny.
- **NOT complete.** It was mid-production when snapshotted; the ERC report
  included here reflects that state and carries at least one open warning.
- **Not reconciled** with the older KiCad scratch project preserved
  separately at `docs/hardware/kicad/`. Those are two distinct historical
  artifacts and neither supersedes the other. Do not merge or delete
  either without an explicit reconciliation decision.

## Authority

Where this capture disagrees with the existing source-verified electrical
documentation, **the existing documentation remains authoritative** until a
reconciliation is explicitly performed and recorded:

- `projects/sunflower-esp32-s3/docs/current/GPIO_MAP.md`
- `projects/sunflower-esp32-s3/docs/current/ELECTRICAL.md`
- `projects/sunflower-esp32-s3/docs/current/POWER.md`
- `projects/sunny-display-esp32/docs/DISPLAY_HARDWARE.md`

Those documents are verified against firmware source and, for the display,
against the manufacturer schematic. This capture has no equivalent
verification record yet.
