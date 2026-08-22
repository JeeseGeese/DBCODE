#include "Controls.h"
#include "AudioAnalyzer.h"
#include "AudioVisualState.h"
#include "AutoShowcase.h"
#include "BehaviorEngine.h"
#include "ExpressiveMotion.h"
#include "DanceEngine.h"
#include "MusicMotorController.h"
#include "MotorPwmCalibration.h"
#include "SpeakerTest.h"
#include "VisualCue.h"
// BEGIN HARDWARE TEST / MIC RETEST service commands (see main.cpp's
// setup() comment -- these no longer auto-run at boot; 'hardwaretest run'
// and 'micretest run' below invoke them on demand instead).
#include "BenchAudio.h"
#include "HardwareTest.h"
#include "MicRecorder.h"
#include "MicRetest.h"
#include <Adafruit_NeoPixel.h>
// END HARDWARE TEST / MIC RETEST service commands
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

// Real measured frame rate, maintained by main.cpp; read here only for the
// 'status' command. Documented cross-file coupling for one lightweight
// value rather than a full getter API.
extern float g_measuredFps;
// The one NeoPixel strip object, owned/constructed by main.cpp; read here
// only to pass into runHardwareTestSequence() for the 'hardwaretest run'
// service command. Same cross-file coupling pattern as g_measuredFps above.
extern Adafruit_NeoPixel strip;

// --- Selection state ---
static BaseEffect currentBaseEffect = BaseEffect::PETAL_BREATHE;
// The most recently selected NON-AUTO_SHOWCASE effect. AUTO_SHOWCASE never
// overwrites this -- it's how 'a'/re-entering AUTO_SHOWCASE-then-leaving
// gets back to where the user actually was, and it's how the Mode
// button's own effect selection is preserved across a trip through
// AUTO_SHOWCASE.
static BaseEffect lastNormalBaseEffect = BaseEffect::PETAL_BREATHE;
// selectedOverlayMode and audioOverlayEnabled are deliberately independent:
// the selected mode is always one of the real overlays (PULSE, RIPPLE,
// SPARK, LIGHTNING, BASS_BLOOM) and is never itself "OFF" -- OFF is
// represented purely by audioOverlayEnabled being false, so disabling
// never erases which mode was selected.
static AudioOverlay selectedOverlayMode = AudioOverlay::PULSE;
static bool audioOverlayEnabled = false;
static bool muted = false;
// Current body LED brightness, stored as a PERCENTAGE (3-100) rather than
// an index into BRIGHTNESS_PERCENTS -- generalized so the touchscreen can
// set any intermediate value (e.g. 63%) while the physical Brightness
// button still cycles the 9 canonical presets, both against this ONE
// value (see brightnessUp()/brightnessDown()/setBrightnessPercent()
// below -- no separate preset-index state exists anywhere anymore).
static uint8_t currentBrightnessPercent = BRIGHTNESS_PERCENTS[DEFAULT_BRIGHTNESS_INDEX];

// Config.h's own documented relationship ("raw = round(percent * 255 /
// 100)") -- verified to reproduce all 9 BRIGHTNESS_RAW entries exactly
// from BRIGHTNESS_PERCENTS, so it's authoritative for any percentage in
// between too, not just the 9 presets.
static uint8_t percentToRaw(uint8_t pct) { return (uint8_t)(((uint16_t)pct * 255 + 50) / 100); }

// --- Button debounce state (same edge-triggered pattern as the original firmware) ---
struct DebouncedButton {
  uint8_t pin;
  int lastRawReading = HIGH;
  int stableState = HIGH;
  unsigned long lastDebounceTime = 0;
  explicit DebouncedButton(uint8_t p) : pin(p) {}
};

static DebouncedButton modeButton{BUTTON_MODE_PIN};
static DebouncedButton muteButton{BUTTON_MUTE_PIN};
static DebouncedButton brightnessButton{BUTTON_BRIGHTNESS_PIN};
static DebouncedButton button4{BUTTON4_PIN};

static bool buttonPressedEdge(DebouncedButton &b) {
  int reading = digitalRead(b.pin);
  if (reading != b.lastRawReading) b.lastDebounceTime = millis();

  bool pressed = false;
  if ((millis() - b.lastDebounceTime) > DEBOUNCE_DELAY_MS) {
    if (reading != b.stableState) {
      b.stableState = reading;
      if (b.stableState == LOW) pressed = true;
    }
  }
  b.lastRawReading = reading;
  return pressed;
}

// --- Single/double click detection, shared by Mode and Button4 ---
// Fed an "edge" (a debounced press, or in Button4's case a debounced
// release-without-long-press) each call; fires SINGLE once the window
// passes with no follow-up edge, or DOUBLE immediately if a second edge
// arrives inside the window. Never blocks -- both outcomes are detected
// by polling elapsed time, not by waiting.
enum class ClickEvent { NONE, SINGLE, DOUBLE };
struct ClickTracker {
  unsigned long lastEdgeTime = 0;
  bool awaitingSingle = false;
};

static ClickEvent pollClickTracker(ClickTracker &t, bool edgeNow, unsigned long now, unsigned long windowMs) {
  if (edgeNow) {
    if (t.awaitingSingle && (now - t.lastEdgeTime) < windowMs) {
      t.awaitingSingle = false;
      return ClickEvent::DOUBLE;
    }
    t.lastEdgeTime = now;
    t.awaitingSingle = true;
    return ClickEvent::NONE;
  }
  if (t.awaitingSingle && (now - t.lastEdgeTime) >= windowMs) {
    t.awaitingSingle = false;
    return ClickEvent::SINGLE;
  }
  return ClickEvent::NONE;
}

static ClickTracker modeClickTracker;

// Temporary diagnostic: prints raw/debounced Button4 transitions only
// (never every loop) when toggled on via the 'b' serial command.
static bool button4DebugEnabled = false;

// Button4 is dual-purpose: a short press (release before
// BUTTON4_LONG_PRESS_MS) toggles the audio-reactive LED overlay -- the
// original single-purpose behavior, preserved exactly, just now fired on
// RELEASE instead of press so it can be suppressed if a long press
// occurs. A press held past the threshold instead toggles expressive
// audio-reactive motor movement, firing once on threshold crossing (not
// on release), so holding longer never fires it twice and the
// short-press action never also fires on release afterward. (An earlier
// single/double-click gesture architecture was removed from this button
// entirely -- the LED Mode button handles overlay *mode* cycling.)
static unsigned long button4PressStartMs = 0;
static bool button4LongPressFired = false;

// Boot-arming guard: if GPIO5 is LOW at boot (observed on real hardware --
// a wiring/short issue, not something firmware can fix), the debounce
// layer would otherwise treat that as a legitimate press and could
// auto-fire actions before anyone touches the button. Action processing
// stays disabled until one stable debounced HIGH (released) is observed.
static bool button4ArmedAfterRelease = false;
static bool button4ArmWaitPrinted = false;

static const char *levelName(int level) { return level == HIGH ? "HIGH" : "LOW"; }

// --- Serial line buffer (Enter-terminated, so single-letter commands like
// 'o' never collide with word commands like "overlays") ---
static char lineBuf[32];
static uint8_t lineLen = 0;

// ============================================================================
// Selection transitions
// ============================================================================
// AUTO_SHOWCASE is just another BaseEffect value (last before COUNT), so
// it's reached/left by the exact same cycling code path as every other
// effect (advanceBaseEffect(), 'n'/'p', Mode button) -- no special-casing
// needed there. This function is the one hook point that starts/stops its
// timer and tracks lastNormalBaseEffect.
static void setBaseEffect(BaseEffect effect) {
  bool wasAutoShowcase = (currentBaseEffect == BaseEffect::AUTO_SHOWCASE);
  currentBaseEffect = effect;

  if (effect == BaseEffect::AUTO_SHOWCASE) {
    startAutoShowcase(millis());
  } else {
    if (wasAutoShowcase) stopAutoShowcase();
    lastNormalBaseEffect = effect;
    resetBaseEffectState(effect, millis());
  }
  Serial.printf("[EFFECT] Base: %s\n", BASE_EFFECT_NAMES[(uint8_t)effect]);
}

static void advanceBaseEffect(int direction) {
  int idx = (int)currentBaseEffect;
  idx = (idx + direction + NUM_BASE_EFFECTS) % NUM_BASE_EFFECTS;
  setBaseEffect((BaseEffect)idx);
}

// Serial 'a': jump straight to/from AUTO_SHOWCASE without cycling through
// every effect in between. Leaving always returns to whichever normal
// effect was last selected (never resets to PETAL_BREATHE unless that
// was genuinely the last one chosen).
static void toggleAutoShowcase() {
  if (currentBaseEffect == BaseEffect::AUTO_SHOWCASE) {
    setBaseEffect(lastNormalBaseEffect);
  } else {
    setBaseEffect(BaseEffect::AUTO_SHOWCASE);
  }
}

// Advances the SELECTED overlay mode only -- never touches
// audioOverlayEnabled. selectedOverlayMode is always one of the real
// overlays (never OFF), so this is a plain wraparound cycle with no OFF
// slot to skip. Used by the Mode button (paired with a base-effect
// advance) and by serial 'o'.
static void advanceOverlayMode() {
  uint8_t nonOffCount = NUM_AUDIO_OVERLAYS - 1; // OFF excluded: selectedOverlayMode is never OFF
  uint8_t prevIdx = (uint8_t)selectedOverlayMode;
  uint8_t idx = (prevIdx % nonOffCount) + 1;
  const char *prevName = AUDIO_OVERLAY_NAMES[prevIdx];
  selectedOverlayMode = (AudioOverlay)idx;
  resetAudioOverlayState(selectedOverlayMode, millis());
  if (audioOverlayEnabled) {
    Serial.printf("[AUDIO] Selected overlay: %s -> %s\n", prevName, AUDIO_OVERLAY_NAMES[idx]);
  } else {
    Serial.printf("[AUDIO] Selected overlay: %s -> %s (overlay currently OFF)\n", prevName, AUDIO_OVERLAY_NAMES[idx]);
  }
}

