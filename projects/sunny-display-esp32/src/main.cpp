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

extern const lv_image_dsc_t sunny_home_bg_image;  // Home background layer, 320x240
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

// Mock state update: the status readout mirrors the tapped mode in the
// approved badge colors. Replaced by the real animation state machine
// when SD playback lands.
void setMockState(const char *label, uint32_t bgColor, uint32_t textColor) {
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

void modeButtonEvent(lv_event_t *e) {
  const ModeButtonSpec *spec = static_cast<const ModeButtonSpec *>(lv_event_get_user_data(e));
  logNavTouch(spec->name);
  setMockState(spec->name, spec->bg, spec->text);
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
  lv_obj_center(label);
  lv_obj_add_event_cb(button, modeButtonEvent, LV_EVENT_CLICKED, const_cast<ModeButtonSpec *>(spec));
  lv_obj_set_ext_click_area(button, 1);  // 38px visible -> 40px touch; +1 is the max before neighbors overlap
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

  lv_obj_t *bg = lv_image_create(homeScreen);
  lv_image_set_src(bg, &sunny_home_bg_image);
  lv_obj_set_pos(bg, 0, 0);

  lv_obj_t *header = lv_image_create(homeScreen);
  lv_image_set_src(header, &sunny_header_image);
  lv_obj_set_pos(header, 0, 0);

  addNavSelectionOverlay(homeScreen, 0);  // HOME active -- patches sit on the header, under Sunny

  lv_obj_t *sunny = lv_image_create(homeScreen);
  lv_image_set_src(sunny, &sunny_idle_sprite);
  lv_obj_set_pos(sunny, SUNNY_SPRITE_X, SUNNY_SPRITE_Y);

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
  makeModeCircle(260, 165, 38, &MODE_SPECS[0]);  // RAGE -- apex
  makeModeCircle(227, 189, 38, &MODE_SPECS[1]);  // HEADBANG -- left
  makeModeCircle(293, 189, 38, &MODE_SPECS[2]);  // GYRATE -- right
  makeModeCircle(260, 213, 38, &MODE_SPECS[3]);  // IDLE -- bottom (mode select, distinct from the left status readout)

  addNavHitboxes(homeScreen, NAV_HITBOXES);  // top input layer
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

  addNavHitboxes(screen, NAV_HITBOXES);  // standardized geometry; on top, header region only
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

  addNavSelectionOverlay(statusScreen, 1);  // STATUS active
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

  addNavSelectionOverlay(diagScreen, 2);  // DIAG active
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

// ---- 60-second loading sequence ----
// Timing/stages/progress keyframes ported VERBATIM from the approved
// SunnyUI boot sequence (src/animations/sunnyBootSequence.js, SunnyUI
// commit ed279a7): one continuous 60,000ms composition, one status
// message at a time above a loading bar driven by an eased keyframe
// table. The "Sunny by Do Better Design" logo is the loading screen's
// dedicated foreground element and never appears during normal runtime.
// No nav hitboxes exist on this screen, so touch cannot leave loading;
// on completion it hands off to HOME and deletes itself.
constexpr uint32_t BOOT_DURATION_MS = 60000;

struct BootStage {
  const char *text;
  uint32_t from;
};
constexpr BootStage BOOT_STAGES[] = {
    {"Booting.....", 0},
    {"LEDS Initializing...", 5000},
    {"Running Diag....", 14000},
    {"Engaging Motor.....", 23000},
    {"Testing Speaker.....", 33000},
    {"Photosynthesizing...", 43000},
    {"Complete", 57900},
};
constexpr int BOOT_STAGE_COUNT = sizeof(BOOT_STAGES) / sizeof(BOOT_STAGES[0]);

enum class BootEase : uint8_t { Linear, InOutSine, OutSine, OutQuart, OutCubic };
struct BootKey {
  uint32_t t;
  float pct;
  BootEase ease;
};
constexpr BootKey BOOT_KEYS[] = {
    {0, 0, BootEase::Linear},        {1000, 0, BootEase::Linear},
    {5000, 8, BootEase::InOutSine},  {14000, 23, BootEase::OutQuart},
    {16000, 28, BootEase::InOutSine},{16600, 28, BootEase::Linear},
    {18600, 32, BootEase::InOutSine},{19200, 32, BootEase::Linear},
    {21000, 35, BootEase::InOutSine},{21600, 35, BootEase::Linear},
    {23000, 38, BootEase::InOutSine},{25000, 41, BootEase::InOutSine},
    {32600, 55, BootEase::OutSine},  {33000, 55, BootEase::Linear},
    {38000, 64, BootEase::InOutSine},{43000, 72, BootEase::InOutSine},
    {52000, 90, BootEase::OutSine},  {53600, 94, BootEase::InOutSine},
    {55000, 96, BootEase::InOutSine},{56200, 98, BootEase::InOutSine},
    {57000, 98, BootEase::Linear},   {57900, 100, BootEase::OutCubic},
};
constexpr int BOOT_KEY_COUNT = sizeof(BOOT_KEYS) / sizeof(BOOT_KEYS[0]);

float bootEase(BootEase ease, float t) {
  switch (ease) {
    case BootEase::InOutSine: return -(cosf(PI * t) - 1.0f) / 2.0f;
    case BootEase::OutSine: return sinf((t * PI) / 2.0f);
    case BootEase::OutQuart: return 1.0f - powf(1.0f - t, 4.0f);
    case BootEase::OutCubic: return 1.0f - powf(1.0f - t, 3.0f);
    default: return t;
  }
}

float bootProgressAt(uint32_t ms) {
  if (ms <= BOOT_KEYS[0].t) return BOOT_KEYS[0].pct;
  for (int i = 1; i < BOOT_KEY_COUNT; i++) {
    if (ms <= BOOT_KEYS[i].t) {
      const BootKey &a = BOOT_KEYS[i - 1], &b = BOOT_KEYS[i];
      float p = (b.t == a.t) ? 1.0f : (float)(ms - a.t) / (float)(b.t - a.t);
      if (p < 0) p = 0;
      if (p > 1) p = 1;
      return a.pct + (b.pct - a.pct) * bootEase(b.ease, p);
    }
  }
  return 100.0f;
}

lv_obj_t *loadingScreen = nullptr;
lv_obj_t *loadingLabel = nullptr;
lv_obj_t *loadingBar = nullptr;
uint32_t bootStartMs = 0;
int bootStageIndex = -1;

void bootTimerCallback(lv_timer_t *timer) {
  uint32_t elapsed = millis() - bootStartMs;

  int stage = 0;
  for (int i = 0; i < BOOT_STAGE_COUNT; i++)
    if (elapsed >= BOOT_STAGES[i].from) stage = i;
  if (stage != bootStageIndex) {
    bootStageIndex = stage;
    lv_label_set_text(loadingLabel, BOOT_STAGES[stage].text);
    lv_obj_align(loadingLabel, LV_ALIGN_TOP_MID, 0, 166);
    Serial.printf("[BOOT] %s\n", BOOT_STAGES[stage].text);
  }
  lv_bar_set_value(loadingBar, (int)(bootProgressAt(elapsed) + 0.5f), LV_ANIM_OFF);

  if (elapsed >= BOOT_DURATION_MS + 500) {
    lv_timer_delete(timer);
    Serial.println(F("[BOOT] loading complete -- handing off to HOME"));
    showHomeScreen();
    lv_obj_delete(loadingScreen);
    loadingScreen = nullptr;
    loadingLabel = nullptr;
    loadingBar = nullptr;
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
  lv_label_set_text(loadingLabel, BOOT_STAGES[0].text);
  lv_obj_set_style_text_color(loadingLabel, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(loadingLabel, LV_ALIGN_TOP_MID, 0, 166);

  loadingBar = lv_bar_create(loadingScreen);
  lv_obj_set_size(loadingBar, 240, 10);
  lv_obj_set_pos(loadingBar, 40, 196);
  lv_bar_set_range(loadingBar, 0, 100);
  lv_bar_set_value(loadingBar, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(loadingBar, lv_color_hex(0x333333), LV_PART_MAIN);  // track readable on black
  lv_obj_set_style_bg_color(loadingBar, lv_color_hex(COL_SUNFLOWER), LV_PART_INDICATOR);

  lv_screen_load(loadingScreen);
  Serial.println(F("[SCREEN] LOADING (approved 60s boot sequence, logo showcase)"));
  bootStartMs = millis();
  bootStageIndex = -1;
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
  // TEMPORARY V1.2.3 build -- see block at top of file. Startup flow:
  // LOADING (60s approved boot sequence, logo showcase) -> HOME.
  buildHomeScreen();
  buildStatusScreen();
  buildDiagScreen();
  showLoadingScreen();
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
