# Sunny Display — Animation / Rage Freeze Incident & Rendering Rules

**Incident date: 2026-08-22.** Written for someone who was *not* in the room.
Raw evidence lives in the scratchpad incident packages (see "Evidence" below);
this document is the explanation, not a duplicate of the binaries.

---

## NEVER REPEAT THIS (read this part even if you read nothing else)

> We kept adding visually tiny effects that secretly forced expensive LVGL
> rendering paths. Sunny still reported free RAM, so memory *looked* fine — but
> the remaining heap could be fragmented into chunks too small for LVGL's
> temporary drawing buffers. Rage's barely-visible tilt/squash finally proved it
> by creating a ~4 KB heap split and then failing a ~2.4 KB **contiguous**
> allocation. HYPNO taught the same lesson from the rendering side: decoration
> steals the budget from the character animation. From now on: protect
> contiguous memory, avoid runtime transforms unless measured, pre-render
> expensive effects, checkpoint a known-good baseline before experimenting, and
> always prioritise smooth Sunny animation over cosmetic effects.

---

## 1. Executive summary in plain English

Sunny was **not simply "running out of RAM."**

The ESP32 could still report thousands of bytes free, but that memory had become
broken into smaller pieces. Think of a car park that is half empty but has no two
adjacent spaces free — a bus cannot park even though there is plenty of room.

Rage used tiny runtime rotation and scale effects. Those effects forced LVGL onto
a much more expensive *software image-transform* path. Whenever Rage **changed**
those transform values, LVGL made an allocation that split the remaining heap by
about 4 KB. Immediately afterwards, the renderer needed *another* block of about
2.3–2.5 KB — and it had to be one continuous piece.

Sometimes there was plenty of memory in total but no single chunk big enough.
LVGL then hit an out-of-memory assertion. The stock assert handler entered
`while(1)`, so the touchscreen appeared **permanently frozen** — no reboot, no
error, nothing.

Removing Rage's runtime rotation/scale eliminated the mechanism entirely. Rage
kept its bob/positional movement, which is a cheap ordinary position update and
preserves the character of the animation.

---

## 2. What was physically observed

- Animations sometimes looked choppy.
- Rage repeatedly **hard-froze** the touchscreen.
- The frozen screen stayed **fully rendered** — RAGE label and Rage pose visible,
  no tearing, no partial redraw, no corruption.
- Touch stopped responding entirely.
- PING / Body-link heartbeat stopped.
- No further animation or SD activity.
- The device stayed frozen **indefinitely**.
- In the original configuration there was **no watchdog, no Guru Meditation, no
  automatic reset**.

**The timing was inconsistent, and this is what made it look like several
different bugs:**

- sometimes at/near Rage entry,
- sometimes after several scenes,
- one build survived **106 minutes / 320 transitions / 80 Rage entries**,
- a later build died after **41 seconds** on its first Rage.

That inconsistency is *expected* once you understand the cause: the failure needs
an unlucky heap split, not a steady drift.

---

## 3. Evidence discipline (this is why we solved it)

Five hard-hang incidents were **preserved rather than immediately reset**:

    scratchpad/frozen-evidence/                 incident #1 (HYPNO era)
    scratchpad/frozen-evidence-rage-prefetch/   incident #2
    scratchpad/frozen-evidence-rage-nostats/    incident #3  <- first real error message
    scratchpad/frozen-evidence-rage-entry/      incidents #4/#5 + entry breadcrumbs

Each holds the frozen screen photograph, the serial tail, the **matching**
firmware ELF/BIN, a source snapshot, SHA-256 hashes, and incident notes.

Passive touch tests on the frozen boards (up to 240 s of active tapping) produced:

    no [TOUCH]   no PING   no [LINK]   no [ANIM]   no SD activity

That is what proved this was **not merely a stuck framebuffer** — the cooperative
firmware loop itself was dead.

**A trap worth remembering:** the `ch341` USB-serial driver *discards* incoming
data when no reader has the port open. In incidents #1 and #2 our capture windows
happened to close moments before the freeze, so the decisive LVGL error line was
transmitted with nobody listening and was lost. We only caught it in incident #3
because the port happened to be open at the instant of failure. If you are
hunting an intermittent hang, **keep a logger attached continuously.**