// Mode-button single press: advances the base effect AND the selected
// overlay mode together. advanceBaseEffect()'s own [EFFECT] print is
// preserved exactly (unchanged, still used standalone by serial 'n'/'p'
// and by Mode's own double-press-for-previous); this adds the paired
// [MODE] LED: PREV -> NEW announcement on top so the pairing is obvious,
// without altering advanceBaseEffect()'s existing behavior at all.
static void advanceModeAndOverlay() {
  const char *prevEffectName = BASE_EFFECT_NAMES[(uint8_t)currentBaseEffect];
  uint8_t nextEffectIdx = ((uint8_t)currentBaseEffect + 1) % NUM_BASE_EFFECTS;
  Serial.printf("[MODE] LED: %s -> %s\n", prevEffectName, BASE_EFFECT_NAMES[nextEffectIdx]);
  advanceBaseEffect(1);
  advanceOverlayMode();
}

// Sets audioOverlayEnabled to an explicit target state and prints the
// "[AUDIO] Overlay: ON/OFF" line -- shared by toggleOverlayOffOn() (Button4
// short press / serial 'x') and setUserAudioModeEnabled() (Button4 long
// hold / unified Audio Mode) below. Idempotent no-op if already at the
// target. Deliberately does NOT fire a visual cue -- a bare LED-overlay
// toggle and a full Audio Mode transition use different cues, so each
// caller fires its own.
static void setAudioOverlayEnabledInternal(bool enabled, unsigned long now) {
  if (audioOverlayEnabled == enabled) return;
  audioOverlayEnabled = enabled;
  if (audioOverlayEnabled) {
    resetAudioOverlayState(selectedOverlayMode, now);
    Serial.println(F("[AUDIO] Overlay: ON"));
  } else {
    Serial.println(F("[AUDIO] Overlay: OFF"));
  }
}

// Mechanism-only motor-half apply (NO cue firing -- callers decide cue
// policy, since a coordinated Unified Audio Mode transition must fire
// exactly ONE cue for both halves together, while a standalone touchscreen
// Audio Motor request fires its own). This is the ONE motor-enable code
// path -- both setUserAudioModeEnabled() and the standalone
// setAudioReactiveMotorEnabled() below call this; there is no second
// motor-starting implementation anywhere. Same ownership/safety checks
// either way. Returns true on success (including an idempotent no-op),
// false if rejected (already logged the reason).
static bool applyAudioReactiveMotorCore(bool enabled) {
  if (!enabled) {
    musicMotorDisable();  // always allowed, idempotent, same safe-shutdown entry point as before
    return true;
  }
  if (isMusicMotorControllerActive()) return true;  // already on -- idempotent no-op
  // Motor ownership must be secured before touching anything -- note:
  // MusicMotorController already being active is a partial state this call
  // can complete, not a conflict (isAnyMotorDiagnosticActive() would
  // otherwise report true for MusicMotorController's own presence).
  if (isAnyMotorDiagnosticActive() && !isMusicMotorControllerActive()) {
    const char *owner = currentMotorOwnerName();
    Serial.printf("[AUDIO MOTOR] Enable rejected: motor owned by %s\n", owner ? owner : "another diagnostic");
    return false;
  }
  musicMotorEnable();  // idempotent -- "[MUSIC MOTOR] Already enabled" no-op if already on
  if (!isMusicMotorControllerActive()) {
    // musicMotorEnable() refused internally (e.g. isExpressiveMotionMoving()).
    Serial.println(F("[AUDIO MOTOR] Enable rejected: MusicMotorController failed to start"));
    return false;
  }
  return true;
}

// Trigger point for the visual cue and the ON/OFF toggle itself --
// Button4's short-press release edge and serial 'x'. Never changes which
// overlay mode is selected, only whether it's currently active. The cue is
// armed and the confirmation printed unconditionally, even while muted;
// only the actual LED rendering is suppressed while muted, in main.cpp.
// Shares its mechanism with the standalone touchscreen setter below --
// this is that same function, just always flipping instead of taking an
// explicit target.
static void toggleOverlayOffOn() { setAudioReactiveLedsEnabled(!audioOverlayEnabled); }

// Unified Audio Mode -- see Controls.h for the full contract. Derived
// read, never stored separately, so it can't drift from the two states it
// reports on.
bool isUserAudioModeEnabled() {
  return audioOverlayEnabled && isMusicMotorControllerActive();
}

// The ONLY coordinated enable/disable path for Audio Mode -- Button4's
// long-hold handler and the 'audiomode on/off' serial command both funnel
// through this. See Controls.h for the full contract (rejection semantics,
// idempotence, return value). Calls the SAME core mechanisms
// (applyAudioReactiveMotorCore / setAudioOverlayEnabledInternal) the two
// standalone touchscreen setters use -- but fires exactly ONE cue for the
// whole coordinated transition (never one per half), matching the
// physically-validated button behavior byte-for-byte.
bool setUserAudioModeEnabled(bool enabled) {
  unsigned long now = millis();

  if (!enabled) {
    // Disabling is always allowed, matching emergency-stop's own "always
    // permitted to stop" philosophy -- never refused, even if only one
    // half was actually on.
    setAudioOverlayEnabledInternal(false, now);
    applyAudioReactiveMotorCore(false);
    startVisualCue(VisualCueType::OVERLAY_DISABLED, now);
    Serial.println(F("[AUDIO MODE] OFF | LED overlay=OFF | MusicMotor=OFF | Motor=STOPPED"));
    return true;
  }

  if (isUserAudioModeEnabled()) {
    Serial.println(F("[AUDIO MODE] Already ON"));
    return true;
  }

  // Motor ownership must be secured before touching the LED half -- do not
  // silently enable the LED overlay while the motor half fails.
  if (!applyAudioReactiveMotorCore(true)) {
    startVisualCue(VisualCueType::AUDIO_MODE_BLOCKED, now);
    return false;
  }

  setAudioOverlayEnabledInternal(true, now);
  startVisualCue(VisualCueType::OVERLAY_ENABLED, now);
  Serial.println(F("[AUDIO MODE] ON | LED overlay=ON | MusicMotor=ON"));
  return true;
}

// Any command that gives the user direct control of expressive movement
// (motion off/idle/audio/next/demo, Button4 long-press) must first hand
// movement ownership back from the Behavior Engine, if it currently has
// it -- see BehaviorEngine.h's setBehaviorState() doc comment. Guarded so
// the common case (Behavior Engine was never touched, already MANUAL)
// doesn't print a redundant "(unchanged)" line on every motion command.
static void takeManualMotionControl() {
  if (getBehaviorState() != BehaviorState::MANUAL) setBehaviorState(BehaviorState::MANUAL);
}

static void toggleMute() {
  muted = !muted;
  Serial.println(muted ? F("[MUTE] ON") : F("[MUTE] OFF"));
}

// Exported setter (unlike toggleMute() above, which stays file-local) --
// added for MotorPowerGuard to save/force/restore mute state around motor
// engagement without duplicating LED-control logic elsewhere. Same
// underlying `muted` flag and print behavior as toggleMute(); idempotent
// (no-op, no print) if already at the requested value. Does not touch
// brightness, base effect, or overlay selection -- those are unaffected by
// mute either way.
void setMuted(bool value) {
  if (muted == value) return;
  muted = value;
  Serial.println(muted ? F("[MUTE] ON") : F("[MUTE] OFF"));
}

// Advances to the smallest canonical preset STRICTLY GREATER than the
// CURRENT ACTUAL brightness (which may be a touchscreen-set intermediate
// value, not a preset) -- wraps to the first preset (3%) if already at or
// above the top one. This is why a touchscreen value of e.g. 63% makes
// the next physical press land on 68% (not a stale button-cycle index):
// there is no button-side position separate from currentBrightnessPercent.
static void brightnessUp() {
  uint8_t next = BRIGHTNESS_PERCENTS[0];
  for (uint8_t i = 0; i < NUM_BRIGHTNESS_LEVELS; i++) {
    if (BRIGHTNESS_PERCENTS[i] > currentBrightnessPercent) { next = BRIGHTNESS_PERCENTS[i]; break; }
  }
  currentBrightnessPercent = next;
  Serial.printf("[BRIGHTNESS] %d%% | raw=%d\n", currentBrightnessPercent, percentToRaw(currentBrightnessPercent));
}

// Mirror of brightnessUp(): largest preset STRICTLY LESS than the current
// actual value, wrapping to the last preset (100%) if already at or below
// the bottom one.
static void brightnessDown() {
  uint8_t prev = BRIGHTNESS_PERCENTS[NUM_BRIGHTNESS_LEVELS - 1];
  for (int i = NUM_BRIGHTNESS_LEVELS - 1; i >= 0; i--) {
    if (BRIGHTNESS_PERCENTS[i] < currentBrightnessPercent) { prev = BRIGHTNESS_PERCENTS[i]; break; }
  }
  currentBrightnessPercent = prev;
  Serial.printf("[BRIGHTNESS] %d%% | raw=%d\n", currentBrightnessPercent, percentToRaw(currentBrightnessPercent));
}

// ============================================================================
// Button handlers
// ============================================================================
// Single press: existing behavior, now also advances the overlay mode.
// Double press: existing "previous base effect" behavior, unchanged --
// does not touch the overlay (only the single/"next" case pairs with it,
// matching the paired-announcement example this was specified against).
static void handleModeButton(unsigned long now) {
  bool pressed = buttonPressedEdge(modeButton);
  ClickEvent evt = pollClickTracker(modeClickTracker, pressed, now, DOUBLE_PRESS_WINDOW_MS);
  if (evt == ClickEvent::SINGLE) advanceModeAndOverlay();
  else if (evt == ClickEvent::DOUBLE) advanceBaseEffect(-1);
}

static void handleMuteButton() {
  if (buttonPressedEdge(muteButton)) toggleMute();
}

static void handleBrightnessButton() {
  if (buttonPressedEdge(brightnessButton)) brightnessUp();
}

// Button4 long-press action: toggles the unified Audio Mode (LED
// audio-reactive overlay + MusicMotorController together -- see
// setUserAudioModeEnabled() above). This is the ONLY physical-button path
// to music-driven motor dancing; normal users never need the serial
// monitor to start it.
//
// Formerly toggled ExpressiveMotion's AUDIO_REACTIVE mode instead (gentle
// idle-style audio-reactive pulses, a different and still-fully-present
// system -- see ExpressiveMotion.h). That mode has simply lost its
// physical-button binding now that MusicMotorController Revision 10.1 is
// Sunny's production music-driven dancing engine; it remains reachable via
// the 'motion audio' serial command for development/comparison.
static void handleButton4LongPress(unsigned long now) {
  (void)now;  // setUserAudioModeEnabled() times its own cue internally
  setUserAudioModeEnabled(!isUserAudioModeEnabled());
}

