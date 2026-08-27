# Sunny audio source assets — preservation copies

**Unmodified.** Nothing here was normalized, recompressed, resampled,
renamed, or edited. Original filenames and timestamps preserved.

Rescued 2026-08-27 from `/home/jeese/Downloads/`, where they were the only
copies and were under no version control.

| File | Original path | Size (B) | Format | SHA-256 |
|---|---|---|---|---|
| `Soaring_In_The_Sky.wav` | `~/Downloads/Soaring_In_The_Sky.wav` | 35,528,782 | PCM 16-bit **stereo 48 kHz** | `1f63ac4954d6d660d5971ed65055c92b8489d333dde22b41ff787227c7269a38` |
| `sunny_soaring_test.wav` | `~/Downloads/sunny_soaring_test.wav` | 2,880,044 | PCM 16-bit **mono 16 kHz** | `468c5bfe05db3beee4e8d6162f414465822077c6dc5c203162682889490b040a` |
| `sunny_bench_loop.wav` | `~/Downloads/sunny_bench_loop.wav` | 192,044 | PCM 16-bit **mono 16 kHz** | `74cb90c5f6f7de6dbaf6a334e73a704c9e15393f9632e21c658e4c47fe0838fa` |

Verified byte-for-byte after copying (`sha256sum -c` and `cmp`).

## What each one is

- **`Soaring_In_The_Sky.wav`** — the full-quality **master**: 48 kHz stereo.
  This is the only high-resolution audio source preserved. Keep it: the
  16 kHz mono clips can be regenerated from it, but not the reverse.
- **`sunny_soaring_test.wav`** — a **derived** clip in Sunny's required
  playback format (16 kHz / 16-bit / mono PCM, per
  `projects/sunny-display-esp32/docs/AUDIO_PRELOAD_V1.md`). Same duration
  family as the master; produced from it on 2026-08-19.
- **`sunny_bench_loop.wav`** — a short (~6 s) bench loop in the same
  playback format, used for speaker/amplifier bring-up testing.

**Not recorded anywhere:** the exact conversion command/tool used to
produce the two 16 kHz clips from the master. Treat the derivations as
preserved artifacts rather than reproducible outputs until that is
documented.

## Note on duplication

`sunny_soaring_test.wav` is **byte-identical** (same SHA-256) to a file
that appeared at
`projects/sunny-display-esp32/assets/sdcard/sunny/audio/songs/Sunny_Bench_Test.wav`
during this preservation pass, from a separate concurrent workstream. That
file was untracked at the time and was deliberately not absorbed here.
Reconciling the two locations — source assets vs. SD deployment mirror — is
a follow-up decision, not a Phase 0 one.

## Licensing / provenance

The origin and licensing of `Soaring_In_The_Sky.wav` are **not recorded**.
Confirm before any public distribution or performance use.
