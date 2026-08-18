#include "VisualCue.h"

struct CuePhase {
  bool on;
  uint32_t durationMs;
  const char *label; // for the [CUE] transition diagnostics only
};

// ENABLED: leading black (cuts cleanly away from whatever the base effect
// was showing, so the cue can't visually blend into the prior frame),
// then one deliberate green flash, then a short recovery gap.
static const CuePhase ENABLED_PHASES[] = {
    {false, 60, "OFF"},
    {true, 300, "GREEN"},
    {false, 120, "OFF"},
};
// DISABLED: same leading black, then two distinct red flashes separated
// by a clearly-off gap, then a short recovery gap.
static const CuePhase DISABLED_PHASES[] = {
    {false, 60, "OFF"},
    {true, 180, "RED"},
    {false, 140, "OFF"},
    {true, 180, "RED"},
    {false, 120, "OFF"},
};

// MOTOR_AUDIO_REACTIVE_ON/OFF: single-flash shape identical to
// ENABLED_PHASES (one deliberate flash, not the double-flash DISABLED
// pattern) -- these confirm the expressive-motion audio-reactive motor
// mode specifically, distinct from the LED-overlay cues above, so reusing
// DISABLED's double-flash shape for a single on/off pair would blur that
// distinction rather than reduce it.
static const CuePhase MOTOR_ON_PHASES[] = {
    {false, 60, "OFF"},
    {true, 300, "PURPLE"},
    {false, 120, "OFF"},
};
static const CuePhase MOTOR_OFF_PHASES[] = {
    {false, 60, "OFF"},
    {true, 300, "GOLD"},
    {false, 120, "OFF"},
};

// AUDIO_MODE_BLOCKED: three quick white flashes -- distinct in both count
// and color from every ON/OFF confirmation cue above, so a rejected Audio
// Mode activation can never be mistaken for a successful one.
static const CuePhase BLOCKED_PHASES[] = {
    {false, 60, "OFF"},
    {true, 110, "WHITE"},
    {false, 90, "OFF"},
    {true, 110, "WHITE"},
    {false, 90, "OFF"},
    {true, 110, "WHITE"},
    {false, 120, "OFF"},
};

// Fully saturated -- physical testing showed the previous desaturated
// tones ({40,200,90} / {210,45,35}) read as dim/muddy rather than clearly
// green/red, especially at the (then-lower) brightness cap.
static const RGB8 ENABLED_COLOR = {0, 255, 0};  // pure green
static const RGB8 DISABLED_COLOR = {255, 0, 0}; // pure red
static const RGB8 MOTOR_ON_COLOR = {128, 0, 255};  // clear purple
static const RGB8 MOTOR_OFF_COLOR = {255, 160, 0}; // clear warm gold
static const RGB8 BLOCKED_COLOR = {255, 255, 255}; // pure white

struct VisualCueState {
  VisualCueType type = VisualCueType::NONE;
  uint8_t phase = 0;
  uint32_t phaseStartedMs = 0;
  bool active = false;
};
static VisualCueState cue;

// One-slot pending request -- see startVisualCue()'s comment below for
// why this exists (root cause of the "rapid-toggle cue sometimes never
// visibly flashes" bug: multiple UART commands drained in a single
// updateLinkManager() call, all calling startVisualCue() well inside one
// FRAME_INTERVAL_MS render tick, previously committed instantly and
// could overwrite each other before renderVisualCue() ever painted a
// single frame of the earlier one).
static bool pendingCueSet = false;
static VisualCueType pendingCueType = VisualCueType::NONE;

static const CuePhase *phasesFor(VisualCueType type, uint8_t &count) {
  switch (type) {
    case VisualCueType::OVERLAY_ENABLED:
      count = sizeof(ENABLED_PHASES) / sizeof(ENABLED_PHASES[0]);
      return ENABLED_PHASES;
    case VisualCueType::OVERLAY_DISABLED:
      count = sizeof(DISABLED_PHASES) / sizeof(DISABLED_PHASES[0]);
      return DISABLED_PHASES;
    case VisualCueType::MOTOR_AUDIO_REACTIVE_ON:
      count = sizeof(MOTOR_ON_PHASES) / sizeof(MOTOR_ON_PHASES[0]);
      return MOTOR_ON_PHASES;
    case VisualCueType::MOTOR_AUDIO_REACTIVE_OFF:
      count = sizeof(MOTOR_OFF_PHASES) / sizeof(MOTOR_OFF_PHASES[0]);
      return MOTOR_OFF_PHASES;
    case VisualCueType::AUDIO_MODE_BLOCKED:
      count = sizeof(BLOCKED_PHASES) / sizeof(BLOCKED_PHASES[0]);
      return BLOCKED_PHASES;
    case VisualCueType::NONE:
      break;
  }
  count = 0;
  return nullptr;
}