// Button4 is dual-purpose (see the state variables' comment above): a
// short press toggles the audio-reactive LED overlay (fires on RELEASE,
// only if no long press occurred this hold); a press held past
// BUTTON4_LONG_PRESS_MS instead toggles expressive audio-reactive motor
// movement (fires once, on threshold crossing).
static void handleButton4(unsigned long now) {
  // Read raw GPIO.
  int reading = digitalRead(button4.pin);
  if (reading != button4.lastRawReading) {
    if (button4DebugEnabled) {
      Serial.printf("[BUTTON4 RAW] %s -> %s\n", levelName(button4.lastRawReading), levelName(reading));
    }
    button4.lastDebounceTime = now;
  }

  // Update debounce state; capture the press/release edges.
  bool pressedEdge = false;
  bool releasedEdge = false;
  if ((now - button4.lastDebounceTime) > BUTTON4_DEBOUNCE_MS) {
    if (reading != button4.stableState) {
      button4.stableState = reading;
      if (button4.stableState == LOW) {
        pressedEdge = true;
        if (button4DebugEnabled) Serial.println(F("[BUTTON4 DEBOUNCED] PRESSED"));
      } else {
        releasedEdge = true;
        if (button4DebugEnabled) Serial.println(F("[BUTTON4 DEBOUNCED] RELEASED"));
      }
    }
  }
  button4.lastRawReading = reading;

  // Boot-arming: don't act on a press that was already in progress (or a
  // stuck-LOW pin) before firmware even started. Require one observed
  // stable released/HIGH state first. If the pin never reaches HIGH, this
  // intentionally disables Button4 entirely rather than firing a spurious
  // toggle -- that's a hardware fault to fix, not something more firmware
  // logic can paper over.
  if (!button4ArmedAfterRelease) {
    if (!button4ArmWaitPrinted) {
      Serial.println(F("[BUTTON4] Waiting for released HIGH state before arming"));
      button4ArmWaitPrinted = true;
    }
    if (button4.stableState == HIGH) {
      button4ArmedAfterRelease = true;
      Serial.println(F("[BUTTON4] Armed"));
    }
    return;
  }

  if (pressedEdge) {
    button4PressStartMs = now;
    button4LongPressFired = false;
  }

  // Long-press: fires exactly once, the instant the held duration crosses
  // the threshold -- not on release, so a longer hold never fires it
  // again (button4LongPressFired latches until the next press edge), and
  // switch bounce can't create duplicate events since this only evaluates
  // against the already-debounced stableState==LOW, not raw readings.
  if (button4.stableState == LOW && !button4LongPressFired && (now - button4PressStartMs) >= BUTTON4_LONG_PRESS_MS) {
    button4LongPressFired = true;
    handleButton4LongPress(now);
  }

  if (releasedEdge) {
    if (button4LongPressFired) {
      // Long press already handled its own action above -- release after
      // a long press must not also fire the short-press overlay toggle.
      return;
    }
    Serial.println(F("[BUTTON4] Audio overlay toggle"));
    toggleOverlayOffOn();
  }
}

// ============================================================================
// Serial commands
// ============================================================================
static void printHelp() {
  Serial.println();
  Serial.println(F("[HELP] Serial commands (press Enter after each):"));
  Serial.println(F("  n = next base effect       p = previous base effect"));
  Serial.println(F("  o = next audio overlay     x = toggle audio overlay off/on"));
  Serial.println(F("  + = brightness up          - = brightness down"));
  Serial.println(F("  m = mute toggle            d = audio diagnostics"));
  Serial.println(F("  h = this help"));
  Serial.println(F("  effects  = list base effects"));
  Serial.println(F("  overlays = list audio overlays"));
  Serial.println(F("  status   = full system status"));
  Serial.println(F("  micdiag on|off = throttled Mic Sensitivity calibration trace (rms/floorAdj/sens/norm, ~8Hz)"));
  Serial.println(F("  hardwaretest run = deep LED/mic hardware test (~25s, blocking) -- service tool, no longer auto-run at boot"));
  Serial.println(F("  micretest run    = deep 5-phase mic retest (~30s, blocking) -- service tool, no longer auto-run at boot"));
  Serial.println(F("  record start|stop|play [gain]|status = record mic PCM into PSRAM, then play it back"));
  Serial.println(F("  recordtest       = legacy: record ~5s raw mic PCM into PSRAM (blocking, superseded by 'record start')"));
  Serial.println(F("  playrecording [gain] = TEMPORARY: play the last 'recordtest' capture, scaled by gain (default 1.0x)"));
  Serial.println(F("  motion [next|off|idle|audio|status|demo] = expressive motion (dev branch, see README)"));
  Serial.println(F("  behavior/beh [next|manual|idle|curious|listening|pondering|excited|sleeping|status|demo]"));
  Serial.println(F("           = personality-state coordinator (dev branch, see README)"));
  Serial.println(F("  speaker tone = Stage S2 bring-up test tone (440Hz, 300ms, 5% amplitude) -- the recommended"));
  Serial.println(F("           FIRST physical sound test, see docs/SPEAKER_BRINGUP_PLAN.md   speaker stop = stop it"));
  Serial.println(F("  speaker t|1|2|3 = bench tones (440/220/440/880Hz) at the current normal volume   speaker stop = stop"));
  Serial.println(F("  speaker volume|v [<percent>|up|down]|+|- = normal volume (35/50/60/70/80/90/100%, default 70%)"));
  Serial.println(F("           speaker h = bench help"));
  Serial.println(F("  speaker fmt1|fmt2|fmt3 = buzz/distortion A/B diagnostic (16/24/32-bit slot packing,"));
  Serial.println(F("           440Hz/750ms/2% each)   speaker fmtstatus = describe all three formats"));
  Serial.println(F("  speaker sweep|melody|chord|lowmidhigh|speechtest|musictest|noise = diagnostics at current volume"));
  Serial.println(F("           (noise capped at 10% regardless of volume)   speaker h = full bench help"));
  Serial.println(F("  speaker silencecheck|carriercheck = hold digital zero until 'speaker stop' (buzz isolation)"));
  Serial.println(F("  speaker isolate on|off|status = diagnostic motor-stop + LED-mute mode (best-effort, see h)"));
  Serial.println(F("  speaker voltest|volquick = automatic 2->100% multi-tone volume ladder (full ~49s / quick ~9.5s)"));
  Serial.println(F("           speaker volstop = abort it   speaker volstatus = show its state"));
  Serial.println(F("  t/s = speaker sine/square 440Hz test tone (dev branch, see README)"));
  Serial.println(F("  low|mid|high = speaker sine test at 150/440/1500Hz     sweep = 150->3000Hz log sweep"));
  Serial.println(F("  melody = C5 E5 G5 C6 x2      beep = 1000Hz 150ms on/off x5      noise = white noise"));
  Serial.println(F("  loud = [TEMPORARY DIAGNOSTIC, NOT the first test] 1000Hz at 20% amplitude"));
  Serial.println(F("  music1|music2|music3|music4 = Twinkle/Mary/Ode to Joy/Mario (loops until stopped)"));
  Serial.println(F("  stopmusic = stop music playback, return to digital silence"));
  Serial.println(F("  g = [DIAGNOSTIC ONLY] force the enabled/green cue, no overlay state change"));
  Serial.println(F("  r = [DIAGNOSTIC ONLY] force the disabled/red cue, no overlay state change"));
  Serial.println(F("  b = [DIAGNOSTIC ONLY] toggle raw/debounced Button4 transition trace"));
  Serial.println(F("  a = toggle AUTO_SHOWCASE (jump to it, or back to the last normal effect)"));
  Serial.println(F("  c = force AUTO_SHOWCASE to its next effect now (no-op if not active)"));
  Serial.println(F("  v = print current audio visual-control state (level/bass/transient/derived bands, pool counts)"));
  Serial.println(F("  mf/mr = select motor PWM-test direction forward/reverse     mstop = coast + cancel motor test"));
  Serial.println(F("  m20|m30|...|m100 (any m1-m100) = run selected direction continuously at that % duty"));
  Serial.println(F("  mramp = automatic PWM ramp test      mcycle = automatic dance-style speed/direction test"));
  Serial.println(F("  mkick = toggle startup kick on/off   mstatus = full motor PWM-test status (dev branch, see README)"));
#if ENABLE_LEGACY_DANCE_ENGINE
  Serial.println(F("  danceon/danceoff = enable/disable live mic-driven Dance Engine (80-100% validated active range)"));
  Serial.println(F("  dancestatus = full dance status      dancetest/dancetestoff = deterministic simulated sequence"));
  Serial.println(F("  dancequiet|dancemid|dancehigh|dancepeak = temporarily simulate that energy band (dev branch, see README)"));
#endif
  Serial.println(F("  audiomode on/off/status = unified Audio Mode (LED overlay + MusicMotor together) -- same as"));
  Serial.println(F("           Button4 long-hold; normal users use the button, this is a dev/test convenience"));
  Serial.println(F("  musicmotor on/off = enable/disable music-reactive movement ALONE (intensity sway -> bass accent"));
  Serial.println(F("           -> hip shake/extended spin -> decel)   musicmotor status = full status"));
  Serial.println(F("  musicmotor intensity = energy/band/threshold snapshot   musicmotor spin = manual test spin"));
  Serial.println(F("  musicmotor motion = physical calibration/tuning surface (floor, ranges, drop-hold, hip-shake, spin)"));
  Serial.println(F("  musicmotor slow|fast|hitthreshold|beatthreshold|accel|hold|decel <value> = temporary tuning"));
  Serial.println(F("  musicmotor lowthreshold|mediumthreshold|highthreshold <value> = intensity-band tuning"));
  Serial.println(F("  musicmotor peakthreshold <0.0-1.0> = set PEAK threshold (validated: must exceed highthreshold)"));
  Serial.println(F("  musicmotor bandpeak <0.0-1.0>    alias for peakthreshold, same underlying value"));
  Serial.println(F("  musicmotor spintime|spincooldown <value> = spin tuning (does not persist through reboot; see README)"));
  Serial.println(F("  musicmotor rotationhold <ms> = min time committed to a direction before an ordinary reversal (favor continuation)"));
  Serial.println(F("  musicmotor debug on|off|status = detailed decision diagnostics (dropHold/band/strongHit/"));
  Serial.println(F("           choreography evaluation lines); diagnostic only, never changes movement behavior"));
  Serial.println(F("  musicmotor summary = revision 9 compact post-song session stats (band time, drops, phrases, max speed)"));
  Serial.println(F("  musicmotor dropdetect on|off = revision 9 relative/song-adaptive (EDM/dubstep) drop-detection A/B toggle"));
  Serial.println(F("  musicmotor dynamics status = revision 10 motion palette/duty-cycle/drop-phrase config surface"));
  Serial.println(F("  musicmotor quietmotion on|off = revision 10 QUIET_BUILDUP subtle-sway toggle"));
  Serial.println(F("  musicmotor switchchance <0-100>|switchcooldown <ms>|switchlimit <count> = revision 10 drop-phrase tuning"));
  Serial.println(F("  musicmotor test = one-command physical-test setup (on+dropdetect+debug+quietmotion, summary reset)"));
  Serial.println(F("  musicmotor test stop = ends test mode: prints summary, disables debug logging, stops safely"));
  Serial.println();
}