---

## 4. Misleading clues — recorded deliberately

### 4.1 The truncated `[ANIM] HB c...` line

Incident #1 ended with a truncated serial line reading roughly `[ANIM] HB c` while
the screen visibly showed **RAGE**. This looked like a serious contradiction and
consumed real investigation time.

Partial explanation: cycle statistics are printed for the **outgoing** animation
*before* `advanceAnimationCycle()` runs, so "HB printed, Rage visible" can be
legitimate ordering.

**However — that never fully explained the truncation, and we never obtained
certainty about it.** Do not retroactively claim we did. What we *do* now know is
that the arbitrary truncation points (11 bytes, 64 bytes) are consistent with the
host-side capture artifact described in §3, not with device-side truncation.

### 4.2 We wrongly blamed a `Serial.printf`

For a long stretch the leading theory was that the verbose end-of-cycle
`Serial.printf` was blocking forever (`tx_buffer_size = 0` genuinely does make
`uart_write_bytes` an unbounded wait, and a semaphore-blocked task still yields so
the task watchdog never fires — the theory was *mechanically plausible*).

We disabled it, ran a **106-minute soak with zero freezes**, and declared it fixed.

**It then froze again with that print compiled out.** The soak was variance, not a
fix. `ANIM_CYCLE_STATS_SERIAL = 0` was kept anyway — verbose logging at a
timing-critical boundary is unnecessary risk — but it is **NOT the root cause**.

> Lesson: a long clean run is weak evidence when the failure is probabilistic.
> Know your baseline failure *rate* before claiming a fix.

### 4.3 Total free heap was the wrong metric

Rage froze at **14,448 B** free — a value that also appeared in runs that never
froze (healthy soak range was 12,220–17,424 B). Another freeze happened at 9,632 B.

    esp_get_free_heap_size()   was NOT sufficient to diagnose this

The metric that mattered was **largest contiguous free block**
(`heap_caps_get_largest_free_block`).

### 4.4 Other things wrongly suspected along the way

- **HYPNO** — absent from incidents #2–#5, so it was never the hard-hang cause
  (it *was* a genuine performance regression; see §11).
- **The enlarged prefetch buffer** — incident #1 happened before it existed. It
  did not create the bug; it reduced the margin that was hiding it.
- **A stale-prefetch race across animation switches** — audited and found
  generation-guarded (`stopAnimations()` bumps `prefetchGen`; stale results are
  discarded) with a `return`, not a block. No deadlock path found.
- **The Idle rotation** — removed early; incidents continued.

---

## 5. The proven mechanism

Measured **on the device**, at the moment Rage's transform values changed:

    free 15200 -> 11140  (-4060)    largest 6644 -> 2676
    free 14320 -> 10260  (-4060)    largest 5108 -> 1652   <-- FAILS
    free 15760 -> 11700  (-4060)    largest 6644 -> 2676
    free 14992 -> 14992  (    +0)   largest 5364 -> 5364   (values unchanged, no alloc)

The Rage setters were:

```cpp
lv_image_set_rotation(sunnySprite, ...);
lv_image_set_scale_x(sunnySprite, ...);
lv_image_set_scale_y(sunnySprite, ...);
```

The transform was **visually tiny**:

    maximum rotation  ~1.8 degrees
    scale range       ~0.976 - 1.024   (i.e. +/- 2.4%)

Yet **any** non-neutral rotation/scale sends LVGL down the software
image-transform path. That path needs a scratch buffer:

    lv_draw_sw_img.c:  MAX_BUF_SIZE = 4 * hor_res * color_size = 4 * 320 * 2 = 2560 B
    measured demand across all 24 Rage frames: 2,268 - 2,544 B CONTIGUOUS

Note the allocation is **capped** — it does *not* scale with frame size or with
how large the rotation is. An earlier hypothesis that "the biggest frame needs the
biggest buffer" was **wrong and is retracted**.

Sequence of failure:

1. Rage changes transform values.
2. LVGL allocates ~4,060 B, splitting the heap.
3. Largest remaining contiguous block becomes 1,652–2,676 B.
4. `transform_and_recolor` then requests 2,268–2,544 B contiguous.
5. On the unlucky split (1,652 B) the request cannot be met.

