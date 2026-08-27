#include <Arduino.h>
#include <lvgl.h>

#include "DisplayManager.h"
#include "SDManager.h"
#include "Screens.h"
#include "TouchManager.h"
#include "UIState.h"
#include <FS.h>
#include <SD.h>
#include "sunny_headbang_frames.h"
#include "sunny_gyrate_frames.h"
#include "sunny_rage_frames.h"
#include "sunny_railrider_frames.h"
#include "sunny_stage_cues.h"  // approved timing/offsets only -- frame PIXELS live on microSD
#include "LinkManager.h"       // body <-> display link -- fully wired; see LinkManager.h's protocol comment
#include "DebugHistory.h"    // DIAG -> DEBUG HISTORY: 32-entry static RAM ring, no heap/SD
#include "AudioUiState.h"    // DIAG -> AUDIO LAB screen state; pure logic, no LVGL/UART (see its header)

// ---------------------------------------------------------------------------
// Wi-Fi + ArduinoOTA -- a DEVELOPMENT CONVENIENCE, never a boot dependency.
// Sunny must boot, animate, mount SD and drive the Body with no network at all.
// Credentials live ONLY in the gitignored include/secrets.h; there are
// deliberately NO fallbacks, so an OTA build without it fails loudly here
// rather than silently joining some default network.
// See docs/OTA_WORKFLOW.md and docs/SECURITY_SECRETS.md.
#define SUNNY_ENABLE_OTA 0   // gate failed: +27,276B static RAM breaks the 52,224B display buffer
#if SUNNY_ENABLE_OTA
  #if __has_include("secrets.h")
    #include "secrets.h"
  #else
    #error "OTA-enabled build requires include/secrets.h -- copy include/secrets.h.example to include/secrets.h and fill in your local values (see docs/OTA_WORKFLOW.md). No fallback credentials exist by design."
  #endif
  #if !defined(SUNNY_WIFI_SSID) || !defined(SUNNY_WIFI_PASSWORD)
    #error "include/secrets.h must define both SUNNY_WIFI_SSID and SUNNY_WIFI_PASSWORD."
  #endif
  #include <WiFi.h>
  #include <ArduinoOTA.h>
#endif

// ---------------------------------------------------------------------------
// TEMPORARY — V1.2.3 three-screen UI (2026-08-16, uncommitted).
// HOME: the physically-approved fullscreen Sunny image (SunnyUI commit
// ed279a7), byte-identical to the validated navigation build. STATUS and
// DIAG: real screens sharing a FIXED stage/nav header image (the Home
// capture's top 120 rows, see src/sunny_header_image.c) so the nav sits
// at the same physical position/scale on every screen, with approved
// SunnyUI content below — STATUS as a scrollable LVGL re-flow of the
// approved Status page (mock-local values), DIAG as the approved
// Display/background panel. Empty taps do nothing.
//
// Hitbox coordinates are DERIVED from the approved composition, not
// guessed: SunnyNavBar's hand-measured percentage hotspots mapped
// through the master-scale transform (scale 240/759, x-offset 17.71)
// onto the exact 320x240 capture, then verified by rendering the boxes
// over assets/reference/sunny-home-320x240.png (2026-08-16). Slightly
// height-padded for resistive-finger forgiveness; adjacent, no overlap.
//
// TOUCH_VALIDATION_BOOT=1 boots the existing V1.2.2 five-point
// touch-validation screen instead (calibration code, constants, and
// screens are all untouched — this flag is the only way in; no gesture
// reaches it). Delete this block + the #if in setup() to restore exact
// V1.2.2 behavior.
// ---------------------------------------------------------------------------
#define TOUCH_VALIDATION_BOOT 0

                                                  // (gradient + glow + IDLE badge +
                                                  // Idle button; no header, no Sunny)
extern const lv_image_dsc_t sunny_idle_sprite;    // Sunny idle pose, 133x120 RGB565A8
                                                  // (rendered from approved source
                                                  // hb01.png; the foreground layer
                                                  // future animation frames replace)
extern const lv_image_dsc_t sunny_header_image;   // shared LOGO-FREE stage/nav header,
                                                  // 320x146, mounted at the top of every
                                                  // runtime screen (the logo now lives on
                                                  // the loading screen only)
extern const lv_image_dsc_t sunny_loading_logo;   // "Sunny by Do Better Design", 260x87
                                                  // RGB565A8 -- loading-screen branding,
                                                  // never shown during normal runtime

namespace {
// Sunny palette -- from the approved SunnyUI theme (src/theme/sunny.css).
constexpr uint32_t COL_CREAM = 0xFFF8E7;
constexpr uint32_t COL_PAPER = 0xFFFDF5;
constexpr uint32_t COL_CHARCOAL = 0x282828;
constexpr uint32_t COL_MUTED = 0x737373;
constexpr uint32_t COL_SUNFLOWER = 0xF6B92B;
constexpr uint32_t COL_ORANGE = 0xFF8A30;
constexpr uint32_t COL_GREEN = 0x63B857;

constexpr int HEADER_H = 146;  // logo-free full-width header at top of screen; content y 146..240

// Status/Diag ONLY (Home's HEADER_H/stage geometry above is untouched).
// Measured, not guessed: NAV_BAR_Y(94)+NAV_BAR_H(5)=99, the already-
// validated bottom of the stage-beam/nav indicator row -- see
// NAV_BAR_Y's own definition below. The white settings panel's content
// viewport starts here instead of at HEADER_H(146), reclaiming the
// ~46px gap between the beam and the old panel top; the still-146px-tall
// header image (potato banner included, unchanged/unmoved/unshrunk)
// keeps rendering ON TOP of that reclaimed region -- see
// buildStageScreen()'s z-order comment for how.
constexpr int STATUS_DIAG_CONTENT_TOP_Y = 100;
constexpr int TOOL_HEADER_H = 36;  // focused tool screens (buildToolScreen) -- compact bar, no banner art

lv_obj_t *homeScreen = nullptr;
lv_obj_t *statusScreen = nullptr;
lv_obj_t *diagScreen = nullptr;
lv_obj_t *audioScreen = nullptr;  // DIAG sub-screen (AUDIO LAB) -- not a 4th nav destination
lv_obj_t *debugScreen = nullptr;   // DIAG sub-screen (DEBUG HISTORY) -- also not a nav destination
lv_obj_t *sunnySprite = nullptr;   // the ONE Sunny foreground layer -- idle sprite or SD frame
lv_obj_t *homeHeaderImage = nullptr;  // the fully-lit runtime header (hidden during stage power-on)

void showHomeScreen();
void showStatusScreen();
void showDiagScreen();
void showAudioScreen();  // DIAG -> AUDIO LAB
void showDebugScreen();  // DIAG -> DEBUG HISTORY
void noteDebugEvent(DbgSource src, DbgSeverity sev, const char *msg);
void applyTheme(int mode);         // 0=LIGHT 1=DARK 2=PARTY (defined below)
void startIdleAnimation();
void startHeadbangAnimation();
void startGyrateAnimation();
void startRageAnimation();
void startRailRiderAnimation();
void stopAnimations();
void noteUserInteraction();        // resets the idle auto-cycle inactivity timer


// Last-processed touch point, for the [TOUCH] log lines only — read from
// LVGL's active indev, no TouchManager/calibration involvement.
void logNavTouch(const char *name) {
  if (linkQuiet()) return;  // UART0 is the P2 wire during a song preload
  noteUserInteraction();  // every nav/mode touch is "meaningful interaction" for the auto-cycle
  lv_point_t p = {-1, -1};
  lv_indev_t *indev = lv_indev_active();
  if (indev) lv_indev_get_point(indev, &p);
  Serial.printf("[TOUCH] %s pressed x=%d y=%d\n", name, (int)p.x, (int)p.y);
}

lv_obj_t *makeInvisibleHitbox(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t onClicked) {
  lv_obj_t *box = lv_obj_create(parent);
  lv_obj_remove_style_all(box);  // no background, no border, fully invisible
  lv_obj_set_pos(box, x, y);
  lv_obj_set_size(box, w, h);
  lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(box, onClicked, LV_EVENT_CLICKED, nullptr);
  return box;
}

// STANDARDIZED navigation geometry -- ONE identical header/nav across
// HOME/STATUS/DIAG (wide-header normalization pass): stage assembly 255px
// wide at x=32, banner y 40..156, rendered from the same source-art
// transform on every screen (Home's full image and the shared
// sunny-header-wide-320x160.png header). Hitboxes derived from
// SunnyNavBar's measured percentages at that geometry, overlay-verified
// 2026-08-16. Same physical tap locations everywhere -- muscle memory.
struct NavHitboxRect {
  int x, y, w, h;
};
constexpr NavHitboxRect NAV_HITBOXES[3] = {{69, 33, 61, 55}, {130, 33, 61, 55}, {191, 33, 61, 55}};

void addNavHitboxes(lv_obj_t *screen, const NavHitboxRect rects[3]) {
  makeInvisibleHitbox(screen, rects[0].x, rects[0].y, rects[0].w, rects[0].h, [](lv_event_t *) {
    logNavTouch("HOME");
    showHomeScreen();
  });
  makeInvisibleHitbox(screen, rects[1].x, rects[1].y, rects[1].w, rects[1].h, [](lv_event_t *) {
    logNavTouch("STATUS");
    showStatusScreen();
  });
  makeInvisibleHitbox(screen, rects[2].x, rects[2].y, rects[2].w, rects[2].h, [](lv_event_t *) {
    logNavTouch("DIAG");
    showDiagScreen();
  });
}

// ---- Active-nav indicator (every screen) ----
// The standardized header is rendered from the SOURCE banner art, whose
// underglow bars are all lit; the approved SunnyNavBar mechanic dims the
// unselected two with dark masks. Replicated here: mask the two inactive
// bars dark (#332F31, sampled from the approved masked-bar tone) and let
// the active item's own lit artwork show through. Bar rectangles from
// SunnyNavBar's measured `bar` percentages at the 255px banner geometry
// (banner rect x=32 y=40 w=255 h=116). Non-clickable: taps pass through
// to the nav hitboxes.
constexpr int NAV_BAR_Y = 94, NAV_BAR_W = 38, NAV_BAR_H = 5;
constexpr int NAV_BAR_X[3] = {79, 140, 205};  // home, status, diag (banner rect x=0 y=0 w=320 h=145)

void makeNavBarPatch(lv_obj_t *screen, int x, uint32_t color) {
  lv_obj_t *bar = lv_obj_create(screen);
  lv_obj_remove_style_all(bar);
  lv_obj_set_pos(bar, x, NAV_BAR_Y);
  lv_obj_set_size(bar, NAV_BAR_W, NAV_BAR_H);
  lv_obj_set_style_bg_color(bar, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(bar, 1, 0);
  lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
}

void addNavSelectionOverlay(lv_obj_t *screen, int activeIndex) {
  for (int i = 0; i < 3; i++) {
    if (i == activeIndex) continue;
    makeNavBarPatch(screen, NAV_BAR_X[i], 0x332F31);  // dim the inactive bars
  }
}

// Sunny idle sprite placement -- derived from the approved layout
// (SunnyCharacter's 133px contain-fit box, bottom-anchored so the pot
// bottom lands at the measured y=209) and verified by compositing the
// layers against the previously-approved baked render.
constexpr int SUNNY_SPRITE_X = 74;
constexpr int SUNNY_SPRITE_Y = 80;  // three-zone layout: saucer bottom at y=232, 3px above the safe line

// ---- HOME lower-layout state (three-zone pass) ----
lv_obj_t *statusReadout = nullptr;       // LEFT status pill -- dynamic, reports Sunny's state
lv_obj_t *statusReadoutLabel = nullptr;

// Status readout update: the lower-left pill always reports Sunny's REAL
// current state (IDLE/HEADBANG/RAGE/GYRATE/IDLIN') in the approved badge
// colors -- set by the animation start functions themselves, never
// speculatively, so a failed start can't leave a stale label displayed.
void setStatusReadout(const char *label, uint32_t bgColor, uint32_t textColor) {
  if (!statusReadout) return;
  lv_label_set_text(statusReadoutLabel, label);
  lv_obj_set_style_bg_color(statusReadout, lv_color_hex(bgColor), 0);
  lv_obj_set_style_text_color(statusReadoutLabel, lv_color_hex(textColor), 0);
  lv_obj_center(statusReadoutLabel);
}

// Circular mode-button cluster (user-directed second pass): three compact
// 44px circles in a triangle in the measured L-shaped free region --
// apex (RAGE) in the tall gap between the DIAG sign and the right ribbon
// (ribbon left edge measured x=255, art bottom row 142), bottom pair
// below the ribbon. Clearances >=4px from ribbon, >=5px from Sunny's
// petals/leaves (measured edges x202/x197), 6px from IDLE. HEAD/BANG is
// the user-pre-approved two-line fallback; touch targets equal the
// visible circles (expanding them would overlap neighbors).
struct ModeButtonSpec {
  const char *name;     // canonical name -- serial log + status readout
  const char *display;  // label inside the circle (may be two-line)
  uint32_t bg, text;
  const lv_font_t *font;
};
const ModeButtonSpec MODE_SPECS[] = {
    {"RAGE", "RAGE", 0x3B82F6, 0xFFFFFF, &lv_font_montserrat_10},
    {"HEADBANG", "HEAD\nBANG", 0xE5534B, 0xFFFFFF, &lv_font_montserrat_10},
    {"GYRATE", "GYRATE", 0xFFD447, COL_CHARCOAL, &lv_font_montserrat_10},
    {"IDLE", "IDLE", COL_CHARCOAL, 0xFFFFFF, &lv_font_montserrat_10},
};

// Manual mode selection -- ported from useSunnyIdleAutoCycle's setUserState:
// manual input always wins; picking IDLE re-arms the fresh 30s sway timer,
// picking any animation shows it with NO further auto behavior until IDLE
// is pressed again. The start functions own the status readout.
bool manualAnimHold = false;  // true after a manual non-idle pick (auto-cycle stays off)

void modeButtonEvent(lv_event_t *e) {
  const ModeButtonSpec *spec = static_cast<const ModeButtonSpec *>(lv_event_get_user_data(e));
  logNavTouch(spec->name);
  if (strcmp(spec->name, "IDLE") == 0) { manualAnimHold = false; startIdleAnimation(); }
  else if (strcmp(spec->name, "HEADBANG") == 0) { manualAnimHold = true; startHeadbangAnimation(); }
  else if (strcmp(spec->name, "GYRATE") == 0) { manualAnimHold = true; startGyrateAnimation(); }
  else if (strcmp(spec->name, "RAGE") == 0) { manualAnimHold = true; startRageAnimation(); }
}

void makeModeCircle(int centerX, int centerY, int diameter, const ModeButtonSpec *spec) {
  lv_obj_t *button = lv_button_create(homeScreen);
  lv_obj_set_pos(button, centerX - diameter / 2, centerY - diameter / 2);
  lv_obj_set_size(button, diameter, diameter);
  lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(button, lv_color_hex(spec->bg), 0);
  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, spec->display);
  lv_obj_set_style_text_color(label, lv_color_hex(spec->text), 0);
  lv_obj_set_style_text_font(label, spec->font, 0);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  // montserrat_10 is the smallest compiled font; condense spacing so the
  // labels sit as far inside the 30px circles as physically possible
  lv_obj_set_style_text_letter_space(label, -1, 0);
  lv_obj_set_style_text_line_space(label, -2, 0);
  if (strcmp(spec->name, "GYRATE") == 0)  // user-approved: white label on the yellow circle
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(label);
  lv_obj_add_event_cb(button, modeButtonEvent, LV_EVENT_CLICKED, const_cast<ModeButtonSpec *>(spec));
  lv_obj_set_ext_click_area(button, 2);  // 30px visible -> 34px touch; center spacing 35px keeps targets non-overlapping
}

// ================= Sunny animation engine (V1.2.5) =================
// sunnySprite is the ONE Sunny presentation layer (173x173 box, bottom at
// y=237). IDLE = the approved idle: static hb01 pose + the approved
// "sunnyNaturalIdle" wobble (2.8s loop, +/-3px translateY, +/-0.6deg
// rotation about 50%/88%) as LVGL transforms -- this IS the approved
// idle per sunnyAnimations.js; it needs no frames.
// Every other mode streams SD-resident frames through the SAME clock-
// driven engine the physically-approved Headbang established (authored
// wall-clock authoritative, stale states skipped, dual-core prefetch,
// synchronous fallback, static-Sunny failure fallback):
//   HEADBANG  27 RGB565A8 poses,   /sunny/animations/headbang/  (approved)
//   GYRATE    40 I8 baked samples, /sunny/animations/gyrate/    (2.35s warped loop)
//   RAGE      24 RGB565A8 cells,   /sunny/animations/rage/      (runtime energy
//             overlay + five-step speed ramp via LVGL transform, sunny_rage_frames.h)
//   RAILRIDER 19+24 I8 frames,     /sunny/animations/rail_rider/ (spin transform
//             intro at 45ms samples, wave loop at authored 14fps) -- status "IDLIN'"
enum class SunnyAnimState { IDLE, HEADBANG, GYRATE, RAGE, RAILRIDER };
SunnyAnimState currentAnimState = SunnyAnimState::IDLE;
lv_timer_t *animTimer = nullptr;
int hbFrame = 0, hbRep = 0, hbRepTarget = 0;
uint32_t hbLoadSumMs = 0, hbLoadMaxMs = 0, hbLoadCount = 0;
uint32_t hbReadSumMs = 0;  // SD-read portion of the frame time (profiling)
uint32_t animHeapMin = 0xFFFFFFFF;
int animLoopsDone = 0;         // completed loops of the CURRENT animation (auto-cycle boundary counter)
bool railIntroPhase = false;   // RAILRIDER: spin-transform schedule active (before the wave loop)
int rageStep = 0, rageCycleInStep = 0;  // approved five-step speed ramp position
constexpr int SUNNY_BOX_X = 74, SUNNY_BOX_TOP = 64;  // 173x173 box; bottom = 237

void idleWobbleY(void *obj, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t *>(obj), v, 0); }

volatile uint32_t prefetchGen = 0;  // bumped on every animation/frame-target change; stale results are ignored

void stopAnimations() {
  if (!sunnySprite) return;
  prefetchGen++;  // invalidate any in-flight prefetch so a late frame from the prior animation can't display
  lv_anim_delete(sunnySprite, nullptr);
  if (animTimer) { lv_timer_delete(animTimer); animTimer = nullptr; }
  lv_obj_set_style_translate_y(sunnySprite, 0, 0);
  lv_image_set_rotation(sunnySprite, 0);
  lv_image_set_scale_x(sunnySprite, 256);  // clear any RAGE runtime transform
  lv_image_set_scale_y(sunnySprite, 256);
  lv_image_set_src(sunnySprite, &sunny_idle_sprite);  // static fallback pose
  lv_obj_set_pos(sunnySprite, SUNNY_SPRITE_X, SUNNY_SPRITE_Y);
}

// ---------------------------------------------------------------------------
// Wi-Fi / OTA service. Deliberately tiny: no UI, no captive portal, no mDNS
// browsing beyond what ArduinoOTA needs. Nothing here may block loop().
#if SUNNY_ENABLE_OTA
constexpr char SUNNY_OTA_HOSTNAME[] = "sunny-display";
bool otaServiceUp = false;
bool otaInProgress = false;
uint32_t wifiNextAttemptMs = 0;
int wifiAttempts = 0;

