#pragma once

#include <Arduino.h>
#include "AudioOverlays.h"
#include "Config.h"
#include "LedEffects.h"

// Configures button GPIOs, sets initial base effect/overlay/brightness
// state, and prints the corresponding boot announcements. Call once from
// setup(), after LedEffects/AudioOverlays are ready to receive reset calls.
void initControls();

// Polls all four buttons (debounced, edge/hold/double-click detection).
// Non-blocking -- call every loop() iteration regardless of frame pacing
// or mute state. Does NOT read Serial -- see feedSerialByte() below.
void updateControls(unsigned long now);

// Feeds one incoming serial byte to Controls' Enter-terminated
// line-command parser (n/p/o/x/+/-/m/d/h/g/r/b/a/c/v and the word
// commands effects/overlays/status). Called by main.cpp's
// pollSerialDispatcher() for every byte not claimed by the motor/LED
// interceptor -- that dispatcher is the ONLY place in the program that
// reads Serial directly; this function must never call
// Serial.read()/available() itself (see pollSerialDispatcher()'s comment
// in main.cpp for why a former independent reader here was unsafe).
void feedSerialByte(char c);

// Discards any partially-typed word-command line without dispatching it.
// Used by main.cpp's emergency-stop handling so an interrupted line can't
// combine with later input into an unintended command.
void clearPendingSerialLine();

// True while a word-command line is mid-type (bytes received, no '\n'
// yet). See main.cpp's pollSerialDispatcher() for how this is used to
// avoid misinterpreting a byte inside a word (e.g. "effects") as a
// reserved single-char motor command.
bool isSerialLinePending();

BaseEffect getCurrentBaseEffect();

// Exported setter for LinkManager (touchscreen LED_MODE requests) -- the
// SAME canonical transition the physical Mode button's advanceBaseEffect()
// ultimately calls (Controls.cpp's file-local setBaseEffect()), just
// reachable from outside this file. Deliberately does NOT also advance
// the audio overlay the way the physical single-click Mode button does --
// direct effect selection is an intentional touchscreen enhancement, and
// BaseEffect/overlay are separate states (see the physical Mode button's
// own doc comment). Both interfaces still share the one canonical
// currentBaseEffect -- a touchscreen selection is immediately visible to
// the next physical Mode-button press's own advanceBaseEffect() cycling.
void requestBaseEffect(BaseEffect effect);

// getCurrentAudioOverlay() returns the EFFECTIVE overlay for rendering:
// selectedOverlayMode when enabled, AudioOverlay::OFF when disabled. The
// selected mode and the enabled flag are independent -- see
// getSelectedOverlayMode() / isAudioOverlayEnabled() below to read them
// separately (e.g. the mode stays RIPPLE even while disabled).
AudioOverlay getCurrentAudioOverlay();
AudioOverlay getSelectedOverlayMode();
bool isAudioOverlayEnabled();

// Unified "Audio Mode" -- the one user-facing state Button4's long-hold
// gesture (and the 'audiomode on/off' serial command) controls. ON means
// BOTH the LED audio-reactive overlay AND MusicMotorController are active
// together; OFF means both are inactive and the motor is safely stopped.
// DanceEngine is never part of this state (see DanceEngine.h -- disabled
// by default, superseded by MusicMotorController).
//
// isUserAudioModeEnabled() is a derived read, not a separately-stored
// flag -- it can never drift from the two real states it reports on
// (isAudioOverlayEnabled() && isMusicMotorControllerActive()). It returns
// false for every "half enabled" state (e.g. MusicMotorController started
// standalone via 'musicmotor on' with the overlay still off) -- callers
// that need to distinguish a partial state from full Audio Mode should
// check isAudioOverlayEnabled()/isMusicMotorControllerActive() directly
// (see 'status' output).
bool isUserAudioModeEnabled();

// setUserAudioModeEnabled(true): enables the LED overlay and
// MusicMotorController together, atomically from the caller's point of
// view -- if motor ownership can't be secured, neither half is left
// enabled (see Controls.cpp for the exact rejection path and
// AUDIO_MODE_BLOCKED cue). No-op/success if Audio Mode is already fully
// ON. Idempotent-safe to call even if MusicMotorController was already
// running standalone (completes the LED half rather than refusing).
//
// setUserAudioModeEnabled(false): always succeeds -- disables the overlay,
// safely stops/resets MusicMotorController (musicMotorDisable()), and
// leaves DanceEngine untouched (already disabled by default). Matches the
// emergency-stop philosophy that disabling/stopping is never refused.
//
// Returns true if Audio Mode ends the call ON (enable) or OFF (disable);
// false only for a rejected enable request.
bool setUserAudioModeEnabled(bool enabled);

// Independently-addressable halves of Audio Mode, for LinkManager
// (touchscreen "Audio Reactive"/"Audio Motor" controls) -- per the
// permanent design rule (unified state != identical user interfaces),
// the touchscreen exposes both components separately rather than only
// the combined Button4 long-hold gesture. isUserAudioModeEnabled() above
// stays derived and automatically becomes true the moment BOTH of these
// are true, from ANY combination of sources (touchscreen, Button4 short
// press, Button4 long hold) -- there is no third stored "unified" flag.
//
// setAudioReactiveLedsEnabled(): LED-overlay-only, always succeeds (no
// ownership conflict exists for LEDs alone). Fires the SAME green/
// double-red cue Button4's short press uses -- exactly once, only on an
// actual state change (idempotent request = silent no-op).
bool setAudioReactiveLedsEnabled(bool enabled);

// setAudioReactiveMotorEnabled(): MusicMotorController-only, deliberately
// NOT setUserAudioModeEnabled() (which intentionally couples both
// halves) -- calls the exact same underlying motor-enable mechanism/
// ownership checks as the coordinated path (one motor-enable code path,
// not a second engine), just addressable on its own. Can be rejected
// (motor owned elsewhere, or MusicMotorController itself refuses) --
// fires AUDIO_MODE_BLOCKED and returns false in that case, same cue the
// coordinated path already uses for rejection. OFF always succeeds.
bool setAudioReactiveMotorEnabled(bool enabled);
bool isAudioReactiveMotorEnabled();

bool isMuted();

// Exported setter for MotorPowerGuard (see include/MotorPowerGuard.h) --
// saves/forces/restores mute state around motor engagement. Idempotent:
// no-op if already at the requested value. Does not touch brightness,
// base effect, or overlay selection.
void setMuted(bool value);
uint8_t getBrightnessIndex();
uint8_t getBrightnessRaw();
uint8_t getBrightnessPercent();

// Exported setter for LinkManager (touchscreen BODY_BRIGHTNESS requests) --
// mutates the SAME currentBrightnessPercent value the physical Brightness
// button's brightnessUp()/serial brightnessDown() read and advance from,
// so a touchscreen precision value (e.g. 63%) and the next physical
// button press share one canonical brightness: the button always jumps
// to the next/previous of the 9 presets RELATIVE TO WHATEVER THIS SET
// LAST, not a stale index. Accepts any value in the closed range
// [BRIGHTNESS_PERCENTS[0], BRIGHTNESS_PERCENTS[NUM_BRIGHTNESS_LEVELS-1]]
// (3-100) -- intermediate values are the intentional touchscreen-only
// enhancement (precision slider vs. the button's 9-step cycle), not an
// error. Returns false (no state change, reject rather than silently
// clamp) only for a value outside that range. Independent of mute/Body
// Lights/Audio Mode/BaseEffect -- touches only the brightness value.
bool setBrightnessPercent(uint8_t pct);

// Full system status dump ('status' serial command).
void printStatus();