static void printEffectsList() {
  Serial.println(F("[EFFECTS]"));
  for (uint8_t i = 0; i < NUM_BASE_EFFECTS; i++) {
    Serial.printf("  %s%d - %s\n", (i == (uint8_t)currentBaseEffect) ? "-> " : "   ", i, BASE_EFFECT_NAMES[i]);
  }
}

static void printOverlaysList() {
  Serial.println(F("[OVERLAYS]"));
  for (uint8_t i = 0; i < NUM_AUDIO_OVERLAYS; i++) {
    Serial.printf("  %s%d - %s\n", (i == (uint8_t)selectedOverlayMode) ? "-> " : "   ", i, AUDIO_OVERLAY_NAMES[i]);
  }
}

static void printAudioVisualState() {
  const AudioVisualState &v = getAudioVisualState();
  Serial.println(F("[VISUAL]"));
  Serial.printf("  level=%.3f envelope=%.3f bass=%.3f transient=%.3f transientStrength=%.3f clap=%d\n", v.level,
                v.envelope, v.bass, v.transient, v.transientStrength, v.clap ? 1 : 0);
  Serial.printf("  lowRange=%.3f midRange=%.3f highRange=%.3f (derived animation-control bands -- NOT real frequency bands, see README)\n",
                v.lowRange, v.midRange, v.highRange);
  Serial.printf("  energy8=%u bass8=%u transient8=%u\n", v.energy8, v.bass8, v.transient8);
  Serial.printf("  activeRipples=%u activeSparks=%u activeComets=%u\n", getActiveRippleCount(), getActiveSparkCount(),
                getActiveCometCount());
}

void printStatus() {
  const AudioFeatures &f = getAudioFeatures();
  const AudioVisualState &v = getAudioVisualState();
  unsigned long now = millis();
  Serial.println(F("[STATUS]"));
  Serial.printf("  baseEffect=%s\n", BASE_EFFECT_NAMES[(uint8_t)currentBaseEffect]);
  if (currentBaseEffect == BaseEffect::AUTO_SHOWCASE) {
    Serial.printf("  autoShowcaseCurrentEffect=%s\n", BASE_EFFECT_NAMES[(uint8_t)getAutoShowcaseCurrentEffect()]);
    Serial.printf("  autoShowcaseMsRemaining=%lu\n", (unsigned long)getAutoShowcaseMsRemaining(now));
  }
  Serial.printf("  brightness=%d%% raw=%d\n", currentBrightnessPercent, percentToRaw(currentBrightnessPercent));
  Serial.printf("  mute=%s\n", muted ? "ON" : "OFF");
  Serial.printf("  rms=%.0f normalized=%.3f envelope=%.3f noiseFloor=%.0f micSensitivity=%u%%\n", f.rms, f.normalized,
                f.envelope, getNoiseFloorEstimate(), (unsigned)getMicSensitivityPercent());
  Serial.printf("  clap=%d transient=%d lowFrequencyEnergy=%.3f\n", f.clap ? 1 : 0, f.transient ? 1 : 0,
                f.lowFrequencyEnergy);
  Serial.printf("  frameIntervalMs=%d measuredFps=%.1f\n", FRAME_INTERVAL_MS, g_measuredFps);
  Serial.printf("  Selected audio-overlay mode: %s\n", AUDIO_OVERLAY_NAMES[(uint8_t)selectedOverlayMode]);
  Serial.printf("  Audio overlay enabled: %s\n", audioOverlayEnabled ? "YES" : "NO");
  {
    // Unified Audio Mode -- derived, never stored separately (see
    // isUserAudioModeEnabled()). PARTIAL means exactly one half is on,
    // which only happens after independently toggling the LED overlay
    // ('x') or MusicMotorController ('musicmotor on/off') via serial --
    // Button4 long-hold and 'audiomode on/off' always drive both together.
    bool motorOn = isMusicMotorControllerActive();
    const char *audioModeState = (audioOverlayEnabled && motorOn)   ? "ON"
                                  : (!audioOverlayEnabled && !motorOn) ? "OFF"
                                                                        : "PARTIAL";
    Serial.printf("  Audio Mode (unified): %s | LED overlay=%s MusicMotor=%s\n", audioModeState,
                  audioOverlayEnabled ? "ON" : "OFF", motorOn ? "ON" : "OFF");
  }
  Serial.printf("  Current audio energy=%.3f Current bass control=%.3f Current transient control=%.3f\n", v.level,
                v.bass, v.highRange);
  Serial.printf("  Active ripple count=%u Active particle/comet count=%u\n", getActiveRippleCount(),
                (uint16_t)getActiveSparkCount() + getActiveCometCount());
  Serial.printf("  Button 4 pin: GPIO%d\n", BUTTON4_PIN);
  Serial.printf("  Button 4 raw state: %s\n", levelName(digitalRead(BUTTON4_PIN)));
  Serial.printf("  Button 4 debounced state: %s\n", button4.stableState == LOW ? "PRESSED" : "RELEASED");
  Serial.printf("  Button 4 debounce interval: %ums\n", (unsigned)BUTTON4_DEBOUNCE_MS);
  Serial.printf("  Button 4 long-press threshold: %ums\n", (unsigned)BUTTON4_LONG_PRESS_MS);
}

// "motion" word command -- see include/ExpressiveMotion.h. `args` is
// whatever follows "motion" in the line (leading spaces stripped below),
// e.g. "" or "next" for a bare "motion", or "off"/"idle"/"audio"/"status"/
// "demo" for "motion off" etc. Routed here from dispatchCommand() below,
// which is itself fed one byte at a time by main.cpp's central serial
// dispatcher via feedSerialByte() -- no new Serial reader is introduced.
static void dispatchMotionCommand(const char *args) {
  while (*args == ' ') args++;
  // "status" is a read-only query -- it does not change movement ownership,
  // so it deliberately does not call takeManualMotionControl() (see that
  // function's comment). Every other recognized subcommand below takes
  // direct manual control of expressive movement.
  if (strcasecmp(args, "status") == 0) {
    printExpressiveMotionDebugState();
  } else if (*args == '\0' || strcasecmp(args, "next") == 0) {
    takeManualMotionControl();
    cycleExpressiveMotionMode();
  } else if (strcasecmp(args, "off") == 0) {
    takeManualMotionControl();
    setExpressiveMotionMode(ExpressiveMotionMode::OFF);
  } else if (strcasecmp(args, "idle") == 0) {
    takeManualMotionControl();
    setExpressiveMotionMode(ExpressiveMotionMode::IDLE_ALIVE);
  } else if (strcasecmp(args, "audio") == 0) {
    takeManualMotionControl();
    setExpressiveMotionMode(ExpressiveMotionMode::AUDIO_REACTIVE);
  } else if (strcasecmp(args, "demo") == 0) {
    takeManualMotionControl();
    startMotionDemo();
  } else {
    Serial.printf("[CMD] Unknown 'motion' subcommand '%s' -- try: motion [next|off|idle|audio|status|demo]\n", args);
  }
}

// "behavior"/"beh" word command -- see include/BehaviorEngine.h. `args` is
// whatever follows the matched prefix in the line (leading spaces stripped
// below). No-arg "behavior" (or "beh") prints subcommand help + current
// status, matching the spec's "no-arg = help+status" requirement.
// "pondering", not "thinking": the central serial dispatcher
// (main.cpp's pollSerialDispatcher()) intercepts 'k' unconditionally, even
// mid-word (deliberately -- see its own comment, from the original
// emergency-stop race investigation). "thinking" contains a 'k', so typing
// it would always trigger an emergency stop partway through and corrupt
// the rest of the line -- found via serial validation testing. The
// BehaviorState::THINKING enum name itself is unaffected; only this
// serial-facing token is renamed.
static void printBehaviorHelp() {
  Serial.println(F(
      "[BEHAVIOR] Subcommands: next|manual|idle|curious|listening|pondering|excited|sleeping|status|demo"));
}

static BehaviorState nextBehaviorState(BehaviorState s) {
  switch (s) {
    case BehaviorState::MANUAL: return BehaviorState::IDLE;
    case BehaviorState::IDLE: return BehaviorState::CURIOUS;
    case BehaviorState::CURIOUS: return BehaviorState::LISTENING;
    case BehaviorState::LISTENING: return BehaviorState::THINKING;
    case BehaviorState::THINKING: return BehaviorState::EXCITED;
    case BehaviorState::EXCITED: return BehaviorState::SLEEPING;
    case BehaviorState::SLEEPING: return BehaviorState::MANUAL;
  }
  return BehaviorState::MANUAL;
}