```
[LVGL] [Error] transform_and_recolor: Asserted at expression:
       transformed_buf != NULL (Out of memory)   lv_draw_sw_img.c:519
```

Describe this accurately as **fragmentation / contiguous-block failure caused by
the runtime transform path**. It was **not** a progressive memory leak and **not**
plain total-heap exhaustion. A *single unlucky split* creates the failure
condition — which is exactly why the timing looked random.

---

## 6. Why the freeze was permanent

LVGL's default `LV_ASSERT_HANDLER` is `while(1);`. So the failed allocation did
not reboot Sunny — it span forever *inside* `lv_refr_now()`, inside the LVGL timer
callback, on the Arduino main loop.

No watchdog fired because Arduino's `loopTask` is not subscribed to the task
watchdog. The framebuffer stayed intact because the display was never touched
again. Every symptom in §2 follows from this one line.

**New production policy:**

    LVGL fatal/assert
      -> concise malloc-safe diagnostic (esp_rom_printf)
      -> short drain opportunity (esp_rom_delay_us)
      -> controlled esp_restart()

Implemented in `include/sunny_lv_assert.h` as `sunny_lv_assert_fatal()`, wired via
`LV_ASSERT_HANDLER` in `lv_conf.h`. It uses only ESP-safe, malloc-free primitives
so it is valid from a fault context and keeps `lv_conf.h` valid C.

> **Rule: never "ignore and continue" after an arbitrary LVGL assertion.** An
> assertion may mean an invariant is already violated. A controlled reboot is far
> safer than pretending library state is valid — and infinitely better than a
> permanently frozen touchscreen.

---

## 7. The final Rage fix

Stable Rage architecture:

    pre-rendered Rage frames + ordinary image blit + positional/bob movement

**Removed:** runtime `rotation`, `scale_x`, `scale_y`.
**Preserved:** Rage artwork, authored timing, tempo ramp, and the bob/positional
character movement (`lv_obj_set_style_translate_y` — a plain object-position
style update that never enters the transform path).

The visual sacrifice is ~1.8° of tilt and ~2.4% of squash. That is nothing
compared with repeated hard freezes.

> **Lesson: if a barely visible effect forces a dramatically heavier rendering
> path, remove it or pre-render it — do not pay for it at runtime.**

---

## 8. The prefetch-buffer experiment (a lesson in measuring the wrong thing)

Original: display ~51 KB, prefetch ~43 KB. Several Headbang/Rage frames exceeded
the prefetch capacity and fell back to **synchronous SD reads inside the timed
render section**.

Experiment: display 52,224 B, prefetch 52,224 B.

Results:
- every frame became prefetchable, `syncReads` reached **0**
- Rage render avg 25.4 -> 22.2 ms, max 72 -> 49 ms, true skip 8.1% -> 1.1%
- **but** runtime heap margin fell from ~24 KB to ~12–17 KB
- **and Headbang throughput did not meaningfully improve** (true skip 59% -> 67%)

Why Headbang did not improve:

    render current frame  ->  only THEN start prefetch of next frame

`kickPrefetchPos()` runs *after* `lv_refr_now()`, so SD and render are
**serialized** despite living on different cores. The bigger buffer moved SD time
*out of the measured render section* without actually overlapping the work.

> **Rule: a successful allocation and a better microbenchmark do not mean better
> system throughput. Measure the behaviour the user actually perceives.**

The safer original buffer configuration was **restored** while stability work
continued. The real fix — starting the next-frame prefetch *before* the current
render — remains **deferred** until stability is fully locked down, because it
adds concurrency to the animation pipeline.

---

## 9. Headbang is a SEPARATE problem

Do not conflate it with the Rage freeze. Headbang is a **performance-budget
mismatch**:

- many authored holds are 30–45 ms
- historical average render cost ~42 ms, worst frames ~100 ms
- very high true skip rate
- its five largest RGB565A8 frames (45–51 KB) exceeded the original prefetch cap,
  adding synchronous SD reads — and they sit inside the 5–10x repeat window at the
  *shortest* holds

