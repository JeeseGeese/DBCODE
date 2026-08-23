# Sunny Display — UI Components & LVGL Engineering Rules

> **See also:** [`ANIMATION_RENDERING_LESSONS.md`](ANIMATION_RENDERING_LESSONS.md)
> — the Rage hard-freeze incident and the Sunny Display Rendering Rules.
> `[RULE]` items here cover LVGL *layout/interaction*; that document covers
> LVGL *rendering cost and memory*. Runtime rotation/scale is effectively
> banned without measurement — see its Rule 2.


Living document for the touchscreen's **shared UI vocabulary** and the LVGL
behaviours that have physically bitten this project. The builders themselves
live in `src/main.cpp` alongside the screens; this file explains *which* to
reach for and *why*, so screens stay consistent instead of each inventing a
look.

Design tokens (`COL_CREAM/PAPER/CHARCOAL/MUTED/SUNFLOWER/ORANGE/GREEN`,
`src/main.cpp`) are byte-identical to `tokens.js` in the React SunnyUI
prototype repo — the two share one design system, so a colour decision made in
either place is already the other's.

---

## 1. Panel vs. Nav Card — the load-bearing distinction

Two container builders exist, and choosing between them is a **semantic**
decision, not a cosmetic one:

| Builder | Looks like | Means |
|---|---|---|
| `makePanel()` | flat white paper card, 1px charcoal border @10% | **information / settings content** |
| `makeNavCard()` | raised card, sunflower border, orange depth edge | **TAP ME — this opens another screen** |

> **Do not promote an ordinary informational panel to a nav card** because it
> looks plain. The entire value of `makeNavCard()` is that it is *rare*: it
> tells the user "there is more behind this one". If settings panels adopt the
> raised treatment, that signal is destroyed and every screen becomes noise.
>
> Equally, do not build a submenu entry out of `makePanel()`. That was the
> first attempt here, and on the physical panel it read as just another white
> information box — users had no cue it was enterable.

### Approved `makeNavCard()` treatment (physically validated)

- white → cream **face gradient** (deliberately *not* the flat `COL_PAPER` a
  panel uses, so the two separate at a glance)
- **2px sunflower border** — the same accent `styleChoiceCard()` uses for an
  active card, so the vocabulary is shared rather than invented
- hard **orange bottom/right depth layer** (`NAV_CARD_DEPTH`, 4px)
- white **top/left highlight layer** (`NAV_CARD_HILITE`, 2px)
- 12px corner radius, matching `makePanel()`
- right-facing chevron (`LV_SYMBOL_RIGHT`) in orange
- **pressed state physically collapses** — face travels down/right into its
  base, orange thickness collapses to nothing, highlight flips to bottom/right
  (what a sunken surface looks like under a top-left light). Outer size is
  identical in both states, so pressing never reflows the page.
- **one authoritative clickable object** (see §2)

Intended for DIAG destinations: **Audio / Recorder** (shipped), and planned
**Visualizer**, **Debug History**, and the future hidden AI menu.

### Why the depth is real geometry, not a shadow

The first implementation used `lv_obj_set_style_shadow_*`. On the physical
320×240 TFT it was **effectively invisible** — the card read as "a white panel
with a sunflower outline". LVGL's shadow is a soft alpha halo, and soft
low-contrast gradients are exactly what this panel renders worst.

The approved version instead stacks three real objects, sized purely by
asymmetric padding, so the panel cannot fail to draw them:

```
base  (orange)   pad: top 0      left 0      bottom DEPTH  right DEPTH
  hl  (white)    pad: top HILITE left HILITE bottom 0      right 0
    face         border + gradient + content
```

Each layer pads only two sides, so the layer beneath peeks out along exactly
those edges. Pressed simply **inverts** both paddings.

> **[RULE] On this TFT, prefer hard-edged stacked geometry over soft shadows
> and subtle gradients.** Low-contrast, blurred effects that look convincing on
> a desktop mockup can disappear entirely on the physical panel. Judge depth
> effects on hardware, never in a simulator or a code review.

### Typography note

This project compiles Montserrat **10/12/14 with no bold cut**, and flash sits
at ~94.5%, so adding a face is not free. Hierarchy in `makeNavCard()` is made
from **size + case + colour + tracking** (uppercase 14px charcoal with +1
letter-spacing over 12px muted) rather than weight.

---

## 2. [RULE] LVGL 9 nested-clickable — decorative children steal touches

