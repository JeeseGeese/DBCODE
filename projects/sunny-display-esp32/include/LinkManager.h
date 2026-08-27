#pragma once
#include "DebugHistory.h"

#include <Arduino.h>

// LINK layer -- Sunny display <-> body communication (V1.2.6, physically
// validated 2026-08-17: 32/32 PING/PONG, 8/8 GET_STATUS, zero desyncs,
// with the touchscreen powered ONLY via its P2 "Serial Port" connector
// and USB-C fully disconnected -- see
// docs/V1.2.5_TOUCHSCREEN_VALIDATION.md and the body project's matching
// link-architecture doc for the full validation record).
//
// Uses the board's physical 4-pin "Serial Port" connector (P2), which
// per the manufacturer's own schematic IS UART0 -- "connected to the
// same serial port as the onboard USB-to-serial port module" (the
// manual's own words), not an independent second UART. CONSEQUENCE:
// this link uses the SAME `Serial` object as every debug log line and
// the "SFX ..." dev-command parser in main.cpp's loop(). It does not own
// a separate UART and does not read Serial itself -- main.cpp's single
// existing Serial-reading block calls handleLinkLine() for any line
// that isn't an "SFX ..." command.
//
// FINAL VALIDATED OPERATING MODE: P2 pin 1 = +5V (from Sunny's
// regulated rail) / pin 2 = GND / pin 3 = TXD0 -> body RX / pin 4 =
// RXD0 <- body TX. Touchscreen USB-C is disconnected during normal
// operation (CH340 contends with the body's TX on the shared RXD0 net
// whenever a USB host is actively enumerated -- physically confirmed;
// power-only via P2 does not have this problem, also physically
// confirmed). NEVER connect touchscreen USB-C and Sunny's external 5V
// simultaneously -- proven unsafe from the schematic (both would drive
// the same undiode-isolated raw +5V node).
//
// Development workflow: disconnect the P2 cable before flashing over
// USB-C or using `pio device monitor` interactively; reconnect P2 (and
// only P2 -- never with USB-C also attached) to run on Sunny's power.
//
// This link remains an ADDITIONAL, optional control path: the display
// must boot and run its full standalone UI whether or not P2 is present
// or the body controller is responding. No UI/animation code may block
// on or be gated by link state.
//
// Protocol (newline-delimited ASCII, 115200 baud):
//   PING                          -> PONG                  (heartbeat)
//   GET_STATUS                    -> STATUS BODY_LIGHTS=<0|1> LED_MODE=...
//                                     MUTED=... AUDIO_MODE=... BRIGHTNESS=...
//   BODY_LIGHTS ON | BODY_LIGHTS OFF -> STATE BODY_LIGHTS ON|OFF
//   LED_MODE <NAME>               -> STATE LED_MODE <NAME>
//     (NAME is one of the body's 9 canonical BaseEffect names verbatim --
//     PETAL_BREATHE/COLOR_WAVE/SUNSET_SPIN/RAINBOW_FLOW/SPARKLE_BLOOM/
//     FIREFLY_GARDEN/AURORA/SOLAR_FLARE/AUTO_SHOWCASE. Body also sends
//     STATE BODY_LIGHTS/STATE LED_MODE unsolicited whenever the real
//     state changes for ANY reason, e.g. a physical button.)
//   BODY_BRIGHTNESS <3-100>       -> STATE BRIGHTNESS <pct>
//     (ANY integer 3-100, not just the physical button's 9 presets --
//     the touchscreen's precision slider is an intentional enhancement
//     over the button's preset-cycle interface; both share the one
//     canonical body brightness value. Body also sends STATE BRIGHTNESS
//     unsolicited on any change, e.g. the physical Brightness button.)
//   AUDIO_LED ON | AUDIO_LED OFF  -> STATE AUDIO_LED ON|OFF
//     (LED audio-reactive overlay only -- the SAME half physical Button4's
//     SHORT press controls; fires that same green/double-red body LED cue.)
//   AUDIO_MOTOR ON | AUDIO_MOTOR OFF -> STATE AUDIO_MOTOR ON|OFF
//     (MusicMotorController only -- independently addressable from
//     AUDIO_LED, per the permanent design rule: unified state != identical
//     interfaces. ON can be rejected -- ERR AUDIO_MOTOR BLOCKED -- if
//     motor ownership can't be secured; OFF always succeeds. There is NO
//     separate "unified mode" command -- physical Button4's long-hold
//     enables/disables BOTH halves together and the touchscreen will see
//     two STATE pushes, one per component, from that single gesture.
//     AUDIO_MODE in STATUS/GET_STATUS is a DERIVED convenience field
//     (AUDIO_LED && AUDIO_MOTOR), never a third stored state.)
//   MIC_SENSITIVITY <1-100>       -> STATE MIC_SENSITIVITY <pct>
//     (SOFTWARE mapping from measured mic RMS into Sunny's normalized
//     audio-reactive level, NOT analog microphone gain -- the INMP441 is
//     digital. Shared by the Audio Reactive LED overlay and
//     MusicMotorController, which already read the same canonical
//     normalized level this rescales -- one sensitivity value affects
//     both coherently. Configuration/state, like BODY_BRIGHTNESS above;
//     also included in GET_STATUS. Body also sends STATE MIC_SENSITIVITY
//     unsolicited on any change.)
//   MIC_LEVEL <0-100>             (body -> display only, UNSOLICITED)
//     (Read-only telemetry, not a STATE line and not requestable: the
//     body's current normalized audio-reactive level, sent at a throttled
//     rate -- see the body's sendMicLevel() -- deliberately excluded from
//     GET_STATUS/STATUS since it changes far faster than configuration
//     fields. No display->body command exists for this field.)
//   LEDS_READY/MIC_READY/SPEAKER_READY/MOTOR_READY/BOOT_COMPLETE
//     (body -> display only, in GET_STATUS/STATUS and unsolicited
//     "STATE <FIELD> 1|0" on change -- Phase 1 hardware-readiness state,
//     no display->body command exists for any of these. Each proves a
//     SPECIFIC, narrow thing -- see the body's HardwareState.h/
//     AudioAnalyzer.h/SpeakerTest.h for exactly what: LEDS_READY/
//     MOTOR_READY are open-loop bring-up checks (commands issued without
//     error, NOT physically verified movement/light -- no feedback
//     hardware exists for either). MIC_READY/SPEAKER_READY mean their I2S
//     path initialized, not that audio was acoustically confirmed. All
//     five are essentially unobservable during a cold boot: the body
//     can't process ANY UART traffic, including PING, until its ~56-59s
//     of existing boot diagnostics finish -- see the diagnostic-
//     architecture audit. They matter for STATUS -> Hardware and for
//     detecting a runtime body reset while the display stays powered.)
//   RECORD START | RECORD STOP | RECORD PLAY | RECORD STATUS
//                                 -> STATE RECORD <READY|RECORDING|PLAYING|STOPPED>
//                                    STATE RECORD_SECS <n>
//                                    (or ERR RECORD REFUSED, followed by the
//                                     TRUE state, if the Body declined)
//     (Operates the Body's physically validated Record/Playback V1 --
//     MicRecorder.h -- rather than any recorder on this board. The BODY IS
//     AUTHORITATIVE: this display never decides it is recording, it is told.
//     Every command is answered with the real state whether it succeeded or
//     not, so a refusal (e.g. 'record start' while the speaker is playing,
//     'record play' while recording) self-corrects the UI instead of leaving
//     it showing something that never happened. Body also pushes STATE RECORD
//     unsolicited on any change, so a capture started from the Body's serial
//     console, or an auto-stop at its 30s buffer ceiling, updates the
//     touchscreen exactly like a physical button already does for Body
//     Lights. RECORD_SECS is the Body's real captured length in seconds --
//     the touchscreen timer shows that, not a locally guessed clock.)
//   (invalid request)             -> ERR <reason>