// Free heap AND largest contiguous block. After the Rage incident we never
// judge memory safety by total free heap alone -- MALLOC_CAP_DEFAULT is the
// pool malloc()/lv_malloc() actually draw from.
void heapMark(const char *tag) {
  Serial.printf("[MEM] %-30s free=%lu largest=%lu\n", tag,
                (unsigned long)esp_get_free_heap_size(),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
}

// OTA-ON-DEMAND. Measured: always-on Wi-Fi cannot coexist with the validated
// animation budget -- screens 78,520 + Wi-Fi ~49,024 + display 52,224 + minimal
// prefetch 20,000 = 199,768 B against 178,900 B available after SD. Short by
// ~21 KB even with the stage buffer removed and prefetch at its floor.
// So NORMAL MODE never touches the radio; OTA MODE releases the 97,268 B of
// animation buffers FIRST and only then brings Wi-Fi up.
void beginSunnyNetwork() {
  // Deliberately empty at boot. No WiFi.mode(), no WiFi.begin(), no
  // ArduinoOTA.begin(). NOTE: WiFi.mode(WIFI_STA) alone costs ~49,024 B --
  // merely "not associating" is NOT dormancy.
}

void startOtaService() {
  ArduinoOTA.setHostname(SUNNY_OTA_HOSTNAME);
  ArduinoOTA.onStart([]() {
    otaInProgress = true;
    // Stop LVGL animation work and SD frame streaming before the flash write.
    stopAnimations();
    Serial.println(F("[OTA] update starting -- animations halted"));
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static int lastPct = -1;
    int pct = total ? (int)((done * 100UL) / total) : 0;
    if (pct / 20 != lastPct / 20) { lastPct = pct; Serial.printf("[OTA] %d%%\n", pct); }
  });
  ArduinoOTA.onEnd([]() { Serial.println(F("[OTA] complete -- rebooting into the updated slot")); });
  ArduinoOTA.onError([](ota_error_t e) {
    otaInProgress = false;
    Serial.printf("[OTA] ERROR %u -- device stays on the current firmware\n", (unsigned)e);
  });
  ArduinoOTA.begin();
  otaServiceUp = true;
  // SSID is intentionally NOT logged; the password never is, anywhere.
  Serial.printf("[NET] connected ip=%s host=%s.local -- OTA ready\n",
                WiFi.localIP().toString().c_str(), SUNNY_OTA_HOSTNAME);
  heapMark("after WiFi connected + OTA");
}

bool otaModeActive = false;

// Only ever runs while OTA MODE is active. In NORMAL MODE this is a single
// bool test per loop() -- no radio, no mDNS, no allocation.
void updateSunnyNetwork(uint32_t now) {
  if (!otaModeActive) return;
  if (otaServiceUp) { ArduinoOTA.handle(); return; }
  if (WiFi.status() == WL_CONNECTED) { startOtaService(); return; }
  if ((int32_t)(now - wifiNextAttemptMs) < 0) return;  // conservative backoff; never blocks
  wifiAttempts++;
  wifiNextAttemptMs = now + 15000UL;
  Serial.printf("[NET] not connected (attempt %d) -- retrying\n", wifiAttempts);
  WiFi.disconnect();
  WiFi.begin(SUNNY_WIFI_SSID, SUNNY_WIFI_PASSWORD);
}
#else
void heapMark(const char *tag) {
  Serial.printf("[MEM] %-30s free=%lu largest=%lu\n", tag,
                (unsigned long)esp_get_free_heap_size(),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
}
inline void beginSunnyNetwork() {}
inline void updateSunnyNetwork(uint32_t) {}
#endif

void startIdleAnimation() {
  stopAnimations();
  currentAnimState = SunnyAnimState::IDLE;
  noteUserInteraction();  // entering idle re-arms the fresh 30s sway window
  setStatusReadout("IDLE", COL_CHARCOAL, 0xFFFFFF);
  // NO rotation animation here. A non-zero rotation forces LVGL's transform
  // draw path (inverse-map + bilinear) over the 173x157 = 27,161px idle
  // sprite -- 2.3x Gyrate's redraw area, the largest in the whole animation
  // system, stepped at LV_DEF_REFR_PERIOD (30ms), the shortest interval in
  // the system. At the measured 2.02us/px blit rate that is >=55ms per
  // redraw against a 30ms budget, before the transform penalty, and it
  // bought +/-0.6deg of visible motion. The vertical sway below keeps Idle
  // alive on the plain blit path. Pivot stays set for RAGE, which reassigns
  // it per frame anyway; with rotation and scale both neutral it is inert.
  lv_image_set_pivot(sunnySprite, 87, 138);  // 50% x, 88% y of the 173x157 idle sprite
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, sunnySprite);
  lv_anim_set_exec_cb(&a, idleWobbleY);
  lv_anim_set_values(&a, 0, -3);
  lv_anim_set_duration(&a, 1400);
  lv_anim_set_playback_duration(&a, 1400);
  lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
  lv_anim_start(&a);
  Serial.println(F("[ANIM] IDLE start (sway only, no rotation)"));
}

// Bulk frame loader: one SD read of the whole .bin into a heap buffer,
// then LVGL renders from RAM. LVGL's own file-backed path reads frames
// line-by-line through VFS/FAT (measured avg 311ms/frame); a single bulk
// read is the difference between slideshow and animation.
// Dual-core prefetch pipeline: while core 1 renders the current frame
// and waits out its authored hold, a core-0 task reads the NEXT frame
// from SD into the spare buffer -- the ~31ms SD read disappears from the
// frame interval, so playback approaches the approved tempo without
// touching a single authored hold value.
// Fixed-role buffers sized to what ESP32 DRAM regions can actually
// provide contiguously at boot: display 52KB (every frame fits), prefetch
// staging 46KB (23 of 27 frames fit; the 4 oversized blur frames fall
// back to a synchronous read). Prefetched data is memcpy'd to the display
// buffer on swap (~2ms) -- far cheaper than the ~30ms SD read it hides.
// Largest frame across ALL animations, verified by regenerating every
// converter and measuring the output: Headbang f13 (160x106 RGB565A8).
// Rage max 47,964B (r07); Gyrate 14,016B; Rail intro 30,965B; wave 21,623B.
constexpr size_t LARGEST_ANIM_FRAME_BYTES = 50892;
constexpr size_t HB_BUF_DISPLAY_SIZE = 51 * 1024;  // 52,224B -- holds LARGEST_ANIM_FRAME_BYTES
uint8_t *hbBufDisplay = nullptr, *hbBufPrefetch = nullptr;
size_t hbPrefetchCap = 0;  // sized at boot from the actual largest free block
volatile size_t prefetchBytes = 0;
volatile bool prefetchTooBig = false;
lv_image_dsc_t hbFrameDsc;
TaskHandle_t sdPrefetchTaskHandle = nullptr;
volatile int prefetchFrameIndex = -1;
volatile bool prefetchReady = false;
volatile bool prefetchOk = false;

// ---- Clock-driven schedule (user-directed): the authored timeline is
// authoritative; the display shows whichever pose the clock says should
// be visible NOW, skipping intermediate poses only when the hardware
// falls behind. All 27 frames stay on SD; nothing is pre-thinned. ----
int schedFrame[172];
uint32_t schedStart[172];
int schedCount = 0;
uint32_t cycleTotalMs = 0;
uint32_t cycleStartMs = 0;
int displayedPos = -1, prefetchPos = -1;
int clockPercent = 100;  // SFX TEMPO 100|95|90 for physical comparison
uint32_t statRendered = 0, statSkipped = 0, statRenderSumMs = 0, statRenderMaxMs = 0;
uint32_t statSyncFallback = 0;  // frames too big for the prefetch buffer -> blocking SD read in animTick

// ---- Frame-pacing (jitter) instrumentation -- MEASUREMENT ONLY -------------
// Perceived smoothness tracks frame-to-frame PRESENTATION INTERVAL consistency,
// not average render time or average skip% (Rail Rider renders slower and skips
// more than Rage, yet is physically smooth). These are 1ms-bin histograms in
// .bss (2,560B static -- NOT heap; runtime heap min is ~12KB and must not move).
// Nothing is printed from animTick(); the summary is emitted on demand from the
// console handler in loop(). ANIM_CYCLE_STATS_SERIAL stays 0.
constexpr int JIT_BINS = 256;                  // 1ms bins, 0..254ms, 255 = overflow
uint16_t jitHist[5][JIT_BINS];
uint32_t jitCount[5], jitMin[5], jitMax[5], jitWait[5];
uint64_t jitSum[5], jitSumSq[5];
uint32_t jitLastPresentMs = 0;                 // 0 = no previous frame in this run

// ---- Heap fragmentation probe (Incident #3) --------------------------------
// LVGL's software transform allocates transformed_buf, HARD-CAPPED at
// MAX_BUF_SIZE = 4*hor_res*color_size = 4*320*2 = 2560B (lv_draw_sw_img.c:36).
// Measured demand across all 24 Rage frames: 2268-2544B. Incident #3 died on
// that allocation while esp_get_free_heap_size() reported 14,448B FREE --
// so the suspect is loss of a large enough CONTIGUOUS block, not exhaustion.
// Only Rage reaches this path (applyRageTransform is the sole per-frame caller
// of lv_image_set_rotation/scale_x/scale_y). Sampled once per RENDERED frame;
// at most 5 threshold lines are ever emitted, so this cannot become the flood.
// ---- RAGE ENTRY breadcrumbs (Incident #4) ----------------------------------
// lv_malloc -> lv_malloc_core -> malloc() -> ESP-IDF MALLOC_CAP_DEFAULT.
// We therefore query MALLOC_CAP_DEFAULT (the pool LVGL actually draws from) and
// also 8BIT for cross-checking. Traced for the first few presentations after a
// Rage entry only -- steady state prints nothing.
int rageTrace = 0;
void rbc(const char *tag) {
  if (rageTrace <= 0) return;
  Serial.printf("[RAGE-ENTRY %s] free=%lu largest=%lu lg8=%lu min=%lu\n", tag,
                (unsigned long)esp_get_free_heap_size(),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                (unsigned long)esp_get_minimum_free_heap_size());
}
uint32_t heapLbMin = 0xFFFFFFFF, heapLbMinFree = 0;
uint32_t heapLbLast = 0, heapFreeLast = 0;
uint8_t  heapThreshHit = 0;
constexpr uint32_t HEAP_THRESH[5] = {8192, 6144, 4096, 3072, 2560};
int jitWaitedFor = -1;                         // dedupe: one wait counted per target frame

void jitReset() {
  memset(jitHist, 0, sizeof(jitHist));
  for (int i = 0; i < 5; i++) { jitCount[i] = jitSum[i] = jitSumSq[i] = 0; jitMax[i] = jitWait[i] = 0; jitMin[i] = 0xFFFFFFFF; }
  jitLastPresentMs = 0; jitWaitedFor = -1;
}

uint32_t jitPercentile(int a, uint32_t nth) {   // nth = 1-based rank within jitCount[a]
  uint32_t seen = 0;
  for (int b = 0; b < JIT_BINS; b++) { seen += jitHist[a][b]; if (seen >= nth) return (uint32_t)b; }
  return 0;
}

void jitReport() {  // called from the console handler -- NEVER from animTick()
  static const char *nm[] = {"IDLE", "HB", "GYRATE", "RAGE", "RAIL"};
  Serial.println(F("[JIT] anim  n   min  p50  mean  p95  p99  max  sdev  waits"));
  for (int a = 0; a < 5; a++) {
    if (!jitCount[a]) continue;
    uint32_t n = jitCount[a];
    uint32_t mean10 = (uint32_t)((jitSum[a] * 10) / n);           // mean x10
    uint64_t var100 = (jitSumSq[a] * 100) / n - (uint64_t)mean10 * mean10;
    uint32_t sd10 = 0; while ((uint64_t)(sd10 + 1) * (sd10 + 1) <= var100) sd10++;
    Serial.printf("[JIT] %-6s %5lu %4lu %4lu %5lu.%lu %4lu %4lu %4lu %4lu.%lu %5lu\n",
                  nm[a], (unsigned long)n, (unsigned long)jitMin[a],
                  (unsigned long)jitPercentile(a, (n + 1) / 2),
                  (unsigned long)(mean10 / 10), (unsigned long)(mean10 % 10),
                  (unsigned long)jitPercentile(a, (uint32_t)((uint64_t)n * 95 / 100)),
                  (unsigned long)jitPercentile(a, (uint32_t)((uint64_t)n * 99 / 100)),
                  (unsigned long)jitMax[a], (unsigned long)(sd10 / 10), (unsigned long)(sd10 % 10),
                  (unsigned long)jitWait[a]);
  }
  Serial.printf("[HEAP] largestBlockMin %lu (freeHeapThen %lu) | now largest %lu free %lu\n",
                (unsigned long)heapLbMin, (unsigned long)heapLbMinFree,
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                (unsigned long)esp_get_free_heap_size());
  Serial.printf("[JIT] rendered %lu skipped %lu syncReads %lu heapMin %lu\n",
                (unsigned long)statRendered, (unsigned long)statSkipped,
                (unsigned long)statSyncFallback, (unsigned long)animHeapMin);
}

// The ACTIVE frame table -- which approved animation the shared engine is
// streaming. Every animation reuses the same schedule/prefetch machinery
// the physically-approved Headbang established.
const SunnyAnimFrame *animTable = HEADBANG_FRAMES;
int animTableCount = HEADBANG_FRAME_COUNT;
volatile uint32_t prefetchGenDone = 0;  // generation the core-0 task last completed

void buildHeadbangCycle() {
  animTable = HEADBANG_FRAMES;
  animTableCount = HEADBANG_FRAME_COUNT;
  int reps = random(HEADBANG_REPEAT_MIN, HEADBANG_REPEAT_MAX + 1);
  schedCount = 0;
  uint32_t t = 0;
  auto push = [&](int f) {
    schedFrame[schedCount] = f;
    schedStart[schedCount] = t;
    t += HEADBANG_FRAMES[f].holdMs;
    schedCount++;
  };
  for (int f = 0; f <= 5; f++) push(f);
  for (int r = 0; r < reps; r++)
    for (int f = HEADBANG_REPEAT_FROM; f <= HEADBANG_REPEAT_UNTIL; f++) push(f);
  for (int f = 21; f <= 26; f++) push(f);
  cycleTotalMs = t;
}

// Straight run of a whole frame table at its authored holds (GYRATE's 40
// baked samples, RAILRIDER's intro and wave tables).
void buildTableCycle(const SunnyAnimFrame *table, int count) {
  animTable = table;
  animTableCount = count;
  schedCount = 0;
  uint32_t t = 0;
  for (int f = 0; f < count; f++) {
    schedFrame[schedCount] = f;
    schedStart[schedCount] = t;
    t += table[f].holdMs;
    schedCount++;
  }
  cycleTotalMs = t;
}

// RAGE: authored per-frame DURs divided by the current ramp speed -- the
// reference advances its frame clock at (speed/100)x, which is exactly a
// schedule whose holds are DUR*100/speed. First pass after a fresh start
// begins at RAGE_START_FRAME (approved anti-"stuck first frame" behavior).
void buildRageCycle(int startFrame) {
  animTable = RAGE_FRAMES;
  animTableCount = RAGE_FRAME_COUNT;
  int speed = RAGE_SPEED_STEPS[rageStep];
  schedCount = 0;
  uint32_t t = 0;
  for (int f = startFrame; f < RAGE_FRAME_COUNT; f++) {
    schedFrame[schedCount] = f;
    schedStart[schedCount] = t;
    t += (RAGE_FRAMES[f].holdMs * 100 + speed / 2) / speed;
    schedCount++;
  }
  cycleTotalMs = t;
}

int readFrameFromPath(const char *vfsPath, uint8_t *buf, size_t cap, size_t *outSize) {
  File file = SD.open(vfsPath);
  if (!file) return 0;
  size_t size = file.size();
  if (size < 12) { file.close(); return 0; }
  if (size > cap) { file.close(); return -1; }  // too big for this buffer
  size_t got = file.read(buf, size);
  file.close();
  if (outSize) *outSize = size;
  return got == size ? 1 : 0;
}

int readFrameIntoBuffer(int index, uint8_t *buf, size_t cap, size_t *outSize) {
  if (index < 0 || index >= animTableCount) return 0;  // never index past the active table
  return readFrameFromPath(animTable[index].path + 2, buf, cap, outSize);  // +2 strips LVGL's "S:" prefix
}

// The core-0 task reads ONLY this main-core snapshot of the requested frame
// path -- it never touches animTable/schedFrame itself, so an animation
// switch on core 1 can't race it into a stale table or index (a mid-switch
// overwrite at worst yields a torn-but-terminated path string whose open()
// fails, which the generation check below then discards).
char prefetchPath[72] = "";

void sdPrefetchTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t gen = prefetchGen;  // the request generation this read serves
    size_t size = 0;
    int r = readFrameFromPath(prefetchPath, hbBufPrefetch, hbPrefetchCap, &size);
    prefetchBytes = size;
    prefetchTooBig = (r == -1);
    prefetchOk = (r == 1);
    prefetchGenDone = gen;
    prefetchReady = true;
  }
}

void kickPrefetchPos(int pos) {
  if (pos >= schedCount) pos = schedCount - 1;
  prefetchGen++;  // any older in-flight read becomes stale
  prefetchPos = pos;
  prefetchFrameIndex = schedFrame[pos];
  snprintf(prefetchPath, sizeof(prefetchPath), "%s", animTable[prefetchFrameIndex].path + 2);
  prefetchReady = false;
  if (sdPrefetchTaskHandle && hbBufPrefetch) xTaskNotifyGive(sdPrefetchTaskHandle);
  else { prefetchGenDone = prefetchGen; prefetchReady = true; prefetchOk = false; prefetchTooBig = true; }  // no prefetch buffer: sync path
}

void useDisplayBuffer() {  // build the LVGL descriptor from hbBufDisplay (.bin header is authoritative)
  uint16_t w = hbBufDisplay[4] | (hbBufDisplay[5] << 8);
  uint16_t h = hbBufDisplay[6] | (hbBufDisplay[7] << 8);
  uint8_t cf = hbBufDisplay[1];
  hbFrameDsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  hbFrameDsc.header.w = w;
  hbFrameDsc.header.h = h;
  if (cf == 0x07) {  // I8 shared-palette (GYRATE / RAIL RIDER): 1KB BGRA palette + indices
    hbFrameDsc.header.cf = LV_COLOR_FORMAT_I8;
    hbFrameDsc.header.stride = w;
    hbFrameDsc.data_size = 1024 + (uint32_t)w * h;
  } else {           // RGB565A8 (HEADBANG / RAGE)
    hbFrameDsc.header.cf = LV_COLOR_FORMAT_RGB565A8;
    hbFrameDsc.header.stride = w * 2;
    hbFrameDsc.data_size = (uint32_t)w * h * 3;
  }
  hbFrameDsc.data = hbBufDisplay + 12;
}

// ---- Idle auto-cycle (ported from SunnyUI useSunnyIdleAutoCycle) ----
// 30s untouched Idle -> Rail Rider transform ("IDLIN'") -> ~30s more ->
// indefinite Rage -> Headbang -> Gyrate -> Rail Rider cycling, each state
// held for a random 2-10 of ITS OWN complete loops. Per user direction the
// auto-cycle only ever switches at CLEAN LOOP BOUNDARIES (the reference's
// wall-clock timers are re-expressed as loop counts, using the same 2-10
// randomization) -- an animation is never cut mid-loop. Manual input wins.
enum class AutoPhase { SWAY, INTRO, CYCLE };
AutoPhase autoPhase = AutoPhase::SWAY;
uint32_t swayStartMs = 0;    // last "meaningful interaction" (or idle entry)
uint32_t introStartMs = 0;   // Rail Rider intro phase start
int autoCycleIndex = 0;
int autoLoopTarget = 0;
constexpr uint32_t AUTO_IDLE_SWAY_MS = 30000;        // IDLE_SWAY_SECONDS
constexpr uint32_t AUTO_RAIL_INTRO_MS = 30000;       // RAIL_RIDER_INTRO_SECONDS
constexpr SunnyAnimState AUTO_CYCLE_ORDER[4] = {SunnyAnimState::RAGE, SunnyAnimState::HEADBANG,
                                                SunnyAnimState::GYRATE, SunnyAnimState::RAILRIDER};
bool autoCycleEngaged() { return autoPhase == AutoPhase::INTRO || autoPhase == AutoPhase::CYCLE; }

void startAutoCycleState(SunnyAnimState next) {
  autoLoopTarget = random(2, 11);  // approved 2-10 complete loops
  const char *names[] = {"IDLE", "HEADBANG", "GYRATE", "RAGE", "RAILRIDER"};
  Serial.printf("[AUTO] -> %s for %d loops\n", names[(int)next], autoLoopTarget);
  switch (next) {
    case SunnyAnimState::RAGE: startRageAnimation(); break;
    case SunnyAnimState::HEADBANG: startHeadbangAnimation(); break;
    case SunnyAnimState::GYRATE: startGyrateAnimation(); break;
    default: startRailRiderAnimation(); break;
  }
}

// approved sequence advance (wind-up 0..5, repeat window 6..20 x N, settle 21..26)
int advanceHeadbangIndex(int current) {
  if (current == HEADBANG_REPEAT_UNTIL && hbRep < hbRepTarget) { hbRep++; return HEADBANG_REPEAT_FROM; }
  if (current >= HEADBANG_FRAME_COUNT - 1) {
    hbRep = 0;
    hbRepTarget = random(HEADBANG_REPEAT_MIN, HEADBANG_REPEAT_MAX + 1);
    return 0;
  }
  return current + 1;
}

// RAGE runtime motion overlay -- the reference's energy-driven bob/rotate/
// squash, computed live so the intra-frame interpolation and speed-ramp
// intensity stay exact (LVGL image transform about the 50%/88% pivot; the
// same mechanism as the approved idle wobble).
void applyRageTransform(uint32_t elapsed) {
  if (displayedPos < 0) return;
  int pos = displayedPos;
  int i = schedFrame[pos];
  uint32_t start = schedStart[pos];
  uint32_t end = pos + 1 < schedCount ? schedStart[pos + 1] : cycleTotalMs;
  float p = end > start ? (float)(elapsed - start) / (float)(end - start) : 1.0f;
  if (p < 0) p = 0;
  if (p > 1) p = 1;
  float e0 = RAGE_ENERGY100[i] / 100.0f, e1 = RAGE_ENERGY100[(i + 1) % RAGE_FRAME_COUNT] / 100.0f;
  float eMix = e0 + (e1 - e0) * p;
  int speed = RAGE_SPEED_STEPS[rageStep];
  float intensity = 0.45f + 0.55f * (float)(speed - RAGE_MIN_SPEED) / (float)(RAGE_MAX_SPEED - RAGE_MIN_SPEED);
  float s = sinf(p * PI);
  float dir = (i % 2 == 0) ? 1.0f : -1.0f;
  float bob = -s * (1.2f + eMix * 4.6f) * intensity * RAGE_MOTION_SCALE;
  float rot = dir * s * eMix * 1.8f * intensity;
  float sq = 1.0f + s * eMix * 0.024f * intensity;
  // RAGE STABILITY FIX (incidents #1-#5, mechanism PROVEN by the entry probe).
  // lv_image_set_rotation/scale_x/scale_y put LVGL on the software transform
  // path. Measured directly on device: each time those setters CHANGED value
  // LVGL allocated exactly 4,060 B and the largest contiguous block collapsed
  //     6644 -> 2676        5108 -> 1652        6644 -> 2676
  // while transform_and_recolor then needs 2,268-2,544 B contiguous
  // (MAX_BUF_SIZE = 4*320*2 = 2560 B cap, lv_draw_sw_img.c:36). At 1,652 B the
  // request cannot be met -> LV_ASSERT_MALLOC -> hard wedge.
  // The entire visual cost of removing this is <=1.8 deg of tilt and <=2.4% of
  // squash. Not worth repeated hard freezes.
  // The bob is a plain object-position style update -- it does NOT invoke the
  // image transform path -- so the positional character motion is preserved.
  (void)rot; (void)sq;
  lv_obj_set_style_translate_y(sunnySprite, (int32_t)lroundf(bob), 0);
}

// One approved loop just completed -- rebuild the next cycle's schedule, or
// hand control to the auto-cycle at this clean boundary. Returns false if
// the animation was switched (the caller's timer is already gone).
bool advanceAnimationCycle() {
  switch (currentAnimState) {
    case SunnyAnimState::RAILRIDER:
      if (railIntroPhase) {  // spin transform done -> wave loop (not a loop boundary)
        railIntroPhase = false;
        buildTableCycle(RAILRIDER_WAVE_FRAMES, RAILRIDER_WAVE_COUNT);
        return true;
      }
      animLoopsDone++;
      break;
    case SunnyAnimState::RAGE:
      animLoopsDone++;
      if (++rageCycleInStep >= RAGE_CYCLES_PER_STEP) {  // approved ramp: 2 full sheet passes per speed step
        rageCycleInStep = 0;
        rageStep = (rageStep + 1) % RAGE_SPEED_STEP_COUNT;
      }
      break;
    default:
      animLoopsDone++;
      break;
  }

  if (autoCycleEngaged()) {
    if (autoPhase == AutoPhase::INTRO && currentAnimState == SunnyAnimState::RAILRIDER &&
        millis() - introStartMs >= AUTO_RAIL_INTRO_MS) {
      autoPhase = AutoPhase::CYCLE;
      autoCycleIndex = 0;
      startAutoCycleState(AUTO_CYCLE_ORDER[autoCycleIndex]);
      return false;
    }
    if (autoPhase == AutoPhase::CYCLE && animLoopsDone >= autoLoopTarget) {
      autoCycleIndex = (autoCycleIndex + 1) % 4;
      startAutoCycleState(AUTO_CYCLE_ORDER[autoCycleIndex]);
      return false;
    }
  }

  switch (currentAnimState) {  // next loop of the same animation
    case SunnyAnimState::HEADBANG: buildHeadbangCycle(); break;
    case SunnyAnimState::GYRATE: buildTableCycle(GYRATE_FRAMES, GYRATE_FRAME_COUNT); break;
    case SunnyAnimState::RAGE: buildRageCycle(0); break;
    default: buildTableCycle(RAILRIDER_WAVE_FRAMES, RAILRIDER_WAVE_COUNT); break;
  }
  return true;
}

void animTick(lv_timer_t *timer) {
  (void)timer;
  uint32_t wall = millis() - cycleStartMs;
  uint32_t elapsed = (uint32_t)((uint64_t)wall * clockPercent / 100);
  if (currentAnimState == SunnyAnimState::RAGE) applyRageTransform(elapsed);
  if (elapsed >= cycleTotalMs) {
    // DIAGNOSTIC BUILD -- hard-hang isolation, incidents #1 and #2.
    // Both hard hangs stopped mid-transmission inside THIS Serial.printf, at a
    // cycle boundary, with the whole cooperative loop then permanently dead and
    // no watchdog/panic/reset. Serial is UART0 with tx_buffer_size = 0 (Arduino
    // default; only setRxBufferSize is called), so uart_write_bytes() blocks on
    // a portMAX_DELAY semaphore while holding both UART_MUTEX and HSERIAL_MUTEX.
    // A task blocked on a semaphore yields, so the idle task still feeds the
    // task watchdog -- which is exactly why neither incident produced one.
    // This build performs ZERO Serial writes at the cycle boundary. Counters
    // below still update in RAM. Set to 1 to restore the summary.
#define ANIM_CYCLE_STATS_SERIAL 0
#if ANIM_CYCLE_STATS_SERIAL
    static const char *cycleNames[] = {"IDLE", "HB", "GYRATE", "RAGE", "RAIL"};
    Serial.printf("[ANIM] %s cycle: target %lums actual %lums (%d%%), rendered %lu skipped %lu (%lu%%), render avg %lums max %lums, syncReads %lu, heap min %lu\n",
                  cycleNames[(int)currentAnimState], (unsigned long)cycleTotalMs, (unsigned long)wall,
                  (int)(cycleTotalMs ? (100UL * cycleTotalMs) / wall : 0),
                  (unsigned long)statRendered, (unsigned long)statSkipped,
                  (unsigned long)(statRendered + statSkipped ? (100 * statSkipped) / (statRendered + statSkipped) : 0),
                  (unsigned long)(statRendered ? statRenderSumMs / statRendered : 0), (unsigned long)statRenderMaxMs,
                  (unsigned long)statSyncFallback, (unsigned long)animHeapMin);
#else
    (void)wall;  // counters keep updating in RAM; nothing is transmitted here
#endif
    if (!advanceAnimationCycle()) return;  // switched to another animation at this boundary
    cycleStartMs = millis();
    displayedPos = -1;
    kickPrefetchPos(0);
    return;
  }
  // which schedule position should be visible now?
  int desired = displayedPos < 0 ? 0 : displayedPos;
  while (desired + 1 < schedCount && schedStart[desired + 1] <= elapsed) desired++;
  if (desired == displayedPos) return;          // current pose still correct
  if (!prefetchReady || prefetchGenDone != prefetchGen) {  // next frame still loading (or stale); hold current pose
    if (jitWaitedFor != desired) { jitWait[(int)currentAnimState]++; jitWaitedFor = desired; }  // SD is the limiter here
    return;
  }
  if (prefetchPos < desired && (prefetchOk || prefetchTooBig)) {
    statSkipped += desired - prefetchPos;       // obsolete prefetch -- skip ahead to the clock
    kickPrefetchPos(desired);
    return;
  }
  int showPos = prefetchPos;
  rbc("09 prefetch-ready pre-memcpy");
  uint32_t t0 = millis();
  if (prefetchOk) {
    memcpy(hbBufDisplay, hbBufPrefetch, prefetchBytes);
  } else if (prefetchTooBig) {
    statSyncFallback++;  // must stay 0 now that the prefetch buffer holds every frame
    if (readFrameIntoBuffer(schedFrame[showPos], hbBufDisplay, HB_BUF_DISPLAY_SIZE, nullptr) != 1) {
      Serial.println(F("[ANIM] ERROR frame read failed"));
      Serial.println(F("[ANIM] fallback to static Sunny"));
      startIdleAnimation();
      return;
    }
  } else {
    Serial.println(F("[ANIM] ERROR prefetched frame unavailable"));
    Serial.println(F("[ANIM] fallback to static Sunny"));
    startIdleAnimation();
    return;
  }
  const SunnyAnimFrame &f = animTable[schedFrame[showPos]];
  useDisplayBuffer();
  lv_image_set_src(sunnySprite, nullptr);
  lv_image_set_src(sunnySprite, &hbFrameDsc);
  lv_obj_set_pos(sunnySprite, SUNNY_BOX_X + f.offX, SUNNY_BOX_TOP + f.offY);
  if (currentAnimState == SunnyAnimState::RAGE)  // keep the runtime-motion pivot at 50%/88% of the BOX
    lv_image_set_pivot(sunnySprite, RAGE_PIVOT_X - f.offX, RAGE_PIVOT_Y - f.offY);
  rbc("10 pre-lv_refr_now");
  lv_refr_now(nullptr);
  rbc("11 post-lv_refr_now  FRAME PRESENTED");
  if (rageTrace > 0) rageTrace--;
  uint32_t dt = millis() - t0;
  statRenderSumMs += dt;
  statRendered++;
  if (dt > statRenderMaxMs) statRenderMaxMs = dt;
  if (displayedPos >= 0 && showPos > displayedPos + 1) statSkipped += showPos - displayedPos - 1;
  displayedPos = showPos;
  {  // frame-pacing sample: interval between successive VISIBLE frames
    uint32_t nowMs = millis();
    if (jitLastPresentMs) {
      uint32_t iv = nowMs - jitLastPresentMs;
      int a = (int)currentAnimState;
      jitHist[a][iv < JIT_BINS ? iv : JIT_BINS - 1]++;
      jitCount[a]++; jitSum[a] += iv; jitSumSq[a] += (uint64_t)iv * iv;
      if (iv < jitMin[a]) jitMin[a] = iv;
      if (iv > jitMax[a]) jitMax[a] = iv;
    }
    jitLastPresentMs = nowMs;
  }
  uint32_t heap = esp_get_free_heap_size();
  if (heap < animHeapMin) animHeapMin = heap;
  {  // contiguous-block probe -- the metric that actually failed in Incident #3
    uint32_t lb = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    heapLbLast = lb; heapFreeLast = heap;
    if (lb < heapLbMin) { heapLbMin = lb; heapLbMinFree = heap; }
    for (int i = 0; i < 5; i++) {
      if (!(heapThreshHit & (1 << i)) && lb < HEAP_THRESH[i]) {
        heapThreshHit |= (1 << i);
        Serial.printf("[HEAP] largest<%lu lb=%lu free=%lu anim=%d frame=%d\n",
                      (unsigned long)HEAP_THRESH[i], (unsigned long)lb, (unsigned long)heap,
                      (int)currentAnimState, schedFrame[showPos]);
      }
    }
  }
  kickPrefetchPos(showPos + 1);
}

