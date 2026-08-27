#include "LinkManager.h"

#include "AudioAnalyzer.h"  // Mic Sensitivity setter/getter + AudioFeatures.envelope for MIC_LEVEL telemetry --
                             // a deliberate exception to this file otherwise only calling Controls.h: mic
                             // sensitivity/level are audio-analysis concepts AudioAnalyzer.cpp already owns,
                             // not LED/motor/brightness output control the way everything else here is.
#include "Controls.h"
#include "BenchAudio.h"  // isBenchAudioReceiving() -- debug-print suppression during binary load
#include "HardwareState.h"  // LEDS_READY/MOTOR_READY/BOOT_COMPLETE -- see that header for exactly what each proves
#include "LedEffects.h"
#include "SpeakerTest.h"
#include "MicRecorder.h"  // isSpeakerReady() -- reused directly, never duplicated

// LINK layer -- Sunny body <-> touchscreen communication. Physically
// validated 2026-08-17: 32/32 PING/PONG, 8/8 GET_STATUS, zero desyncs,
// with the touchscreen powered ONLY via its P2 "Serial Port" connector
// (its USB-C fully disconnected). See docs/... link-architecture note
// for the full wiring/validation record: touchscreen P2 pin1=+5V (from
// Sunny's regulated rail)/pin2=GND/pin3=TXD0->here RX(12)/pin4=RXD0<-
// here TX(13). This board's own USB-C may stay connected for
// power/debugging throughout -- only the TOUCHSCREEN side has the
// USB-vs-P2 mutual-exclusion rule (its CH340 shares UART0 with P2).
//
// BODY_LIGHTS ON/OFF reuses the EXISTING mute state (Controls.h's
// setMuted()/isMuted()) -- the same flag the physical Mute button
// (GPIO11) flips via toggleMute(). No second LED-enable state exists;
// "lights on" == !isMuted(). This module never writes muted directly --
// only through the exported setMuted() API, same as MotorPowerGuard
// does today.