// One-time announce + initial GET_STATUS attempt. Call once from
// setup(), after Serial.begin().
void initLinkManager();

// Call once per loop() iteration. Drives a modest PING heartbeat (needed
// so isBodyLinked() correctly decays if the body goes quiet -- an idle
// but healthy link would otherwise never emit any traffic to prove it's
// still alive). Never blocks.
void updateLinkManager(unsigned long nowMs);

// Classifies one already-trimmed, newline-stripped line from `Serial`.
// Returns true if this module recognized and handled it -- false means
// the caller should try other handlers (e.g. "SFX ..." commands) or
// ignore it. Never blocks.
bool handleLinkLine(const String &line);

// Sends "PING\n". Logs "[LINK] TX PING".
void sendLinkPing();

// P2 BINARY TRANSFER GATE. The Display's link IS UART0 -- the same wire that
// carries every debug line. During a binary song preload, ANY stray Serial
// output would be injected straight into the Body's framed payload stream and
// corrupt the chunk (the loader treats a mismatch as an error, never a seek).
// While quiet is set, the heartbeat and its logging are suppressed; the reader
// stays active so ACK/READY/COMPLETE lines are still processed.
void setLinkQuiet(bool quiet);

// Body ERR replies become one short human line here. main.cpp's sink shows a
// brief banner AND appends to Debug History, so rejections are never silent.
void setLinkErrorSink(void (*fn)(const char *, DbgSeverity));
void noteLinkError(const char *friendly, DbgSeverity sev);
bool linkQuiet();