**In LVGL 9, every object from `lv_obj_create()` is CLICKABLE by default**
(`lv_obj.c:584`, `obj->flags = LV_OBJ_FLAG_CLICKABLE;`). LVGL hit-tests the
**topmost clickable object** under the pointer.

So when a composite control is built from decorative child `lv_obj` layers,
those children sit above the control and **silently intercept every touch**.
Nothing errors; the control simply stops responding.

### Physically observed failure

`makeNavCard()`'s raised look added three decorative layers. Measured at
runtime:

```
[NAVCARD] before: base=1 hl=1 face=1 text=1     <- all clickable
[NAVCARD] after:  base=1 hl=0 face=0 text=0     <- only base owns the pointer
```

With all four clickable, `face`/`textColumn` won every hit-test and `base` —
which held the handlers — never received `PRESSED` or `CLICKED`. The card
neither sank nor navigated. **The callbacks were never lost; they were intact
but unreachable**, which is why the symptom looked like a registration bug.

### The rule

For any reusable compound button / navigation card:

> **ONE authoritative object owns** `CLICKABLE`, `PRESSED`, `RELEASED`,
> `PRESS_LOST`, `CLICKED`, and the navigation/action callback.
>
> Every decorative child `lv_obj` must have its clickable flag cleared:
>
> ```c
> lv_obj_clear_flag(child, LV_OBJ_FLAG_CLICKABLE);
> ```
>
> unless that child genuinely needs independent interaction.

**Do NOT** fix this by registering duplicate navigation handlers on every
visual layer. That makes ownership ambiguous, multiplies the work on every
future style change, and risks double-firing an action.

Validated fix:

```c
lv_obj_clear_flag(hl,         LV_OBJ_FLAG_CLICKABLE);
lv_obj_clear_flag(face,       LV_OBJ_FLAG_CLICKABLE);
lv_obj_clear_flag(textColumn, LV_OBJ_FLAG_CLICKABLE);
```

**Labels need nothing** — `lv_label`'s constructor already removes the flag
(`lv_label.c:762`). Only `lv_obj_create()` containers are the hazard.

> **This is latent across the whole file, not specific to `makeNavCard()`.**
> `makeCardChoiceRow()` escapes it today only because its cards contain labels
> and nothing else. The moment any choice card gains an `lv_obj_create()`
> child, it will break in exactly this way. Also handle `PRESS_LOST`, or
> dragging a finger off a pressed control leaves it visually stuck down.

---

## 3. [RULE] LVGL 9 ignores v8 `LV_MEM_CUSTOM` memory configuration

`include/lv_conf.h` originally configured memory with **LVGL v8 syntax**:

```c
#define LV_MEM_CUSTOM 1
#define LV_MEM_CUSTOM_ALLOC malloc
```

This project builds against **LVGL 9.5**, which **ignores those macros
entirely**. LVGL silently fell back to its v9 default — the built-in allocator
with a fixed **64KB static pool** — rather than the system `malloc` the config
plainly intended.

This was **latent for the whole project's life** and only surfaced when a
fourth screen (AUDIO LAB) was added: the pool filled, `lv_label_create()`
returned NULL, and boot died on

```
[LVGL] [Error] lv_label_set_text: Asserted at expression: obj != NULL  lv_label.c:133
```

**The diagnostic tell:** `esp_get_free_heap_size()` read *identical* before and
after constructing three entire screens. LVGL was never touching the system
heap at all.

### The correction — DO NOT REVERT

```c
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
```

This is the v9 spelling of what the v8 lines were always asking for. Effects
measured on hardware:

| | before | after |
|---|---|---|
| static RAM | 116,084 (35.4%) | **50,524 (15.4%)** |
| free heap after SD | 146,248 | **203,816** |
| heap after 4 screens | (crashed) | **76,912** |

Growing the static pool instead was tried first and **overflowed
`dram0_0_seg` by 24,280 bytes** — a static pool competes with `.bss` in a
region already nearly full. Routing through the heap avoids that and gives
LVGL a far larger, more flexible budget.

> **[RULE] When a library major-version bump lands, audit its config file for
> renamed options.** Settings that no longer exist do not warn — they are
> silently ignored, and the library quietly runs on defaults you never chose.
> An option that *looks* set is not evidence it is in force; verify with a
> runtime measurement (here, heap that failed to move).

---