static void dispatchBehaviorCommand(const char *args) {
  while (*args == ' ') args++;
  if (*args == '\0') {
    printBehaviorHelp();
    printBehaviorStatus();
  } else if (strcasecmp(args, "next") == 0) {
    setBehaviorState(nextBehaviorState(getBehaviorState()));
  } else if (strcasecmp(args, "manual") == 0) {
    setBehaviorState(BehaviorState::MANUAL);
  } else if (strcasecmp(args, "idle") == 0) {
    setBehaviorState(BehaviorState::IDLE);
  } else if (strcasecmp(args, "curious") == 0) {
    setBehaviorState(BehaviorState::CURIOUS);
  } else if (strcasecmp(args, "listening") == 0) {
    setBehaviorState(BehaviorState::LISTENING);
  } else if (strcasecmp(args, "pondering") == 0) {
    setBehaviorState(BehaviorState::THINKING);
  } else if (strcasecmp(args, "excited") == 0) {
    setBehaviorState(BehaviorState::EXCITED);
  } else if (strcasecmp(args, "sleeping") == 0) {
    setBehaviorState(BehaviorState::SLEEPING);
  } else if (strcasecmp(args, "status") == 0) {
    printBehaviorStatus();
  } else if (strcasecmp(args, "demo") == 0) {
    startBehaviorDemo();
  } else {
    printBehaviorHelp();
    Serial.printf("[CMD] Unknown 'behavior' subcommand '%s'\n", args);
  }
}

// "speaker" word command -- Stage S2 speaker bring-up (see
// docs/SPEAKER_BRINGUP_PLAN.md). "speaker tone" plays the deliberate,
// conservative bring-up test tone (startSpeakerBringupTone(), see
// include/SpeakerTest.h); "speaker stop" returns to digital silence.
// Deliberately separate from the existing flat 't'/'s'/'low'/.../'loud'
// diagnostic commands -- this is the one namespaced entry point meant to
// be the FIRST sound a human triggers during physical bring-up, distinct
// from that older diagnostic suite. Never touches MusicMotorController,
// Audio Mode, or the microphone.
//
// "speaker t"/"1"/"2"/"3"/"v"/"+"/"-"/"h" are the gain/volume bring-up test
// bench (see SPEAKER_BENCH_* in Config.h and include/SpeakerTest.h for the
// full rationale) -- namespaced here rather than given bare single-char
// tokens because 't'/'s'/'v'/'h'/'+'/'-' are ALL already reserved by other,
// currently-working commands (the original speaker sine/square tests,
// printAudioVisualState, general help, LED brightness), and bare '1'/'2'/'3'
// are live, no-Enter MOTOR test triggers in main.cpp's pollSerialDispatcher
// (IDLE_SWAY/priority-test/breakaway-test, ENABLE_MOTOR_BEHAVIOR_TEST) --
// repurposing any of those would silently break an existing verified
// control or risk firing a physical motor test. "speaker stop" (already
// above) doubles as this bench's stop command.
//
// "speaker fmt1"/"fmt2"/"fmt3"/"fmtstatus" are the Stage S3 buzz/distortion
// A/B diagnostic (see include/SpeakerTest.h) -- three candidate 32-bit I2S
// slot packings (16-bit MSB-justified / 24-bit left-justified / full
// 32-bit), fixed 440Hz/750ms/2% each, for isolating which packing the
// physically-connected MAX98357A reproduces cleanly.
//
// "speaker sweep"/"melody"/"chord"/"noise" are multi-tone bring-up tests
// (see include/SpeakerTest.h) for judging the amplifier + a real speaker
// load more realistically than a single tone -- all at the current bench
// volume except noise, which is independently capped at 10%.
//
// "speaker voltest"/"volquick"/"volstop"/"volstatus" are the automatic
// digital-amplitude ladder diagnostic (see include/SpeakerTest.h) --
// progressively raises amplitude through a fixed sequence of levels,
// playing a short multi-tone diagnostic at each, for judging usable
// loudness/distortion onset/hiss growth/amplifier stability. Fully
// non-blocking, aborts immediately on any I2S write fault.
static void dispatchSpeakerCommand(const char *args) {
  while (*args == ' ') args++;
  if (strcasecmp(args, "tone") == 0) {
    startSpeakerBringupTone();
  } else if (strcasecmp(args, "stop") == 0) {
    stopSpeakerBringupTone();
  } else if (strcmp(args, "t") == 0) {
    startSpeakerBenchT();
  } else if (strcmp(args, "1") == 0) {
    startSpeakerBench1();
  } else if (strcmp(args, "2") == 0) {
    startSpeakerBench2();
  } else if (strcmp(args, "3") == 0) {
    startSpeakerBench3();
  } else if (strcmp(args, "v") == 0) {
    printSpeakerVolume();
  } else if (strcmp(args, "+") == 0) {
    speakerVolumeUp();
  } else if (strcmp(args, "-") == 0) {
    speakerVolumeDown();
  } else if (strncasecmp(args, "volume", 6) == 0 && (args[6] == '\0' || args[6] == ' ')) {
    const char *volArgs = args + 6;
    while (*volArgs == ' ') volArgs++;
    if (*volArgs == '\0') {
      printSpeakerVolume();
    } else if (strcasecmp(volArgs, "up") == 0) {
      speakerVolumeUp();
    } else if (strcasecmp(volArgs, "down") == 0) {
      speakerVolumeDown();
    } else {
      char *endPtr = nullptr;
      long percent = strtol(volArgs, &endPtr, 10);
      if (endPtr != volArgs && *endPtr == '\0' && percent >= 0 && percent <= 100) {
        setSpeakerVolumePercent((uint8_t)percent);
      } else {
        Serial.printf("[CMD] Unknown 'speaker volume' argument '%s' -- try: (none)|up|down|<percent>\n", volArgs);
      }
    }
  } else if (strcmp(args, "h") == 0) {
    printSpeakerBenchHelp();
  } else if (strcasecmp(args, "silencecheck") == 0) {
    startSpeakerSilenceCheck();
  } else if (strcasecmp(args, "carriercheck") == 0) {
    startSpeakerCarrierCheck();
  } else if (strcasecmp(args, "lowmidhigh") == 0) {
    startSpeakerLowMidHigh();
  } else if (strcasecmp(args, "speechtest") == 0) {
    startSpeakerSpeechTest();
  } else if (strcasecmp(args, "musictest") == 0) {
    startSpeakerMusicTest();
  } else if (strcasecmp(args, "sample") == 0) {
    startSpeakerSample();
  } else if (strncasecmp(args, "isolate", 7) == 0 && (args[7] == '\0' || args[7] == ' ')) {
    const char *isoArgs = args + 7;
    while (*isoArgs == ' ') isoArgs++;
    if (strcasecmp(isoArgs, "on") == 0) {
      speakerIsolateOn();
    } else if (strcasecmp(isoArgs, "off") == 0) {
      speakerIsolateOff();
    } else if (strcasecmp(isoArgs, "status") == 0 || *isoArgs == '\0') {
      printSpeakerIsolateStatus();
    } else {
      Serial.printf("[CMD] Unknown 'speaker isolate' argument '%s' -- try: on|off|status\n", isoArgs);
    }
  } else if (strcasecmp(args, "fmt1") == 0) {
    startSpeakerFmt1();
  } else if (strcasecmp(args, "fmt2") == 0) {
    startSpeakerFmt2();
  } else if (strcasecmp(args, "fmt3") == 0) {
    startSpeakerFmt3();
  } else if (strcasecmp(args, "fmtstatus") == 0) {
    printSpeakerFmtStatus();
  } else if (strcasecmp(args, "sweep") == 0) {
    startSpeakerBenchSweep();
  } else if (strcasecmp(args, "melody") == 0) {
    startSpeakerBenchMelody();
  } else if (strcasecmp(args, "chord") == 0) {
    startSpeakerBenchChord();
  } else if (strcasecmp(args, "noise") == 0) {
    startSpeakerBenchNoise();
  } else if (strcasecmp(args, "voltest") == 0) {
    startSpeakerVolTest();
  } else if (strcasecmp(args, "volquick") == 0) {
    startSpeakerVolQuick();
  } else if (strcasecmp(args, "volstop") == 0) {
    stopSpeakerVolTest();
  } else if (strcasecmp(args, "volstatus") == 0) {
    printSpeakerVolStatus();
  } else if (strncasecmp(args, "txchunk", 7) == 0 && (args[7] == '\0' || args[7] == ' ')) {
    const char *arg = args + 7;
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
      printSpeakerTxChunkStatus();
    } else {
      char *endPtr = nullptr;
      long frames = strtol(arg, &endPtr, 10);
      if (endPtr != arg && *endPtr == '\0') setSpeakerTxChunkFrames((int)frames);
      else Serial.printf("[CMD] Unknown 'speaker txchunk' argument '%s' -- try: (none)|<frames>\n", arg);
    }
  } else if (strncasecmp(args, "wav", 3) == 0 && (args[3] == '\0' || args[3] == ' ')) {
    const char *arg = args + 3;
    while (*arg == ' ') arg++;
    if (strncasecmp(arg, "load", 4) == 0 && (arg[4] == '\0' || arg[4] == ' ')) {
      const char *countArg = arg + 4;
      while (*countArg == ' ') countArg++;
      char *endPtr = nullptr;
      long byteCount = strtol(countArg, &endPtr, 10);
      if (endPtr != countArg && *endPtr == '\0' && byteCount > 0) startBenchAudioLoad((uint32_t)byteCount);
      else Serial.printf("[CMD] Unknown 'speaker wav load' argument '%s' -- try: <byteCount>\n", countArg);
    } else if (strcasecmp(arg, "play") == 0) {
      startBenchAudioPlay(false);
    } else if (strcasecmp(arg, "loop") == 0) {
      startBenchAudioPlay(true);
    } else if (strcasecmp(arg, "stop") == 0) {
      stopSpeakerBringupTone();  // same underlying "stop whatever's playing" as 'speaker stop' -- thin alias, not a second implementation
    } else if (strcasecmp(arg, "abort") == 0) {
      // Operator escape hatch. Routes through the same DRAIN path as every
      // other failure, so residual PCM still cannot reach the command parser
      // -- see BenchAudio.h's safety invariant.
      abortBenchAudioLoad("operator-abort");
    } else if (strcasecmp(arg, "status") == 0 || *arg == '\0') {
      printBenchAudioStatus();
    } else {
      Serial.printf("[CMD] Unknown 'speaker wav' subcommand '%s' -- try: load <bytes>|play|loop|abort|status\n", arg);
    }
  } else {
    Serial.printf(
        "[CMD] Unknown 'speaker' subcommand '%s' -- try: "
        "tone|stop|t|1|2|3|volume|v|+|-|h|fmt1|fmt2|fmt3|fmtstatus|sweep|melody|chord|lowmidhigh|"
        "speechtest|musictest|sample|noise|silencecheck|carriercheck|isolate|"
        "voltest|volquick|volstop|volstatus|wav|txchunk\n",
        args);
  }
}