// Sends "GET_STATUS\n". Logs "[LINK] TX GET_STATUS". Call when the link
// first comes online and whenever the Status screen is opened, so its
// toggle reflects fresh reality.
void sendLinkGetStatus();

// Sends "BODY_LIGHTS ON\n" or "BODY_LIGHTS OFF\n". Logs
// "[LINK] TX BODY_LIGHTS ON|OFF". Does NOT optimistically update
// isBodyLightsOn() -- the UI must wait for a real STATE reply (the body
// is authoritative).
void sendBodyLightsCommand(bool on);

// True if a PONG/STATUS/STATE line has been received within the last
// LINK_TIMEOUT_MS. False (never blocks/crashes) whenever P2 is
// disconnected or the body controller isn't responding -- the normal,
// fully-supported standalone state.
bool isBodyLinked();

// The body's last CONFIRMED Body Lights state (from a STATUS or STATE
// reply -- never from an unconfirmed request). Only meaningful if
// bodyLightsKnown() is true.
bool isBodyLightsOn();
bool bodyLightsKnown();

// Sends "LED_MODE <name>\n" (name must be one of the 9 canonical
// BaseEffect names -- see the protocol comment above). Logs
// "[LINK] TX LED_MODE <name>". Does NOT optimistically update
// currentLedMode() -- waits for the body's STATE reply, same as
// sendBodyLightsCommand().
void sendLedModeCommand(const char *name);

// The body's last CONFIRMED LED mode (canonical name, e.g. "AURORA"),
// from a STATUS or STATE reply -- never from an unconfirmed request.
// Empty string if ledModeKnown() is false.
const char *currentLedMode();
bool ledModeKnown();

// Sends "BODY_BRIGHTNESS <pct>\n" (pct 3-100, any value -- the
// touchscreen slider's precision enhancement). Logs
// "[LINK] TX BODY_BRIGHTNESS <pct>". Does NOT optimistically update
// currentBodyBrightness() -- waits for the body's STATE reply.
void sendBodyBrightnessCommand(uint8_t pct);

// The body's last CONFIRMED brightness percentage (0 if unknown -- check
// bodyBrightnessKnown() first), from a STATUS or STATE reply -- never
// from an unconfirmed request.
uint8_t currentBodyBrightness();
bool bodyBrightnessKnown();

// Sends "AUDIO_LED ON\n" / "AUDIO_LED OFF\n". Logs
// "[LINK] TX AUDIO_LED ON|OFF". Does NOT optimistically update
// isAudioLedOn() -- waits for the body's STATE reply.
void sendAudioLedCommand(bool on);
bool isAudioLedOn();
bool audioLedKnown();

// Sends "AUDIO_MOTOR ON\n" / "AUDIO_MOTOR OFF\n". Logs
// "[LINK] TX AUDIO_MOTOR ON|OFF". Does NOT optimistically update
// isAudioMotorOn() -- waits for the body's STATE reply (which may never
// arrive if the body rejects an ON request -- watch for ERR AUDIO_MOTOR
// BLOCKED via handleLinkLine()'s normal ERR logging).
void sendAudioMotorCommand(bool on);
bool isAudioMotorOn();
bool audioMotorKnown();