// Shared start machinery for every SD-streamed animation: probe the frame
// set, secure the buffers/prefetch task, reset stats, arm the clock-driven
// timer. buildSchedule ran by the caller AFTER stopAnimations so the fresh
// prefetch generation can't race a dying one.
bool beginFrameAnimation(const char *probePath, const char *name, SunnyAnimState state) {
  if (!sdFileExists(probePath)) {
    Serial.printf("[ANIM] ERROR %s frames missing on SD\n", name);
    Serial.println(F("[ANIM] fallback to static Sunny"));
    startIdleAnimation();
    return false;
  }
  if (!hbBufDisplay) hbBufDisplay = static_cast<uint8_t *>(malloc(HB_BUF_DISPLAY_SIZE));
  if (!hbBufDisplay) {
    Serial.println(F("[ANIM] ERROR frame buffer allocation failed"));
    Serial.println(F("[ANIM] fallback to static Sunny"));
    startIdleAnimation();
    return false;
  }
  if (!sdPrefetchTaskHandle && hbBufPrefetch)
    xTaskCreatePinnedToCore(sdPrefetchTask, "sdPrefetch", 4096, nullptr, 1, &sdPrefetchTaskHandle, 0);
  stopAnimations();
  currentAnimState = state;
  animLoopsDone = 0;
  statRendered = statSkipped = statRenderSumMs = statRenderMaxMs = statSyncFallback = 0;
  animHeapMin = 0xFFFFFFFF;
  return true;
}

void launchFrameAnimation(const char *name) {
  cycleStartMs = millis();
  displayedPos = -1;
  jitLastPresentMs = 0;  // never span an animation switch with an interval sample
  jitWaitedFor = -1;
  Serial.printf("[ANIM] %s start (clock-driven at %d%%, cycle %lums, %d positions), heap before %lu\n",
                name, clockPercent, (unsigned long)cycleTotalMs, schedCount, (unsigned long)esp_get_free_heap_size());
  kickPrefetchPos(0);
  animTimer = lv_timer_create(animTick, 10, nullptr);
}

void startHeadbangAnimation() {
  if (!beginFrameAnimation("/sunny/animations/headbang/f01.bin", "HEADBANG", SunnyAnimState::HEADBANG)) return;
  setStatusReadout("HEADBANG", 0xE5534B, 0xFFFFFF);
  buildHeadbangCycle();
  launchFrameAnimation("HEADBANG");
}

void startGyrateAnimation() {
  if (!beginFrameAnimation("/sunny/animations/gyrate/g01.bin", "GYRATE", SunnyAnimState::GYRATE)) return;
  setStatusReadout("GYRATE", 0xFFD447, COL_CHARCOAL);
  buildTableCycle(GYRATE_FRAMES, GYRATE_FRAME_COUNT);
  launchFrameAnimation("GYRATE");
}

void startRageAnimation() {
  rageTrace = 0;  // breadcrumbs OFF for the stability build (set >0 to re-arm)
  rbc("01 request received");
  if (!beginFrameAnimation("/sunny/animations/rage/r01.bin", "RAGE", SunnyAnimState::RAGE)) { rageTrace = 0; return; }
  rbc("02 prev-anim stopped, state=RAGE, buffers ensured");
  setStatusReadout("RAGE", 0x3B82F6, 0xFFFFFF);
  rbc("03 status readout set");
  rageStep = 0;
  rageCycleInStep = 0;
  buildRageCycle(RAGE_START_FRAME);  // approved fresh-mount behavior: skip the low-energy antic once
  rbc("04 schedule built");
  launchFrameAnimation("RAGE");
  rbc("06 first prefetch kicked, timer armed");
}

void startRailRiderAnimation() {
  if (!beginFrameAnimation("/sunny/animations/rail_rider/i01.bin", "RAILRIDER", SunnyAnimState::RAILRIDER)) return;
  setStatusReadout("IDLIN'", COL_CHARCOAL, 0xFFFFFF);  // approved label: never "IDLE" during Rail Rider
  railIntroPhase = true;  // approved spin transform always precedes the wave loop
  buildTableCycle(RAILRIDER_INTRO_FRAMES, RAILRIDER_INTRO_COUNT);
  launchFrameAnimation("RAILRIDER");
}

void noteUserInteraction() {
  swayStartMs = millis();
  if (autoCycleEngaged()) {
    autoPhase = AutoPhase::SWAY;  // manual input immediately exits the auto-cycle
    Serial.println(F("[AUTO] manual interaction -- auto-cycle exited"));
  }
}

// ================= Display theme (Diag Light/Dark/Party) =================
// Faithful to the approved SunnyUI background-mode design: only the page
// CANVAS changes; panels keep their light paper surfaces, and the stage/
// Sunny artwork stays untouched (no recolored assets, no second Home
// image -- Home just hides its baked light background in dark/party).
struct CardChoiceGroup {
  lv_obj_t *cards[3];
  int selected;
};
CardChoiceGroup backgroundGroup = {};  // Diag's Light/Dark/Party picker -- mirrors currentThemeMode

void styleChoiceCard(lv_obj_t *card, bool active) {
  lv_obj_set_style_border_color(card, lv_color_hex(active ? COL_SUNFLOWER : COL_CHARCOAL), 0);
  lv_obj_set_style_border_opa(card, active ? LV_OPA_COVER : LV_OPA_10, 0);
  lv_obj_set_style_border_width(card, 2, 0);
  lv_obj_set_style_bg_color(card, lv_color_hex(active ? 0xFFF3CC : COL_PAPER), 0);
}

// currentThemeMode is the ONE authoritative theme state: the Diag picker's
// highlighted card is always re-derived from it here, never tracked
// separately -- so a DARK cold boot shows DARK selected, and the selection
// stays synchronized however the theme is changed.
// ---- HOME background themes: DARK and PARTY ----
//
// These two are the physically validated modes. Three other backgrounds were
// built and REJECTED; the history is kept so none of them is attempted again
// without new information (full record in docs/SUNNY_UI_COMPONENTS.md, and the
// hard-hang evidence package under scratchpad/frozen-evidence/):
//
//   LIGHT  -- 320x240 compiled RGB565 bitmap, 153,600 bytes of Flash. Retired
//             to recover that space; sunny_home_bg_image is NOT coming back.
//             Streaming it from microSD was tried first and rejected: LIGHT
//             became choppy with white redraw artifacts while DARK/PARTY
//             stayed smooth.
//   FADE   -- procedural colour wash. Performed acceptably, looked dull.
//   HYPNO  -- rotating spiral. Tried three ways, all rejected:
//             * 13-14 concentric lv_arc widgets (outermost 400x400 on a
//               320x240 panel) -- FROZE the display; even hidden, the resident
//               arc objects cost 7.6KB and made Headbang/Gyrate/Rage choppy.
//             * 16 SD-streamed I1 frames at 940ms, then 288x160 at 2200ms --
//               both still slowed Idle, even with the redraw rate tuned BELOW
//               the version that had already caused the slowdown.
//             * static I1 image + 10s palette cycle -- HARD HANG during Rage:
//               120s of total serial silence, no watchdog, no Guru, no reset.
//
// The through-line: on this Display, ANY persistent full-stage background that
// participates in composition competes with Sunny's own animation. Bounded
// frame streaming into a reused buffer (the stage/headbang/gyrate/rage system)
// remains correct and untouched -- that architecture is not the problem.
//
// Foreground animation quality wins. Do not reintroduce a full-stage
// background without a fundamentally cheaper rendering approach.
enum { THEME_DARK = 0, THEME_PARTY = 1 };
constexpr int THEME_COUNT = 2;
lv_obj_t *themeCards[THEME_COUNT] = {};