static const char *cueTypeName(VisualCueType type) {
  switch (type) {
    case VisualCueType::OVERLAY_ENABLED: return "AUDIO_ENABLED";
    case VisualCueType::OVERLAY_DISABLED: return "AUDIO_DISABLED";
    case VisualCueType::MOTOR_AUDIO_REACTIVE_ON: return "MOTOR_AUDIO_REACTIVE_ON";
    case VisualCueType::MOTOR_AUDIO_REACTIVE_OFF: return "MOTOR_AUDIO_REACTIVE_OFF";
    case VisualCueType::AUDIO_MODE_BLOCKED: return "AUDIO_MODE_BLOCKED";
    case VisualCueType::NONE: break;
  }
  return "NONE";
}

static RGB8 colorFor(VisualCueType type) {
  switch (type) {
    case VisualCueType::OVERLAY_ENABLED: return ENABLED_COLOR;
    case VisualCueType::OVERLAY_DISABLED: return DISABLED_COLOR;
    case VisualCueType::MOTOR_AUDIO_REACTIVE_ON: return MOTOR_ON_COLOR;
    case VisualCueType::MOTOR_AUDIO_REACTIVE_OFF: return MOTOR_OFF_COLOR;
    case VisualCueType::AUDIO_MODE_BLOCKED: return BLOCKED_COLOR;
    case VisualCueType::NONE: break;
  }
  return RGB8{0, 0, 0};
}

// Retrigger semantics: the NEWEST request always wins, exactly one cue
// slot, never a queue -- but the commit itself is DEFERRED to the next
// renderVisualCue() call rather than applied instantly here. Multiple
// calls to this function between two render ticks (e.g. several UART
// commands drained in one updateLinkManager() pass, well inside one
// FRAME_INTERVAL_MS) only ever leave the LAST one pending; whichever cue
// is actually committed at the next render always gets to paint at least
// one full frame before anything else can interrupt it, since nothing
// else commits except through that same render-time step. This is what
// "latest state wins" means in practice: the final accepted transition's
// cue is guaranteed visible, not just requested.
void startVisualCue(VisualCueType type, uint32_t now) {
  (void)now;  // committed with the render call's OWN `now`, at most one FRAME_INTERVAL_MS later -- imperceptible
  Serial.printf("[CUE] request %s\n", cueTypeName(type));
  pendingCueType = type;
  pendingCueSet = true;
}

bool renderVisualCue(uint32_t now, RGB8 *buf) {
  if (pendingCueSet) {
    pendingCueSet = false;
    if (pendingCueType == VisualCueType::NONE) {
      if (cue.active) Serial.println(F("[CUE] interrupt -> NONE"));
      cue.active = false;
    } else {
      if (cue.active) Serial.printf("[CUE] interrupt %s -> %s\n", cueTypeName(cue.type), cueTypeName(pendingCueType));
      cue.type = pendingCueType;
      cue.phase = 0;
      cue.phaseStartedMs = now;
      cue.active = true;
      uint8_t startCount;
      const CuePhase *startPhases = phasesFor(cue.type, startCount);
      Serial.printf("[CUE] Start: %s\n", cueTypeName(cue.type));
      if (startPhases && startCount > 0) {
        Serial.printf("[CUE] Phase 0: %s %ums\n", startPhases[0].label, (unsigned)startPhases[0].durationMs);
      }
    }
  }

  if (!cue.active) return false;

  uint8_t count;
  const CuePhase *phases = phasesFor(cue.type, count);
  if (!phases) {
    cue.active = false;
    return false;
  }

  // Wrap-safe unsigned elapsed time; advances through (and prints) every
  // phase boundary crossed, carrying overshoot forward into the next
  // phase's baseline rather than resetting to `now` -- so timing doesn't
  // drift even if a call is late (e.g. right after an unmute).
  uint32_t elapsed = now - cue.phaseStartedMs;
  while (cue.phase < count && elapsed >= phases[cue.phase].durationMs) {
    elapsed -= phases[cue.phase].durationMs;
    cue.phaseStartedMs += phases[cue.phase].durationMs;
    cue.phase++;

    if (cue.phase < count) {
      Serial.printf("[CUE] Phase %u: %s %ums\n", cue.phase, phases[cue.phase].label,
                    (unsigned)phases[cue.phase].durationMs);
    } else {
      Serial.println(F("[CUE] Complete"));
    }
  }

  if (cue.phase >= count) {
    cue.active = false;
    return false;
  }

  RGB8 color = colorFor(cue.type);
  bool on = phases[cue.phase].on;
  RGB8 frameColor = on ? color : RGB8{0, 0, 0};
  // Every LED explicitly written every cue frame, including OFF phases --
  // never leaves a stale base-effect pixel showing through.
  for (int i = 0; i < NUM_LEDS; i++) buf[i] = frameColor;
  return true;
}