// "audiomode" word command -- the serial-facing equivalent of Button4's
// long-hold gesture (see setUserAudioModeEnabled() above). A development/
// testing convenience only; normal users operate Audio Mode via the
// physical button and never need this. "audiomode status" (or bare
// "audiomode") reports ON/OFF/PARTIAL the same way 'status' does, so a
// partial state left over from independent 'x' / 'musicmotor on|off' use
// is never mistaken for full Audio Mode.
static void dispatchAudioModeCommand(const char *args) {
  while (*args == ' ') args++;
  if (strcasecmp(args, "on") == 0) {
    setUserAudioModeEnabled(true);
  } else if (strcasecmp(args, "off") == 0) {
    setUserAudioModeEnabled(false);
  } else if (strcasecmp(args, "status") == 0 || *args == '\0') {
    bool motorOn = isMusicMotorControllerActive();
    const char *state = (audioOverlayEnabled && motorOn)      ? "ON"
                         : (!audioOverlayEnabled && !motorOn)  ? "OFF"
                                                                : "PARTIAL";
    Serial.printf("[AUDIO MODE] %s | LED overlay=%s MusicMotor=%s\n", state, audioOverlayEnabled ? "ON" : "OFF",
                  motorOn ? "ON" : "OFF");
  } else {
    Serial.printf("[CMD] Unknown 'audiomode' subcommand '%s' -- try: on|off|status\n", args);
  }
}

// "musicmotor" word command -- see include/MusicMotorController.h. `args`
// is whatever follows "musicmotor" in the line (leading spaces stripped
// below). Tuning subcommands ("slow"/"fast"/"hitthreshold"/"beatthreshold"/
// "accel"/"hold"/"decel") each take one trailing numeric value and are
// temporary physical-tuning aids -- values do not persist through reboot.
static void dispatchMusicMotorCommand(const char *args) {
  while (*args == ' ') args++;
  if (strcasecmp(args, "on") == 0) {
    musicMotorEnable();
    return;
  } else if (strcasecmp(args, "off") == 0) {
    musicMotorDisable();
    return;
  } else if (strcasecmp(args, "status") == 0) {
    musicMotorPrintStatus();
    return;
  } else if (strcasecmp(args, "intensity") == 0) {
    musicMotorPrintIntensity();
    return;
  } else if (strcasecmp(args, "motion") == 0) {
    musicMotorPrintMotion();
    return;
  } else if (strcasecmp(args, "summary") == 0) {
    musicMotorPrintSummary();
    return;
  } else if (strncasecmp(args, "test", 4) == 0 && (args[4] == '\0' || args[4] == ' ')) {
    // "musicmotor test" / "musicmotor test stop" -- one-command physical
    // validation setup/teardown. No other subcommands under "test".
    const char *testArg = args + 4;
    while (*testArg == ' ') testArg++;
    if (*testArg == '\0') {
      musicMotorEnterTestMode();
    } else if (strcasecmp(testArg, "stop") == 0) {
      musicMotorExitTestMode();
    } else {
      Serial.printf("[CMD] Unknown 'musicmotor test' subcommand '%s' -- try: (none)|stop\n", testArg);
    }
    return;
  } else if (strcasecmp(args, "spin") == 0) {
    musicMotorTriggerSpin();
    return;
  } else if (strncasecmp(args, "dropdetect", 10) == 0 && (args[10] == '\0' || args[10] == ' ')) {
    // "musicmotor dropdetect on|off" -- Revision 9 relative-drop A/B
    // toggle, same word-subcommand shape as "musicmotor debug".
    const char *dropArg = args + 10;
    while (*dropArg == ' ') dropArg++;
    if (strcasecmp(dropArg, "on") == 0) {
      musicMotorSetRelativeDropEnabled(true);
    } else if (strcasecmp(dropArg, "off") == 0) {
      musicMotorSetRelativeDropEnabled(false);
    } else {
      Serial.printf("[CMD] Unknown 'musicmotor dropdetect' subcommand '%s' -- try: on|off\n", dropArg);
    }
    return;
  } else if (strncasecmp(args, "debug", 5) == 0 && (args[5] == '\0' || args[5] == ' ')) {
    // "musicmotor debug on|off|status" -- a word sub-argument, not a
    // numeric value, so handled here rather than falling into the generic
    // "<name> <number>" parser below.
    const char *debugArg = args + 5;
    while (*debugArg == ' ') debugArg++;
    if (strcasecmp(debugArg, "on") == 0) {
      musicMotorSetDebugLogging(true);
    } else if (strcasecmp(debugArg, "off") == 0) {
      musicMotorSetDebugLogging(false);
    } else if (strcasecmp(debugArg, "status") == 0) {
      musicMotorPrintDebugStatus();
    } else {
      Serial.printf("[CMD] Unknown 'musicmotor debug' subcommand '%s' -- try: on|off|status\n", debugArg);
    }
    return;
  } else if (strncasecmp(args, "dynamics", 8) == 0 && (args[8] == '\0' || args[8] == ' ')) {
    // "musicmotor dynamics status" -- Revision 10 config surface.
    const char *dynArg = args + 8;
    while (*dynArg == ' ') dynArg++;
    if (strcasecmp(dynArg, "status") == 0) {
      musicMotorPrintDynamicsStatus();
    } else {
      Serial.printf("[CMD] Unknown 'musicmotor dynamics' subcommand '%s' -- try: status\n", dynArg);
    }
    return;
  } else if (strncasecmp(args, "quietmotion", 11) == 0 && (args[11] == '\0' || args[11] == ' ')) {
    // "musicmotor quietmotion on|off" -- Revision 10 QUIET_BUILDUP toggle.
    const char *qmArg = args + 11;
    while (*qmArg == ' ') qmArg++;
    if (strcasecmp(qmArg, "on") == 0) {
      musicMotorSetQuietBuildupMotionEnabled(true);
    } else if (strcasecmp(qmArg, "off") == 0) {
      musicMotorSetQuietBuildupMotionEnabled(false);
    } else {
      Serial.printf("[CMD] Unknown 'musicmotor quietmotion' subcommand '%s' -- try: on|off\n", qmArg);
    }
    return;
  }

  // Remaining subcommands are "<name> <number>" -- split on the first space.
  const char *space = strchr(args, ' ');
  size_t nameLen = space ? (size_t)(space - args) : strlen(args);
  const char *valueStr = space ? space + 1 : "";
  while (*valueStr == ' ') valueStr++;

  auto nameIs = [&](const char *name) { return strlen(name) == nameLen && strncasecmp(args, name, nameLen) == 0; };

  if (nameIs("slow")) {
    musicMotorSetSlowPercent((uint8_t)constrain((int)strtol(valueStr, nullptr, 10), 0, 100));
  } else if (nameIs("fast")) {
    musicMotorSetFastPercent((uint8_t)constrain((int)strtol(valueStr, nullptr, 10), 0, 100));
  } else if (nameIs("hitthreshold")) {
    musicMotorSetStrongHitThreshold((float)atof(valueStr));
  } else if (nameIs("beatthreshold")) {
    musicMotorSetBeatThreshold((float)atof(valueStr));
  } else if (nameIs("accel")) {
    musicMotorSetAccelMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("reversecoast")) {
    musicMotorSetReverseCoastMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("hold")) {
    musicMotorSetHoldMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("decel")) {
    musicMotorSetDecelMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("lowthreshold")) {
    musicMotorSetLowThreshold((float)atof(valueStr));
  } else if (nameIs("mediumthreshold")) {
    musicMotorSetMediumThreshold((float)atof(valueStr));
  } else if (nameIs("highthreshold")) {
    musicMotorSetHighThreshold((float)atof(valueStr));
  } else if (nameIs("peakthreshold") || nameIs("bandpeak")) {
    // "bandpeak" is an alias for "peakthreshold" -- both update the exact
    // same tunablePeakThreshold variable via the same setter (which also
    // owns the low<medium<high<peak<=1.0 ordering validation), never a
    // separate value. See MusicMotorController.cpp's musicMotorSetPeakThreshold().
    musicMotorSetPeakThreshold((float)atof(valueStr));
  } else if (nameIs("spintime")) {
    musicMotorSetSpinTimeMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("spincooldown")) {
    musicMotorSetSpinCooldownMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("rotationhold")) {
    musicMotorSetMinRotationHoldMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("switchchance")) {
    musicMotorSetSwitchChancePercent((uint8_t)constrain((int)strtol(valueStr, nullptr, 10), 0, 100));
  } else if (nameIs("switchcooldown")) {
    musicMotorSetSwitchCooldownMs((uint32_t)strtoul(valueStr, nullptr, 10));
  } else if (nameIs("switchlimit")) {
    musicMotorSetSwitchLimit((uint8_t)constrain((int)strtol(valueStr, nullptr, 10), 0, 255));
  } else {
    Serial.printf(
        "[CMD] Unknown 'musicmotor' subcommand '%s' -- try: on|off|status|intensity|motion|summary|test|test stop|spin|"
        "slow|fast|hitthreshold|beatthreshold|accel|reversecoast|hold|decel|lowthreshold|mediumthreshold|highthreshold|peakthreshold "
        "(alias: bandpeak)|spintime|spincooldown|rotationhold|switchchance|switchcooldown|switchlimit|debug "
        "on|off|status|dropdetect on|off|dynamics status|quietmotion on|off\n",
        args);
  }
}