## 3b. [RULE] Not every large asset belongs on microSD — redraw participation decides

**Physically tested and REJECTED, 2026-08-21.** `sunny_home_bg_image` (320x240
RGB565, 153,600 bytes — the largest single symbol in the firmware) was migrated
to microSD and streamed by LVGL's bin decoder. It was reverted after physical
validation.

The Flash and RAM numbers were excellent. The *rendering* was not:

| Theme | Result |
|---|---|
| DARK | animation smooth |
| PARTY | animation smooth |
| **LIGHT** (SD-streamed background visible) | **very slow/choppy, white redraw artifacts** |

Measured cost was genuinely as designed — Flash 1,241,917 → 1,088,437
(−153,480), heap unchanged within ~130 bytes, largest free block identical,
animation prefetch still 43KB. The image really was streamed and really was
never resident. **The implementation worked; the approach was wrong.**

### Outcome: LIGHT was RETIRED, not relocated

Rather than keep a 153,600-byte bitmap in Flash for a theme that was rarely
visible, the LIGHT theme itself was removed and replaced by **FADE**, a
procedural background generated entirely by LVGL (see `fadeTick()` /
`applyTheme()` in main.cpp). Themes are now **FADE / DARK / PARTY**.

FADE costs a few hundred bytes of code -- no image, no SD asset, no pixel
buffer. Its design is dominated by the same lesson: because changing a screen's
background colour invalidates the whole 320x240 area, it updates at a
deliberately conservative **250ms** and gets its smoothness from MANY SMALL
STEPS (28 interpolated steps per 7s segment, 49s cycle) rather than from a fast
tick. The timer is created once and paused/resumed, so it is completely dormant
in DARK/PARTY and repeated theme switching cannot leak timers or leave a stale
callback painting over the theme just chosen.

Measured: Flash 1,241,917 -> 1,088,773, **153,144 bytes recovered**.

> **[RULE]** When a large asset exists only to serve one optional theme, ask
> whether the THEME is worth the Flash -- not merely where to store the asset.
> Retiring LIGHT recovered ~153KB that neither SD streaming nor compression
> could have.

### The distinguishing property is HOW OFTEN the asset is re-read

```
GOOD -- bounded frame streaming into a reused buffer
    Animation frames: read ONCE into stageBuf/hbBufDisplay, displayed, replaced.
    One SD read per frame, into memory the renderer then treats as ordinary RAM.
    This is Sunny's proven SD-first pattern and it works well.

PROBLEMATIC -- a persistent full-screen image inside the composition
    The HOME background is not read once and cached; it is a source the
    renderer re-samples during composition, on every redraw, for as long as it
    is on screen. Backing that with file I/O puts the SD card inside the render
    loop, and on this hardware the frame rate collapses.
```

**Do NOT generalise this to "SD images are bad."** The animation system disproves
that daily. The rule is narrower and about access pattern:

> **[RULE]** Before moving an asset to microSD to save Flash, ask whether it is
> read ONCE into a buffer, or RE-SAMPLED during redraw. Bounded, reused-buffer
> streaming is safe. A persistent, always-visible, full-screen source that
> participates in composition is not — it belongs in Flash.
>
> Judge this on hardware. The Flash/RAM figures for the rejected version were
> all favourable; only the physical frame rate revealed the problem.

`sunny_header_image` (140,160 B) is in the **same problematic class** — it is
drawn on every root screen — and was deliberately never migrated.

**Consequence for capacity planning:** asset migration is largely exhausted as a
Flash-recovery strategy for this project. The remaining large images
(`sunny_header_image`, `sunny_idle_sprite`, `sunny_loading_logo`) are all
redraw-participating or boot-critical. The structurally clean route to headroom
is the **partition table** — the unused 1,441,792-byte SPIFFS partition — which
costs no RAM and no frame rate. See §1.

## 4. Screen construction budget

Screens are built once at boot and kept resident. Measured cost:

```
HOME 5,576 B · STATUS 29,168 B · DIAG 10,596 B · AUDIO 30,944 B
[SCREENS] built 4; heap 76,912, largest 73,716
[ANIM] frame buffers: display OK, prefetch OK (43KB)
```

The `[SCREENS]` line is permanent and deliberately placed after construction:
the animation prefetch buffer is sized from whatever heap remains, so this
figure is what actually predicts animation quality. A future fifth screen
should be checked against it — and note **flash is the tighter constraint at
~94.5%**, not RAM.