namespace {
constexpr int LINK_PIN_RX = 12;  // touchscreen TX -> here
constexpr int LINK_PIN_TX = 13;  // here -> touchscreen TX
constexpr uint32_t LINK_BAUD = 115200;

char lineBuf[96];
size_t lineLen = 0;

// Last Body Lights state actually PUSHED to the touchscreen (distinct
// from isMuted() itself) -- lets updateLinkManager() notice a change
// from ANY source (a BODY_LIGHTS command just applied, the physical
// Mute button, MotorPowerGuard saving/restoring mute) and push exactly
// one "STATE BODY_LIGHTS ..." line per real change, never duplicated,
// never missed. Starts desynced from isMuted()'s actual boot value so
// the very first loop() tick sends an initial STATE line.
bool lastPushedLightsOn = true;
bool everPushed = false;
BaseEffect lastPushedMode = BaseEffect::COUNT;  // never a real value -- forces an initial push
bool modeEverPushed = false;
uint16_t lastPushedBrightness = 0xFFFF;  // never a real percent (0-100) -- forces an initial push
bool brightnessEverPushed = false;
bool lastPushedAudioLed = true;  // desynced from boot default (false) -- forces an initial push
bool audioLedEverPushed = false;
bool lastPushedAudioMotor = true;
bool audioMotorEverPushed = false;
uint16_t lastPushedMicSensitivity = 0xFFFF;  // never a real percent (1-100) -- forces an initial push
bool micSensitivityEverPushed = false;

// Hardware-readiness state (see HardwareState.h/AudioAnalyzer.h/
// SpeakerTest.h for what each field genuinely proves). Same
// change-detection STATE push pattern as everything else -- these values
// only ever flip false->true once during boot in current firmware, so
// this fires at most 5 times total, negligible bandwidth. NOTE: since
// updateLinkManager() only runs from loop(), and loop() doesn't start
// until setup()'s ~56-59s of boot diagnostics finish, in practice these
// all become true within the same tick the link first comes alive --
// see the diagnostic-architecture audit for the full explanation.
bool lastPushedLedsReady = true;  // desynced from boot default (false) -- forces an initial push
bool ledsReadyEverPushed = false;
bool lastPushedMicReady = true;
bool micReadyEverPushed = false;
bool lastPushedSpeakerReady = true;
bool speakerReadyEverPushed = false;
bool lastPushedMotorReady = true;
bool motorReadyEverPushed = false;
bool lastPushedBootComplete = true;
bool bootCompleteEverPushed = false;

// Speaker playback state ('STATE SPEAKER ...', see SpeakerTest.h's
// SpeakerPlaybackState) -- same change-detection push pattern as LED_MODE
// (a string-valued field, not a plain 0/1 bool), but change-driven like
// everything else here rather than a fixed poll rate: playback transitions
// (READY->PLAYING->READY, or ->FAULT) happen rarely enough that per-change
// pushes are negligible bandwidth, same reasoning as the readiness fields.
SpeakerPlaybackState lastPushedSpeakerState = SpeakerPlaybackState::FAULT;  // never the real boot value (READY) -- forces an initial push
bool speakerStateEverPushed = false;

// Mic Level telemetry (see sendMicLevel() below) -- fast-changing, so it's
// a separate periodic push, NOT the change-detection STATE pattern the
// fields above use (a STATE-per-change would flood the link during any
// sustained sound). Rate-capped AND change-thresholded together: only
// sent if MIC_LEVEL_SEND_INTERVAL_MS has elapsed AND the value moved by
// at least MIC_LEVEL_CHANGE_THRESHOLD, so silence sends nothing at all.
uint8_t lastSentMicLevel = 0xFF;  // never a real percent (0-100) -- forces an initial send
unsigned long lastMicLevelSendMs = 0;
constexpr uint32_t MIC_LEVEL_SEND_INTERVAL_MS = 80;  // ~12.5Hz ceiling -- within the requested 10-15Hz telemetry rate
constexpr uint8_t MIC_LEVEL_CHANGE_THRESHOLD = 1;    // percentage points

// Bounded, explicit-reject parse of a 1-3 digit percentage (no atoi/strtol
// on unbounded/untrusted input) -- true only for a well-formed, in-range
// (per BRIGHTNESS_PERCENTS[0]..[NUM_BRIGHTNESS_LEVELS-1]) integer with no
// trailing garbage.
bool parsePercent(const char *s, uint8_t *out) {
  if (!*s) return false;
  uint16_t v = 0;
  for (int i = 0; s[i]; i++) {
    if (i >= 3 || s[i] < '0' || s[i] > '9') return false;  // reject non-digits or overlong input
    v = v * 10 + (s[i] - '0');
  }
  if (v < BRIGHTNESS_PERCENTS[0] || v > BRIGHTNESS_PERCENTS[NUM_BRIGHTNESS_LEVELS - 1]) return false;
  *out = (uint8_t)v;
  return true;
}

// Same bounded, explicit-reject digit parse as parsePercent() above, but
// against Mic Sensitivity's own 1-100 range (not brightness's) -- kept as
// a separate small function rather than generalizing parsePercent() with
// a min/max parameter, per the "don't refactor beyond what's needed" rule.
bool parseMicSensitivity(const char *s, uint8_t *out) {
  if (!*s) return false;
  uint16_t v = 0;
  for (int i = 0; s[i]; i++) {
    if (i >= 3 || s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + (s[i] - '0');
  }
  if (v < 1 || v > 100) return false;
  *out = (uint8_t)v;
  return true;
}

// Uses LedEffects.h's own BASE_EFFECT_NAMES[NUM_BASE_EFFECTS] directly --
// the exact canonical name table, not a second hand-maintained copy (it
// stays correct automatically if effects are ever added/renamed).
// Bounded: only matches one of the NUM_BASE_EFFECTS real entries, never
// an arbitrary string into an unsafe lookup.
bool nameToBaseEffect(const char *name, BaseEffect *out) {
  for (uint8_t i = 0; i < NUM_BASE_EFFECTS; i++) {
    if (strcmp(name, BASE_EFFECT_NAMES[i]) == 0) {
      *out = (BaseEffect)i;
      return true;
    }
  }
  return false;
}

// Forward declaration: the recorder helpers are defined further down, beside
// the other STATE pushes, but STATUS needs them here.
const char *recordStateName();

void sendStatus() {
  // 256, not 160: the worst-case rendered line (longest LED_MODE name,
  // every field at its max width) measures 198 chars -- verified with
  // python3 -c "print(len(...))" rather than trusting a guess, the same
  // precaution this file already applies to string-offset parsing.
  char msg[256];
  // AUDIO_LED/AUDIO_MOTOR are the two independently-addressable canonical
  // components; AUDIO_MODE is kept for compatibility but stays a DERIVED
  // read (isUserAudioModeEnabled() = AUDIO_LED && AUDIO_MOTOR) -- never a
  // third stored flag, per the permanent unified-state design rule.
  // MIC_SENSITIVITY is configuration/state, included here like every other
  // STATUS field; the fast-changing Mic Level is deliberately NOT here --
  // see sendMicLevel()'s own comment for why that's a separate telemetry
  // concept, not part of STATUS. LEDS_READY/MIC_READY/SPEAKER_READY/
  // MOTOR_READY/BOOT_COMPLETE are Phase 1 hardware-readiness state -- see
  // HardwareState.h for exactly what each does and doesn't prove.
  snprintf(msg, sizeof(msg),
           "STATUS BODY_LIGHTS=%d LED_MODE=%s MUTED=%d AUDIO_LED=%d AUDIO_MOTOR=%d AUDIO_MODE=%d BRIGHTNESS=%u "
           "MIC_SENSITIVITY=%u LEDS_READY=%d MIC_READY=%d SPEAKER_READY=%d MOTOR_READY=%d BOOT_COMPLETE=%d "
           "RECORD=%s RECORD_SECS=%lu SPEAKER_VOLUME=%u\n",
           isMuted() ? 0 : 1, BASE_EFFECT_NAMES[(uint8_t)getCurrentBaseEffect()], isMuted() ? 1 : 0,
           isAudioOverlayEnabled() ? 1 : 0, isAudioReactiveMotorEnabled() ? 1 : 0, isUserAudioModeEnabled() ? 1 : 0,
           (unsigned)getBrightnessPercent(), (unsigned)getMicSensitivityPercent(), isLedsReady() ? 1 : 0,
           isMicReady() ? 1 : 0, isSpeakerReady() ? 1 : 0, isMotorBringupReady() ? 1 : 0, isBodyBootComplete() ? 1 : 0,
           recordStateName(), (unsigned long)micRecordedSeconds(), (unsigned)getSpeakerVolumePercent());
  Serial1.print(msg);
  Serial.printf("[LINK] TX %s", msg);  // msg already ends in \n
}

void sendBodyLightsState() {
  bool on = !isMuted();
  Serial1.print(on ? F("STATE BODY_LIGHTS ON\n") : F("STATE BODY_LIGHTS OFF\n"));
  Serial.printf("[LINK] STATE BODY_LIGHTS %s\n", on ? "ON" : "OFF");
  lastPushedLightsOn = on;
  everPushed = true;
}

void sendLedModeState() {
  BaseEffect e = getCurrentBaseEffect();
  const char *name = BASE_EFFECT_NAMES[(uint8_t)e];
  Serial1.printf("STATE LED_MODE %s\n", name);
  Serial.printf("[LINK] STATE LED_MODE %s\n", name);
  lastPushedMode = e;
  modeEverPushed = true;
}

void sendBrightnessState() {
  uint8_t pct = getBrightnessPercent();
  Serial1.printf("STATE BRIGHTNESS %u\n", (unsigned)pct);
  Serial.printf("[LINK] STATE BRIGHTNESS %u\n", (unsigned)pct);
  lastPushedBrightness = pct;
  brightnessEverPushed = true;
}

void sendAudioLedState() {
  bool on = isAudioOverlayEnabled();
  Serial1.print(on ? F("STATE AUDIO_LED ON\n") : F("STATE AUDIO_LED OFF\n"));
  Serial.printf("[LINK] STATE AUDIO_LED %s\n", on ? "ON" : "OFF");
  lastPushedAudioLed = on;
  audioLedEverPushed = true;
}

void sendAudioMotorState() {
  bool on = isAudioReactiveMotorEnabled();
  Serial1.print(on ? F("STATE AUDIO_MOTOR ON\n") : F("STATE AUDIO_MOTOR OFF\n"));
  Serial.printf("[LINK] STATE AUDIO_MOTOR %s\n", on ? "ON" : "OFF");
  lastPushedAudioMotor = on;
  audioMotorEverPushed = true;
}

void sendMicSensitivityState() {
  uint8_t pct = getMicSensitivityPercent();
  Serial1.printf("STATE MIC_SENSITIVITY %u\n", (unsigned)pct);
  Serial.printf("[LINK] STATE MIC_SENSITIVITY %u\n", (unsigned)pct);
  lastPushedMicSensitivity = pct;
  micSensitivityEverPushed = true;
}

// Read-only telemetry, deliberately NOT "STATE MIC_LEVEL" -- see the
// protocol doc comment in LinkManager.h for why Mic Level is its own
// concept (fast-changing measurement) distinct from every "STATE <FIELD>"
// confirmed-configuration-change line above. Reports AudioFeatures.envelope
// (the already attack/release-smoothed value both the Audio Reactive LED
// overlay and MusicMotorController derive from) so the touchscreen shows
// the SAME meaningful level Sunny uses internally, not a second value.
void sendMicLevel(uint8_t pct) {
  Serial1.printf("MIC_LEVEL %u\n", (unsigned)pct);
  lastSentMicLevel = pct;
}

// Hardware-readiness STATE pushes -- Body-only source (no display->body
// command exists for any of these; they only ever change as a real
// consequence of setup() reaching the relevant point). See
// HardwareState.h/AudioAnalyzer.h/SpeakerTest.h for what each proves.
void sendLedsReadyState() {
  bool ready = isLedsReady();
  Serial1.print(ready ? F("STATE LEDS_READY 1\n") : F("STATE LEDS_READY 0\n"));
  Serial.printf("[LINK] STATE LEDS_READY %d\n", ready ? 1 : 0);
  lastPushedLedsReady = ready;
  ledsReadyEverPushed = true;
}
void sendMicReadyState() {
  bool ready = isMicReady();
  Serial1.print(ready ? F("STATE MIC_READY 1\n") : F("STATE MIC_READY 0\n"));
  Serial.printf("[LINK] STATE MIC_READY %d\n", ready ? 1 : 0);
  lastPushedMicReady = ready;
  micReadyEverPushed = true;
}
void sendSpeakerReadyState() {
  bool ready = isSpeakerReady();
  Serial1.print(ready ? F("STATE SPEAKER_READY 1\n") : F("STATE SPEAKER_READY 0\n"));
  Serial.printf("[LINK] STATE SPEAKER_READY %d\n", ready ? 1 : 0);
  lastPushedSpeakerReady = ready;
  speakerReadyEverPushed = true;
}
void sendMotorReadyState() {
  bool ready = isMotorBringupReady();
  Serial1.print(ready ? F("STATE MOTOR_READY 1\n") : F("STATE MOTOR_READY 0\n"));
  Serial.printf("[LINK] STATE MOTOR_READY %d\n", ready ? 1 : 0);
  lastPushedMotorReady = ready;
  motorReadyEverPushed = true;
}
void sendBootCompleteState() {
  bool complete = isBodyBootComplete();
  Serial1.print(complete ? F("STATE BOOT_COMPLETE 1\n") : F("STATE BOOT_COMPLETE 0\n"));
  Serial.printf("[LINK] STATE BOOT_COMPLETE %d\n", complete ? 1 : 0);
  lastPushedBootComplete = complete;
  bootCompleteEverPushed = true;
}

// See SpeakerPlaybackState's own comment in SpeakerTest.h for what each
// value proves; FAULT is reported over the wire as "ERROR" -- the
// touchscreen-facing word, not the internal enum name (FAULT was chosen
// internally only to avoid colliding with an ERROR macro).
const char *speakerStateName(SpeakerPlaybackState s) {
  switch (s) {
    case SpeakerPlaybackState::PLAYING: return "PLAYING";
    case SpeakerPlaybackState::FAULT: return "ERROR";
    case SpeakerPlaybackState::READY:
    default: return "READY";
  }
}
void sendSpeakerPlaybackState() {
  SpeakerPlaybackState s = getSpeakerPlaybackState();
  const char *name = speakerStateName(s);
  Serial1.printf("STATE SPEAKER %s\n", name);
  Serial.printf("[LINK] STATE SPEAKER %s\n", name);
  lastPushedSpeakerState = s;
  speakerStateEverPushed = true;
}

// ---- Recorder state (MicRecorder.h) ----
// The BODY is authoritative: the touchscreen never decides it is recording,
// it is told. Derived from the recorder's real state so a refusal, an
// auto-stop at the 30s buffer ceiling, or a capture started from the serial
// console all reach the display identically -- exactly like the physical
// buttons already do for Body Lights.
//
// PLAYING is reported only when the speaker is busy AND a capture exists to
// play; the speaker being busy with music1 or a bench tone is NOT the
// recorder playing, and claiming otherwise would put a false PLAYING on the
// touchscreen.
const char *recordStateName() {
  if (isMicRecordingActive()) return "RECORDING";
  if (micHaveRecording() && getSpeakerPlaybackState() == SpeakerPlaybackState::PLAYING) return "PLAYING";
  if (micHaveRecording()) return "STOPPED";
  return "READY";
}

String lastPushedRecordState;
uint32_t lastPushedRecordSecs = 0;
bool recordStateEverPushed = false;

void sendRecordState() {
  const char *name = recordStateName();
  uint32_t secs = micRecordedSeconds();
  Serial1.printf("STATE RECORD %s\n", name);
  Serial1.printf("STATE RECORD_SECS %lu\n", (unsigned long)secs);
  Serial.printf("[LINK] STATE RECORD %s (%lus)\n", name, (unsigned long)secs);
  lastPushedRecordState = name;
  lastPushedRecordSecs = secs;
  recordStateEverPushed = true;
}

// Speaker volume -- the EXISTING authoritative volume ladder (SpeakerTest.h's
// speakerVolumeIndex), not a new control. Deliberately reused rather than
// adding a second volume: this one value already scales every normal-use
// playback path, so 'record play' and WAV playback both follow it, and a
// competing display-side gain would fight it.
//
// UP/DOWN rather than a raw percentage because setSpeakerVolumePercent()
// accepts only exact ladder entries (35/50/60/70/80/90/100) and rejects
// anything else. Letting the BODY step its own ladder means the touchscreen
// never has to duplicate that table, and can never send a value the Body
// would refuse. A literal percentage is still accepted for future/servicing
// use, and is clamped by the Body's own validation.
uint8_t lastPushedVolume = 0xFF;  // impossible value -- forces an initial push

void sendSpeakerVolumeState() {
  uint8_t pct = getSpeakerVolumePercent();
  Serial1.printf("STATE SPEAKER_VOLUME %u\n", (unsigned)pct);
  Serial.printf("[LINK] STATE SPEAKER_VOLUME %u\n", (unsigned)pct);
  lastPushedVolume = pct;
}

void handleLine(const char *line) {
  if (strcmp(line, "PING") == 0) {
    // Debug echo only -- suppressed while a BenchAudio binary load is in
    // flight. Sunny's continuous PING/PONG + relayed display chatter was
    // enough Serial TX backpressure to stall loop() and drop inbound PCM
    // bytes (observed: two failed 2.88MB loads). Serial1 protocol traffic
    // below is NEVER suppressed -- the link itself keeps working normally.
    if (!isBenchAudioReceiving()) Serial.println(F("[LINK] RX PING"));
    Serial1.print(F("PONG\n"));
    if (!isBenchAudioReceiving()) Serial.println(F("[LINK] TX PONG"));
  } else if (strcmp(line, "PONG") == 0) {
    if (!isBenchAudioReceiving()) Serial.println(F("[LINK] RX PONG"));
  } else if (strcmp(line, "SPEAKER_VOLUME UP") == 0) {
    Serial.println(F("[LINK] RX SPEAKER_VOLUME UP"));
    speakerVolumeUp();          // Body owns the ladder and its own end-stops
    sendSpeakerVolumeState();   // report what was ACTUALLY applied, not what was asked
  } else if (strcmp(line, "SPEAKER_VOLUME DOWN") == 0) {
    Serial.println(F("[LINK] RX SPEAKER_VOLUME DOWN"));
    speakerVolumeDown();
    sendSpeakerVolumeState();
  } else if (strncmp(line, "SPEAKER_VOLUME ", 15) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    // 0 is VALID -- it is mute, the whole point of the continuous range. Only
    // a non-numeric or out-of-range request is an error. The Body clamps
    // inside setSpeakerVolumePercent() and always reports what it applied.
    const char *arg = line + 15;
    bool numeric = arg[0] != '\0';
    for (const char *c = arg; *c; c++)
      if (*c < '0' || *c > '9') numeric = false;
    int pct = atoi(arg);
    if (!numeric || pct > 100) {
      Serial1.print(F("ERR SPEAKER_VOLUME INVALID\n"));
      Serial.println(F("[LINK] TX ERR SPEAKER_VOLUME INVALID"));
    } else {
      setSpeakerVolumePercent((uint8_t)pct);
    }
    sendSpeakerVolumeState();  // truth either way -- a refusal cannot leave a fake value on screen
  } else if (strncmp(line, "AUDIO_LOAD ", 11) == 0) {
    // Touchscreen preload: arm the SAME framed loader the USB console uses.
    // Payload is headerless 16k/16-bit/mono PCM; the Display strips the WAV
    // header. Reply (READY/ACK/COMPLETE/ERR) goes back over P2 only.
    uint32_t bytes = (uint32_t)strtoul(line + 11, nullptr, 10);
    startBenchAudioLoadFromP2(bytes);
  } else if (strcmp(line, "AUDIO_PLAY") == 0) {
    bool ok = startBenchAudioPlay(false);
    Serial1.printf("STATE PLAYBACK %s\n", ok ? "PLAYING" : "ERROR");
  } else if (strcmp(line, "AUDIO_STOP") == 0) {
    stopSpeakerTest();
    Serial1.println(F("STATE PLAYBACK STOPPED"));
  } else if (strcmp(line, "AUDIO_ABORT") == 0) {
    abortBenchAudioLoad("p2-abort");
  } else if (strcmp(line, "RECORD START") == 0) {
    Serial.println(F("[LINK] RX RECORD START"));
    // startMicRecording() enforces the existing mutual exclusion (it refuses
    // while the speaker is playing). We do NOT second-guess it here -- the
    // Body's safety logic stays the single authority, and we simply report
    // what it decided.
    if (!startMicRecording()) {
      Serial1.print(F("ERR RECORD REFUSED\n"));
      Serial.println(F("[LINK] TX ERR RECORD REFUSED"));
    }
    sendRecordState();  // truth either way -- the UI corrects itself on refusal
  } else if (strcmp(line, "RECORD STOP") == 0) {
    Serial.println(F("[LINK] RX RECORD STOP"));
    if (!stopMicRecording()) {
      Serial1.print(F("ERR RECORD REFUSED\n"));
      Serial.println(F("[LINK] TX ERR RECORD REFUSED"));
    }
    sendRecordState();
  } else if (strcmp(line, "RECORD PLAY") == 0) {
    Serial.println(F("[LINK] RX RECORD PLAY"));
    if (!startMicRecordPlayback(1.0f)) {
      Serial1.print(F("ERR RECORD REFUSED\n"));
      Serial.println(F("[LINK] TX ERR RECORD REFUSED"));
    }
    sendRecordState();
  } else if (strcmp(line, "RECORD STATUS") == 0) {
    Serial.println(F("[LINK] RX RECORD STATUS"));
    sendRecordState();
  } else if (strncmp(line, "RECORD", 6) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized RECORD argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized RECORD argument"));
  } else if (strcmp(line, "GET_STATUS") == 0) {
    Serial.println(F("[LINK] RX GET_STATUS"));
    sendStatus();
  } else if (strcmp(line, "BODY_LIGHTS ON") == 0) {
    Serial.println(F("[LINK] RX BODY_LIGHTS ON"));
    setMuted(false);  // same call the physical Mute button/MotorPowerGuard use
  } else if (strcmp(line, "BODY_LIGHTS OFF") == 0) {
    Serial.println(F("[LINK] RX BODY_LIGHTS OFF"));
    setMuted(true);
  } else if (strncmp(line, "BODY_LIGHTS", 11) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized BODY_LIGHTS argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized BODY_LIGHTS argument"));
  } else if (strncmp(line, "LED_MODE ", 9) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    BaseEffect requested;
    if (nameToBaseEffect(line + 9, &requested)) {
      requestBaseEffect(requested);  // same canonical path advanceBaseEffect() uses; STATE push handled below
    } else {
      Serial1.print(F("ERR LED_MODE UNKNOWN\n"));
      Serial.println(F("[LINK] TX ERR LED_MODE UNKNOWN"));
    }
  } else if (strncmp(line, "BODY_BRIGHTNESS ", 16) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    uint8_t pct;
    if (parsePercent(line + 16, &pct) && setBrightnessPercent(pct)) {
      // STATE push handled below, same single-path pattern as Body Lights/LED Mode
    } else {
      Serial1.print(F("ERR BRIGHTNESS INVALID\n"));
      Serial.println(F("[LINK] TX ERR BRIGHTNESS INVALID"));
    }
  } else if (strcmp(line, "AUDIO_LED ON") == 0) {
    Serial.println(F("[LINK] RX AUDIO_LED ON"));
    setAudioReactiveLedsEnabled(true);  // always succeeds; STATE push handled below
  } else if (strcmp(line, "AUDIO_LED OFF") == 0) {
    Serial.println(F("[LINK] RX AUDIO_LED OFF"));
    setAudioReactiveLedsEnabled(false);
  } else if (strncmp(line, "AUDIO_LED", 9) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized AUDIO_LED argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized AUDIO_LED argument"));
  } else if (strcmp(line, "AUDIO_MOTOR ON") == 0) {
    Serial.println(F("[LINK] RX AUDIO_MOTOR ON"));
    if (!setAudioReactiveMotorEnabled(true)) {
      Serial1.print(F("ERR AUDIO_MOTOR BLOCKED\n"));
      Serial.println(F("[LINK] TX ERR AUDIO_MOTOR BLOCKED"));
    }
    // success: STATE push handled below, same single-path pattern as everything else
  } else if (strcmp(line, "AUDIO_MOTOR OFF") == 0) {
    Serial.println(F("[LINK] RX AUDIO_MOTOR OFF"));
    setAudioReactiveMotorEnabled(false);  // always succeeds
  } else if (strncmp(line, "AUDIO_MOTOR", 11) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized AUDIO_MOTOR argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized AUDIO_MOTOR argument"));
  } else if (strcmp(line, "SPEAKER_TEST SAMPLE") == 0) {
    Serial.println(F("[LINK] RX SPEAKER_TEST SAMPLE"));
    if (!startSpeakerSample()) {
      Serial1.print(F("ERR SPEAKER_TEST NOT_READY\n"));
      Serial.println(F("[LINK] TX ERR SPEAKER_TEST NOT_READY"));
    }
    // success: STATE SPEAKER push handled below, same single-path pattern as everything else
  } else if (strncmp(line, "SPEAKER_TEST", 12) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized SPEAKER_TEST argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized SPEAKER_TEST argument"));
  } else if (strncmp(line, "MIC_SENSITIVITY ", 16) == 0) {
    // "MIC_SENSITIVITY " is exactly 16 chars (verified: python3 -c
    // "print(len(...))" -- this exact off-by-one class of bug already bit
    // STATE LED_MODE once; double-checking here rather than trusting
    // manual counting again, same as STATE BRIGHTNESS's own comment).
    Serial.printf("[LINK] RX %s\n", line);
    uint8_t pct;
    if (parseMicSensitivity(line + 16, &pct)) {
      setMicSensitivityPercent(pct);  // STATE push handled below, same single-path pattern as everything else
    } else {
      Serial1.print(F("ERR MIC_SENSITIVITY INVALID\n"));
      Serial.println(F("[LINK] TX ERR MIC_SENSITIVITY INVALID"));
    }
  } else if (line[0] != '\0') {
    // This one relays ALL display-side chatter into the Body console and is
    // by far the highest-volume debug print -- the main suppression target.
    if (!isBenchAudioReceiving()) Serial.printf("[LINK] RX (unrecognized) %s\n", line);
  }
  // Note: BODY_LIGHTS ON/OFF does NOT reply here -- updateLinkManager()'s
  // change-detection (below) notices the resulting isMuted() flip on the
  // very next tick and pushes the one authoritative "STATE ..." line,
  // the same path a physical button press takes. Single code path,
  // never duplicated.
}
}  // namespace

void initLinkManager() {
  // MUST precede begin() -- setRxBufferSize() is a silent no-op afterwards.
  // The default 256 B ring is HALF a 512-byte loader chunk, so any loop() stall
  // (LED show, i2s_read, motor work) destroyed payload bytes mid-transfer.
  // 2048 B restores the loader's "chunk <= a quarter of the ring" invariant.
  size_t p2Ring = Serial1.setRxBufferSize(2048);
  Serial1.begin(LINK_BAUD, SERIAL_8N1, LINK_PIN_RX, LINK_PIN_TX);
  noteBenchAudioP2Ring((uint32_t)p2Ring);  // report the REAL size, not the request
  Serial.printf("[LINK] UART1 ready (RX=GPIO%d TX=GPIO%d @ %lu baud, RX ring %u B, P2 maxChunk %lu B)\n",
                LINK_PIN_RX, LINK_PIN_TX, (unsigned long)LINK_BAUD, (unsigned)p2Ring,
                (unsigned long)benchAudioMaxChunkBytes());
}

void updateLinkManager(unsigned long nowMs) {
  while (Serial1.available()) {
    char c = (char)Serial1.read();
    // BINARY LOADER OWNS THE LINK. While a P2-armed transfer is in HEADER,
    // PAYLOAD or DRAIN, every incoming byte goes to the framed state machine
    // and NONE reaches handleLine(). This is the P2 enforcement point for the
    // permanent invariant: RAW BINARY AUDIO MUST NEVER BE INTERPRETED AS
    // SUNNY COMMANDS. It must stay first in this loop, and it must remain
    // true across the whole DRAIN, exactly as the USB path does.
    if (isBenchAudioReceiving() && benchAudioSourceIsP2()) {
      feedBenchAudioByte((uint8_t)c);
      continue;
    }
    if (c == '\n' || c == '\r') {
      if (lineLen > 0) {
        lineBuf[lineLen] = '\0';
        handleLine(lineBuf);
        lineLen = 0;
      }
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = c;
    }
  }
  // Unsolicited push on ANY real change (physical button, MotorPowerGuard,
  // or a BODY_LIGHTS command just applied above) -- so a stale touchscreen
  // toggle never lingers, regardless of what changed the real state.
  if (!everPushed || (!isMuted()) != lastPushedLightsOn) sendBodyLightsState();
  // Same principle for LED mode: physical Mode button (single or double
  // press), AUTO_SHOWCASE's own internal rotation, or a touchscreen
  // LED_MODE request -- whichever changed currentBaseEffect, this is the
  // one path that notices and pushes STATE LED_MODE.
  if (!modeEverPushed || getCurrentBaseEffect() != lastPushedMode) sendLedModeState();
  // Same principle for brightness: physical Brightness button (forward or
  // serial-only backward), or a touchscreen BODY_BRIGHTNESS request --
  // whichever changed the value, this is the one path that notices and
  // pushes STATE BRIGHTNESS.
  if (!brightnessEverPushed || getBrightnessPercent() != lastPushedBrightness) sendBrightnessState();
  // Same principle for the two independent Audio Mode components: a
  // touchscreen AUDIO_LED/AUDIO_MOTOR request, physical Button4 (short
  // press = LED only, long hold = coordinated path affecting both), or
  // MotorPowerGuard stopping the motor all flow through this one check.
  if (!audioLedEverPushed || isAudioOverlayEnabled() != lastPushedAudioLed) sendAudioLedState();
  if (!audioMotorEverPushed || isAudioReactiveMotorEnabled() != lastPushedAudioMotor) sendAudioMotorState();
  // Same principle for Mic Sensitivity: a touchscreen MIC_SENSITIVITY
  // request is currently the only source (no physical control for it),
  // but this still goes through the shared change-detection path rather
  // than replying inline, matching every other field here.
  if (!micSensitivityEverPushed || getMicSensitivityPercent() != lastPushedMicSensitivity) sendMicSensitivityState();
  // Hardware-readiness state: Body-only source, same change-detection
  // pattern as everything above -- these only ever flip once during a
  // normal boot, so this is negligible bandwidth.
  if (!ledsReadyEverPushed || isLedsReady() != lastPushedLedsReady) sendLedsReadyState();
  if (!micReadyEverPushed || isMicReady() != lastPushedMicReady) sendMicReadyState();
  if (!speakerReadyEverPushed || isSpeakerReady() != lastPushedSpeakerReady) sendSpeakerReadyState();
  if (!motorReadyEverPushed || isMotorBringupReady() != lastPushedMotorReady) sendMotorReadyState();
  if (!bootCompleteEverPushed || isBodyBootComplete() != lastPushedBootComplete) sendBootCompleteState();
  // Speaker playback state: a touchscreen SPEAKER_TEST SAMPLE request, or
  // (once record/playback exists) any other playback trigger -- whichever
  // changed getSpeakerPlaybackState(), this is the one path that notices
  // and pushes STATE SPEAKER, same principle as every field above.
  if (!speakerStateEverPushed || getSpeakerPlaybackState() != lastPushedSpeakerState) sendSpeakerPlaybackState();

  // Recorder state -- same change-detection push as everything else, which is
  // what makes the touchscreen correct no matter WHO acted: a 'record start'
  // typed at the serial console, or the recorder auto-stopping at its 30s
  // buffer ceiling, both reach the display unsolicited. The seconds field is
  // included in the comparison so a live capture ticks the touchscreen timer
  // from the Body's real sample count rather than a locally guessed clock.
  if (lastPushedVolume != getSpeakerVolumePercent()) sendSpeakerVolumeState();

  if (!recordStateEverPushed || lastPushedRecordState != recordStateName() ||
      lastPushedRecordSecs != micRecordedSeconds()) {
    sendRecordState();
  }

  // Mic Level telemetry -- deliberately NOT change-detection (see
  // sendMicLevel()'s comment): rate-capped AND change-thresholded so
  // silence sends nothing, but sustained sound updates at up to ~12.5Hz.
  if (nowMs - lastMicLevelSendMs >= MIC_LEVEL_SEND_INTERVAL_MS) {
    uint8_t pct = (uint8_t)constrain((int)(getAudioFeatures().envelope * 100.0f + 0.5f), 0, 100);
    int delta = (int)pct - (int)lastSentMicLevel;
    if (lastSentMicLevel == 0xFF || abs(delta) >= (int)MIC_LEVEL_CHANGE_THRESHOLD) {
      lastMicLevelSendMs = nowMs;
      sendMicLevel(pct);
    }
  }
}