> **The scheduler was never broken.** It was correctly holding wall-clock timing
> by skipping frames it could not render in time. Cycle timing measured 99–100%
> throughout — which is exactly why "cycle duration correct" is a useless health
> metric on its own.

Headbang optimisation is future work, tracked separately.

---

## 10. Idle lesson

Idle originally used a 173x157 RGB565A8 sprite with **±0.6° rotation** plus ~3 px
vertical translation, stepped at `LV_DEF_REFR_PERIOD` (30 ms).

That tiny rotation forced the transform path across the **largest animated sprite
in the system** at the **fastest cadence in the system**. Visual benefit:
negligible.

Final: **rotation removed, vertical bob preserved.**

> **Lesson: on this ESP32/LVGL setup, prefer cheap positional movement over
> runtime rotation/scaling whenever they look nearly equivalent.**

---

## 11. The HYPNO detour (same budget lesson, rendering side)

- **Procedural LVGL arcs** — many anti-aliased software arcs, some ~400x400 on a
  320x240 panel, overlapping, with persistent object heap use and repeated
  software redraw. Result: **freeze / severe performance loss.**
- **Animated SD Hypno frames** — memory-efficient I1 assets worked technically,
  but continuously redrawing a large background competed with the foreground
  Sunny animation. Result: **foreground animation slowdown.**
- **Static full-stage I1 Hypno** — removed the animation cost but still increased
  composition/redraw work beneath the foreground.

HYPNO was removed. Production themes are **DARK** and **PARTY**. LIGHT stays
retired (~153 KB Flash preserved).

Future HYPNO work is allowed **only** as an isolated, reversible experiment on top
of a checkpointed stable baseline.

---

## 12. Sunny Display Rendering Rules

> **Rule 1 was later vindicated a second time.** The Wi-Fi/OTA investigation
> (2026-08-23) failed three times on contiguous internal RAM, never on total
> heap and never on Flash. See [`OTA_WORKFLOW.md`](OTA_WORKFLOW.md) — including
> the non-overlapping-lifetime buffer-sharing lesson.

**Rule 1 — Protect contiguous memory.** Never judge memory safety by total free
heap. Always consider free heap **and** largest contiguous block **and** minimum
free heap for memory-sensitive rendering changes.

**Rule 2 — Runtime transforms are expensive.** Treat rotation, scale and complex
software transforms as costly on this Display. Measure before adopting.

**Rule 3 — Pre-render expensive visuals.** If an effect can be baked on the dev PC
and stored as ordinary frames, prefer that over runtime geometry.

**Rule 4 — Character animation wins.** Background/theme decoration must never
degrade Idle, Headbang, Gyrate, Rage, Rail, or touch responsiveness.

**Rule 5 — Preserve known-good checkpoints.** Physically validate -> checkpoint ->
experiment on top. Never let an experiment replace the only known-good baseline.

**Rule 6 — Measure actual throughput.** Track render time, frame skips, prefetch
behaviour, SD fallback and largest block — not "it builds" and "RAM % looks fine"
and "cycle duration is correct".

**Rule 7 — Keep experiments reversible.** New rendering work should be removable
without touching unrelated UI/animation code.

**Rule 8 — Don't optimise a metric instead of the system.** The 52 KB prefetch
experiment improved render measurements and did nothing for Headbang throughput.

**Rule 9 — Preserve frozen evidence before reset.** On a hard hang: do not reset;
capture the serial tail, run a passive touch test, photograph the screen, preserve
the matching ELF/BIN/source, hash the artifacts — *then* recover. And keep a
serial logger attached continuously (see the ch341 trap in §3).

**Rule 10 — Fail safely.** Fatal UI-library conditions must recover with a
controlled reboot, never a permanent `while(1)` lockup.

---

## 13. Evidence index

| package | incident | key artifact |
|---|---|---|
| `frozen-evidence/` | #1 | truncated `[ANIM] HB c`, HYPNO present |
| `frozen-evidence-rage-prefetch/` | #2 | frozen RAGE photo, 52 KB prefetch |
| `frozen-evidence-rage-nostats/` | #3 | **first complete LVGL OOM assert line** |
| `frozen-evidence-rage-entry/` | #4/#5 | entry breadcrumbs proving the 4,060 B split |

Do not delete or rewrite these.