static void dispatchCommand(const char *cmd) {
  size_t len = strlen(cmd);
  if (len == 1) {
    switch (tolower((unsigned char)cmd[0])) {
      case 'n': advanceBaseEffect(1); return;
      case 'p': advanceBaseEffect(-1); return;
      case 'o': advanceOverlayMode(); return;
      case 'x': toggleOverlayOffOn(); return;
      case '+': brightnessUp(); return;
      case '-': brightnessDown(); return;
      case 'm': toggleMute(); return;
      case 'd': printAudioDiagnostics(); return;
      case 'h': printHelp(); return;
      // Diagnostic-only: force a cue in isolation, without touching overlay
      // state, to separate cue-rendering bugs from button/overlay logic.
      case 'g': startVisualCue(VisualCueType::OVERLAY_ENABLED, millis()); return;
      case 'r': startVisualCue(VisualCueType::OVERLAY_DISABLED, millis()); return;
      // Diagnostic-only: raw/debounced Button4 transition trace, for
      // isolating input-detection issues from overlay/cue logic.
      case 'b':
        button4DebugEnabled = !button4DebugEnabled;
        Serial.println(button4DebugEnabled ? F("[BUTTON4 DEBUG] ON") : F("[BUTTON4 DEBUG] OFF"));
        return;
      case 'a': toggleAutoShowcase(); return;
      case 'c':
        if (currentBaseEffect == BaseEffect::AUTO_SHOWCASE) {
          autoShowcaseForceNext(millis());
          Serial.println(F("[AUTO_SHOWCASE] Forced next effect"));
        } else {
          Serial.println(F("[CMD] 'c' only applies while AUTO_SHOWCASE is active (see 'a')"));
        }
        return;
      case 'v': printAudioVisualState(); return;
      // Speaker diagnostic suite -- Enter-terminated word commands, not
      // reserved immediate bytes in main.cpp's dispatcher (unlike an
      // earlier revision of this feature): 't'/'s' being reserved-and-
      // immediate meant the very first byte of any WORD command starting
      // with 't'/'s' -- including the pre-existing "status" and this
      // suite's own "sweep" -- was intercepted before a pending line
      // existed to route it through instead, silently corrupting the rest
      // of the word (e.g. "sweep" fired the 's' square-wave test, then
      // dispatched the leftover "weep" as an unknown command). Moving
      // both here removes the collision at its root; the only user-visible
      // change is that 't'/'s' now need Enter, matching every other
      // command in this suite.
      case 't': startSpeakerTestTone(); return;
      case 's': startSpeakerSquareWaveTest(); return;
      default: break;
    }
    Serial.printf("[CMD] Unknown command '%c' -- press 'h' for help\n", cmd[0]);
    return;
  }

  if (strcasecmp(cmd, "effects") == 0) printEffectsList();
  else if (strcasecmp(cmd, "overlays") == 0) printOverlaysList();
  else if (strcasecmp(cmd, "status") == 0) printStatus();
  else if (strncasecmp(cmd, "micdiag", 7) == 0 && (cmd[7] == '\0' || cmd[7] == ' ')) {
    const char *arg = cmd + 7;
    while (*arg == ' ') arg++;
    if (strcasecmp(arg, "on") == 0) setMicDiagEnabled(true);
    else if (strcasecmp(arg, "off") == 0) setMicDiagEnabled(false);
    else Serial.printf("[CMD] Unknown 'micdiag' subcommand '%s' -- try: on|off\n", arg);
  }
  // Deep diagnostics, on demand only (see main.cpp's setup() comment) --
  // 'run' is the only subcommand; no timing/state dependency on normal
  // boot, safe to invoke any time nothing else owns the motor/strip.
  else if (strncasecmp(cmd, "hardwaretest", 12) == 0 && (cmd[12] == '\0' || cmd[12] == ' ')) {
    const char *arg = cmd + 12;
    while (*arg == ' ') arg++;
    if (strcasecmp(arg, "run") == 0) runHardwareTestSequence(strip);
    else Serial.printf("[CMD] Unknown 'hardwaretest' subcommand '%s' -- try: run\n", arg);
  }
  else if (strncasecmp(cmd, "micretest", 9) == 0 && (cmd[9] == '\0' || cmd[9] == ' ')) {
    const char *arg = cmd + 9;
    while (*arg == ' ') arg++;
    if (strcasecmp(arg, "run") == 0) runMicRetest();
    else Serial.printf("[CMD] Unknown 'micretest' subcommand '%s' -- try: run\n", arg);
  }
  // Mic Record/Playback V1 (MicRecorder.h) -- operator-controlled capture into
  // PSRAM and playback through the existing validated speaker path. Same
  // "explicit only, never automatic" discipline as hardwaretest/micretest.
  //
  // The word-boundary test matters here: "record" is a strict prefix of
  // "recordtest", so a bare strncasecmp(cmd, "record", 6) would swallow the
  // legacy command too. Requiring cmd[6] to be end-of-string or a space keeps
  // the two dispatchable independently regardless of clause order -- the same
  // pattern 'speaker wav' already uses.
  else if (strncasecmp(cmd, "record", 6) == 0 && (cmd[6] == '\0' || cmd[6] == ' ')) {
    const char *arg = cmd + 6;
    while (*arg == ' ') arg++;
    if (strcasecmp(arg, "start") == 0) {
      startMicRecording();
    } else if (strcasecmp(arg, "stop") == 0) {
      stopMicRecording();
    } else if (strncasecmp(arg, "play", 4) == 0 && (arg[4] == '\0' || arg[4] == ' ')) {
      const char *gainArg = arg + 4;
      while (*gainArg == ' ') gainArg++;
      if (*gainArg == '\0') {
        startMicRecordPlayback(1.0f);
      } else {
        char *endPtr = nullptr;
        float parsed = strtof(gainArg, &endPtr);
        if (endPtr != gainArg && *endPtr == '\0' && parsed > 0.0f) startMicRecordPlayback(parsed);
        else Serial.printf("[CMD] Unknown 'record play' gain '%s' -- try: (none)|<positive number>\n", gainArg);
      }
    } else if (strcasecmp(arg, "status") == 0 || *arg == '\0') {
      printMicRecorderStatus();
    } else {
      Serial.printf("[CMD] Unknown 'record' subcommand '%s' -- try: start|stop|play [gain]|status\n", arg);
    }
  }
  // Legacy blocking capture, superseded by 'record start'/'record stop' but
  // retained during bring-up so a suspect non-blocking capture can be A/B'd
  // against a known-good blocking one. Shares the same buffer and playback path.
  else if (strcasecmp(cmd, "recordtest") == 0) {
    startMicRecordTest();
  }
  else if (strncasecmp(cmd, "playrecording", 13) == 0 && (cmd[13] == '\0' || cmd[13] == ' ')) {
    const char *arg = cmd + 13;
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
      startMicRecordPlayback(1.0f);
    } else {
      char *endPtr = nullptr;
      float parsed = strtof(arg, &endPtr);
      if (endPtr != arg && *endPtr == '\0' && parsed > 0.0f) startMicRecordPlayback(parsed);
      else Serial.printf("[CMD] Unknown 'playrecording' gain '%s' -- try: (none)|<positive number>\n", arg);
    }
  }
  else if (strncasecmp(cmd, "motion", 6) == 0 && (cmd[6] == '\0' || cmd[6] == ' ')) dispatchMotionCommand(cmd + 6);
  else if (strncasecmp(cmd, "behavior", 8) == 0 && (cmd[8] == '\0' || cmd[8] == ' ')) dispatchBehaviorCommand(cmd + 8);
  else if (strncasecmp(cmd, "beh", 3) == 0 && (cmd[3] == '\0' || cmd[3] == ' ')) dispatchBehaviorCommand(cmd + 3);
  else if (strncasecmp(cmd, "musicmotor", 10) == 0 && (cmd[10] == '\0' || cmd[10] == ' '))
    dispatchMusicMotorCommand(cmd + 10);
  else if (strncasecmp(cmd, "audiomode", 9) == 0 && (cmd[9] == '\0' || cmd[9] == ' '))
    dispatchAudioModeCommand(cmd + 9);
  else if (strncasecmp(cmd, "speaker", 7) == 0 && (cmd[7] == '\0' || cmd[7] == ' '))
    dispatchSpeakerCommand(cmd + 7);
  // Speaker diagnostic suite word commands (see include/SpeakerTest.h) --
  // ordinary Enter-terminated word commands, matching "motion"/"behavior"
  // ('t'/'s' are single-char but ALSO Enter-terminated -- see this file's
  // own case 't'/case 's' labels above for why they moved out of
  // main.cpp's immediate-byte dispatcher).
  else if (strcasecmp(cmd, "low") == 0) startSpeakerLowTest();
  else if (strcasecmp(cmd, "mid") == 0) startSpeakerMidTest();
  else if (strcasecmp(cmd, "high") == 0) startSpeakerHighTest();
  else if (strcasecmp(cmd, "sweep") == 0) startSpeakerSweepTest();
  else if (strcasecmp(cmd, "melody") == 0) startSpeakerMelodyTest();
  else if (strcasecmp(cmd, "beep") == 0) startSpeakerBeepTest();
  else if (strcasecmp(cmd, "noise") == 0) startSpeakerNoiseTest();
  else if (strcasecmp(cmd, "loud") == 0) startSpeakerLoudTest();
  // Procedural music player -- see include/SpeakerTest.h. "stopmusic" is
  // checked as its own full word (not a "music" prefix) so it doesn't
  // collide with "music1".."music4".
  else if (strcasecmp(cmd, "music1") == 0) startSpeakerMusic1();
  else if (strcasecmp(cmd, "music2") == 0) startSpeakerMusic2();
  else if (strcasecmp(cmd, "music3") == 0) startSpeakerMusic3();
  else if (strcasecmp(cmd, "music4") == 0) startSpeakerMusic4();
  else if (strcasecmp(cmd, "stopmusic") == 0) stopSpeakerMusic();
  // Motor PWM calibration test -- see include/MotorPwmCalibration.h. Word
  // commands, Enter-terminated like every other multi-char command here;
  // 'm' itself stays the existing single-char mute toggle (see the len==1
  // switch above) since these are only checked once len>1.
  else if (strcasecmp(cmd, "mf") == 0) motorCalSelectDirection(MotorCalDirection::FORWARD);
  else if (strcasecmp(cmd, "mr") == 0) motorCalSelectDirection(MotorCalDirection::REVERSE);
  else if (strcasecmp(cmd, "mstop") == 0) {
    motorCalStop();
    cancelDanceEngine();  // 'mstop' is a universal "stop the motor now" -- also cancels DanceEngine and
    cancelMusicMotorController();  // MusicMotorController if either happened to own the motor (silent/idempotent
                                     // no-op if they didn't)
  }
  else if (strcasecmp(cmd, "mramp") == 0) motorCalStartRamp();
  else if (strcasecmp(cmd, "mcycle") == 0) motorCalStartCycle();
  else if (strcasecmp(cmd, "mkick") == 0) motorCalToggleKick();
  else if (strcasecmp(cmd, "mstatus") == 0) motorCalPrintStatus();
  // Dance Engine -- see include/DanceEngine.h. Superseded by
  // MusicMotorController; these commands only exist in a build with
  // ENABLE_LEGACY_DANCE_ENGINE set (see DanceEngine.h). Word commands,
  // Enter-terminated like every other multi-char command here.
