#include <Arduino.h>
#include <lvgl.h>

#include "DisplayManager.h"
#include "SDManager.h"
#include "Screens.h"
#include "TouchManager.h"
#include "UIState.h"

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

extern const lv_image_dsc_t sunny_home_image;    // full approved Home, 320x240
extern const lv_image_dsc_t sunny_header_image;  // shared logo+stage/nav header, 320x120
                                                 // (rows 0..119 of the Home capture, Sunny's
                                                 // flower-top sliver background-filled -- the
                                                 // approved STATUS/DIAG pages show the stage
                                                 // without Sunny; see assets/reference/)

namespace {
// Sunny palette -- from the approved SunnyUI theme (src/theme/sunny.css).
constexpr uint32_t COL_CREAM = 0xFFF8E7;
constexpr uint32_t COL_PAPER = 0xFFFDF5;
constexpr uint32_t COL_CHARCOAL = 0x282828;
constexpr uint32_t COL_MUTED = 0x737373;
constexpr uint32_t COL_SUNFLOWER = 0xF6B92B;
constexpr uint32_t COL_ORANGE = 0xFF8A30;
constexpr uint32_t COL_GREEN = 0x63B857;

constexpr int HEADER_H = 120;  // shared header height; content region is y 120..240

lv_obj_t *homeScreen = nullptr;
lv_obj_t *statusScreen = nullptr;
lv_obj_t *diagScreen = nullptr;

void showHomeScreen();
void showStatusScreen();
void showDiagScreen();

// Last-processed touch point, for the [TOUCH] log lines only — read from
// LVGL's active indev, no TouchManager/calibration involvement.
void logNavTouch(const char *name) {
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

// FROZEN primary navigation geometry -- physically validated. Identical
// on every screen; do not tune per-screen.
void addNavHitboxes(lv_obj_t *screen) {
  makeInvisibleHitbox(screen, 106, 45, 37, 44, [](lv_event_t *) {
    logNavTouch("HOME");
    showHomeScreen();
  });
  makeInvisibleHitbox(screen, 143, 45, 35, 44, [](lv_event_t *) {
    logNavTouch("STATUS");
    showStatusScreen();
  });
  makeInvisibleHitbox(screen, 178, 45, 36, 44, [](lv_event_t *) {
    logNavTouch("DIAG");
    showDiagScreen();
  });
}

// ---- Active-nav indicator (Status/Diag screens only) ----
// The shared header is cropped from the Home capture, whose baked-in art
// shows HOME's neon underglow lit and the other two masked dark (the
// approved SunnyNavBar mechanic: all-lit source art + dark masks over
// unselected bars). On Status/Diag we cover the baked lit HOME bar with a
// dark patch matching the masked-bar tone, and light the active item's
// bar in its approved underglow color (pink for Home/Diag, cyan for
// Status -- colors sampled from the approved captures). Bar rectangles
// derived from SunnyNavBar's measured `bar` percentages through the same
// master-scale transform as the hitboxes. Non-clickable: taps pass
// through to the nav hitboxes.
constexpr int NAV_BAR_Y = 86, NAV_BAR_W = 22, NAV_BAR_H = 3;
constexpr int NAV_BAR_X_HOME = 114, NAV_BAR_X_STATUS = 149, NAV_BAR_X_DIAG = 186;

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

void addNavSelectionOverlay(lv_obj_t *screen, int activeBarX, uint32_t litColor) {
  makeNavBarPatch(screen, NAV_BAR_X_HOME, 0x332F31);  // mask the baked-in lit HOME bar
  makeNavBarPatch(screen, activeBarX, litColor);      // light the active item's bar
}

void buildHomeScreen() {
  homeScreen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(homeScreen);
  lv_obj_set_size(homeScreen, lv_pct(100), lv_pct(100));

  lv_obj_t *img = lv_image_create(homeScreen);
  lv_image_set_src(img, &sunny_home_image);
  lv_obj_set_pos(img, 0, 0);  // 1:1, no scale/stretch/crop — image itself is NOT clickable

  addNavHitboxes(homeScreen);
}

// ---- Shared scaffold for Status/Diag: cream screen, the stage/nav header
// image at the SAME position/scale as Home, the frozen nav hitboxes, and a
// vertically scrollable content region below the header. ----
lv_obj_t *buildStageScreen(lv_obj_t **contentOut) {
  lv_obj_t *screen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(screen);
  lv_obj_set_size(screen, lv_pct(100), lv_pct(100));
  lv_obj_set_style_bg_color(screen, lv_color_hex(COL_CREAM), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

  lv_obj_t *header = lv_image_create(screen);
  lv_image_set_src(header, &sunny_header_image);
  lv_obj_set_pos(header, 0, 0);

  lv_obj_t *content = lv_obj_create(screen);
  lv_obj_remove_style_all(content);
  lv_obj_set_pos(content, 0, HEADER_H);
  lv_obj_set_size(content, 320, 240 - HEADER_H);
  lv_obj_set_style_pad_hor(content, 8, 0);
  lv_obj_set_style_pad_bottom(content, 8, 0);
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(content, 8, 0);
  lv_obj_set_scroll_dir(content, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_AUTO);

  addNavHitboxes(screen);  // created after content: always on top, header region only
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

// "Label + description on the left, switch on the right" -- SunnyToggle.
void makeToggleRow(lv_obj_t *panel, const char *label, const char *description, bool checked) {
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
void makeHardwareRow(lv_obj_t *panel, const char *name, const char *detail) {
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

  makeLabel(row, "READY", COL_GREEN);
}

// Three side-by-side selectable cards (LED Modes / background modes) with
// mock-local selection state -- SunnyModeCard / SunnyBackgroundPicker.
struct CardChoiceGroup {
  lv_obj_t *cards[3];
  int selected;
};

void styleChoiceCard(lv_obj_t *card, bool active) {
  lv_obj_set_style_border_color(card, lv_color_hex(active ? COL_SUNFLOWER : COL_CHARCOAL), 0);
  lv_obj_set_style_border_opa(card, active ? LV_OPA_COVER : LV_OPA_10, 0);
  lv_obj_set_style_border_width(card, 2, 0);
  lv_obj_set_style_bg_color(card, lv_color_hex(active ? 0xFFF3CC : COL_PAPER), 0);
}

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
      for (int c = 0; c < 3; c++) {
        bool active = (g->cards[c] == clicked);
        if (active) g->selected = c;
        styleChoiceCard(g->cards[c], active);
      }
    }, LV_EVENT_CLICKED, group);
  }
}

CardChoiceGroup ledModeGroup;
CardChoiceGroup backgroundGroup;

// ---- STATUS: first real touchscreen-specific screen. Approved content,
// terminology, ordering and styling from SunnyUI's Status page
// (ComponentShowcase.jsx), re-flowed as a scrollable 320-wide column.
// All values are LOCAL MOCKS matching the approved defaults -- no body-
// controller connection yet. ----
void buildStatusScreen() {
  lv_obj_t *content = nullptr;
  statusScreen = buildStageScreen(&content);

  lv_obj_t *behavior = makePanel(content);
  makeLabel(behavior, "Behavior", COL_CHARCOAL);
  makeToggleRow(behavior, "Audio Reactive", "Respond to music", true);
  makeToggleRow(behavior, "LEDs", "Body lights", true);
  makeToggleRow(behavior, "Motor", "Sunny movement", true);

  lv_obj_t *ledModes = makePanel(content);
  makeLabel(ledModes, "LED Modes", COL_CHARCOAL);
  static const char *modeTitles[3] = {"Party", "Rainbow", "Sparkle"};
  static const char *modeCaptions[3] = {nullptr, nullptr, nullptr};
  makeCardChoiceRow(ledModes, &ledModeGroup, modeTitles, modeCaptions, 0);
  makeSliderRow(ledModes, "Body Light Brightness", 20, 5, 100);

  lv_obj_t *microphone = makePanel(content);
  makeLabel(microphone, "Microphone", COL_CHARCOAL);
  makeSliderRow(microphone, "Mic Sensitivity", 65, 0, 100);
  lv_obj_t *micRow = lv_obj_create(microphone);
  lv_obj_remove_style_all(micRow);
  lv_obj_set_width(micRow, lv_pct(100));
  lv_obj_set_height(micRow, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(micRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(micRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(micRow, LV_OBJ_FLAG_SCROLLABLE);
  makeLabel(micRow, "Mic Level", COL_CHARCOAL);
  makeLabel(micRow, "58%", COL_MUTED);
  lv_obj_t *micBar = lv_bar_create(microphone);
  lv_obj_set_width(micBar, lv_pct(96));
  lv_obj_set_height(micBar, 10);
  lv_bar_set_range(micBar, 0, 100);
  lv_bar_set_value(micBar, 58, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(micBar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);

  lv_obj_t *hardware = makePanel(content);
  makeLabel(hardware, "Hardware", COL_CHARCOAL);
  makeHardwareRow(hardware, "ESP32-S3", "Controller online");
  makeHardwareRow(hardware, "WS2812 LEDs", "36 LEDs");
  makeHardwareRow(hardware, "DRV8833 Motor", "Driver ready");
  makeHardwareRow(hardware, "INMP441 Mic", "Listening");
  makeHardwareRow(hardware, "MAX98357A Amp", "Amplifier ready");

  addNavSelectionOverlay(statusScreen, NAV_BAR_X_STATUS, 0x84C0B2);  // cyan -- STATUS underglow
}

// ---- DIAG: approved Display/background-picker content (SunnyUI Diag
// page), same fixed nav geometry. Selection is mock-local. ----
void buildDiagScreen() {
  lv_obj_t *content = nullptr;
  diagScreen = buildStageScreen(&content);

  lv_obj_t *display = makePanel(content);
  makeLabel(display, "Display", COL_CHARCOAL);
  makeLabel(display, "BACKGROUND", COL_MUTED);
  static const char *bgTitles[3] = {"Light", "Dark", "Party"};
  static const char *bgCaptions[3] = {"The classic cream.", "Easy on the eyes.", "Festival glow."};
  makeCardChoiceRow(display, &backgroundGroup, bgTitles, bgCaptions, 0);

  addNavSelectionOverlay(diagScreen, NAV_BAR_X_DIAG, 0xD166A0);  // pink -- DIAG underglow
}

void showHomeScreen() {
  Serial.println(F("[SCREEN] HOME"));
  lv_screen_load(homeScreen);
}

void showStatusScreen() {
  Serial.println(F("[SCREEN] STATUS"));
  lv_screen_load(statusScreen);
}

void showDiagScreen() {
  Serial.println(F("[SCREEN] DIAG"));
  lv_screen_load(diagScreen);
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

void setup() {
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

  // V1.2.2: touch is now calibrated with physically-measured constants
  // (see TouchManager.cpp) -- boot into the normal touch-validation
  // screen. showScreen(CALIBRATION) remains available as a diagnostic/
  // manual mode for future recalibration; showScreen(BRING_UP_TAP_TEST)
  // remains available for reference/regression (see Screens.h). Neither
  // is the default here.
#if TOUCH_VALIDATION_BOOT
  showScreen(SunnyUIScreen::TOUCH_VALIDATION);  // explicit dev boot mode -- see flag at top of file
#else
  // TEMPORARY V1.2.3 three-screen build -- see block at top of file.
  buildHomeScreen();
  buildStatusScreen();
  buildDiagScreen();
  showHomeScreen();
#endif

  printDisplayManagerStatus();
  printTouchManagerStatus();
}

void loop() {
  unsigned long now = millis();
  updateDisplayManager(now);
  updateActiveScreen();
  delay(5);  // LVGL's own recommendation: a small yield between timer_handler() calls
}