// Sends "MIC_SENSITIVITY <pct>\n" (pct 1-100). Logs
// "[LINK] TX MIC_SENSITIVITY <pct>". Does NOT optimistically update
// currentMicSensitivity() -- waits for the body's STATE reply, same as
// sendBodyBrightnessCommand().
void sendMicSensitivityCommand(uint8_t pct);

// The body's last CONFIRMED Mic Sensitivity percentage (0 if unknown --
// check micSensitivityKnown() first), from a STATUS or STATE reply --
// never from an unconfirmed request.
uint8_t currentMicSensitivity();
bool micSensitivityKnown();

// The body's last received Mic Level telemetry (0-100), from an
// unsolicited "MIC_LEVEL <pct>" line -- read-only, no send function
// exists for this field (see the protocol comment above). 0 if never
// received; check micLevelKnown() first. Not "confirmed state" the way
// the STATE-backed getters above are -- just the most recent measurement.
uint8_t currentMicLevel();
bool micLevelKnown();

// Body hardware-readiness state (see the protocol comment above for what
// each field genuinely proves). Read-only, no send functions -- Body-only
// source. Each *Known() is only meaningful once a STATUS or STATE reply
// has actually been received; false before that (e.g. during the body's
// long boot diagnostics, when the link can't respond to anything at all).
bool isBodyLedsReady();
bool bodyLedsReadyKnown();
bool isBodyMicReady();
bool bodyMicReadyKnown();
bool isBodySpeakerReady();
bool bodySpeakerReadyKnown();
bool isBodyMotorReady();
bool bodyMotorReadyKnown();
bool isBodyBootComplete();
bool bodyBootCompleteKnown();

// Last-known full raw status line verbatim after "STATUS " (e.g.
// "BODY_LIGHTS=1 LED_MODE=RAINBOW_FLOW MUTED=0 AUDIO_MODE=0
// BRIGHTNESS=62 MIC_SENSITIVITY=50"). Empty if never received.
// --- Recorder (Body Record/Playback V1) ---
// Sends "RECORD START|STOP|PLAY|STATUS". Like every other command here, this
// does NOT optimistically update the accessors below -- the UI must wait for
// the Body's STATE reply, because the Body is authoritative.
void sendRecordCommand(const char *action);

// The Body's last CONFIRMED recorder state: "READY", "RECORDING", "PLAYING"
// or "STOPPED". Only meaningful when bodyRecordStateKnown() is true; before
// that the UI must show an unknown/placeholder value, never a guessed one.
const char *bodyRecordState();
bool bodyRecordStateKnown();

// The Body's real captured length in seconds (live while recording).
uint32_t bodyRecordSeconds();

// True once if the Body refused the most recent recorder command. Reading it
// CLEARS it -- it is a one-shot edge for showing a transient UI notice, not a
// sticky state (the authoritative state arrives separately as STATE RECORD).
bool consumeRecordRefused();

// --- Speaker volume: ONE global authoritative value ---
//   SPEAKER_VOLUME <0-100>  ->  STATE SPEAKER_VOLUME <actual>
//
// The Body owns the single speaker volume (SpeakerTest.cpp's
// speakerVolumePercent) and every playback path scales by it -- 'record play',
// WAV/BenchAudio, and future SD songs. There is NO separate Audio-screen
// volume, STATUS volume, or recorder volume: both touchscreen controls send to
// this one command and BOTH render from bodySpeakerVolume() below, so changing
// it on either screen updates the other with no second source of truth.
//
// The Body clamps and answers with what it actually applied, so a rejected or
// clamped request can never leave either slider showing a value that is not
// real. 0 is a valid value -- it mutes without disturbing playback state.
void sendSpeakerVolumeCommand(uint8_t percent);

// The Body's last CONFIRMED speaker volume percentage -- the ONE value every
// on-screen volume control renders from. Only meaningful when
// bodySpeakerVolumeKnown() is true.
uint8_t bodySpeakerVolume();
bool bodySpeakerVolumeKnown();

const char *lastBodyStatus();