#if ENABLE_LEGACY_DANCE_ENGINE
  else if (strcasecmp(cmd, "danceon") == 0) danceEngineEnable();
  else if (strcasecmp(cmd, "danceoff") == 0) danceEngineDisable();
  else if (strcasecmp(cmd, "dancestatus") == 0) danceEnginePrintStatus();
  else if (strcasecmp(cmd, "dancetestoff") == 0) danceEngineStopTest();
  else if (strcasecmp(cmd, "dancetest") == 0) danceEngineStartTest();
  else if (strcasecmp(cmd, "dancequiet") == 0) danceEngineSimQuiet();
  else if (strcasecmp(cmd, "dancemid") == 0) danceEngineSimMid();
  else if (strcasecmp(cmd, "dancehigh") == 0) danceEngineSimHigh();
  else if (strcasecmp(cmd, "dancepeak") == 0) danceEngineSimPeak();
#endif
  else if ((cmd[0] == 'm' || cmd[0] == 'M') && len > 1 && isdigit((unsigned char)cmd[1])) {
    bool allDigits = true;
    for (size_t i = 1; i < len; i++) {
      if (!isdigit((unsigned char)cmd[i])) { allDigits = false; break; }
    }
    long percent = allDigits ? strtol(cmd + 1, nullptr, 10) : -1;
    if (allDigits && percent >= 1 && percent <= 100) {
      motorCalManualSpeed((uint8_t)percent);
    } else {
      Serial.printf("[CMD] Motor speed must be 'm' + 1-100 (got '%s')\n", cmd);
    }
  }
  else Serial.printf("[CMD] Unknown command '%s' -- press 'h' for help\n", cmd);
}

// Fed one byte at a time by main.cpp's pollSerialDispatcher() -- the ONLY
// place in the whole program that calls Serial.read()/available() (see
// docs/DRV8833_MOTOR_BRINGUP.md, command-5 emergency-stop investigation).
// This function must never read Serial itself: an earlier version of this
// file independently drained Serial in its own while loop, racing
// main.cpp's motor/LED interceptor for the same byte stream -- proven (via
// temporary instrumentation) to occasionally steal 'k' before the
// interceptor ever saw it, since the two loops ran at different points in
// the same loop() iteration with an unbounded byte-arrival gap between
// them. Routing every byte through one owner removes that race entirely
// rather than shrinking its window. Implements the same Enter-terminated
// line buffering as before, just byte-at-a-time instead of self-driven.
void feedSerialByte(char c) {
  if (c == '\r') return;
  if (c == '\n') {
    lineBuf[lineLen] = '\0';
    if (lineLen > 0) dispatchCommand(lineBuf);
    lineLen = 0;
    return;
  }
  if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = c;
}

// Discards any partially-typed word-command line without dispatching it.
// Used by main.cpp's emergency-stop latch so a line interrupted mid-type
// (e.g. "stat" before 'k' arrives) can't silently combine with later
// input into an unintended command.
void clearPendingSerialLine() { lineLen = 0; }

// True while a word-command line is mid-type (bytes received, no '\n'
// yet). main.cpp's dispatcher uses this so a byte that would otherwise
// look like a reserved single-char motor command (e.g. the 'f' inside
// "effects") is routed here instead of intercepted, as long as it's really
// the continuation of an in-progress word -- see that dispatcher's
// comment for the full reasoning ('k' itself is the one exception: it
// stays reserved unconditionally, even mid-word).
bool isSerialLinePending() { return lineLen > 0; }

// ============================================================================
// Public API
// ============================================================================
void initControls() {
  pinMode(BUTTON_MODE_PIN, INPUT_PULLUP);
  pinMode(BUTTON_MUTE_PIN, INPUT_PULLUP);
  pinMode(BUTTON_BRIGHTNESS_PIN, INPUT_PULLUP);
  pinMode(BUTTON4_PIN, INPUT_PULLUP);

  Serial.println(F("[BUTTON] GPIO10 using INPUT_PULLUP (Mode: press=next LED mode + next overlay mode, double-press=previous LED mode)"));
  Serial.println(F("[BUTTON] GPIO11 using INPUT_PULLUP (Mute: toggles LED output off/on)"));
  Serial.println(F("[BUTTON] GPIO17 using INPUT_PULLUP (Brightness: press=next level)"));
  Serial.println(F("[BUTTON] GPIO5 using INPUT_PULLUP (Button4: short press=toggle LED audio overlay ON/OFF, long press=toggle unified Audio Mode -- LED overlay + MusicMotorController)"));

  setBaseEffect(currentBaseEffect);
  resetAudioOverlayState(selectedOverlayMode, millis());
  Serial.printf("[AUDIO] Selected audio overlay: %s\n", AUDIO_OVERLAY_NAMES[(uint8_t)selectedOverlayMode]);
  Serial.printf("[AUDIO] Audio overlay enabled: %s\n", audioOverlayEnabled ? "YES" : "NO");
  Serial.printf("[BRIGHTNESS] %d%% | raw=%d\n", currentBrightnessPercent, percentToRaw(currentBrightnessPercent));
  printHelp();
}

void updateControls(unsigned long now) {
  handleModeButton(now);
  handleMuteButton();
  handleBrightnessButton();
  handleButton4(now);
  // Serial is no longer polled here -- main.cpp's pollSerialDispatcher()
  // is the single owner of Serial.read()/available() and calls
  // feedSerialByte() for every byte it doesn't claim itself. See that
  // function's comment for why (a former independent poll here raced it).
}

BaseEffect getCurrentBaseEffect() { return currentBaseEffect; }

// See Controls.h for the full contract. Bounds-checked defensively even
// though LinkManager's own nameToBaseEffect() lookup already only ever
// resolves one of the real names -- never trust a cross-module caller's
// range without a local check too.
void requestBaseEffect(BaseEffect effect) {
  if ((uint8_t)effect >= NUM_BASE_EFFECTS) return;
  setBaseEffect(effect);
}
AudioOverlay getCurrentAudioOverlay() { return audioOverlayEnabled ? selectedOverlayMode : AudioOverlay::OFF; }
AudioOverlay getSelectedOverlayMode() { return selectedOverlayMode; }
bool isAudioOverlayEnabled() { return audioOverlayEnabled; }
bool isMuted() { return muted; }
// Best-effort only -- there is no single "index" once brightness can be
// an arbitrary touchscreen-set percentage; returns the nearest preset's
// index for any callers that still want a coarse bucket (none currently
// do -- kept for interface stability). Never used to derive raw/percent.
uint8_t getBrightnessIndex() {
  uint8_t best = 0;
  int bestDiff = 256;
  for (uint8_t i = 0; i < NUM_BRIGHTNESS_LEVELS; i++) {
    int diff = abs((int)BRIGHTNESS_PERCENTS[i] - (int)currentBrightnessPercent);
    if (diff < bestDiff) { bestDiff = diff; best = i; }
  }
  return best;
}
uint8_t getBrightnessRaw() { return percentToRaw(currentBrightnessPercent); }
uint8_t getBrightnessPercent() { return currentBrightnessPercent; }

// See Controls.h for the full contract.
bool setBrightnessPercent(uint8_t pct) {
  if (pct < BRIGHTNESS_PERCENTS[0] || pct > BRIGHTNESS_PERCENTS[NUM_BRIGHTNESS_LEVELS - 1]) return false;
  if (currentBrightnessPercent == pct) return true;  // idempotent no-op, still a valid request
  currentBrightnessPercent = pct;
  Serial.printf("[BRIGHTNESS] %d%% | raw=%d\n", currentBrightnessPercent, percentToRaw(currentBrightnessPercent));
  return true;
}

// Standalone LED-only control for LinkManager (touchscreen "Audio
// Reactive" toggle). Always succeeds (no ownership conflict exists for
// LEDs alone) -- fires the SAME green/double-red cue physical Button4's
// short press uses, exactly once, only if the state actually changes
// (idempotent request = silent no-op, no redundant cue).
bool setAudioReactiveLedsEnabled(bool enabled) {
  bool wasEnabled = audioOverlayEnabled;
  unsigned long now = millis();
  setAudioOverlayEnabledInternal(enabled, now);
  if (audioOverlayEnabled != wasEnabled) {
    if (audioOverlayEnabled) {
      startVisualCue(VisualCueType::OVERLAY_ENABLED, now);
      Serial.println(F("[CUE] Audio overlay enabled (green flash)"));
    } else {
      startVisualCue(VisualCueType::OVERLAY_DISABLED, now);
      Serial.println(F("[CUE] Audio overlay disabled (double red flash)"));
    }
  }
  return true;
}

bool isAudioReactiveMotorEnabled() { return isMusicMotorControllerActive(); }

// Standalone motor-only control for LinkManager (touchscreen "Audio
// Motor" toggle) -- deliberately NOT setUserAudioModeEnabled(), which
// intentionally couples both halves. Calls the exact same
// applyAudioReactiveMotorCore() mechanism setUserAudioModeEnabled() uses
// for its own motor half (one motor-enable code path, not a second
// engine), with the same ownership/safety checks, then fires its own
// green/double-red cue (or AUDIO_MODE_BLOCKED on rejection) since this
// standalone request IS the whole transition, not one half of a
// coordinated pair. Idempotent request = silent no-op, no redundant cue.
bool setAudioReactiveMotorEnabled(bool enabled) {
  bool wasActive = isMusicMotorControllerActive();
  bool ok = applyAudioReactiveMotorCore(enabled);
  unsigned long now = millis();
  if (!ok) {
    startVisualCue(VisualCueType::AUDIO_MODE_BLOCKED, now);
    return false;
  }
  bool nowActive = isMusicMotorControllerActive();
  if (nowActive != wasActive) {
    if (nowActive) {
      startVisualCue(VisualCueType::OVERLAY_ENABLED, now);
      Serial.println(F("[CUE] Audio motor enabled (green flash)"));
    } else {
      startVisualCue(VisualCueType::OVERLAY_DISABLED, now);
      Serial.println(F("[CUE] Audio motor disabled (double red flash)"));
    }
  }
  return true;
}