int currentThemeMode = 0;
void applyTheme(int mode) {
  currentThemeMode = mode;
  static const char *names[] = {"DARK", "PARTY"};
  Serial.printf("[THEME] %s\n", names[mode]);
  if (themeCards[0]) {
    for (int i = 0; i < THEME_COUNT; i++) styleChoiceCard(themeCards[i], i == mode);
  }

  // Both themes are static fills -- no timer, no per-tick work, nothing to
  // start or stop. This is the known-good pre-experiment behaviour.
  uint32_t bg = (mode == THEME_DARK) ? 0x1C1917 : 0x1B1420;
  uint32_t grad = (mode == THEME_PARTY) ? 0x46215C : bg;

  lv_obj_t *screens[] = {homeScreen, statusScreen, diagScreen, audioScreen};
  for (lv_obj_t *scr : screens) {
    if (!scr) continue;
    lv_obj_set_style_bg_color(scr, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(grad), 0);
    lv_obj_set_style_bg_grad_dir(scr, mode == THEME_PARTY ? LV_GRAD_DIR_VER : LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  }
}

// ================= Stage power-on (REBUILT: real lighting states) =================
// User-directed rebuild: the black-overlay technique is gone. The stage
// now powers on via 12 complete stage-lighting FRAMES generated from the
// approved art (dim structure -> banner glows -> truss neon -> station
// discs -> surge -> full), stored on the microSD at
// /sunny/ui/stage_power/s01..s12.bin (SD-first rule). Light groups use
// feathered organic masks that follow the light shapes -- no rectangles.
// s12 is byte-identical to the runtime header composited on the dark
// canvas, so the handoff is seamless. Timing keeps the authored 5.7s
// envelope and cue order, with small flicker states.
bool stagePowerOnDone = false;
lv_obj_t *stageOverlay = nullptr;      // input blocker while powering
lv_obj_t *stageAnimImage = nullptr;    // the frame display object
uint32_t stageStartMs = 0;
uint8_t *stageBuf = nullptr;
constexpr size_t STAGE_BUF_SIZE = 49 * 1024;  // I8 shared-palette frames are 47,756B
lv_image_dsc_t stageDsc;
int stageCueIndex = -1;

// Cue table now generated from the authored curves: sunny_stage_cues.h

void ensureAnimationBuffers() {  // called once the stage buffer is freed
  if (!hbBufDisplay) hbBufDisplay = static_cast<uint8_t *>(malloc(HB_BUF_DISPLAY_SIZE));
  if (!hbBufPrefetch) {
    // The prefetch buffer MUST be able to hold the largest frame in every
    // animation (Headbang f13 = 50,892B). Anything smaller silently routes
    // the biggest frames down the synchronous path in animTick(), which
    // performs a ~50KB blocking SD read INSIDE the timed presentation
    // section -- measured at ~38ms, and Headbang hits it on 30% of every
    // cycle. The former `min(largest - 4096, 46KB)` heuristic predates the
    // stage buffer (and Gyrate/Rage/Rail): its own commit intended "2x
    // contiguous 52KB" but clamped to 46KB anyway. Ask for the full size
    // first; keep the old heuristic purely as a never-worse fallback.
    // REVERTED to the original safer sizing. The full-size (52,224B) prefetch
    // buffer did make every frame prefetchable (syncReads 0) but cost ~7KB of
    // runtime heap margin, and it did NOT improve Headbang throughput because
    // render and prefetch are still serialized. Restoring the margin matters
    // more while Rage stability is being re-established.
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    hbPrefetchCap = largest > 20 * 1024 + 4096 ? largest - 4096 : 0;
    if (hbPrefetchCap > 46 * 1024) hbPrefetchCap = 46 * 1024;
    hbBufPrefetch = hbPrefetchCap ? static_cast<uint8_t *>(malloc(hbPrefetchCap)) : nullptr;
  }
  heapMark("after animation buffers");
  Serial.printf("[ANIM] frame buffers: display %s (%uB), prefetch %s (%uB), largest frame %uB -> %s, heap %lu\n",
                hbBufDisplay ? "OK" : "FAILED", (unsigned)HB_BUF_DISPLAY_SIZE,
                hbBufPrefetch ? "OK" : "none", (unsigned)hbPrefetchCap,
                (unsigned)LARGEST_ANIM_FRAME_BYTES,
                hbPrefetchCap >= LARGEST_ANIM_FRAME_BYTES ? "ALL FRAMES PREFETCHABLE" : "SYNC FALLBACK POSSIBLE",
                (unsigned long)esp_get_free_heap_size());
}

bool loadStageState(const char *name) {
  char path[64];
  snprintf(path, sizeof(path), "/sunny/ui/stage_power/%s.bin", name);
  File f = SD.open(path);
  if (!f) return false;
  size_t size = f.size();
  if (size < 12 || size > STAGE_BUF_SIZE) { f.close(); return false; }
  size_t got = f.read(stageBuf, size);
  f.close();
  if (got != size) return false;
  stageDsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  stageDsc.header.cf = LV_COLOR_FORMAT_I8;
  stageDsc.header.w = 320;
  stageDsc.header.h = 146;
  stageDsc.header.stride = 320;
  stageDsc.data_size = 1024 + 320 * 146;
  stageDsc.data = stageBuf + 12;
  return true;
}

// Row-partial state load: reads ONLY the changed rows into the persistent
// frame buffer (a truss flicker reads ~29KB instead of 93KB), keeping the
// clock-driven timeline honest at full RGB565 fidelity.
bool loadStageStateRows(const char *name, int ry, int rh) {
  char path[64];
  snprintf(path, sizeof(path), "/sunny/ui/stage_power/%s.bin", name);
  File f = SD.open(path);
  if (!f) return false;
  size_t offset = 12 + 1024 + (size_t)ry * 320;  // past header+shared palette (identical every state)
  size_t bytes = (size_t)rh * 320;
  bool ok = f.seek(offset) && f.read(stageBuf + offset, bytes) == bytes;
  f.close();
  return ok;
}

void finishStagePowerOn() {
  if (homeHeaderImage) lv_obj_clear_flag(homeHeaderImage, LV_OBJ_FLAG_HIDDEN);
  if (stageAnimImage) { lv_obj_delete(stageAnimImage); stageAnimImage = nullptr; }
  if (stageOverlay) { lv_obj_delete(stageOverlay); stageOverlay = nullptr; }
  if (stageBuf) { free(stageBuf); stageBuf = nullptr; }
  ensureAnimationBuffers();  // the freed stage buffer region now hosts the animation buffers
  stagePowerOnDone = true;
  Serial.println(F("[STAGE] power-on complete"));
  startIdleAnimation();
}

// clock-driven: the authored timeline decides which lighting state should
// be visible NOW; stale intermediate states are skipped, never queued.
uint32_t stageSdSumMs = 0, stageSdMaxMs = 0, stageMaxLateMs = 0;
int stageShown = 0, stageSkipped = 0;

void stageTick(lv_timer_t *timer) {
  uint32_t elapsed = millis() - stageStartMs;
  int wanted = stageCueIndex;
  while (wanted + 1 < STAGE_POWER_CUE_COUNT && STAGE_POWER_CUES[wanted + 1].atMs <= elapsed) wanted++;
  if (wanted != stageCueIndex && stageAnimImage) {
    if (stageCueIndex >= 0 && wanted > stageCueIndex + 1) stageSkipped += wanted - stageCueIndex - 1;
    stageCueIndex = wanted;
    if (wanted >= STAGE_POWER_CUE_COUNT - 1) {  // FULL POWER: reveal the real runtime header
      lv_obj_clear_flag(homeHeaderImage, LV_OBJ_FLAG_HIDDEN);
      lv_obj_delete(stageAnimImage);
      stageAnimImage = nullptr;
      Serial.println(F("[STAGE] full power"));
    } else {
      uint32_t t0 = millis();
      const StagePowerCue &c = STAGE_POWER_CUES[wanted];
      if (loadStageStateRows(c.name, c.ry, c.rh)) {  // changed rows only, in place
        lv_area_t area = {(lv_coord_t)c.rx, (lv_coord_t)c.ry, (lv_coord_t)(c.rx + c.rw - 1), (lv_coord_t)(c.ry + c.rh - 1)};
        lv_obj_invalidate_area(stageAnimImage, &area);
        lv_refr_now(nullptr);
      }
      uint32_t dt = millis() - t0;
      stageSdSumMs += dt;
      if (dt > stageSdMaxMs) stageSdMaxMs = dt;
      stageShown++;
      uint32_t late = (millis() - stageStartMs) - STAGE_POWER_CUES[wanted].atMs;
      if (late > stageMaxLateMs) stageMaxLateMs = late;
    }
  }
  if (elapsed >= 5700) {
    lv_timer_delete(timer);
    Serial.printf("[STAGE] timeline: %d states shown, %d skipped, load avg %lums max %lums, max lateness %lums\n",
                  stageShown, stageSkipped, (unsigned long)(stageShown ? stageSdSumMs / stageShown : 0),
                  (unsigned long)stageSdMaxMs, (unsigned long)stageMaxLateMs);
    finishStagePowerOn();
  }
}

// Called BEFORE Home becomes visible: hides the fully-lit runtime header
// and stages the powered-down first frame so Home's very first rendered
// frame is already the dark stage. Returns false -> caller uses the safe
// fallback (straight to full power, header visible).
bool prepareStagePowerOn() {
  bool framesOk = stageBuf && sdFileExists("/sunny/ui/stage_power/s01.bin");
  if (!framesOk) {
    Serial.printf("[STAGE] skipping to full power (%s)\n", stageBuf ? "frames missing on SD" : "no frame buffer");
    if (stageBuf) { free(stageBuf); stageBuf = nullptr; }
    return false;
  }
  stageShown = 0;
  stageSkipped = 0;
  stageSdSumMs = stageSdMaxMs = stageMaxLateMs = 0;
  lv_obj_add_flag(homeHeaderImage, LV_OBJ_FLAG_HIDDEN);  // no lit header until the full-power cue
  stageAnimImage = lv_image_create(homeScreen);
  lv_obj_set_pos(stageAnimImage, 0, 0);
  // Z-ORDER FIX: a freshly-created child stacks ABOVE every earlier sibling,
  // which put the 320x146 stage frame over Sunny's head (sprite rows y64-146).
  // Slot it at the hidden runtime header's own layer position instead, so the
  // stage animates exactly where the header lives -- behind the nav patches,
  // behind the COMPLETE Sunny sprite, behind the controls -- and the
  // full-power handoff swaps layers without Sunny ever changing.
  lv_obj_move_to_index(stageAnimImage, (int32_t)lv_obj_get_index(homeHeaderImage) + 1);
  uint32_t t0 = millis();
  if (!loadStageState(STAGE_POWER_CUES[0].name)) {
    Serial.println(F("[STAGE] first frame load failed -- skipping to full power"));
    lv_obj_delete(stageAnimImage);
    stageAnimImage = nullptr;
    lv_obj_clear_flag(homeHeaderImage, LV_OBJ_FLAG_HIDDEN);
    free(stageBuf);
    stageBuf = nullptr;
    return false;
  }
  lv_image_set_src(stageAnimImage, &stageDsc);
  Serial.printf("[STAGE] initial dark frame ready (%lums preload)\n", (unsigned long)(millis() - t0));
  stageOverlay = lv_obj_create(homeScreen);  // input blocker until powered
  lv_obj_remove_style_all(stageOverlay);
  lv_obj_set_pos(stageOverlay, 0, 0);
  lv_obj_set_size(stageOverlay, 320, HEADER_H);
  lv_obj_add_flag(stageOverlay, LV_OBJ_FLAG_CLICKABLE);
  stageCueIndex = 0;  // s01 already displayed
  return true;
}

void beginStagePowerOn() {
  Serial.println(F("[STAGE] power-on start"));
  stageStartMs = millis();
  lv_timer_create(stageTick, 10, nullptr);
}

// Auto-cycle inactivity watcher (500ms): only ever ACTS while Home is the
// live screen after stage power-on; anywhere else it just keeps re-arming,
// so returning to Home always starts a fresh 30s count (the reference
// hook's `active` gate behaves the same way).
void autoCycleTick(lv_timer_t *) {
  if (!stagePowerOnDone || lv_screen_active() != homeScreen) { swayStartMs = millis(); return; }
  if (autoPhase == AutoPhase::SWAY && !manualAnimHold && currentAnimState == SunnyAnimState::IDLE &&
      millis() - swayStartMs >= AUTO_IDLE_SWAY_MS) {
    autoPhase = AutoPhase::INTRO;
    introStartMs = millis();
    Serial.println(F("[AUTO] idle 30s -> Rail Rider transform (IDLIN')"));
    startRailRiderAnimation();
  }
}

// HOME visual stack (user-approved layering, back to front):
//   background -> header/stage -> active-bar overlay -> SUNNY -> nav hitboxes
// Sunny deliberately renders IN FRONT of the stage artwork wherever they
// overlap; the nav hitboxes stay the top input layer, so navigation works
// even where Sunny visually covers it. Home now shares the exact same
// sunny_header_image as Status/Diag -- one header asset everywhere -- and
// every future SD-backed animation frame replaces only the sprite layer.
void buildHomeScreen() {
  homeScreen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(homeScreen);
  lv_obj_set_size(homeScreen, lv_pct(100), lv_pct(100));

  // No background layer on HOME: the retired LIGHT bitmap's slot stays empty
  // and the screen's themed colour shows directly. See the theme note above
  // for why nothing replaced it.        // only HYPNO reveals it

  lv_obj_t *header = lv_image_create(homeScreen);
  lv_image_set_src(header, &sunny_header_image);
  lv_obj_set_pos(header, 0, 0);
  homeHeaderImage = header;

  addNavSelectionOverlay(homeScreen, 0);  // HOME active -- patches sit on the header, under Sunny

  sunnySprite = lv_image_create(homeScreen);
  lv_image_set_src(sunnySprite, &sunny_idle_sprite);
  lv_obj_set_pos(sunnySprite, SUNNY_SPRITE_X, SUNNY_SPRITE_Y);

  // ---- Three-zone lower layout (user-directed): LEFT status readout,
  // CENTER Sunny, RIGHT animation controls. The tiny Rage/Headbang/Gyrate
  // capsules on the pot artwork are untouched; the right-side buttons are
  // their physically-usable functional duplicates, colored per the
  // approved STATE_BADGE_COLORS language (rage=blue, headbang=danger,
  // gyrate=yellow, idle=charcoal). Mock-local state only: taps log and
  // update the status readout; real animation wiring comes with the SD
  // playback work. Everything stays above the y=235 bottom safe line. ----

  // LEFT: dynamic status display (reports state; not a button)
  statusReadout = lv_obj_create(homeScreen);
  lv_obj_remove_style_all(statusReadout);
  lv_obj_set_pos(statusReadout, 8, 206);
  lv_obj_set_size(statusReadout, 88, 24);  // widened so "HEADBANG" fits when displayed
  lv_obj_set_style_bg_color(statusReadout, lv_color_hex(COL_CHARCOAL), 0);
  lv_obj_set_style_bg_opa(statusReadout, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(statusReadout, 12, 0);
  lv_obj_clear_flag(statusReadout, LV_OBJ_FLAG_CLICKABLE);
  statusReadoutLabel = lv_label_create(statusReadout);
  lv_label_set_text(statusReadoutLabel, "IDLE");
  lv_obj_set_style_text_color(statusReadoutLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(statusReadoutLabel);

  // RIGHT: four-circle rhombus mode cluster (user-directed), fully
  // beneath the ribbon (art bottom row 142): RAGE apex, HEADBANG/GYRATE
  // sides, IDLE bottom. d=38, center spacing 40.8px, all measured gaps
  // >=3px (ribbon 4px, Sunny 11px, screen edge 8px, safe line 3px).
  // 2x2 grid packed to the right, sized around the MEASURED 27-frame
  // Headbang envelope (x 74..247): left column edge sits at x=247 --
  // zero-clearance contact with the single most extreme swing frame,
  // >=5px clear of every other frame (a fully clear layout is impossible
  // at readable sizes; least-intrusive placement per design rule).
  makeModeCircle(262, 172, 30, &MODE_SPECS[0]);  // RAGE
  makeModeCircle(297, 172, 30, &MODE_SPECS[1]);  // HEADBANG
  makeModeCircle(262, 209, 30, &MODE_SPECS[2]);  // GYRATE
  makeModeCircle(297, 209, 30, &MODE_SPECS[3]);  // IDLE

  addNavHitboxes(homeScreen, NAV_HITBOXES);  // top input layer
}

// ---- Shared scaffold for Status/Diag: cream screen, the stage/nav header
// art at the SAME position/scale as Home, the frozen nav hitboxes, and a
// vertically scrollable content region below the header. ----
// Layer order (back to front): screen bg (cream) -> hanging-banner tails
// (a clipped window onto sunny_header_image rows
// STATUS_DIAG_CONTENT_TOP_Y..HEADER_H-1 -- verified by
// assets/reference/inspect_header.js that the ONLY opaque content in that
// row band is the two potato banners) -> content (white settings panel,
// extends up behind the banners and crops them wherever it's opaque) ->
// beam/truss/nav art (a second clipped window onto the SAME image, rows
// 0..STATUS_DIAG_CONTENT_TOP_Y-1 -- never actually overlaps content since
// content starts at STATUS_DIAG_CONTENT_TOP_Y, so this is visually
// unchanged from before) -> nav hitboxes (top input layer).
//
// Both bands reuse the ONE existing sunny_header_image resource (an
// oversized child image inside a clipping container, vertically offset so
// only the desired row range shows through) rather than a second image
// asset -- LVGL objects clip their children to their own bounds by
// default (the same mechanism `content` already relies on for scrolling),
// so this needs zero new flash and no pixel data is duplicated or edited.
// Home's own header usage (sunny_header_image, homeHeaderImage) is
// untouched. Same creation-order-is-z-order lesson as the stage-power-on
// Sunny-clipping bug, applied at screen-build time since this hierarchy
// is static.
lv_obj_t *buildStageScreen(lv_obj_t **contentOut) {
  lv_obj_t *screen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(screen);
  lv_obj_set_size(screen, lv_pct(100), lv_pct(100));
  lv_obj_set_style_bg_color(screen, lv_color_hex(COL_CREAM), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

  lv_obj_t *bannerClip = lv_obj_create(screen);
  lv_obj_remove_style_all(bannerClip);
  lv_obj_clear_flag(bannerClip, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_pos(bannerClip, 0, STATUS_DIAG_CONTENT_TOP_Y);
  lv_obj_set_size(bannerClip, 320, HEADER_H - STATUS_DIAG_CONTENT_TOP_Y);
  lv_obj_t *bannerImg = lv_image_create(bannerClip);
  lv_image_set_src(bannerImg, &sunny_header_image);
  lv_obj_set_pos(bannerImg, 0, -STATUS_DIAG_CONTENT_TOP_Y);  // slides the full image up so only its banner-tail rows land inside bannerClip's window

  lv_obj_t *content = lv_obj_create(screen);
  lv_obj_remove_style_all(content);
  lv_obj_set_pos(content, 0, STATUS_DIAG_CONTENT_TOP_Y);
  lv_obj_set_size(content, 320, 240 - STATUS_DIAG_CONTENT_TOP_Y);
  lv_obj_set_style_pad_hor(content, 8, 0);
  lv_obj_set_style_pad_bottom(content, 8, 0);
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(content, 8, 0);
  lv_obj_set_scroll_dir(content, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_AUTO);

  lv_obj_t *beamClip = lv_obj_create(screen);
  lv_obj_remove_style_all(beamClip);
  lv_obj_clear_flag(beamClip, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_pos(beamClip, 0, 0);
  lv_obj_set_size(beamClip, 320, STATUS_DIAG_CONTENT_TOP_Y);
  lv_obj_t *beamImg = lv_image_create(beamClip);
  lv_image_set_src(beamImg, &sunny_header_image);
  lv_obj_set_pos(beamImg, 0, 0);  // unchanged position -- this window only ever showed rows 0..STATUS_DIAG_CONTENT_TOP_Y-1 anyway

  addNavHitboxes(screen, NAV_HITBOXES);  // standardized geometry; still last -- top input layer, unaffected
  *contentOut = content;
  return screen;
}

// ---- Small builders matching the approved SunnyUI styling language ----

lv_obj_t *makePanel(lv_obj_t *parent) {
  lv_obj_t *panel = lv_obj_create(parent);
  lv_obj_remove_style_all(panel);
  lv_obj_set_width(panel, lv_pct(100));
  lv_obj_set_height(panel, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(panel, lv_color_hex(COL_PAPER), 0);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(panel, 12, 0);
  lv_obj_set_style_border_color(panel, lv_color_hex(COL_CHARCOAL), 0);
  lv_obj_set_style_border_opa(panel, LV_OPA_10, 0);
  lv_obj_set_style_border_width(panel, 1, 0);
  lv_obj_set_style_pad_all(panel, 10, 0);
  lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(panel, 8, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
  return panel;
}

lv_obj_t *makeLabel(lv_obj_t *parent, const char *text, uint32_t color) {
  lv_obj_t *label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  return label;
}

// A RAISED, obviously-tappable navigation card -- the counterpart to
// makePanel(). The two carry a deliberate, load-bearing distinction:
//
//     makePanel()   flat white paper  -> information / settings content
//     makeNavCard() raised sunny card -> TAP ME, this opens another screen
//
// Only navigation/action entries get this treatment. Restyling the ordinary
// panels to match would destroy the very signal this exists to send.
//
// ---------------------------------------------------------------------------
// HOW THE DEPTH IS BUILT -- real geometry, not a shadow
// ---------------------------------------------------------------------------
// A first version used lv_obj_set_style_shadow_*. On this 320x240 TFT it was
// effectively invisible: the card read as "a white panel with a sunflower
// outline", not as a control. LVGL's shadow is a soft alpha halo, and soft
// low-contrast gradients are exactly what this panel renders worst.
//
// So the depth is made of ACTUAL STACKED OBJECTS, which the panel cannot fail
// to draw. Three nested layers, sized purely by asymmetric padding:
//
//     base  (orange)   pad: top 0      left 0      bottom DEPTH  right DEPTH
//       hl  (white)    pad: top HILITE left HILITE bottom 0      right 0
//         face         the actual card surface, border + gradient + content
//
// Because each layer only pads two sides, the layer beneath peeks out along
// exactly those edges -- orange along the bottom/right (the card's THICKNESS,
// catching less light) and white along the top/left (the lit edge). That is
// the physical read the design asks for, drawn as hard edges with no blur.
//
// Colours are the established pairing, not new inventions: sunflower border
// with an orange edge is the same accent combination the sliders already use
// (SUNFLOWER indicator + ORANGE knob). Orange is substantially darker in value
// than cream, so it reads as depth while staying inside the Sunny palette --
// no arbitrary grey is introduced.
//
// PRESSED simply INVERTS both paddings. The face travels down-right into its
// base, the orange thickness collapses to nothing, and the white highlight
// flips to the bottom/right -- which is what a genuinely sunken surface looks
// like under a top-left light. Total outer size is unchanged in both states,
// so pressing never reflows the page.
//
// Typography: this project compiles montserrat 10/12/14 with NO bold cut, and
// flash is ~94.5%, so hierarchy is made from size + case + colour + tracking
// rather than weight.
constexpr int NAV_CARD_DEPTH = 4;      // orange thickness along bottom/right
constexpr int NAV_CARD_HILITE = 2;     // white lit edge along top/left

// Released <-> pressed is only these four paddings, applied to the two outer
// layers. Kept in one place so the two states can never drift apart.
void styleNavCardState(lv_obj_t *base, bool pressed) {
  lv_obj_t *hl = lv_obj_get_child(base, 0);
  int d = NAV_CARD_DEPTH, h = NAV_CARD_HILITE;
  lv_obj_set_style_pad_top(base, pressed ? d : 0, 0);
  lv_obj_set_style_pad_left(base, pressed ? d : 0, 0);
  lv_obj_set_style_pad_bottom(base, pressed ? 0 : d, 0);
  lv_obj_set_style_pad_right(base, pressed ? 0 : d, 0);
  if (!hl) return;
  lv_obj_set_style_pad_top(hl, pressed ? 0 : h, 0);
  lv_obj_set_style_pad_left(hl, pressed ? 0 : h, 0);
  lv_obj_set_style_pad_bottom(hl, pressed ? h : 0, 0);
  lv_obj_set_style_pad_right(hl, pressed ? h : 0, 0);
}

// Derives a darker shade of an existing palette colour. Used for button
// "risers" and pressed faces so every shade on screen is provably descended
// from the approved palette -- no new arbitrary greys or invented colours.
uint32_t darken(uint32_t rgb, uint8_t pct) {
  uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
  r = r * (100 - pct) / 100;
  g = g * (100 - pct) / 100;
  b = b * (100 - pct) / 100;
  return (r << 16) | (g << 8) | b;
}

// MOMENTARY press feedback -- deliberately a different concept from the
// PERSISTENT selected state that styleChoiceCard() paints.
//
//   applyPressFeedback()  "your finger landed"      -- lasts only while held
//   styleChoiceCard()     "this is the active one"  -- persists after release
//
// The two must not be conflated: a tab has to answer BOTH questions at once
// ("I registered your touch" and "this category is now active"), so they are
// expressed through different channels -- press uses travel + a face shift in
// LV_STATE_PRESSED, selection uses border/background in the default state.
//
// LV_STATE_PRESSED is used directly here (unlike makeNavCard, which needed
// explicit events because its travel lives on PARENT padding). LVGL applies
// the state automatically to any clickable object, so this stays declarative.
//
// The face darkens by 18% as well as travelling: on a resistive 320x240 panel
// a couple of pixels of movement alone is easy to miss, and a colour shift
// alone reads as ambiguous. Together they are unmistakable at arm's length.
void applyPressFeedback(lv_obj_t *obj, uint32_t baseColor, int travel) {
  lv_obj_set_style_translate_y(obj, travel, LV_STATE_PRESSED);
  lv_obj_set_style_translate_x(obj, travel / 2, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(obj, lv_color_hex(darken(baseColor, 18)), LV_STATE_PRESSED);
}

lv_obj_t *makeNavCard(lv_obj_t *parent, const char *title, const char *subtitle, lv_event_cb_t onClick) {
  // --- Layer 1: the base. Its exposed bottom/right edge IS the card thickness.
  lv_obj_t *base = lv_obj_create(parent);
  lv_obj_remove_style_all(base);
  lv_obj_set_width(base, lv_pct(100));
  lv_obj_set_height(base, LV_SIZE_CONTENT);
  lv_obj_set_style_radius(base, 12, 0);
  lv_obj_set_style_bg_color(base, lv_color_hex(COL_ORANGE), 0);
  lv_obj_set_style_bg_opa(base, LV_OPA_COVER, 0);
  lv_obj_clear_flag(base, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(base, LV_OBJ_FLAG_CLICKABLE);

  // --- Layer 2: the lit top/left edge.
  lv_obj_t *hl = lv_obj_create(base);
  lv_obj_remove_style_all(hl);
  lv_obj_set_width(hl, lv_pct(100));
  lv_obj_set_height(hl, LV_SIZE_CONTENT);
  lv_obj_set_style_radius(hl, 12, 0);
  lv_obj_set_style_bg_color(hl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(hl, LV_OPA_COVER, 0);
  lv_obj_clear_flag(hl, LV_OBJ_FLAG_SCROLLABLE);

  // --- Layer 3: the card face.
  lv_obj_t *face = lv_obj_create(hl);
  lv_obj_remove_style_all(face);
  lv_obj_set_width(face, lv_pct(100));
  lv_obj_set_height(face, LV_SIZE_CONTENT);
  lv_obj_set_style_radius(face, 12, 0);
  lv_obj_set_style_bg_opa(face, LV_OPA_COVER, 0);
  // Lit face falling into shade -- and deliberately NOT the flat COL_PAPER an
  // informational panel uses, so the two are separable at a glance.
  lv_obj_set_style_bg_color(face, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_grad_color(face, lv_color_hex(COL_CREAM), 0);
  lv_obj_set_style_bg_grad_dir(face, LV_GRAD_DIR_VER, 0);
  // Border weight unchanged at 2px -- the missing cue was depth, not outline.
  lv_obj_set_style_border_color(face, lv_color_hex(COL_SUNFLOWER), 0);
  lv_obj_set_style_border_opa(face, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(face, 2, 0);
  lv_obj_set_style_pad_all(face, 10, 0);
  lv_obj_set_flex_flow(face, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(face, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(face, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *textColumn = lv_obj_create(face);
  lv_obj_remove_style_all(textColumn);
  lv_obj_set_width(textColumn, 230);
  lv_obj_set_height(textColumn, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(textColumn, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(textColumn, 2, 0);
  lv_obj_clear_flag(textColumn, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *titleLabel = makeLabel(textColumn, title, COL_CHARCOAL);
  lv_obj_set_style_text_font(titleLabel, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_letter_space(titleLabel, 1, 0);
  lv_obj_t *subtitleLabel = makeLabel(textColumn, subtitle, COL_MUTED);
  lv_obj_set_style_text_font(subtitleLabel, &lv_font_montserrat_12, 0);

  lv_obj_t *chevron = makeLabel(face, LV_SYMBOL_RIGHT, COL_ORANGE);
  lv_obj_set_style_text_font(chevron, &lv_font_montserrat_14, 0);

  // ---- POINTER OWNERSHIP -------------------------------------------------
  // lv_obj_create() sets LV_OBJ_FLAG_CLICKABLE by DEFAULT (lv_obj.c:584), and
  // LVGL hit-tests the TOPMOST clickable object under the finger. So every
  // decorative layer added above silently outranked the card itself: the press
  // landed on `face` (or `textColumn`), `base` never saw PRESSED/RELEASED/
  // CLICKED, and the card therefore neither sank nor navigated.
  //
  // The fix is to make the decorative layers non-clickable so hit-testing falls
  // through to the one object that owns the behaviour. That keeps a single
  // authoritative click target rather than duplicating handlers onto every
  // layer, and it is why the labels never needed touching -- lv_label's own
  // constructor already removes CLICKABLE (lv_label.c:762).
  // Verified at runtime when this was diagnosed: the layers reported
  // base=1 hl=1 face=1 text=1 before these three lines, and base=1 hl=0 face=0
  // text=0 after -- at which point the press finally reached `base`.
  lv_obj_clear_flag(hl, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(face, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(textColumn, LV_OBJ_FLAG_CLICKABLE);

  styleNavCardState(base, false);

  // The travel is driven by explicit press events rather than LV_STATE_PRESSED
  // styles, because the padding being animated lives on the two PARENT layers
  // -- a pressed style on the base cannot reach the highlight layer's padding.
  // PRESS_LOST is handled too, so dragging off the card releases it visually
  // instead of leaving it stuck down.
  lv_obj_add_event_cb(base, [](lv_event_t *e) {
    styleNavCardState(static_cast<lv_obj_t *>(lv_event_get_target(e)), true);
  }, LV_EVENT_PRESSED, nullptr);
  lv_obj_add_event_cb(base, [](lv_event_t *e) {
    styleNavCardState(static_cast<lv_obj_t *>(lv_event_get_target(e)), false);
  }, LV_EVENT_RELEASED, nullptr);
  lv_obj_add_event_cb(base, [](lv_event_t *e) {
    styleNavCardState(static_cast<lv_obj_t *>(lv_event_get_target(e)), false);
  }, LV_EVENT_PRESS_LOST, nullptr);

  if (onClick) lv_obj_add_event_cb(base, onClick, LV_EVENT_CLICKED, nullptr);
  lv_obj_set_ext_click_area(base, 4);
  return base;
}


// "Label + description on the left, switch on the right" -- SunnyToggle.
// Returns the switch object so a caller that needs to wire it to a real
// control (as opposed to the still-mock Audio Reactive/Motor rows) can
// attach an event handler and later sync its checked-state.
lv_obj_t *makeToggleRow(lv_obj_t *panel, const char *label, const char *description, bool checked) {
  lv_obj_t *row = lv_obj_create(panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *textCol = lv_obj_create(row);
  lv_obj_remove_style_all(textCol);
  lv_obj_set_size(textCol, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(textCol, LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(textCol, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(textCol, label, COL_CHARCOAL);
  makeLabel(textCol, description, COL_MUTED);

  lv_obj_t *toggle = lv_switch_create(row);
  lv_obj_set_size(toggle, 46, 24);
  lv_obj_set_style_bg_color(toggle, lv_color_hex(COL_SUNFLOWER), (uint32_t)LV_PART_INDICATOR | (uint32_t)LV_STATE_CHECKED);
  if (checked) lv_obj_add_state(toggle, LV_STATE_CHECKED);
  return toggle;
}

// Real Body Lights control (the ONLY toggle wired to the link this pass --
// Audio Reactive/Motor stay mock per the approved scope). Body is
// authoritative: tapping never optimistically flips the switch -- it
// requests the opposite of the last CONFIRMED state and immediately
// reverts LVGL's own built-in toggle-on-click, so the visual only ever
// moves once a real STATE reply (or unsolicited push, e.g. from the
// physical Mute button) arrives. See syncBodyLightsToggle(), called every
// loop() tick.
lv_obj_t *bodyLightsToggle = nullptr;

void bodyLightsToggleEvent(lv_event_t *e) {
  lv_obj_t *toggle = static_cast<lv_obj_t *>(lv_event_get_target(e));
  sendBodyLightsCommand(!isBodyLightsOn());
  if (isBodyLightsOn()) lv_obj_add_state(toggle, LV_STATE_CHECKED);
  else lv_obj_clear_state(toggle, LV_STATE_CHECKED);
}

void syncBodyLightsToggle() {
  if (!bodyLightsToggle || !bodyLightsKnown()) return;
  bool want = isBodyLightsOn();
  bool have = lv_obj_has_state(bodyLightsToggle, LV_STATE_CHECKED);
  if (want == have) return;
  if (want) lv_obj_add_state(bodyLightsToggle, LV_STATE_CHECKED);
  else lv_obj_clear_state(bodyLightsToggle, LV_STATE_CHECKED);
}

// The two independently-addressable Audio Mode components (per the
// permanent design rule: unified state != identical interfaces -- no
// third "Unified Audio Mode" toggle exists here). Same authoritative-only
// pattern as bodyLightsToggle: never optimistically flips on tap, only
// moves on a confirmed STATE reply.
lv_obj_t *audioLedToggle = nullptr;
lv_obj_t *audioMotorToggle = nullptr;
lv_obj_t *audioModeActiveLabel = nullptr;  // small derived indicator, shown only when both are confirmed ON

void audioLedToggleEvent(lv_event_t *e) {
  lv_obj_t *toggle = static_cast<lv_obj_t *>(lv_event_get_target(e));
  sendAudioLedCommand(!isAudioLedOn());
  if (isAudioLedOn()) lv_obj_add_state(toggle, LV_STATE_CHECKED);
  else lv_obj_clear_state(toggle, LV_STATE_CHECKED);
}

void audioMotorToggleEvent(lv_event_t *e) {
  lv_obj_t *toggle = static_cast<lv_obj_t *>(lv_event_get_target(e));
  sendAudioMotorCommand(!isAudioMotorOn());  // may be rejected (ERR AUDIO_MOTOR BLOCKED) -- toggle only moves on confirmed STATE
  if (isAudioMotorOn()) lv_obj_add_state(toggle, LV_STATE_CHECKED);
  else lv_obj_clear_state(toggle, LV_STATE_CHECKED);
}

void syncAudioToggles() {
  if (audioLedToggle && audioLedKnown()) {
    bool want = isAudioLedOn();
    if (lv_obj_has_state(audioLedToggle, LV_STATE_CHECKED) != want) {
      if (want) lv_obj_add_state(audioLedToggle, LV_STATE_CHECKED);
      else lv_obj_clear_state(audioLedToggle, LV_STATE_CHECKED);
    }
  }
  if (audioMotorToggle && audioMotorKnown()) {
    bool want = isAudioMotorOn();
    if (lv_obj_has_state(audioMotorToggle, LV_STATE_CHECKED) != want) {
      if (want) lv_obj_add_state(audioMotorToggle, LV_STATE_CHECKED);
      else lv_obj_clear_state(audioMotorToggle, LV_STATE_CHECKED);
    }
  }
  if (audioModeActiveLabel) {
    bool active = audioLedKnown() && audioMotorKnown() && isAudioLedOn() && isAudioMotorOn();
    if (active) lv_obj_clear_flag(audioModeActiveLabel, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(audioModeActiveLabel, LV_OBJ_FLAG_HIDDEN);
  }
}

// Real LED Mode picker -- all 9 of the body's canonical BaseEffect
// values (verified against Sunny body firmware, not guessed; PARTY is a
// DISPLAY theme in Diag, an entirely separate system from these body LED
// effects -- do not confuse the two). Wire names must match the body's
// BASE_EFFECT_NAMES exactly. A 3x3 grid of the same card visual language
// as makeCardChoiceRow's styleChoiceCard(), since 9 items no longer fit
// one row -- the existing Status page already scrolls.
constexpr int NUM_LED_MODES = 9;
struct LedModeEntry { const char *wireName; const char *label; };
constexpr LedModeEntry LED_MODE_TABLE[NUM_LED_MODES] = {
    {"PETAL_BREATHE", "Petal Breathe"}, {"COLOR_WAVE", "Color Wave"},   {"SUNSET_SPIN", "Sunset Spin"},
    {"RAINBOW_FLOW", "Rainbow Flow"},   {"SPARKLE_BLOOM", "Sparkle Bloom"}, {"FIREFLY_GARDEN", "Firefly Garden"},
    {"AURORA", "Aurora"},               {"SOLAR_FLARE", "Solar Flare"}, {"AUTO_SHOWCASE", "Auto Showcase"},
};
lv_obj_t *ledModeCards[NUM_LED_MODES] = {};

void ledModeCardEvent(lv_event_t *e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  sendLedModeCommand(LED_MODE_TABLE[idx].wireName);  // body is authoritative; highlight moves only on confirmed STATE
}

void makeLedModeGrid(lv_obj_t *panel) {
  for (int row = 0; row < 3; row++) {
    lv_obj_t *r = lv_obj_create(panel);
    lv_obj_remove_style_all(r);
    lv_obj_set_width(r, lv_pct(100));
    lv_obj_set_height(r, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    for (int col = 0; col < 3; col++) {
      int idx = row * 3 + col;
      lv_obj_t *card = lv_obj_create(r);
      lv_obj_remove_style_all(card);
      lv_obj_set_size(card, 90, LV_SIZE_CONTENT);
      lv_obj_set_style_radius(card, 10, 0);
      lv_obj_set_style_pad_all(card, 7, 0);
      lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
      styleChoiceCard(card, false);  // real highlight arrives via syncLedModeGrid()
      makeLabel(card, LED_MODE_TABLE[idx].label, COL_CHARCOAL);
      ledModeCards[idx] = card;
      lv_obj_add_event_cb(card, ledModeCardEvent, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
    }
  }
}

// Cheap no-op when unchanged -- only re-styles the 9 cards on a real
// confirmed mode change, called every loop() tick like syncBodyLightsToggle().
// The single place a body-confirmed LED_MODE value becomes a highlight --
// both GET_STATUS/STATUS's LED_MODE= field and unsolicited STATE LED_MODE
// pushes flow through this same currentLedMode() value, so there is only
// ever one authoritative confirmed-selection path (matches
// syncBodyLightsToggle()'s design). Validates against the real 9-entry
// LED_MODE_TABLE before touching any card -- an unrecognized value (bad
// parse, corrupted line, future firmware drift) is logged and the last
// GOOD highlight is left exactly as it was, never silently reset to mode
// 0 or blanked.
void syncLedModeGrid() {
  if (linkQuiet()) return;  // no UART0 output while a preload owns the wire
  if (!ledModeKnown()) return;
  static char lastSynced[16] = "";
  const char *confirmed = currentLedMode();
  if (strcmp(lastSynced, confirmed) == 0) return;
  int matchIdx = -1;
  for (int i = 0; i < NUM_LED_MODES; i++)
    if (strcmp(LED_MODE_TABLE[i].wireName, confirmed) == 0) matchIdx = i;
  if (matchIdx < 0) {
    Serial.printf("[UI] LED_MODE unrecognized value \"%s\" -- keeping last confirmed highlight\n", confirmed);
    return;  // do NOT update lastSynced -- retry classifying this same value if it recurs
  }
  snprintf(lastSynced, sizeof(lastSynced), "%s", confirmed);
  Serial.printf("[UI] LED_MODE confirmed=%s\n", confirmed);
  for (int i = 0; i < NUM_LED_MODES; i++) {
    if (!ledModeCards[i]) continue;
    styleChoiceCard(ledModeCards[i], i == matchIdx);
    if (i == matchIdx) Serial.printf("[UI] highlight=%s\n", LED_MODE_TABLE[i].label);
  }
}

// Real Body Light Brightness control -- a genuine touchscreen enhancement
// over the physical button's 9-preset cycle (per user direction: keep the
// smooth slider, don't downgrade it to discrete steps). Both interfaces
// still mutate the SAME canonical body brightness value -- the slider
// just offers finer precision the button doesn't. Live-drags the visual
// thumb/label locally (standard slider feel) while throttling outbound
// BODY_BRIGHTNESS requests so dragging doesn't flood the UART; the final
// value is always sent on release regardless of the throttle window. The
// body's STATE reply is still what ultimately confirms the value -- sync
// only overwrites the slider when it's not actively being dragged, so a
// live drag is never fought.
lv_obj_t *bodyBrightnessSlider = nullptr;
lv_obj_t *bodyBrightnessValueLabel = nullptr;
uint32_t lastBodyBrightnessSendMs = 0;
constexpr uint32_t BODY_BRIGHTNESS_SEND_THROTTLE_MS = 75;

void bodyBrightnessDragEvent(lv_event_t *e) {
  int val = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e)));
  if (bodyBrightnessValueLabel) lv_label_set_text_fmt(bodyBrightnessValueLabel, "%d%%", val);
  uint32_t now = millis();
  if (now - lastBodyBrightnessSendMs >= BODY_BRIGHTNESS_SEND_THROTTLE_MS) {
    lastBodyBrightnessSendMs = now;
    sendBodyBrightnessCommand((uint8_t)val);
  }
}

void bodyBrightnessReleaseEvent(lv_event_t *e) {
  int val = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e)));
  lastBodyBrightnessSendMs = millis();
  sendBodyBrightnessCommand((uint8_t)val);  // guarantee the settled value is sent even if throttled just before release
}

// Cheap no-op when unchanged; never fights an in-progress drag.
void syncBodyBrightnessSlider() {
  if (!bodyBrightnessSlider || !bodyBrightnessKnown()) return;
  if (lv_obj_has_state(bodyBrightnessSlider, LV_STATE_PRESSED)) return;
  static uint16_t lastSynced = 0xFFFF;
  uint8_t confirmed = currentBodyBrightness();
  if (lastSynced == confirmed) return;
  lastSynced = confirmed;
  lv_slider_set_value(bodyBrightnessSlider, confirmed, LV_ANIM_OFF);
  if (bodyBrightnessValueLabel) lv_label_set_text_fmt(bodyBrightnessValueLabel, "%d%%", confirmed);
}

// Real Mic Sensitivity control -- SOFTWARE mapping on the body from
// measured mic RMS into Sunny's normalized audio-reactive level, NOT
// analog microphone gain (the INMP441 is digital; see LinkManager.h's
// protocol comment). Same drag/throttle/release/sync pattern as Body
// Brightness above -- smooth continuous slider, region label underneath
// is a DERIVED display concept only (never a discrete preset/button).
lv_obj_t *micSensitivitySlider = nullptr;
lv_obj_t *micSensitivityValueLabel = nullptr;
lv_obj_t *micSensitivityRegionLabel = nullptr;
uint32_t lastMicSensitivitySendMs = 0;
constexpr uint32_t MIC_SENSITIVITY_SEND_THROTTLE_MS = 100;  // within the requested ~75-150ms range

// Breakpoints on the 1-100 range (adjustable after physical calibration --
// see docs/... mic calibration notes). Low percent = LOW sensitivity =
// needs a big, loud environment (FESTIVAL); high percent = HIGH
// sensitivity = registers a quiet environment (QUIET).
const char *micSensitivityRegionName(int pct) {
  if (pct <= 30) return "FESTIVAL";
  if (pct <= 70) return "HOME";
  return "QUIET";
}
const char *micSensitivityRegionHint(int pct) {
  if (pct <= 30) return "Massive speakers / high SPL";
  if (pct <= 70) return "TV / stereo / consumer speakers";
  return "Phone / conversation / low volume";
}

void updateMicSensitivityLabels(int pct) {
  if (micSensitivityValueLabel) lv_label_set_text_fmt(micSensitivityValueLabel, "%d%%", pct);
  if (micSensitivityRegionLabel) {
    lv_label_set_text_fmt(micSensitivityRegionLabel, "%s -- %s", micSensitivityRegionName(pct),
                           micSensitivityRegionHint(pct));
  }
}

void micSensitivityDragEvent(lv_event_t *e) {
  int val = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e)));
  updateMicSensitivityLabels(val);
  uint32_t now = millis();
  if (now - lastMicSensitivitySendMs >= MIC_SENSITIVITY_SEND_THROTTLE_MS) {
    lastMicSensitivitySendMs = now;
    sendMicSensitivityCommand((uint8_t)val);
  }
}

void micSensitivityReleaseEvent(lv_event_t *e) {
  int val = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e)));
  lastMicSensitivitySendMs = millis();
  sendMicSensitivityCommand((uint8_t)val);  // guarantee the settled value is sent even if throttled just before release
}

// Cheap no-op when unchanged; never fights an in-progress drag.
void syncMicSensitivitySlider() {
  if (!micSensitivitySlider || !micSensitivityKnown()) return;
  if (lv_obj_has_state(micSensitivitySlider, LV_STATE_PRESSED)) return;
  static uint16_t lastSynced = 0xFFFF;
  uint8_t confirmed = currentMicSensitivity();
  if (lastSynced == confirmed) return;
  lastSynced = confirmed;
  lv_slider_set_value(micSensitivitySlider, confirmed, LV_ANIM_OFF);
  updateMicSensitivityLabels(confirmed);
}

// Real Mic Level telemetry -- read-only bar, body-authoritative, updated
// from unsolicited "MIC_LEVEL <pct>" lines (see LinkManager.h). Shows
// OFFLINE (per the link-disconnect requirement) rather than a stale/frozen
// number once the link has actually timed out -- isBodyLinked() already
// decays on its own if the body goes quiet, so this piggybacks on that
// existing mechanism instead of a second timeout.
lv_obj_t *micLevelBar = nullptr;
lv_obj_t *micLevelValueLabel = nullptr;

void syncMicLevel() {
  if (!micLevelBar || !micLevelValueLabel) return;
  static bool wasOffline = true;  // starts true so the very first sync (if already linked) still updates the label
  static uint16_t lastSynced = 0xFFFF;
  if (!isBodyLinked() || !micLevelKnown()) {
    if (!wasOffline) {
      lv_label_set_text(micLevelValueLabel, "OFFLINE");
      lv_bar_set_value(micLevelBar, 0, LV_ANIM_OFF);
      wasOffline = true;
      lastSynced = 0xFFFF;  // force a real refresh once the link comes back
    }
    return;
  }
  wasOffline = false;
  uint8_t level = currentMicLevel();
  if (lastSynced == level) return;
  lastSynced = level;
  lv_bar_set_value(micLevelBar, level, LV_ANIM_ON);
  lv_label_set_text_fmt(micLevelValueLabel, "%d%%", level);
}

// Real STATUS -> Hardware (Phase 1 of the diagnostic architecture) -- see
// LinkManager.h's protocol comment and the body's HardwareState.h for
// exactly what each field proves. ESP32-S3 row IS the link-connectivity
// indicator (no separate "Body Link" row, per explicit direction). The
// other four rows show "--" (not a false READY) whenever the link is
// down OR the specific field hasn't been confirmed yet -- e.g. during the
// body's long boot diagnostics, when it can't answer GET_STATUS at all.
lv_obj_t *hwEsp32Label = nullptr;
lv_obj_t *hwLedsLabel = nullptr;
lv_obj_t *hwMotorLabel = nullptr;
lv_obj_t *hwMicLabel = nullptr;
lv_obj_t *hwSpeakerLabel = nullptr;

void setHardwareRowText(lv_obj_t *label, bool known, bool ready) {
  if (!known) {
    lv_label_set_text(label, "--");
    lv_obj_set_style_text_color(label, lv_color_hex(COL_MUTED), 0);
  } else if (ready) {
    lv_label_set_text(label, "READY");
    lv_obj_set_style_text_color(label, lv_color_hex(COL_GREEN), 0);
  } else {
    lv_label_set_text(label, "ERROR");
    lv_obj_set_style_text_color(label, lv_color_hex(0xD9534F), 0);  // same red used elsewhere for error states
  }
}

void syncHardwareStatus() {
  if (!hwEsp32Label) return;  // screen not built yet
  // Unconditional every call -- lv_label_set_text() is cheap and already
  // a no-op internally when the text is unchanged; no need for our own
  // change-detection on top of it, unlike the throttled UART sends
  // elsewhere in this file.
  bool linked = isBodyLinked();
  lv_label_set_text(hwEsp32Label, linked ? "ONLINE" : "OFFLINE");
  lv_obj_set_style_text_color(hwEsp32Label, lv_color_hex(linked ? COL_GREEN : 0xD9534F), 0);

  setHardwareRowText(hwLedsLabel, linked && bodyLedsReadyKnown(), isBodyLedsReady());
  setHardwareRowText(hwMotorLabel, linked && bodyMotorReadyKnown(), isBodyMotorReady());
  setHardwareRowText(hwMicLabel, linked && bodyMicReadyKnown(), isBodyMicReady());
  setHardwareRowText(hwSpeakerLabel, linked && bodySpeakerReadyKnown(), isBodySpeakerReady());
}

// "Label + value, slider underneath" -- SunnySlider (mock local values).
void makeSliderRow(lv_obj_t *panel, const char *label, int value, int min, int max) {
  lv_obj_t *row = lv_obj_create(panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(row, label, COL_CHARCOAL);
  char buf[8];
  snprintf(buf, sizeof(buf), "%d%%", value);
  makeLabel(row, buf, COL_MUTED);

  lv_obj_t *slider = lv_slider_create(panel);
  lv_obj_set_width(slider, lv_pct(96));
  lv_obj_set_height(slider, 8);
  lv_slider_set_range(slider, min, max);
  lv_slider_set_value(slider, value, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_ORANGE), LV_PART_KNOB);
}

// Hardware row: "name -- detail" left, green READY right -- SunnyHardwareStatus.
// Returns the right-hand status label so callers can update it later --
// Phase 1 replaces the previously-hardcoded "READY" with real Body
// hardware-readiness state (see syncHardwareStatus()). Visual layout is
// unchanged; only the status text/color source is now real.
lv_obj_t *makeHardwareRow(lv_obj_t *panel, const char *name, const char *detail) {
  lv_obj_t *row = lv_obj_create(panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *textCol = lv_obj_create(row);
  lv_obj_remove_style_all(textCol);
  lv_obj_set_size(textCol, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(textCol, LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(textCol, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(textCol, name, COL_CHARCOAL);
  makeLabel(textCol, detail, COL_MUTED);

  return makeLabel(row, "--", COL_MUTED);  // real value arrives via syncHardwareStatus(); "--" until then, never a false READY
}

// Three side-by-side selectable cards (LED Modes / background modes) --
// SunnyModeCard / SunnyBackgroundPicker. The background group's SELECTION
// STYLING is owned by applyTheme() (one authoritative theme state); the
// row builder only wires the widgets.
void makeCardChoiceRow(lv_obj_t *panel, CardChoiceGroup *group, const char *titles[3], const char *captions[3],
                       int selected) {
  group->selected = selected;
  lv_obj_t *row = lv_obj_create(panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  for (int i = 0; i < 3; i++) {
    lv_obj_t *card = lv_obj_create(row);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 90, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, 7, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    styleChoiceCard(card, i == selected);
    makeLabel(card, titles[i], COL_CHARCOAL);
    if (captions[i]) {
      lv_obj_t *cap = makeLabel(card, captions[i], COL_MUTED);
      lv_label_set_long_mode(cap, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(cap, lv_pct(100));
    }
    group->cards[i] = card;
    lv_obj_add_event_cb(card, [](lv_event_t *e) {
      CardChoiceGroup *g = static_cast<CardChoiceGroup *>(lv_event_get_user_data(e));
      lv_obj_t *clicked = static_cast<lv_obj_t *>(lv_event_get_target(e));
      int idx = -1;
      for (int c = 0; c < 3; c++)
        if (g->cards[c] == clicked) idx = c;
      if (idx < 0) return;
      if (g == &backgroundGroup) {  // real theme switch; applyTheme owns the selection styling
        applyTheme(idx);
        return;
      }
      g->selected = idx;
      for (int c = 0; c < 3; c++) styleChoiceCard(g->cards[c], c == idx);
    }, LV_EVENT_CLICKED, group);
  }
}

// ---- STATUS: first real touchscreen-specific screen. Approved content,
// terminology, ordering and styling from SunnyUI's Status page
// (ComponentShowcase.jsx), re-flowed as a scrollable 320-wide column.
// All values are LOCAL MOCKS matching the approved defaults -- no body-
// controller connection yet. ----
// ---- GLOBAL SPEAKER VOLUME: one value, rendered by every screen ----
//
// There is exactly ONE speaker volume in Sunny and the Body owns it. This file
// stores no authoritative copy: both the STATUS slider and the Audio / Recorder
// slider are just VIEWS of LinkManager's bodySpeakerVolume(), which only ever
// holds a value the Body confirmed. Change it on either screen and both agree,
// because there is nothing to disagree.
//
// Traffic discipline: a resistive drag emits a continuous stream of
// VALUE_CHANGED events, and sending one line per event would flood the same
// UART0 the console shares -- the exact backpressure that once stalled loop()
// and broke binary loads (see the Body's speaker root cause #2). So the label
// tracks the thumb LIVE for responsiveness, but a command is sent only on
// RELEASE. One line per gesture, not per pixel.
lv_obj_t *audioVolumeSlider = nullptr, *audioVolumeLabel = nullptr;
lv_obj_t *statusVolumeSlider = nullptr, *statusVolumeLabel = nullptr;
bool volumeDragging = false;  // suppresses remote sync while a finger owns the thumb

void syncVolumeControls() {
  if (volumeDragging) return;  // never yank the thumb out from under the user
  bool known = bodySpeakerVolumeKnown();
  int pct = known ? (int)bodySpeakerVolume() : 0;
  lv_obj_t *sliders[] = {audioVolumeSlider, statusVolumeSlider};
  lv_obj_t *labels[] = {audioVolumeLabel, statusVolumeLabel};
  for (int i = 0; i < 2; i++) {
    if (sliders[i]) lv_slider_set_value(sliders[i], pct, LV_ANIM_OFF);
    if (labels[i]) {
      if (known) lv_label_set_text_fmt(labels[i], "%d%%", pct);
      else lv_label_set_text(labels[i], "--");  // never invent a volume we were not told
    }
  }
}

void volumeSliderChanged(lv_event_t *e) {  // live label only -- no link traffic
  volumeDragging = true;
  lv_obj_t *slider = static_cast<lv_obj_t *>(lv_event_get_target(e));
  int pct = lv_slider_get_value(slider);
  if (audioVolumeLabel) lv_label_set_text_fmt(audioVolumeLabel, "%d%%", pct);
  if (statusVolumeLabel) lv_label_set_text_fmt(statusVolumeLabel, "%d%%", pct);
  if (audioVolumeSlider && audioVolumeSlider != slider) lv_slider_set_value(audioVolumeSlider, pct, LV_ANIM_OFF);
  if (statusVolumeSlider && statusVolumeSlider != slider) lv_slider_set_value(statusVolumeSlider, pct, LV_ANIM_OFF);
}

void volumeSliderReleased(lv_event_t *e) {  // one command per gesture
  lv_obj_t *slider = static_cast<lv_obj_t *>(lv_event_get_target(e));
  volumeDragging = false;
  sendSpeakerVolumeCommand((uint8_t)lv_slider_get_value(slider));
  // Deliberately NOT updating the stored value here: the displayed percentage
  // becomes authoritative only when STATE SPEAKER_VOLUME arrives.
}

// Builds one "Volume  70%" + slider row. Used verbatim by both screens so they
// cannot drift apart visually or behaviourally.
void makeVolumeRow(lv_obj_t *panel, lv_obj_t **sliderOut, lv_obj_t **labelOut) {
  lv_obj_t *row = lv_obj_create(panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(row, "Volume", COL_CHARCOAL);
  *labelOut = makeLabel(row, "--", COL_MUTED);

  lv_obj_t *slider = lv_slider_create(panel);
  lv_obj_set_width(slider, lv_pct(96));
  lv_obj_set_height(slider, 14);  // taller than the mock rows: this one is really dragged
  lv_slider_set_range(slider, 0, 100);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_ORANGE), LV_PART_KNOB);
  lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);          // bigger physical thumb
  lv_obj_set_style_bg_color(slider, lv_color_hex(darken(COL_ORANGE, 25)), (uint32_t)LV_PART_KNOB | (uint32_t)LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(slider, 12);                      // resistive-finger forgiveness
  lv_obj_add_event_cb(slider, volumeSliderChanged, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slider, volumeSliderReleased, LV_EVENT_RELEASED, nullptr);
  *sliderOut = slider;
}

void buildStatusScreen() {
  lv_obj_t *content = nullptr;
  statusScreen = buildStageScreen(&content);

  lv_obj_t *behavior = makePanel(content);
  makeLabel(behavior, "Behavior", COL_CHARCOAL);
  bodyLightsToggle = makeToggleRow(behavior, "Body Lights", "Sunny's LEDs", false);  // real state arrives via link
  lv_obj_add_event_cb(bodyLightsToggle, bodyLightsToggleEvent, LV_EVENT_CLICKED, nullptr);
  // Audio Reactive = LED overlay only (physical Button4's SHORT press).
  audioLedToggle = makeToggleRow(behavior, "Audio Reactive", "Lights respond to music", false);
  lv_obj_add_event_cb(audioLedToggle, audioLedToggleEvent, LV_EVENT_CLICKED, nullptr);
  // Audio Motor = MusicMotorController only (independently addressable --
  // NOT the same as physical Button4's long-hold, which coordinates both;
  // see LinkManager.h's protocol comment for the full architecture note).
  audioMotorToggle = makeToggleRow(behavior, "Audio Motor", "Sunny moves to music", false);
  lv_obj_add_event_cb(audioMotorToggle, audioMotorToggleEvent, LV_EVENT_CLICKED, nullptr);
  // Small derived indicator -- shown only when both confirmed components
  // are ON; there is no separate stored "unified mode" state anywhere.
  audioModeActiveLabel = makeLabel(behavior, "AUDIO MODE ACTIVE", COL_GREEN);
  lv_obj_add_flag(audioModeActiveLabel, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t *ledModes = makePanel(content);
  makeLabel(ledModes, "LED Modes", COL_CHARCOAL);
  makeLedModeGrid(ledModes);

  // Real Body Light Brightness -- see syncBodyBrightnessSlider() above for
  // why this is bespoke rather than the generic (still-mock) makeSliderRow.
  lv_obj_t *brightRow = lv_obj_create(ledModes);
  lv_obj_remove_style_all(brightRow);
  lv_obj_set_width(brightRow, lv_pct(100));
  lv_obj_set_height(brightRow, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(brightRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(brightRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(brightRow, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(brightRow, "Body Light Brightness", COL_CHARCOAL);
  bodyBrightnessValueLabel = makeLabel(brightRow, "--%", COL_MUTED);  // "--" until GET_STATUS confirms real state

  bodyBrightnessSlider = lv_slider_create(ledModes);
  lv_obj_set_width(bodyBrightnessSlider, lv_pct(96));
  lv_obj_set_height(bodyBrightnessSlider, 10);
  lv_slider_set_range(bodyBrightnessSlider, 3, 100);  // 3% is the body's established minimum usable brightness
  lv_slider_set_value(bodyBrightnessSlider, 20, LV_ANIM_OFF);  // boot-default preview; real value arrives via link
  lv_obj_set_style_bg_color(bodyBrightnessSlider, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(bodyBrightnessSlider, lv_color_hex(COL_ORANGE), LV_PART_KNOB);
  lv_obj_set_ext_click_area(bodyBrightnessSlider, 8);  // resistive-finger forgiveness, matches the Diag brightness slider
  lv_obj_add_event_cb(bodyBrightnessSlider, bodyBrightnessDragEvent, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(bodyBrightnessSlider, bodyBrightnessReleaseEvent, LV_EVENT_RELEASED, nullptr);

  lv_obj_t *microphone = makePanel(content);
  makeLabel(microphone, "Microphone", COL_CHARCOAL);

  // Real Mic Sensitivity -- bespoke, same reasoning as Body Light
  // Brightness above (a generic mock makeSliderRow can't wire real
  // send/sync callbacks or a derived region label).
  lv_obj_t *micSensRow = lv_obj_create(microphone);
  lv_obj_remove_style_all(micSensRow);
  lv_obj_set_width(micSensRow, lv_pct(100));
  lv_obj_set_height(micSensRow, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(micSensRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(micSensRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(micSensRow, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(micSensRow, "Mic Sensitivity", COL_CHARCOAL);
  micSensitivityValueLabel = makeLabel(micSensRow, "--%", COL_MUTED);  // "--" until GET_STATUS confirms real state

  micSensitivitySlider = lv_slider_create(microphone);
  lv_obj_set_width(micSensitivitySlider, lv_pct(96));
  lv_obj_set_height(micSensitivitySlider, 10);
  lv_slider_set_range(micSensitivitySlider, 1, 100);
  lv_slider_set_value(micSensitivitySlider, 50, LV_ANIM_OFF);  // boot-default preview; real value arrives via link
  lv_obj_set_style_bg_color(micSensitivitySlider, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(micSensitivitySlider, lv_color_hex(COL_ORANGE), LV_PART_KNOB);
  lv_obj_set_ext_click_area(micSensitivitySlider, 8);
  lv_obj_add_event_cb(micSensitivitySlider, micSensitivityDragEvent, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(micSensitivitySlider, micSensitivityReleaseEvent, LV_EVENT_RELEASED, nullptr);

  micSensitivityRegionLabel = makeLabel(microphone, "HOME -- TV / stereo / consumer speakers", COL_MUTED);

  // Real Mic Level -- read-only telemetry (see syncMicLevel()).
  lv_obj_t *micRow = lv_obj_create(microphone);
  lv_obj_remove_style_all(micRow);
  lv_obj_set_width(micRow, lv_pct(100));
  lv_obj_set_height(micRow, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(micRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(micRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(micRow, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(micRow, "Mic Level", COL_CHARCOAL);
  micLevelValueLabel = makeLabel(micRow, "--%", COL_MUTED);
  micLevelBar = lv_bar_create(microphone);
  lv_obj_set_width(micLevelBar, lv_pct(96));
  lv_obj_set_height(micLevelBar, 10);
  lv_bar_set_range(micLevelBar, 0, 100);
  lv_bar_set_value(micLevelBar, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(micLevelBar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);

  // SPEAKER: the same global volume the Audio / Recorder tool exposes. Placed
  // with the other audio controls, above Hardware. Not a second value -- see
  // syncVolumeControls().
  lv_obj_t *speaker = makePanel(content);
  makeLabel(speaker, "Speaker", COL_CHARCOAL);
  makeVolumeRow(speaker, &statusVolumeSlider, &statusVolumeLabel);

  lv_obj_t *hardware = makePanel(content);
  makeLabel(hardware, "Hardware", COL_CHARCOAL);
  // ESP32-S3 row IS the connectivity indicator (ONLINE/OFFLINE via
  // isBodyLinked()) -- deliberately no separate "Body Link" row, per
  // explicit direction not to duplicate that on this small screen.
  hwEsp32Label = makeHardwareRow(hardware, "ESP32-S3", "Controller");
  hwLedsLabel = makeHardwareRow(hardware, "WS2812 LEDs", "36 LEDs");
  hwMotorLabel = makeHardwareRow(hardware, "DRV8833 Motor", "Driver");
  hwMicLabel = makeHardwareRow(hardware, "INMP441 Mic", "Microphone");
  hwSpeakerLabel = makeHardwareRow(hardware, "MAX98357A Amp", "Speaker");

  addNavSelectionOverlay(statusScreen, 1);  // STATUS active
}

// ---- DIAG: approved Display/background-picker content (SunnyUI Diag
// page), same fixed nav geometry. Theme selection derives from the real
// currentThemeMode (applyTheme owns it); brightness drives the REAL
// backlight PWM on GPIO21 (session-only -- cold boot returns to the
// approved default duty). ----
constexpr int BRIGHTNESS_DEFAULT_DUTY = 200;  // physically-approved boot value (setup())
lv_obj_t *brightnessValueLabel = nullptr;
int lastLoggedBrightnessPct = -1;

void applyBrightnessPercent(int pct, bool logIt) {
  if (pct < 10) pct = 10;    // floor: never let the panel go unusably dark
  if (pct > 100) pct = 100;
  setBacklightBrightness((uint8_t)((pct * 255 + 50) / 100));
  if (brightnessValueLabel) {
    lv_label_set_text_fmt(brightnessValueLabel, "%d%%", pct);
  }
  if (logIt && pct != lastLoggedBrightnessPct) {
    lastLoggedBrightnessPct = pct;
    Serial.printf("[DISPLAY] brightness=%d%%\n", pct);
  }
}

// A FOCUSED FULL-SCREEN TOOL SHELL -- the counterpart to buildStageScreen().
//
//   buildStageScreen()  ROOT screens (HOME/STATUS/DIAG): banner artwork plus
//                       the three nav hitboxes, present on every root screen
//   buildToolScreen()   FOCUSED tool screens: the whole 320x240 panel, with
//                       NO banner and -- critically -- NO nav hitboxes at all
//
// The distinction is a safety property, not decoration. buildStageScreen()
// ends with addNavHitboxes(), which installs three invisible CLICKABLE boxes
// across the top of the screen. On the Audio screen those sat beneath the
// content and turned any stray tap near the top edge into an instant jump to
// HOME or STATUS, losing the user's place mid-recording.
//
// This shell simply never creates them. That is the important part: the
// hitboxes are ABSENT, not hidden or disabled, so no flag can be flipped and
// no z-order accident can resurrect them. There is nothing invisible left to
// tap. Root navigation is reachable only by deliberately pressing BACK.
//
// Reusable as-is for future focused tools (Visualizer, Debug History, hidden
// AI tools) -- pass a title and a back handler.
lv_obj_t *buildToolScreen(const char *title, lv_event_cb_t onBack, lv_obj_t **contentOut) {
  lv_obj_t *screen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(screen);
  lv_obj_set_size(screen, lv_pct(100), lv_pct(100));
  lv_obj_set_style_bg_color(screen, lv_color_hex(COL_CREAM), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

  // Fixed top bar -- never scrolls away, so BACK is always reachable.
  lv_obj_t *topBar = lv_obj_create(screen);
  lv_obj_remove_style_all(topBar);
  lv_obj_set_pos(topBar, 0, 0);
  lv_obj_set_size(topBar, 320, TOOL_HEADER_H);
  lv_obj_set_style_bg_color(topBar, lv_color_hex(COL_PAPER), 0);
  lv_obj_set_style_bg_opa(topBar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(topBar, lv_color_hex(COL_SUNFLOWER), 0);
  lv_obj_set_style_border_opa(topBar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(topBar, 2, 0);
  lv_obj_set_style_border_side(topBar, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_clear_flag(topBar, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(topBar, LV_OBJ_FLAG_CLICKABLE);  // decorative -- must not shadow the BACK button

  // BACK: a real button with its own press feedback, parked hard left and
  // given a wide gap before the title so it is not adjacent to anything else
  // that could be hit instead.
  lv_obj_t *back = lv_button_create(topBar);
  lv_obj_set_pos(back, 6, 5);
  lv_obj_set_size(back, 92, TOOL_HEADER_H - 12);
  lv_obj_set_style_radius(back, 9, 0);
  lv_obj_set_style_bg_color(back, lv_color_hex(COL_CHARCOAL), 0);
  lv_obj_set_style_shadow_width(back, 0, 0);
  lv_obj_set_style_border_color(back, lv_color_hex(darken(COL_CHARCOAL, 40)), 0);
  lv_obj_set_style_border_width(back, 3, 0);
  lv_obj_set_style_border_side(back, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_border_width(back, 0, LV_STATE_PRESSED);  // riser collapses under the finger
  applyPressFeedback(back, COL_CHARCOAL, 2);
  lv_obj_t *backLabel = lv_label_create(back);
  lv_label_set_text(backLabel, LV_SYMBOL_LEFT " DIAG");
  lv_obj_set_style_text_color(backLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(backLabel, &lv_font_montserrat_12, 0);
  lv_obj_center(backLabel);
  if (onBack) lv_obj_add_event_cb(back, onBack, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *titleLabel = lv_label_create(topBar);
  lv_label_set_text(titleLabel, title);
  lv_obj_set_style_text_color(titleLabel, lv_color_hex(COL_CHARCOAL), 0);
  lv_obj_set_style_text_font(titleLabel, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_letter_space(titleLabel, 1, 0);
  lv_obj_align(titleLabel, LV_ALIGN_RIGHT_MID, -10, 0);

  // Content gets every remaining pixel -- 204px tall against the 140px the
  // root shell left, a ~46% gain that pays for larger touch targets.
  lv_obj_t *content = lv_obj_create(screen);
  lv_obj_remove_style_all(content);
  lv_obj_set_pos(content, 0, TOOL_HEADER_H);
  lv_obj_set_size(content, 320, 240 - TOOL_HEADER_H);
  lv_obj_set_style_pad_hor(content, 8, 0);
  lv_obj_set_style_pad_top(content, 8, 0);
  lv_obj_set_style_pad_bottom(content, 10, 0);
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(content, 10, 0);
  lv_obj_set_scroll_dir(content, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_AUTO);

  *contentOut = content;
  return screen;
}

// ================= DIAG -> AUDIO LAB (Audio / Recorder) =================
// A SUB-SCREEN of DIAG, not a fourth nav item: it is built on the same
// buildStageScreen() shell as HOME/STATUS/DIAG (identical header art, identical
// nav hitbox geometry) and keeps DIAG lit in the nav via
// addNavSelectionOverlay(audioScreen, 2), so the top-level navigation stays
// exactly HOME | STATUS | DIAG. Tapping DIAG from here returns to DIAG through
// the standard hitbox -- no special back-routing needed -- and an explicit
// "< DIAG" affordance sits at the top of the page for discoverability.
//
// Every widget below reads and writes ONLY AudioUiState.h. No widget knows
// about UART, LinkManager or the Body's audio firmware; wiring those up later
// means implementing that header's functions, not editing this screen.
// The Body's validated Record/Playback V1 is untouched by this file.
//
// Layout target is the real 320x240 panel: content column is 304px wide inside
// buildStageScreen()'s 8px horizontal padding, panels add 10px of their own, so
// controls lay out against a 284px inner width. Buttons are 40px tall with
// ext_click_area padding on top -- comfortably finger-sized on the resistive
// panel rather than shrunk to fit everything on one screenful. The page scrolls
// vertically, which buildStageScreen() already provides.

// ---------------------------------------------------------------------------
// SONG PRELOAD: Display microSD -> P2 -> Body PSRAM, using the Body's ALREADY
// PROVEN framed loader (BW/ACK/BE). This is NOT live streaming -- the whole
// clip is transferred first, then the Body plays it from PSRAM through its
// existing validated PCM path. Nothing about the Body's audio stack is
// duplicated here.
//
// THE WIRE IS UART0. Every Serial.printf on this board goes out the same TX
// line the Body is reading payload from, so a single stray debug byte would
// corrupt a chunk -- and the loader treats a mismatch as an error, never a
// seek. Therefore the transfer runs with setLinkQuiet(true) and prints NOTHING
// until it is over. Progress is tracked in RAM for the UI instead.
//
// Flow control is the Body's: exactly one chunk is in flight, and the next is
// sent only when ACK <nextOffset> arrives. A Display stall costs latency, not
// data -- the same property that made the USB loader reliable.
constexpr char AUDIO_SONGS_DIR[] = "/sunny/audio/songs";  // shared by the library scanner and the preloader

enum class SongXfer : uint8_t { IDLE, ARMING, SENDING, FINALIZING, DONE, FAILED };
SongXfer songXferState = SongXfer::IDLE;
File songFile;
uint32_t songTotalPcm = 0, songAckOffset = 0, songMaxChunk = 512;
uint32_t songXferStartMs = 0, songXferLastMs = 0;
uint32_t songUnquietAtMs = 0;  // deferred un-quiet so the Body can finish DRAIN
char songLoadedName[AUDIO_NAME_MAX] = "";   // what the Body currently holds
// Set when the BODY tells us its PSRAM clip is gone (STATE PLAYBACK ERROR).
// The Body is authoritative for playback; the Display must believe it rather
// than keep asserting a cache that a Body reboot already destroyed. PSRAM does
// not survive a reset, so every Body reflash/power-cycle invalidates the clip.
bool songReloadRequired = false;
char songXferName[AUDIO_NAME_MAX] = "";
const char *songXferError = "";
uint8_t songChunk[512];  // the ONLY new buffer this feature adds (512 B static)

constexpr uint32_t SONG_XFER_TIMEOUT_MS = 20000;  // > the Body's own 15s stall timeout

int songProgressPercent() {
  if (songTotalPcm == 0) return 0;
  return (int)((uint64_t)songAckOffset * 100 / songTotalPcm);
}
bool songIsLoaded(const char *name) { return name && songLoadedName[0] && strcmp(songLoadedName, name) == 0; }
bool songXferBusy() { return songXferState == SongXfer::ARMING || songXferState == SongXfer::SENDING ||
                             songXferState == SongXfer::FINALIZING; }

// Validates the canonical 44-byte header and enforces the ONE format the Body
// plays: 16 kHz / 16-bit / mono PCM. Leaves the file positioned at the payload.
bool songValidateWav(File &f, uint32_t *pcmBytes, const char **err) {
  uint8_t h[44];
  if (f.size() < 45)                       { *err = "too-small";   return false; }
  if (f.read(h, 44) != 44)                 { *err = "header-read"; return false; }
  if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { *err = "not-riff-wave"; return false; }
  if (memcmp(h + 12, "fmt ", 4))           { *err = "no-fmt";      return false; }
  uint16_t fmt      = h[20] | (h[21] << 8);
  uint16_t channels = h[22] | (h[23] << 8);
  uint32_t rate     = (uint32_t)h[24] | ((uint32_t)h[25] << 8) | ((uint32_t)h[26] << 16) | ((uint32_t)h[27] << 24);
  uint16_t bits     = h[34] | (h[35] << 8);
  if (fmt != 1)                            { *err = "not-pcm";     return false; }
  if (channels != 1)                       { *err = "not-mono";    return false; }
  if (rate != 16000)                       { *err = "not-16khz";   return false; }
  if (bits != 16)                          { *err = "not-16bit";   return false; }
  if (memcmp(h + 36, "data", 4))           { *err = "no-data";     return false; }
  uint32_t dataSize = (uint32_t)h[40] | ((uint32_t)h[41] << 8) | ((uint32_t)h[42] << 16) | ((uint32_t)h[43] << 24);
  if (dataSize == 0 || dataSize > f.size() - 44) dataSize = f.size() - 44;  // tolerate a slack size field
  *pcmBytes = dataSize;
  return true;  // positioned at byte 44 -- the WAV header is never transmitted
}

void songXferFinish(SongXfer result, const char *err) {
  if (songFile) songFile.close();
  songXferState = result;
  songXferError = err ? err : "";
  if (result == SongXfer::DONE) {
    setLinkQuiet(false);  // clean finish -- the Body is already back in IDLE
  } else {
    // The Body is in DRAIN and exits only after BENCH_DRAIN_QUIET_MS (400ms)
    // of SILENCE. Resuming diagnostics immediately would keep resetting its
    // quiet timer and hold it in DRAIN indefinitely. Stay silent past that.
    songUnquietAtMs = millis() + 800;
  }
  if (result == SongXfer::DONE) {
    snprintf(songLoadedName, sizeof(songLoadedName), "%s", songXferName);
    songReloadRequired = false;  // fresh, Body-verified clip
    Serial.printf("[SONG] loaded \"%s\" %lu PCM bytes in %lus\n", songLoadedName,
                  (unsigned long)songTotalPcm, (unsigned long)((millis() - songXferStartMs) / 1000));
  } else {
    songLoadedName[0] = '\0';  // Body's buffer is not trustworthy after a failure
    {  // meaningful failure -- keep it where the user can find it later
      static char why[DEBUG_MSG_MAX];
      snprintf(why, sizeof(why), "Song load failed: %s", songXferError);
      noteDebugEvent(DbgSource::Audio, DbgSeverity::Error, why);
    }
    Serial.printf("[SONG] transfer FAILED (%s) at %lu/%lu bytes\n", songXferError,
                  (unsigned long)songAckOffset, (unsigned long)songTotalPcm);
  }
}

void songSendChunk() {
  uint32_t remaining = songTotalPcm - songAckOffset;
  uint32_t want = remaining < songMaxChunk ? remaining : songMaxChunk;
  if (want > sizeof(songChunk)) want = sizeof(songChunk);
  int got = songFile.read(songChunk, want);
  if (got != (int)want) { Serial.write('\n'); songXferFinish(SongXfer::FAILED, "sd-read"); return; }
  Serial.printf("BW %lu %lu\n", (unsigned long)songAckOffset, (unsigned long)want);
  Serial.write(songChunk, want);   // counted payload -- never delimiter-scanned
  songXferLastMs = millis();
}

bool startSongPreload(const char *name) {
  if (songXferBusy()) return false;
  char path[96];
  snprintf(path, sizeof(path), "%s/%s", AUDIO_SONGS_DIR, name);
  songFile = SD.open(path);
  if (!songFile) { Serial.printf("[SONG] cannot open %s\n", path); return false; }
  const char *err = "";
  if (!songValidateWav(songFile, &songTotalPcm, &err)) {
    Serial.printf("[SONG] %s rejected: %s\n", name, err);
    songFile.close();
    return false;
  }
  snprintf(songXferName, sizeof(songXferName), "%s", name);
  songAckOffset = 0;
  songMaxChunk = 512;
  songXferStartMs = songXferLastMs = millis();
  songXferState = SongXfer::ARMING;
  // Animations stop first: they are the loudest Serial source and the heaviest
  // SD user, and both would fight this transfer.
  manualAnimHold = true;
  stopAnimations();
  Serial.printf("[SONG] preloading \"%s\" %lu PCM bytes -- link goes quiet\n", name, (unsigned long)songTotalPcm);
  Serial.flush();
  setLinkQuiet(true);
  Serial.printf("AUDIO_LOAD %lu\n", (unsigned long)songTotalPcm);
  return true;
}

// Body replies arrive as ordinary newline-terminated text on the same UART.
// Returns true if the line belonged to the transfer.
bool handleSongXferLine(const String &line) {
  // BODY-AUTHORITATIVE PLAYBACK STATE. Checked BEFORE the transfer-busy guard,
  // because these arrive during normal operation too. The Display never claims
  // PLAYING merely because it sent AUDIO_PLAY -- only the Body decides.
  if (line.startsWith("STATE PLAYBACK ")) {
    String what = line.substring(15);
    if (what.startsWith("PLAYING")) {
      applyBodyTransport(AudioTransport::PLAYING, 0);
    } else if (what.startsWith("STOPPED")) {
      // Ordinary stop / natural end. The Body's PSRAM clip SURVIVES this --
      // deliberately does NOT clear songLoadedName.
      applyBodyTransport(AudioTransport::STOPPED, 0);
    } else if (what.startsWith("ERROR")) {
      // The Body refused to play. The only way that happens for a clip we
      // believed cached is that its PSRAM copy is gone (Body reset/reflash).
      // Believe the Body: drop the stale belief so the next PLAY preloads.
      if (songLoadedName[0]) {
        Serial.printf("[SONG] Body reports no cached clip -- clearing stale \"%s\"\n", songLoadedName);
        noteDebugEvent(DbgSource::Audio, DbgSeverity::Warn, "Song cache lost - reload required");
        songLoadedName[0] = '\0';
        songReloadRequired = true;
      }
      applyBodyTransport(AudioTransport::STOPPED, 0);
    }
    return true;
  }
  if (!songXferBusy()) return false;
  if (line.startsWith("[BENCH AUDIO] READY")) {
    // READY <total> <maxChunk> <ring> -- adopt the Body's negotiated bound.
    int sp = line.indexOf(' ', 20);
    if (sp > 0) {
      uint32_t mc = (uint32_t)line.substring(sp + 1).toInt();
      if (mc >= 64 && mc <= sizeof(songChunk)) songMaxChunk = mc;
    }
    songXferState = SongXfer::SENDING;
    songSendChunk();
    return true;
  }
  if (line.startsWith("ACK ")) {
    songAckOffset = (uint32_t)line.substring(4).toInt();
    songXferLastMs = millis();
    if (songAckOffset >= songTotalPcm) { songXferState = SongXfer::FINALIZING; Serial.print(F("BE\n")); }
    else songSendChunk();
    return true;
  }
  if (line.startsWith("[BENCH AUDIO] COMPLETE")) { songXferFinish(SongXfer::DONE, nullptr); return true; }
  if (line.startsWith("[BENCH AUDIO] ERR"))      { songXferFinish(SongXfer::FAILED, "body-err"); return true; }
  return false;
}

void updateSongXfer(uint32_t now) {
  if (songUnquietAtMs && (int32_t)(now - songUnquietAtMs) >= 0) {
    songUnquietAtMs = 0;
    setLinkQuiet(false);  // Body has had time to complete DRAIN -> IDLE
  }
  if (!songXferBusy()) return;
  if (now - songXferLastMs > SONG_XFER_TIMEOUT_MS) {
    Serial.write('\n');                 // land on a clean framing boundary
    Serial.print(F("AUDIO_ABORT\n"));   // let the Body DRAIN
    songXferFinish(SongXfer::FAILED, "timeout");
  }
}

// ---------------------------------------------------------------------------
// microSD Audio Library backend (V1). Registered with AudioUiState, which stays
// hardware-free; this is the only place that touches SD for the library.
//
// Reads ONLY the 44-byte WAV header per file to derive duration. A single song
// is ~2.8 MB against a ~200 KB heap, so payload is NEVER loaded here -- the UI
// lists files, it does not open audio.
uint16_t wavDurationSeconds(File &f) {
  uint8_t h[44];
  if (f.size() < 44) return 0;
  if (f.read(h, 44) != 44) return 0;
  if (memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) return 0;  // not a RIFF/WAVE
  uint32_t byteRate = (uint32_t)h[28] | ((uint32_t)h[29] << 8) | ((uint32_t)h[30] << 16) | ((uint32_t)h[31] << 24);
  uint32_t dataSize = (uint32_t)h[40] | ((uint32_t)h[41] << 8) | ((uint32_t)h[42] << 16) | ((uint32_t)h[43] << 24);
  if (byteRate == 0) return 0;
  uint32_t secs = dataSize / byteRate;
  return secs > 65535 ? 0 : (uint16_t)secs;
}

void scanSdAudioLibrary() {
  File dir = SD.open(AUDIO_SONGS_DIR);
  if (!dir) { Serial.printf("[AUDIO] library: %s not present\n", AUDIO_SONGS_DIR); return; }
  if (!dir.isDirectory()) { dir.close(); return; }
  int found = 0, skipped = 0;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
    if (e.isDirectory()) { skipped++; e.close(); continue; }   // ignore subdirectories
    const char *n = e.name();
    const char *slash = strrchr(n, '/');
    if (slash) n = slash + 1;                                   // some cores return a full path
    size_t len = strlen(n);
    // .wav only, case-insensitive. Anything else is silently ignored rather
    // than listed as a row the user cannot play.
    if (len > 4 && strcasecmp(n + len - 4, ".wav") == 0) {
      if (audioLibraryAdd(AudioCategory::SONGS, n, wavDurationSeconds(e))) found++;
      else { skipped++; Serial.println(F("[AUDIO] library full -- extra songs not listed")); }
    } else {
      skipped++;
    }
    e.close();
  }
  dir.close();
  Serial.printf("[AUDIO] library scan: %d song(s), %d ignored\n", found, skipped);
  // RECORDINGS deliberately stays empty: the Body owns the PSRAM recording and
  // does not name it. Inventing a filename here would be the same lie the mock
  // rows were removed for.
}

namespace audioui {
constexpr int PANEL_INNER_W = 284;
constexpr int BTN_H = 52;      // transport controls -- enlarged with the space the shell no longer takes
constexpr int BTN_H_SMALL = 42;  // secondary actions (selected-file row)
constexpr uint32_t COL_REC_RED = 0xE5534B;  // same red the HEADBANG mode button uses

// Widgets that need refreshing when state changes. Held rather than re-built so
// a state change never re-creates the page under the user's finger.
lv_obj_t *stateChip = nullptr;
lv_obj_t *stateChipLabel = nullptr;
lv_obj_t *elapsedLabel = nullptr;
lv_obj_t *micLevelBar = nullptr;
lv_obj_t *loopButton = nullptr;
lv_obj_t *loopButtonLabel = nullptr;
lv_obj_t *selectedNameLabel = nullptr;
lv_obj_t *categoryTabs[2] = {nullptr, nullptr};
lv_obj_t *libraryList = nullptr;
lv_obj_t *fxCards[AUDIO_FX_COUNT] = {};
lv_obj_t *confirmOverlay = nullptr;
lv_obj_t *selectedActionsRow = nullptr;
lv_obj_t *selectedEditRow = nullptr;
lv_obj_t *fxNotConnectedLabel = nullptr;

void refreshAll();

// ---- Small builders in the established styling language ----

lv_obj_t *makeRow(lv_obj_t *parent, lv_flex_align_t justify) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, justify, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  return row;
}

// Every Audio button is a PHYSICAL control: it stands on a darker riser
// (a bottom-side border derived from its own colour) which COLLAPSES the
// instant it is pressed, while the face travels down-right and darkens. Same
// tactile vocabulary makeNavCard() established, expressed with LV_STATE_PRESSED
// because lv_button carries state natively.
//
// Momentary only -- this says "your press registered", never "the action
// succeeded". The Body decides the latter, and the transport state on screen
// still changes only when STATE RECORD arrives. A refused command therefore
// gives an honest press animation and no state change.
lv_obj_t *makeAudioButton(lv_obj_t *parent, const char *text, int width, uint32_t bg, uint32_t fg,
                          lv_event_cb_t cb, void *userData, int height = BTN_H) {
  lv_obj_t *button = lv_button_create(parent);
  lv_obj_set_size(button, width, height);
  lv_obj_set_style_radius(button, 10, 0);
  lv_obj_set_style_bg_color(button, lv_color_hex(bg), 0);
  lv_obj_set_style_shadow_width(button, 0, 0);
  lv_obj_set_style_border_color(button, lv_color_hex(darken(bg, 42)), 0);
  lv_obj_set_style_border_width(button, 4, 0);
  lv_obj_set_style_border_side(button, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_border_width(button, 0, LV_STATE_PRESSED);  // riser collapses
  applyPressFeedback(button, bg, 3);
  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_color(label, lv_color_hex(fg), 0);
  lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
  lv_obj_center(label);
  if (cb) lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, userData);
  lv_obj_set_ext_click_area(button, 4);  // resistive-finger forgiveness, same idea as the Diag sliders
  return button;
}

// ---- Destructive-action confirmation ----
// DELETE and RENAME never act on the first tap. A scrim covers the page (so a
// stray tap lands on the scrim, not on whatever is underneath) and the
// confirming button is the one that carries the destructive colour. This is the
// "intentional confirmation" the design calls for, built from the same panel /
// button language as the rest of the screen rather than a stock LVGL msgbox.
void closeConfirmOverlay() {
  if (confirmOverlay) {
    lv_obj_delete(confirmOverlay);
    confirmOverlay = nullptr;
  }
}

void showConfirmOverlay(const char *title, const char *detail, const char *confirmText, uint32_t confirmColor,
                        lv_event_cb_t onConfirm) {
  closeConfirmOverlay();
  confirmOverlay = lv_obj_create(audioScreen);
  lv_obj_remove_style_all(confirmOverlay);
  lv_obj_set_pos(confirmOverlay, 0, 0);
  lv_obj_set_size(confirmOverlay, 320, 240);
  lv_obj_set_style_bg_color(confirmOverlay, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(confirmOverlay, LV_OPA_50, 0);
  lv_obj_add_flag(confirmOverlay, LV_OBJ_FLAG_CLICKABLE);  // swallows taps meant for the page below
  lv_obj_clear_flag(confirmOverlay, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *dialog = lv_obj_create(confirmOverlay);
  lv_obj_remove_style_all(dialog);
  lv_obj_set_size(dialog, 268, LV_SIZE_CONTENT);
  lv_obj_align(dialog, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(dialog, lv_color_hex(COL_PAPER), 0);
  lv_obj_set_style_bg_opa(dialog, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(dialog, 12, 0);
  lv_obj_set_style_border_color(dialog, lv_color_hex(COL_CHARCOAL), 0);
  lv_obj_set_style_border_opa(dialog, LV_OPA_20, 0);
  lv_obj_set_style_border_width(dialog, 1, 0);
  lv_obj_set_style_pad_all(dialog, 12, 0);
  lv_obj_set_flex_flow(dialog, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(dialog, 8, 0);
  lv_obj_clear_flag(dialog, LV_OBJ_FLAG_SCROLLABLE);

  makeLabel(dialog, title, COL_CHARCOAL);
  lv_obj_t *detailLabel = makeLabel(dialog, detail, COL_MUTED);
  lv_label_set_long_mode(detailLabel, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(detailLabel, lv_pct(100));

  lv_obj_t *buttons = makeRow(dialog, LV_FLEX_ALIGN_SPACE_BETWEEN);
  makeAudioButton(buttons, "CANCEL", 112, COL_CHARCOAL, 0xFFFFFF,
                  [](lv_event_t *) { closeConfirmOverlay(); }, nullptr);
  makeAudioButton(buttons, confirmText, 112, confirmColor, 0xFFFFFF, onConfirm, nullptr);
}

// ---- Library list ----
// Rebuilt on selection/category change because the row set itself changes; the
// rest of the page is refreshed in place.
void rebuildLibraryList() {
  if (!libraryList) return;
  lv_obj_clean(libraryList);
  AudioCategory category = audioSelectedCategory();
  int count = audioLibraryCount(category);
  if (count == 0) {
    // Honest empty state. There is no microSD library backend yet, so there
    // are genuinely no files -- say so rather than showing rows that cannot
    // play. Wording is per-category so it reads as a real state, not an error.
    lv_obj_t *empty = makeLabel(libraryList,
                                category == AudioCategory::SONGS ? "No saved songs" : "No saved recordings yet",
                                COL_MUTED);
    lv_obj_set_style_text_font(empty, &lv_font_montserrat_12, 0);
    lv_obj_t *hint = makeLabel(libraryList, "Library arrives with microSD support.", COL_MUTED);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_10, 0);
    return;
  }
  for (int i = 0; i < count; i++) {
    const AudioFileEntry *entry = audioLibraryItem(category, i);
    if (!entry) continue;
    lv_obj_t *rowCard = lv_obj_create(libraryList);
    lv_obj_remove_style_all(rowCard);
    lv_obj_set_width(rowCard, lv_pct(100));
    lv_obj_set_height(rowCard, 42);
    lv_obj_set_style_radius(rowCard, 8, 0);
    lv_obj_set_style_pad_hor(rowCard, 8, 0);
    lv_obj_set_flex_flow(rowCard, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rowCard, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(rowCard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(rowCard, LV_OBJ_FLAG_CLICKABLE);
    // Identical selected-state language to the LED-mode / background cards.
    styleChoiceCard(rowCard, i == audioSelectedIndex());
    applyPressFeedback(rowCard, COL_CREAM, 2);  // lighter than the transport controls, still unmistakable
    lv_obj_t *name = makeLabel(rowCard, entry->name, COL_CHARCOAL);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_12, 0);
    char duration[12];
    audioFormatDuration(duration, sizeof(duration), entry->durationSec);
    lv_obj_t *durationLabel = makeLabel(rowCard, duration, COL_MUTED);
    lv_obj_set_style_text_font(durationLabel, &lv_font_montserrat_12, 0);
    lv_obj_set_ext_click_area(rowCard, 2);
    lv_obj_add_event_cb(rowCard, [](lv_event_t *e) {
      int index = (int)(intptr_t)lv_event_get_user_data(e);
      logNavTouch("AUDIO FILE");
      selectAudioFile(audioSelectedCategory(), index);
      rebuildLibraryList();
      refreshAll();
    }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }
}

// ---- Whole-page state sync ----
// ONE function owns every state-dependent visual, so the screen can never drift
// out of sync with AudioUiState no matter which control caused the change.
void refreshAll() {
  AudioTransport state = audioTransportState();
  // Until the Body has actually told us a recorder state, say so. Showing a
  // confident READY we were never given is the same false-readiness the
  // hardware rows already refuse to print -- and here it would be worse,
  // because READY invites the user to press RECORD on a dead link.
  bool known = audioTransportKnown();
  uint32_t chipColor = COL_MUTED;
  if (known) {
    chipColor = COL_GREEN;
    if (state == AudioTransport::RECORDING) chipColor = COL_REC_RED;
    else if (state == AudioTransport::PLAYING) chipColor = COL_SUNFLOWER;
    else if (state == AudioTransport::STOPPED) chipColor = COL_MUTED;
  }
  if (stateChip) lv_obj_set_style_bg_color(stateChip, lv_color_hex(chipColor), 0);
  if (stateChipLabel) lv_label_set_text(stateChipLabel, known ? audioTransportName() : "NO LINK");

  if (elapsedLabel) {
    char buffer[12];
    audioFormatDuration(buffer, sizeof(buffer), audioElapsedSeconds(millis()));
    lv_label_set_text(elapsedLabel, buffer);
    lv_obj_set_style_text_color(elapsedLabel,
                                lv_color_hex(state == AudioTransport::RECORDING ? COL_REC_RED : COL_CHARCOAL), 0);
  }

  // Mic level is deliberately inert: no real level is available until the Body
  // link is wired, and showing a moving bar would be inventing data.
  if (micLevelBar) lv_bar_set_value(micLevelBar, 0, LV_ANIM_OFF);

  if (loopButton) {
    bool on = audioLoopEnabled();
    lv_obj_set_style_bg_color(loopButton, lv_color_hex(on ? COL_SUNFLOWER : COL_CHARCOAL), 0);
    if (loopButtonLabel) lv_obj_set_style_text_color(loopButtonLabel, lv_color_hex(on ? COL_CHARCOAL : 0xFFFFFF), 0);
  }

  for (int i = 0; i < 2; i++)
    if (categoryTabs[i]) styleChoiceCard(categoryTabs[i], i == (int)audioSelectedCategory());

  const AudioFileEntry *file = audioSelectedFile();
  if (selectedNameLabel) {
    static char sel[64];
    if (songXferBusy()) {
      snprintf(sel, sizeof(sel), "Loading to Sunny... %d%%", songProgressPercent());
    } else if (songReloadRequired && file && audioSelectedCategory() == AudioCategory::SONGS) {
      snprintf(sel, sizeof(sel), "%s  (Reload required)", file->name);
    } else if (file && audioSelectedCategory() == AudioCategory::SONGS && songIsLoaded(file->name)) {
      snprintf(sel, sizeof(sel), "%s  (Ready)", file->name);
    } else {
      snprintf(sel, sizeof(sel), "%s", file ? file->name : "No file selected");
    }
    lv_label_set_text(selectedNameLabel, sel);
  }
  // With an empty library these act on nothing, so they are HIDDEN rather than
  // left looking pressable. A control that visibly does nothing when tapped
  // teaches the user to distrust the whole screen.
  if (selectedActionsRow) {
    if (file) lv_obj_clear_flag(selectedActionsRow, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(selectedActionsRow, LV_OBJ_FLAG_HIDDEN);
  }
  if (selectedEditRow) {
    if (file) lv_obj_clear_flag(selectedEditRow, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(selectedEditRow, LV_OBJ_FLAG_HIDDEN);
  }

  for (int i = 0; i < AUDIO_FX_COUNT; i++)
    if (fxCards[i]) styleChoiceCard(fxCards[i], i == (int)audioPlaybackFx());
}

// ---- Panels ----

void buildHeaderPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);

  // BACK and the screen title now live in buildToolScreen()'s fixed top bar,
  // so this panel no longer carries its own. Keeping a second back control
  // here would also mean two things doing one job, in a screen whose whole
  // purpose was to remove accidental-exit paths.
  lv_obj_t *titleRow = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  makeLabel(titleRow, "STATE", COL_MUTED);

  stateChip = lv_obj_create(titleRow);
  lv_obj_remove_style_all(stateChip);
  lv_obj_set_size(stateChip, 92, 24);
  lv_obj_set_style_radius(stateChip, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(stateChip, LV_OPA_COVER, 0);
  lv_obj_clear_flag(stateChip, LV_OBJ_FLAG_SCROLLABLE);
  stateChipLabel = lv_label_create(stateChip);
  lv_obj_set_style_text_color(stateChipLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(stateChipLabel, &lv_font_montserrat_10, 0);
  lv_obj_center(stateChipLabel);

  lv_obj_t *meterRow = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  elapsedLabel = makeLabel(meterRow, "0:00", COL_CHARCOAL);
  lv_obj_t *micColumn = lv_obj_create(meterRow);
  lv_obj_remove_style_all(micColumn);
  lv_obj_set_size(micColumn, 200, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(micColumn, LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(micColumn, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *micCaption = makeLabel(micColumn, "MIC LEVEL", COL_MUTED);
  lv_obj_set_style_text_font(micCaption, &lv_font_montserrat_10, 0);
  micLevelBar = lv_bar_create(micColumn);
  lv_obj_set_size(micLevelBar, 200, 8);
  lv_bar_set_range(micLevelBar, 0, 100);
  lv_obj_set_style_bg_color(micLevelBar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
}

void buildRecorderPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "RECORDER", COL_MUTED);

  // These three are now REAL: they request an action from the Body and change
  // nothing locally. The displayed state changes only when the Body answers
  // with STATE RECORD -- so a refusal (record start while the speaker plays,
  // record play while recording) can never leave a false RECORDING/PLAYING on
  // screen. See LinkManager.h's RECORD protocol note.
  lv_obj_t *row = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  makeAudioButton(row, LV_SYMBOL_STOP " STOP", 90, COL_CHARCOAL, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO STOP");
    sendRecordCommand("STOP");
  }, nullptr);
  makeAudioButton(row, "REC", 90, COL_REC_RED, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO RECORD");
    sendRecordCommand("START");
  }, nullptr);
  makeAudioButton(row, LV_SYMBOL_PLAY " PLAY", 90, COL_GREEN, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO PLAY");
    sendRecordCommand("PLAY");
  }, nullptr);

  lv_obj_t *loopRow = makeRow(panel, LV_FLEX_ALIGN_CENTER);
  loopButton = makeAudioButton(loopRow, LV_SYMBOL_LOOP " LOOP", PANEL_INNER_W, COL_CHARCOAL, 0xFFFFFF,
                               [](lv_event_t *) {
                                 logNavTouch("AUDIO LOOP");
                                 setLoop(!audioLoopEnabled());
                                 refreshAll();
                               }, nullptr);
  loopButtonLabel = lv_obj_get_child(loopButton, 0);
}

// Drives the Body's EXISTING authoritative volume ladder -- the same value
// that already scales 'record play' and WAV playback. Not a display-side gain,
// and deliberately not a second volume system (see LinkManager.h).
//
// [-] and [+] send UP/DOWN and change nothing locally; the percentage shown is
// whatever the Body reports it actually applied, so hitting an end-stop simply
// shows the same value again rather than a number that drifted out of sync.
void buildVolumePanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "SPEAKER VOLUME", COL_MUTED);

  // Identical control to the one on STATUS -- same builder, same shared state.
  makeVolumeRow(panel, &audioVolumeSlider, &audioVolumeLabel);
}

void buildLibraryPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "AUDIO LIBRARY", COL_MUTED);

  lv_obj_t *tabs = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  static const char *tabNames[2] = {"SONGS", "RECORDINGS"};
  for (int i = 0; i < 2; i++) {
    lv_obj_t *tab = lv_obj_create(tabs);
    lv_obj_remove_style_all(tab);
    lv_obj_set_size(tab, 139, 44);
    lv_obj_set_style_radius(tab, 10, 0);
    lv_obj_clear_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(tab, LV_OBJ_FLAG_CLICKABLE);
    // TWO separate signals: styleChoiceCard() paints the PERSISTENT "this
    // category is active" state, applyPressFeedback() adds the MOMENTARY
    // "I felt that" while held. A tab must answer both questions at once.
    styleChoiceCard(tab, i == (int)audioSelectedCategory());
    applyPressFeedback(tab, COL_CREAM, 2);
    lv_obj_set_ext_click_area(tab, 3);
    lv_obj_t *label = lv_label_create(tab);
    lv_label_set_text(label, tabNames[i]);
    lv_obj_set_style_text_color(label, lv_color_hex(COL_CHARCOAL), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_center(label);
    categoryTabs[i] = tab;
    lv_obj_add_event_cb(tab, [](lv_event_t *e) {
      int index = (int)(intptr_t)lv_event_get_user_data(e);
      logNavTouch("AUDIO CATEGORY");
      setAudioCategory(index == 0 ? AudioCategory::SONGS : AudioCategory::RECORDINGS);
      rebuildLibraryList();
      refreshAll();
    }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }

  libraryList = lv_obj_create(panel);
  lv_obj_remove_style_all(libraryList);
  lv_obj_set_width(libraryList, lv_pct(100));
  lv_obj_set_height(libraryList, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(libraryList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(libraryList, 6, 0);
  lv_obj_clear_flag(libraryList, LV_OBJ_FLAG_SCROLLABLE);
  rebuildLibraryList();
}

void buildSelectedPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "SELECTED", COL_MUTED);
  selectedNameLabel = makeLabel(panel, "Nothing selected", COL_CHARCOAL);
  lv_obj_set_style_text_font(selectedNameLabel, &lv_font_montserrat_12, 0);
  lv_label_set_long_mode(selectedNameLabel, LV_LABEL_LONG_DOT);
  lv_obj_set_width(selectedNameLabel, lv_pct(100));

  lv_obj_t *row = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  // SONGS are real microSD files: PLAY preloads the clip into the Body's PSRAM
  // over P2 (first time only) and then asks the Body to play it. RECORDINGS
  // still drive the Body recorder exactly as before. The UI never claims
  // PLAYING on its own -- the Body confirms via STATE PLAYBACK.
  makeAudioButton(row, "PLAY", 90, COL_GREEN, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO SEL PLAY");
    if (audioSelectedCategory() != AudioCategory::SONGS) { sendRecordCommand("PLAY"); return; }
    const AudioFileEntry *file = audioSelectedFile();
    if (!file) return;
    if (songXferBusy()) return;                       // already loading; ignore repeat taps
    if (songIsLoaded(file->name)) Serial.print(F("AUDIO_PLAY\n"));  // cached in PSRAM -- instant
    else { songReloadRequired = false; startSongPreload(file->name); }  // explicit user action
  }, nullptr, BTN_H_SMALL);
  makeAudioButton(row, "STOP", 90, COL_CHARCOAL, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO SEL STOP");
    if (audioSelectedCategory() != AudioCategory::SONGS) { sendRecordCommand("STOP"); return; }
    Serial.print(F("AUDIO_STOP\n"));
  }, nullptr, BTN_H_SMALL);
  makeAudioButton(row, "LOOP", 90, COL_SUNFLOWER, COL_CHARCOAL, [](lv_event_t *) {
    logNavTouch("AUDIO SEL LOOP");
    setLoop(!audioLoopEnabled());
    refreshAll();
  }, nullptr, BTN_H_SMALL);

  lv_obj_t *editRow = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  selectedEditRow = editRow;
  makeAudioButton(editRow, "RENAME", 139, COL_CHARCOAL, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO RENAME");
    const AudioFileEntry *file = audioSelectedFile();
    if (!file) return;
    static char preview[AUDIO_NAME_MAX];
    snprintf(preview, sizeof(preview), "%s", file->name);
    char *dot = strrchr(preview, '.');
    if (dot) *dot = '\0';
    strncat(preview, "_v2", sizeof(preview) - strlen(preview) - 1);
    static char detail[80];
    snprintf(detail, sizeof(detail), "Rename to %s? (mock -- keyboard entry arrives with SD support)", preview);
    showConfirmOverlay("Rename file", detail, "RENAME", COL_SUNFLOWER, [](lv_event_t *) {
      renameSelectedFile(preview);
      closeConfirmOverlay();
      rebuildLibraryList();
      refreshAll();
    });
  }, nullptr, BTN_H_SMALL);
  makeAudioButton(editRow, "DELETE", 139, COL_REC_RED, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("AUDIO DELETE");
    const AudioFileEntry *file = audioSelectedFile();
    if (!file) return;
    static char detail[80];
    snprintf(detail, sizeof(detail), "Delete %s? This cannot be undone.", file->name);
    showConfirmOverlay("Delete file", detail, "DELETE", COL_REC_RED, [](lv_event_t *) {
      deleteSelectedFile();
      closeConfirmOverlay();
      rebuildLibraryList();
      refreshAll();
    });
  }, nullptr, BTN_H_SMALL);
}

void buildFxPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "PLAYBACK FX", COL_MUTED);
  // Scaffolding stays visible (it is next on the roadmap) but must not imply it
  // does something. Selecting a mode changes the highlight and nothing else --
  // no DSP exists anywhere in this project -- so the UI says so plainly.
  fxNotConnectedLabel = makeLabel(panel, "Not connected yet", COL_MUTED);
  lv_obj_set_style_text_font(fxNotConnectedLabel, &lv_font_montserrat_10, 0);
  for (int row = 0; row < 2; row++) {
    lv_obj_t *fxRow = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
    for (int col = 0; col < 3; col++) {
      int index = row * 3 + col;
      lv_obj_t *card = lv_obj_create(fxRow);
      lv_obj_remove_style_all(card);
      lv_obj_set_size(card, 90, 40);
      lv_obj_set_style_radius(card, 10, 0);
      lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
      // Same two-channel treatment as the tabs: persistent active mode via
      // styleChoiceCard(), momentary touch acknowledgement via press feedback.
      styleChoiceCard(card, index == (int)audioPlaybackFx());
      applyPressFeedback(card, COL_CREAM, 2);
      lv_obj_set_ext_click_area(card, 2);
      lv_obj_t *label = lv_label_create(card);
      lv_label_set_text(label, audioFxName((PlaybackFx)index));
      lv_obj_set_style_text_color(label, lv_color_hex(COL_CHARCOAL), 0);
      lv_obj_set_style_text_font(label, &lv_font_montserrat_10, 0);
      lv_obj_center(label);
      fxCards[index] = card;
      lv_obj_add_event_cb(card, [](lv_event_t *e) {
        logNavTouch("AUDIO FX");
        setPlaybackFx((PlaybackFx)(intptr_t)lv_event_get_user_data(e));
        refreshAll();
      }, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
  }
}

void buildDiagnosticsPanel(lv_obj_t *content) {
  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "AUDIO DIAGNOSTICS", COL_MUTED);
  // REAL values, not mocks -- these four already have honest sources, and the
  // project's rule is never to display a false READY. Sample rate is a fixed
  // architectural fact of the shared I2S bus.
  struct DiagRow {
    const char *name;
    bool ready;
  };
  const DiagRow rows[] = {
      {"MIC", isBodyMicReady()},
      {"SPEAKER", isBodySpeakerReady()},
      {"SD", isSDReady()},
      {"BODY LINK", isBodyLinked()},
  };
  for (const DiagRow &entry : rows) {
    lv_obj_t *row = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
    lv_obj_t *name = makeLabel(row, entry.name, COL_CHARCOAL);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_12, 0);
    lv_obj_t *value = makeLabel(row, entry.ready ? "READY" : "--", entry.ready ? COL_GREEN : COL_MUTED);
    lv_obj_set_style_text_font(value, &lv_font_montserrat_12, 0);
  }
  lv_obj_t *rateRow = makeRow(panel, LV_FLEX_ALIGN_SPACE_BETWEEN);
  lv_obj_t *rateName = makeLabel(rateRow, "SAMPLE RATE", COL_CHARCOAL);
  lv_obj_set_style_text_font(rateName, &lv_font_montserrat_12, 0);
  lv_obj_t *rateValue = makeLabel(rateRow, "16 kHz", COL_MUTED);
  lv_obj_set_style_text_font(rateValue, &lv_font_montserrat_12, 0);
}

// Drives the elapsed timer. Only touches widgets while the Audio screen is the
// loaded screen, so it costs nothing on HOME/STATUS/DIAG.
// Maps the Body's wire word to our enum. Unknown words deliberately fall to
// READY rather than guessing -- but audioTransportKnown() stays false until a
// real value arrives, so the UI can tell "not told yet" from "genuinely ready".
AudioTransport transportFromBody(const char *name) {
  if (strcmp(name, "RECORDING") == 0) return AudioTransport::RECORDING;
  if (strcmp(name, "PLAYING") == 0) return AudioTransport::PLAYING;
  if (strcmp(name, "STOPPED") == 0) return AudioTransport::STOPPED;
  return AudioTransport::READY;
}

void audioTick(lv_timer_t *) {
  if (!audioScreen || lv_screen_active() != audioScreen) return;

  // Pull the Body's authoritative recorder state every tick. This is what
  // makes the screen correct regardless of WHO acted -- a touchscreen tap, a
  // 'record start' typed at the Body's console, or the recorder auto-stopping
  // at its 30s ceiling all arrive the same way. No local timer, no assumption
  // that a tap succeeded.
  if (bodyRecordStateKnown()) {
    applyBodyTransport(transportFromBody(bodyRecordState()), bodyRecordSeconds());
  }
  if (consumeRecordRefused()) {
    // One-shot notice. The true state arrives separately, so this only tells
    // the user their tap was declined -- it never decides what the recorder is.
    Serial.println(F("[AUDIO] Body refused the last recorder command"));
  }
  refreshAll();
}
}  // namespace audioui

// ---------------------------------------------------------------------------
// DIAG -> DEBUG HISTORY. Answers "what meaningful thing went wrong recently?"
// on the device, without a serial cable. Deliberately NOT a console mirror.
//
// The list is rebuilt from the ring on open / on change rather than keeping a
// permanent LVGL object per slot: 32 live label objects would sit in the heap
// forever for a screen that is usually closed, and contiguous heap is this
// board's binding resource.
lv_obj_t *debugListPanel = nullptr;
lv_obj_t *debugEmptyLabel = nullptr;

void rebuildDebugList() {
  if (!debugListPanel) return;
  lv_obj_clean(debugListPanel);
  debugEmptyLabel = nullptr;
  int n = debugHistoryCount();
  if (n == 0) {
    debugEmptyLabel = makeLabel(debugListPanel, "No events recorded.", COL_MUTED);
    makeLabel(debugListPanel, "Problems appear here as they happen.", COL_MUTED);
    return;
  }
  for (int i = 0; i < n; i++) {          // index 0 = newest
    const DebugEntry *e = debugHistoryItem(i);
    if (!e) break;
    static char row[80];
    snprintf(row, sizeof(row), "%02u:%02u  %-7s %-5s %s",
             (unsigned)(e->uptimeSec / 60), (unsigned)(e->uptimeSec % 60),
             debugSourceName(e->source), debugSeverityName(e->severity), e->msg);
    uint32_t col = e->severity == DbgSeverity::Error ? 0xE5534B
                 : e->severity == DbgSeverity::Warn  ? COL_SUNFLOWER : COL_MUTED;
    lv_obj_t *lbl = makeLabel(debugListPanel, row, col);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_10, 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl, lv_pct(100));
  }
}

// Single entry point for history: append, and live-refresh only if the user is
// currently looking at the screen.
void noteDebugEvent(DbgSource src, DbgSeverity sev, const char *msg) {
  debugLog(src, sev, (uint32_t)(millis() / 1000), msg);
  if (debugScreen && lv_screen_active() == debugScreen) rebuildDebugList();
}

void buildDebugScreen() {
  lv_obj_t *content = nullptr;
  // Focused tool shell -- no root HOME/STATUS/DIAG hitboxes inside.
  debugScreen = buildToolScreen("DEBUG HISTORY", [](lv_event_t *) {
    logNavTouch("DEBUG BACK");
    showDiagScreen();
  }, &content);

  lv_obj_t *panel = makePanel(content);
  makeLabel(panel, "RECENT EVENTS", COL_MUTED);
  debugListPanel = panel;
  rebuildDebugList();

  lv_obj_t *row = audioui::makeRow(content, LV_FLEX_ALIGN_SPACE_BETWEEN);
  audioui::makeAudioButton(row, "CLEAR HISTORY", 200, COL_CHARCOAL, 0xFFFFFF, [](lv_event_t *) {
    logNavTouch("DEBUG CLEAR");
    debugHistoryClear();      // static ring only -- nothing persistent to delete
    rebuildDebugList();
  }, nullptr, audioui::BTN_H_SMALL);
}

void showDebugScreen() {
  Serial.println(F("[SCREEN] DEBUG HISTORY"));
  stopAnimations();           // same discipline as STATUS/DIAG/AUDIO
  rebuildDebugList();         // reflect anything logged while the screen was closed
  lv_screen_load(debugScreen);
}

void buildAudioScreen() {
  lv_obj_t *content = nullptr;
  // FOCUSED TOOL SHELL, not the root stage shell. buildStageScreen() would
  // install the three invisible nav hitboxes across the top of this screen,
  // where a stray tap during a recording jumped straight to HOME. This shell
  // never creates them at all -- see buildToolScreen()'s comment.
  audioScreen = buildToolScreen("AUDIO / RECORDER", [](lv_event_t *) {
    logNavTouch("AUDIO BACK");
    showDiagScreen();
  }, &content);
  refreshLibrary();
  audioui::buildHeaderPanel(content);
  audioui::buildRecorderPanel(content);
  audioui::buildVolumePanel(content);
  audioui::buildLibraryPanel(content);
  audioui::buildSelectedPanel(content);
  audioui::buildFxPanel(content);
  audioui::buildDiagnosticsPanel(content);
  audioui::refreshAll();
  // No addNavSelectionOverlay() here: that patches the banner's underglow
  // bars, and this screen has no banner. DIAG remains conceptually the parent
  // (BACK returns there); it simply is not drawn while the tool is open.
  lv_timer_create(audioui::audioTick, 250, nullptr);
}

void showAudioScreen() {
  Serial.println(F("[SCREEN] AUDIO"));
  stopAnimations();  // same discipline as STATUS/DIAG -- no invisible SD frame activity behind other screens
  audioui::closeConfirmOverlay();
  audioui::refreshAll();
  sendRecordCommand("STATUS");  // refresh from real Body state on open, exactly as showStatusScreen() does with GET_STATUS
  sendLinkGetStatus();          // carries SPEAKER_VOLUME too, so the volume readout is real on open
  lv_screen_load(audioScreen);
}

void buildDiagScreen() {
  lv_obj_t *content = nullptr;
  diagScreen = buildStageScreen(&content);

  lv_obj_t *display = makePanel(content);
  makeLabel(display, "Display", COL_CHARCOAL);
  makeLabel(display, "BACKGROUND", COL_MUTED);
  // FOUR modes now, laid out 2x2 rather than squeezed into one row: at 320px
  // wide, four side-by-side cards would be ~70px each, below a comfortable
  // target on a resistive panel. Two rows of two keeps each card the same
  // 139px width already validated for the Audio screen's category tabs.
  //
  // Hand-built rather than routed through makeCardChoiceRow(), which is
  // hard-wired to exactly three cards and is still used elsewhere -- widening
  // it would have touched a path this task must not disturb. Selection state
  // reuses styleChoiceCard() and press feedback reuses applyPressFeedback(),
  // so the visual language is identical to every other choice control.
  static const char *themeTitles[THEME_COUNT] = {"Dark", "Party"};
  static const char *themeCaptions[THEME_COUNT] = {"Easy on the eyes.", "Festival glow."};
  for (int row = 0; row < 1; row++) {
    lv_obj_t *themeRow = lv_obj_create(display);
    lv_obj_remove_style_all(themeRow);
    lv_obj_set_width(themeRow, lv_pct(100));
    lv_obj_set_height(themeRow, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(themeRow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(themeRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(themeRow, LV_OBJ_FLAG_SCROLLABLE);
    for (int col = 0; col < 2; col++) {
      int index = row * 2 + col;
      lv_obj_t *card = lv_obj_create(themeRow);
      lv_obj_remove_style_all(card);
      lv_obj_set_size(card, 139, 46);
      lv_obj_set_style_radius(card, 10, 0);
      lv_obj_set_style_pad_all(card, 6, 0);
      lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
      lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
      styleChoiceCard(card, index == currentThemeMode);   // PERSISTENT selection
      applyPressFeedback(card, COL_CREAM, 2);             // MOMENTARY touch feedback
      lv_obj_set_ext_click_area(card, 3);
      lv_obj_t *t = makeLabel(card, themeTitles[index], COL_CHARCOAL);
      lv_obj_set_style_text_font(t, &lv_font_montserrat_12, 0);
      lv_obj_t *c = makeLabel(card, themeCaptions[index], COL_MUTED);
      lv_obj_set_style_text_font(c, &lv_font_montserrat_10, 0);
      themeCards[index] = card;
      lv_obj_add_event_cb(card, [](lv_event_t *e) {
        logNavTouch("DIAG THEME");
        applyTheme((int)(intptr_t)lv_event_get_user_data(e));  // applyTheme owns all selection styling
      }, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
  }

  // --- Display Brightness: live backlight PWM control (10-100%), styled
  // like the existing slider rows; the page already scrolls, so it sits
  // beneath the background picker at full readable size. ---
  makeLabel(display, "DISPLAY BRIGHTNESS", COL_MUTED);
  lv_obj_t *row = lv_obj_create(display);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(row, "Display Brightness", COL_CHARCOAL);
  int defaultPct = (BRIGHTNESS_DEFAULT_DUTY * 100 + 127) / 255;  // 200/255 -> 78%
  brightnessValueLabel = makeLabel(row, "", COL_MUTED);
  lv_label_set_text_fmt(brightnessValueLabel, "%d%%", defaultPct);

  lv_obj_t *slider = lv_slider_create(display);
  lv_obj_set_width(slider, lv_pct(96));
  lv_obj_set_height(slider, 10);  // slightly taller than the mock rows: this one is really dragged
  lv_slider_set_range(slider, 10, 100);
  lv_slider_set_value(slider, defaultPct, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slider, lv_color_hex(COL_ORANGE), LV_PART_KNOB);
  lv_obj_set_ext_click_area(slider, 8);  // resistive-finger forgiveness
  lv_obj_add_event_cb(slider, [](lv_event_t *e) {  // live while dragging, no log spam
    applyBrightnessPercent(lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e))), false);
  }, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slider, [](lv_event_t *e) {  // one serial line per settled value
    applyBrightnessPercent(lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_target(e))), true);
  }, LV_EVENT_RELEASED, nullptr);

  // --- AUDIO / RECORDER entry, placed AFTER the complete Display section. ---
  // Deliberately below the fold: DIAG opens exactly as it always did, and the
  // user scrolls past the untouched Display controls to reach it. The Display
  // section was NOT shrunk to bring this into view -- the scroll is intended.
  // Uses makeNavCard() (not makePanel) so it reads as raised and tappable
  // rather than as another flat informational panel.
  makeNavCard(content, "AUDIO / RECORDER", "Record, library, playback FX.", [](lv_event_t *) {
    logNavTouch("DIAG AUDIO");
    showAudioScreen();
  });
  makeNavCard(content, "DEBUG HISTORY", "Recent warnings and errors.", [](lv_event_t *) {
    logNavTouch("DIAG DEBUG");
    showDebugScreen();
  });

  addNavSelectionOverlay(diagScreen, 2);  // DIAG active
}

void showHomeScreen() {
  Serial.println(F("[SCREEN] HOME"));
  lv_screen_load(homeScreen);
  if (stagePowerOnDone) {  // resume the appropriate state on return to Home
    if (manualAnimHold) {  // a manually-chosen animation survives navigation
      switch (currentAnimState) {
        case SunnyAnimState::HEADBANG: startHeadbangAnimation(); break;
        case SunnyAnimState::GYRATE: startGyrateAnimation(); break;
        case SunnyAnimState::RAGE: startRageAnimation(); break;
        case SunnyAnimState::RAILRIDER: startRailRiderAnimation(); break;
        default: startIdleAnimation(); break;
      }
    } else {  // idle/auto states restart from plain Idle + a fresh 30s count (reference active-gate)
      startIdleAnimation();
    }
  }
}

void showStatusScreen() {
  Serial.println(F("[SCREEN] STATUS"));
  stopAnimations();  // no invisible SD frame activity behind other screens
  lv_screen_load(statusScreen);
  sendLinkGetStatus();  // refresh Body Lights (and other future fields) from real body state on open
}

void showDiagScreen() {
  Serial.println(F("[SCREEN] DIAG"));
  stopAnimations();
  lv_screen_load(diagScreen);
}

// ---- Real, event-driven loading sequence (2026-08 boot-architecture
// redesign) ----
// Visual chrome (black bg, logo, major-label position, progress bar
// position/size/colors) is UNCHANGED from the originally-approved 60s
// placeholder -- only the DRIVING MECHANISM changed: stages now advance
// on the Body's real hardware-readiness STATE pushes (isBodyLedsReady()/
// isBodyMicReady()/isBodyMotorReady()/isBodyBootComplete(), see
// LinkManager.h) instead of a fixed local timer. A new small secondary
// label (below the bar) shows a truthful one-line technical detail for
// the current stage.
//
// Real event clustering (see the body's BootSequence.cpp): LEDS_READY
// and SPEAKER_READY arrive together (both resolve during the body's
// always-fast synchronous init, before its first loop() tick); MOTOR_
// READY and BOOT_COMPLETE also arrive together (both resolve at the end
// of the short motor bring-up check). Only 3 genuinely distinct real
// moments exist after the initial "waiting for Body" state -- this stage
// table reflects that honestly (SPEAKER folded into the LEDs stage's
// secondary text) rather than inventing extra stages nothing real drives.
// A MIN_STAGE_DWELL_MS floor keeps each stage legible even when the
// underlying event fires faster than a human can read (the CLAIM stays
// true for the whole dwell -- this is a presentation floor, not stalling
// on an unfinished check).
enum class LoadingStage : uint8_t { WAITING_FOR_BODY, LEDS, MIC, MOTOR, COMPLETE };
struct LoadingStageInfo {
  const char *majorText;
  const char *secondaryText;
  int progressPct;
};
// Secondary text kept short (~15-21 chars each) on purpose -- see
// loadingSecondaryLabel's own comment in showLoadingScreen() for the
// actual measured screen-width constraint this must fit inside. Full
// engineering detail (GPIO pins, I2S config, etc.) belongs in DIAG, not
// here -- Loading stays glanceable.
constexpr LoadingStageInfo LOADING_STAGES[] = {
    {"Booting.....", "Waiting for Body link", 5},
    {"Waking the Petals...", "LEDs + audio ready", 30},
    {"Opening Sunny's Ears...", "Mic signal detected", 55},
    {"Stretching the Stem...", "Motor check passed", 85},
    {"Complete", "All systems ready", 100},
};

constexpr uint32_t LOADING_STAGE_MIN_DWELL_MS = 400;  // legibility floor, not a fake wait -- see comment above
// Degraded-mode fallback: if the Body never reaches BOOT_COMPLETE within
// this window (P2 disconnected, standalone mode, or a genuinely slow
// boot), stop waiting and continue into Home anyway -- Loading must never
// hang forever on a link that may not exist (see the permanent
// standalone-mode design rule). Generous relative to the NEW short body
// boot (~1-2s total when linked), but nowhere near the old 60s.
constexpr uint32_t LOADING_LINK_TIMEOUT_MS = 10000;

lv_obj_t *loadingScreen = nullptr;
lv_obj_t *loadingLabel = nullptr;
lv_obj_t *loadingSecondaryLabel = nullptr;
lv_obj_t *loadingBar = nullptr;
uint32_t bootStartMs = 0;
LoadingStage loadingStage = LoadingStage::WAITING_FOR_BODY;
uint32_t loadingStageEnteredMs = 0;
bool loadingDegraded = false;

void enterLoadingStage(LoadingStage stage, uint32_t now) {
  loadingStage = stage;
  loadingStageEnteredMs = now;
  const LoadingStageInfo &info = LOADING_STAGES[(int)stage];
  lv_label_set_text(loadingLabel, info.majorText);
  lv_obj_align(loadingLabel, LV_ALIGN_TOP_MID, 0, 166);
  lv_label_set_text(loadingSecondaryLabel, info.secondaryText);
  lv_obj_align(loadingSecondaryLabel, LV_ALIGN_TOP_MID, 0, 212);
  lv_bar_set_value(loadingBar, info.progressPct, LV_ANIM_ON);
  Serial.printf("[BOOT] %s -- %s\n", info.majorText, info.secondaryText);
}

void bootTimerCallback(lv_timer_t *timer) {
  uint32_t now = millis();
  uint32_t elapsed = now - bootStartMs;
  uint32_t dwell = now - loadingStageEnteredMs;

  if (loadingStage != LoadingStage::COMPLETE && dwell >= LOADING_STAGE_MIN_DWELL_MS) {
    switch (loadingStage) {
      case LoadingStage::WAITING_FOR_BODY:
        if (bodyLedsReadyKnown() && isBodyLedsReady()) enterLoadingStage(LoadingStage::LEDS, now);
        break;
      case LoadingStage::LEDS:
        if (bodyMicReadyKnown() && isBodyMicReady()) enterLoadingStage(LoadingStage::MIC, now);
        break;
      case LoadingStage::MIC:
        if (bodyMotorReadyKnown() && isBodyMotorReady()) enterLoadingStage(LoadingStage::MOTOR, now);
        break;
      case LoadingStage::MOTOR:
        if (bodyBootCompleteKnown() && isBodyBootComplete()) enterLoadingStage(LoadingStage::COMPLETE, now);
        break;
      default: break;
    }
  }

  // Degraded/timeout fallback -- see LOADING_LINK_TIMEOUT_MS's comment.
  // Fires at most once; Loading then finishes shortly after regardless of
  // real Body state, so the display never hangs waiting for a link that
  // may not exist.
  if (!loadingDegraded && loadingStage != LoadingStage::COMPLETE && elapsed >= LOADING_LINK_TIMEOUT_MS) {
    loadingDegraded = true;
    lv_label_set_text(loadingLabel, "Body Offline");
    lv_obj_align(loadingLabel, LV_ALIGN_TOP_MID, 0, 166);
    lv_label_set_text(loadingSecondaryLabel, "Standalone mode");
    lv_obj_align(loadingSecondaryLabel, LV_ALIGN_TOP_MID, 0, 212);
    lv_bar_set_value(loadingBar, 100, LV_ANIM_ON);
    Serial.println(F("[BOOT] Body did not reach BOOT_COMPLETE in time -- continuing in standalone mode"));
  }

  bool genuinelyDone = (loadingStage == LoadingStage::COMPLETE && dwell >= LOADING_STAGE_MIN_DWELL_MS);
  bool degradedDone = (loadingDegraded && (now - loadingStageEnteredMs) >= 1500);
  if (!genuinelyDone && !degradedDone) return;

  lv_timer_delete(timer);
  Serial.println(F("[BOOT] loading complete -- handing off to HOME"));
  bool staged = prepareStagePowerOn();  // dark first frame ready BEFORE Home is visible
  showHomeScreen();
  lv_obj_delete(loadingScreen);
  loadingScreen = nullptr;
  loadingLabel = nullptr;
  loadingSecondaryLabel = nullptr;
  loadingBar = nullptr;
  if (staged) {
    beginStagePowerOn();
  } else {  // safe fallback: full-lit header, no animation
    ensureAnimationBuffers();
    stagePowerOnDone = true;
    Serial.println(F("[STAGE] power-on complete"));
    startIdleAnimation();
  }
}

void showLoadingScreen() {
  loadingScreen = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(loadingScreen, lv_color_hex(0x000000), 0);  // dark-mode loading (user-approved): black bg, white text
  lv_obj_set_style_bg_opa(loadingScreen, LV_OPA_COVER, 0);
  lv_obj_clear_flag(loadingScreen, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *logo = lv_image_create(loadingScreen);
  lv_image_set_src(logo, &sunny_loading_logo);
  lv_obj_set_pos(logo, 30, 24);  // 260x87, top-center -- the branding moment

  loadingLabel = lv_label_create(loadingScreen);
  lv_obj_set_style_text_color(loadingLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(loadingLabel, LV_ALIGN_TOP_MID, 0, 166);

  loadingSecondaryLabel = lv_label_create(loadingScreen);
  lv_obj_set_style_text_color(loadingSecondaryLabel, lv_color_hex(0x999999), 0);  // muted -- secondary detail, below the bar
  // Constrained to the SAME 240px safe content width the progress bar
  // below already uses (measured against this screen's own established
  // 320px-minus-40px-margins zone), with center alignment and wrap as a
  // safety net -- guarantees no left/right clipping regardless of exact
  // Montserrat-14 glyph widths, even though the shortened stage strings
  // (see LOADING_STAGES) are chosen to comfortably fit on one line.
  lv_obj_set_width(loadingSecondaryLabel, 240);
  lv_obj_set_style_text_align(loadingSecondaryLabel, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(loadingSecondaryLabel, LV_LABEL_LONG_WRAP);
  lv_obj_align(loadingSecondaryLabel, LV_ALIGN_TOP_MID, 0, 212);

  loadingBar = lv_bar_create(loadingScreen);
  lv_obj_set_size(loadingBar, 240, 10);
  lv_obj_set_pos(loadingBar, 40, 196);
  lv_bar_set_range(loadingBar, 0, 100);
  lv_bar_set_value(loadingBar, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(loadingBar, lv_color_hex(0x333333), LV_PART_MAIN);  // track readable on black
  lv_obj_set_style_bg_color(loadingBar, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);

  lv_screen_load(loadingScreen);
  Serial.println(F("[SCREEN] LOADING (real Body-event-driven boot sequence, logo showcase)"));
  bootStartMs = millis();
  loadingDegraded = false;
  enterLoadingStage(LoadingStage::WAITING_FOR_BODY, bootStartMs);
  lv_timer_create(bootTimerCallback, 100, nullptr);
}
}  // namespace

// Sunny UI controller -- V1.2.2 (touch calibration + LVGL navigation
// foundation). See docs/DISPLAY_HARDWARE.md for the full architecture.
// This file initializes the subsystems and services them every loop()
// tick; it contains no screen-building or hardware-driver logic itself
// (see DisplayManager.cpp/TouchManager.cpp/Screens.cpp/CalibrationManager.cpp).
//
// STANDALONE-ONLY as of Phase 1: this board must run on its own USB-C
// power/programming connection. Do not wire any Sunny body-controller
// (ESP32-S3) UART/power/ground to this board yet -- see
// docs/DISPLAY_HARDWARE.md's "Standalone-first safety rule".

// ---------------------------------------------------------------------------
// OTA MODE transition. Releases the animation buffers BEFORE the radio comes
// up, so Sunny never has to hold full animation memory and the Wi-Fi stack at
// the same time. Ownership matters here: the core-0 prefetch task and LVGL
// both reference these buffers, so both must be quiesced before free().
#if SUNNY_ENABLE_OTA
bool releaseAnimationBuffers() {
  heapMark("OTA: before stopping animations");
  // 1. no further frames can be scheduled, and the auto-cycle stops nagging
  manualAnimHold = true;
  autoPhase = AutoPhase::SWAY;
  // stopAnimations() deletes animTimer, clears transforms and repoints the
  // sprite at the FLASH-resident idle sprite -- so hbFrameDsc/hbBufDisplay is
  // no longer referenced by LVGL at all.
  stopAnimations();
  lv_refr_now(nullptr);  // flush any pending redraw that still reads the old buffer
  heapMark("OTA: animations stopped");

  // 2. quiesce the core-0 SD prefetch task. Bumping the generation invalidates
  // any in-flight result; then wait for the task to finish whatever read it is
  // already inside before deleting it. Deleting a task mid-SD-read would leak
  // the FAT lock and corrupt the card.
  prefetchGen++;
  uint32_t t0 = millis();
  while (!prefetchReady && (millis() - t0) < 3000) delay(5);
  if (!prefetchReady) { Serial.println(F("[OTA] ABORT: prefetch task did not quiesce")); return false; }
  if (sdPrefetchTaskHandle) { vTaskDelete(sdPrefetchTaskHandle); sdPrefetchTaskHandle = nullptr; }

  // 3. nothing can reach them now
  if (hbBufDisplay) { free(hbBufDisplay); hbBufDisplay = nullptr; }
  heapMark("OTA: display buffer released");
  if (hbBufPrefetch) { free(hbBufPrefetch); hbBufPrefetch = nullptr; hbPrefetchCap = 0; }
  heapMark("OTA: prefetch buffer released");
  return true;
}

void enterOtaMode() {
  if (otaModeActive) { Serial.println(F("[OTA] already active")); return; }
  Serial.println(F("[OTA] entering OTA MODE -- animations will stop"));
  if (!releaseAnimationBuffers()) {
    Serial.println(F("[OTA] could not release animation memory -- staying in NORMAL MODE"));
    return;
  }
  otaModeActive = true;
  heapMark("OTA: before WiFi init");
  WiFi.persistent(false);   // never copy credentials into NVS flash
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(SUNNY_OTA_HOSTNAME);
  WiFi.setAutoReconnect(true);
  heapMark("OTA: after WiFi.mode");
  WiFi.begin(SUNNY_WIFI_SSID, SUNNY_WIFI_PASSWORD);  // non-blocking
  wifiNextAttemptMs = millis() + 15000;
  heapMark("OTA: after WiFi.begin");
  Serial.println(F("[OTA] Wi-Fi starting; waiting for association"));
}

// Cancel path. Restoring buffers in place is possible but fragile; a controlled
// restart back into NORMAL MODE is simpler and provably returns the validated
// 52,224 / 45,044 configuration. Reliability over cleverness.
void exitOtaMode() {
  Serial.println(F("[OTA] leaving OTA MODE -- controlled restart into NORMAL MODE"));
  Serial.flush();
  delay(120);
  esp_restart();
}
#endif

// Brief, non-modal notice. ONE transient label on the active screen, removed by
// a one-shot timer -- deliberately not a modal/overlay framework. It exists so a
// rejected action is visible the moment it happens, without the user having to
// open Debug History.
lv_obj_t *noticeLabel = nullptr;
lv_timer_t *noticeTimer = nullptr;

void clearTransientNotice() {
  if (noticeLabel) { lv_obj_delete(noticeLabel); noticeLabel = nullptr; }
  if (noticeTimer) { lv_timer_delete(noticeTimer); noticeTimer = nullptr; }
}

void showTransientNotice(const char *msg) {
  lv_obj_t *scr = lv_screen_active();
  if (!scr || !msg) return;
  clearTransientNotice();
  noticeLabel = lv_label_create(scr);
  lv_label_set_text(noticeLabel, msg);
  lv_obj_set_style_text_font(noticeLabel, &lv_font_montserrat_10, 0);
  lv_obj_set_style_text_color(noticeLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_color(noticeLabel, lv_color_hex(0xE5534B), 0);
  lv_obj_set_style_bg_opa(noticeLabel, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(noticeLabel, 4, 0);
  lv_obj_set_style_radius(noticeLabel, 4, 0);
  lv_obj_clear_flag(noticeLabel, LV_OBJ_FLAG_CLICKABLE);  // never steal a tap
  lv_obj_align(noticeLabel, LV_ALIGN_TOP_MID, 0, 2);
  lv_obj_move_foreground(noticeLabel);
  noticeTimer = lv_timer_create([](lv_timer_t *) { clearTransientNotice(); }, 3000, nullptr);
  lv_timer_set_repeat_count(noticeTimer, 1);
}

// Body ERR replies land here: the user is told immediately AND the event is
// kept in Debug History. Both, deliberately -- Debug History must never be the
// only way to discover that an action failed.
void linkErrorSink(const char *friendly, DbgSeverity sev) {
  noteDebugEvent(DbgSource::Body, sev, friendly);
  showTransientNotice(friendly);   // brief, non-modal
}

void setup() {
  Serial.setRxBufferSize(8192);  // absorb SD write stalls during SFX serial file transfers
  Serial.begin(115200);
  uint32_t waitStart = millis();
  while (!Serial && (millis() - waitStart) < 3000) delay(10);
  delay(300);

  Serial.println(F("[SYSTEM] Sunny UI controller starting (Phase 1 -- display/touch bring-up)"));
  Serial.println(F("[SYSTEM] STANDALONE MODE -- no connection to the Sunny body ESP32-S3 controller"));

  if (!initDisplayManager()) {
    Serial.println(F("[SYSTEM] FATAL: display init failed, halting"));
    while (true) delay(1000);
  }
  setBacklightBrightness(200);  // explicit -- backlight defaults OFF at power-on, see Config.h

  initTouchManager();

  // V1.2.3 SD bring-up on the freed hardware VSPI (user-approved SPI
  // reallocation -- see LGFXDevice.h / SDManager.h). Display and touch
  // must be up first so an SD failure can never take the UI down with it.
  Serial.printf("[SYSTEM] free heap before SD: %u bytes\n", (unsigned)esp_get_free_heap_size());
  if (initSDManager()) {
    runSDValidation();
  }
  Serial.printf("[SYSTEM] free heap after SD: %u bytes\n", (unsigned)esp_get_free_heap_size());
  heapMark("after SD");

  // Wi-Fi claims its long-lived heap HERE -- after the SD/FAT driver has taken
  // its working memory, but BEFORE the stage buffer and the LVGL screens, and
  // well before ensureAnimationBuffers() sizes the prefetch buffer from
  // heap_caps_get_largest_free_block(). That existing dynamic sizing is what
  // absorbs the Wi-Fi stack: nothing is hardcoded smaller.
  beginSunnyNetwork();

  // Claim the stage frame buffer AFTER the SD/FAT driver has taken its
  // working memory (claiming first starves esp_vfs_fat_register) but
  // BEFORE screen construction fragments the large DRAM region. Freed at
  // power-on completion; the region then hosts the animation buffers.
  stageBuf = static_cast<uint8_t *>(malloc(STAGE_BUF_SIZE));
  Serial.printf("[STAGE] frame buffer %s (heap %lu, largest %u)\n", stageBuf ? "allocated" : "ALLOCATION FAILED",
                (unsigned long)esp_get_free_heap_size(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

  // V1.2.2: touch is now calibrated with physically-measured constants
  // (see TouchManager.cpp) -- boot into the normal touch-validation
  // screen. showScreen(CALIBRATION) remains available as a diagnostic/
  // manual mode for future recalibration; showScreen(BRING_UP_TAP_TEST)
  // remains available for reference/regression (see Screens.h). Neither
  // is the default here.
#if TOUCH_VALIDATION_BOOT
  showScreen(SunnyUIScreen::TOUCH_VALIDATION);  // explicit dev boot mode -- see flag at top of file
#else
  // TEMPORARY V1.2.3 build -- see block at top of file. Startup flow:
  // LOADING (60s approved boot sequence, logo showcase) -> HOME.
  // Must precede buildAudioScreen(), which calls refreshLibrary() during
  // construction -- registering afterwards would leave the first scan empty.
  setLinkErrorSink(linkErrorSink);  // Body ERR -> banner + Debug History
  setAudioLibraryProvider(scanSdAudioLibrary);
  buildHomeScreen();
  buildStatusScreen();
  buildDiagScreen();
  buildAudioScreen();  // DIAG sub-screen; built once here like the others
  buildDebugScreen();  // DIAG sub-screen; same pattern
  // Screens allocate from the system heap (LV_STDLIB_CLIB, see lv_conf.h), and
  // the animation prefetch buffer is sized from whatever is left -- so the
  // post-construction figure is the one that actually predicts animation
  // quality. Kept permanent and concise, matching the [STAGE] line above.
  heapMark("after 4 LVGL screens");
  Serial.printf("[SCREENS] built 4; heap %lu, largest %u\n", (unsigned long)esp_get_free_heap_size(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  jitReset();                // jitMin[] must start at UINT32_MAX, not the zero-init default
  randomSeed(esp_random());  // headbang reps (5-10) + auto-cycle loop counts (2-10)
  applyTheme(THEME_DARK);    // DARK is the default boot theme (user-approved); Home's first frame is already dark
  lv_timer_create(autoCycleTick, 500, nullptr);  // approved idle auto-cycle inactivity watcher
  // Renders the ONE Body-confirmed volume into whichever volume controls exist.
  // Global (not per-screen) so STATUS and Audio are already correct the moment
  // either is opened, and so a 'speaker +' typed at the Body's console moves
  // both sliders exactly like a touchscreen drag would.
  lv_timer_create([](lv_timer_t *) { syncVolumeControls(); }, 300, nullptr);
  showLoadingScreen();
#endif

  printDisplayManagerStatus();
  printTouchManagerStatus();

  // Body-controller link: starts a second, independent UART -- never
  // gates or blocks any UI/animation code above. If nothing is physically
  // connected, isBodyLinked() simply stays false forever (fully-supported
  // standalone mode) -- see showLoadingScreen()'s degraded-mode fallback.
  initLinkManager();
}

void loop() {
  unsigned long now = millis();
  {  // link lost/restored EDGES only -- never the PING/PONG traffic itself
    static bool wasLinked = false, everChecked = false;
    bool nowLinked = isBodyLinked();
    if (!everChecked) { everChecked = true; wasLinked = nowLinked; }
    else if (nowLinked != wasLinked) {
      wasLinked = nowLinked;
      noteDebugEvent(DbgSource::Link, nowLinked ? DbgSeverity::Info : DbgSeverity::Warn,
                     nowLinked ? "Body link restored" : "Body link lost");
    }
  }
  updateSongXfer(now);
  updateSunnyNetwork(now);  // Wi-Fi retry + ArduinoOTA.handle(); outside animTick/LVGL render
  updateDisplayManager(now);
  updateActiveScreen();
  updateLinkManager(now);
  syncBodyLightsToggle();  // cheap no-op when unchanged; only touches LVGL state on a real confirmed change
  syncLedModeGrid();       // same principle for the 9-mode LED picker
  syncBodyBrightnessSlider();  // same principle for the brightness slider (skips while actively dragged)
  syncAudioToggles();          // Audio Reactive / Audio Motor + the derived AUDIO MODE ACTIVE indicator
  syncMicSensitivitySlider();  // same principle for the mic sensitivity slider (skips while actively dragged)
  syncMicLevel();              // real telemetry bar; shows OFFLINE if the link has timed out
  syncHardwareStatus();        // Status -> Hardware: real ESP32-S3/LEDs/Motor/Mic/Speaker readiness

  // Development serial services: SD file provisioning ("SFX PUT ...")
  // and remote animation triggers ("SFX ANIM ...") so playback can be
  // exercised and measured without physically tapping the panel.
  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() > 0 && !handleSongXferLine(line) && !handleSerialFileTransferLine(line)) {
      if (line.startsWith("SFX ANIM") && !stagePowerOnDone)
        Serial.println(F("[ANIM] not ready (loading/stage power-on still running)"));
      // dev triggers mirror the physical buttons exactly: exit any auto-cycle first
      else if (line == "SFX ANIM HEADBANG") { noteUserInteraction(); manualAnimHold = true; startHeadbangAnimation(); }
      else if (line == "SFX ANIM GYRATE") { noteUserInteraction(); manualAnimHold = true; startGyrateAnimation(); }
      else if (line == "SFX ANIM RAGE") { noteUserInteraction(); manualAnimHold = true; startRageAnimation(); }
      else if (line == "SFX ANIM RAILRIDER") { noteUserInteraction(); manualAnimHold = true; startRailRiderAnimation(); }
      else if (line == "SFX ANIM IDLE") { manualAnimHold = false; startIdleAnimation(); }
      else if (line == "SFX AUTO" && stagePowerOnDone) {  // dev shortcut: skip the 30s wait, engage the auto-cycle now
        manualAnimHold = false;
        if (currentAnimState != SunnyAnimState::IDLE) startIdleAnimation();
        swayStartMs = millis() - AUTO_IDLE_SWAY_MS - 1;
        Serial.println(F("[AUTO] dev fast-forward: sway timer expired"));
      }
#if SUNNY_ENABLE_OTA
      else if (line == "SFX OTA") enterOtaMode();
      else if (line == "SFX OTA EXIT") exitOtaMode();
#endif
      else if (line.startsWith("SFX SONG LOAD ")) startSongPreload(line.substring(14).c_str());
      else if (line == "SFX SONG PLAY") Serial.print(F("AUDIO_PLAY\n"));
      else if (line == "SFX SONG STOP") Serial.print(F("AUDIO_STOP\n"));
      else if (line == "SFX SONG STATUS")
        Serial.printf("[SONG] state=%d loaded=\"%s\" %d%%\n", (int)songXferState, songLoadedName, songProgressPercent());
      else if (line == "SFX JITTER") jitReport();
      else if (line == "SFX JRESET") { jitReset(); statRendered = statSkipped = statRenderSumMs = statRenderMaxMs = statSyncFallback = 0; animHeapMin = 0xFFFFFFFF; Serial.println(F("[JIT] reset")); }
      else if (line == "SFX HEAP") Serial.printf("[SYSTEM] free heap %lu largest %lu minEver %lu\n",
                                                 (unsigned long)esp_get_free_heap_size(),
                                                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                                                 (unsigned long)esp_get_minimum_free_heap_size());
      // PLANNED body-link dev triggers (V1.2.6, not yet wired) -- transport-only, no hardware manipulation
      else if (line == "SFX LINK PING") sendLinkPing();
      else if (line == "SFX LINK STATUS") sendLinkGetStatus();
      else if (line == "SFX LINK") Serial.printf("[LINK] linked=%d lastStatus=\"%s\"\n", isBodyLinked() ? 1 : 0, lastBodyStatus());
      else if (line.startsWith("SFX LS ")) {
        File d = SD.open(line.substring(7).c_str());
        if (!d) Serial.println(F("[SD] LS: no such dir"));
        else {
          for (File e = d.openNextFile(); e; e = d.openNextFile()) {
            Serial.printf("[SD] LS %s%s (%lu)\n", e.name(), e.isDirectory() ? "/" : "", (unsigned long)e.size());
            e.close();
          }
          d.close();
        }
      }
      else if (line.startsWith("SFX TEMPO ")) {
        clockPercent = line.substring(10).toInt();
        if (clockPercent < 50) clockPercent = 50;
        if (clockPercent > 120) clockPercent = 120;
        Serial.printf("[ANIM] clock tempo %d%%\n", clockPercent);
      }
      // PLANNED body link (V1.2.6, not yet wired -- see LinkManager.h): shares
      // this SAME Serial/UART0 stream (the physical P2 "Serial Port" connector
      // IS UART0, confirmed via the manufacturer schematic -- no second UART
      // exists for this). Tried last, after every "SFX ..." prefix, so a bare
      // "PING"/"PONG"/"STATUS ..." line from the body controller (or a human
      // testing by hand) is recognized without colliding with dev commands.
      else if (!handleLinkLine(line) && !linkQuiet())
        Serial.printf("[LINK] unrecognized line: %s\n", line.c_str());
    }
  }
  delay(5);  // LVGL's own recommendation: a small yield between timer_handler() calls
}
