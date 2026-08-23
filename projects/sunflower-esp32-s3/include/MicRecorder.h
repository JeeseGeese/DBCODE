#pragma once
#include <stddef.h>
#include <stdint.h>

// Mic Record/Playback V1: proves Sunny can capture real microphone audio into
// PSRAM and play it back through the EXISTING validated speaker path, before
// any touchscreen microSD or streaming work. Reads the SAME shared full-duplex
// I2S_NUM_0 port AudioAnalyzer.cpp reads from (no new I2S driver, no
// reconfiguration) and plays through SpeakerTest.h's startSpeakerPlayBuffer()
// (no new playback engine). Never runs automatically -- explicit commands only.
// Captures the raw microphone stream directly: no Mic Sensitivity gain, no DC
// correction, no AudioFeatures smoothing.
//
// ---------------------------------------------------------------------------
// EXCLUSIVE MIC OWNERSHIP -- the load-bearing invariant of this module
// ---------------------------------------------------------------------------
// There are two consumers of the same I2S RX stream:
//
//   updateAudioAnalyzer()  -- i2s_read(I2S_PORT, ..., 20ms), EVERY loop()
//   this module            -- i2s_read(I2S_PORT, ...) while recording
//
// i2s_read() is destructive: whatever one caller takes, the other never sees.
// If both run, they SPLIT the sample stream between them -- the recording gets
// periodic holes (audible dropouts, and a capture shorter than wall-clock
// time) while Audio Reactive simultaneously starves. Neither side reports an
// error; both just silently receive a fraction of the audio.
//
// The pre-existing blocking 'recordtest' never hit this, but only by accident:
// it monopolises loop() for its whole capture, so updateAudioAnalyzer()
// physically cannot run during it. A non-blocking, loop-serviced recorder has
// no such accidental protection, so ownership must be made explicit:
//
//   main.cpp gates updateAudioAnalyzer() on !isMicRecordingActive()
//
// This is the same fix shape as the console's single-Serial.read()-owner
// invariant (see ENGINEERING_LESSONS.md): establish ONE owner rather than
// narrowing the race window. Consequence, accepted deliberately for V1:
// AudioFeatures hold their last values while recording, so Audio Reactive
// LEDs freeze for the duration and resume on 'record stop'.
//
// V1 is strictly sequential -- 'record start' refuses while the speaker is
// playing, and 'record play' refuses while recording. Simultaneous
// record-while-playing is deliberately out of scope until the simple path is
// physically validated.

// --- Operator-controlled capture: 'record start' / 'record stop' ---

// Arms non-blocking capture and takes exclusive mic ownership. Allocates the
// PSRAM buffer on first use (MIC_RECORD_MAX_SECONDS). Returns false, without
// arming, if already recording, if the speaker is currently playing, or if
// PSRAM allocation fails. Any previous recording is discarded at this point.
bool startMicRecording();

// Ends capture, releases mic ownership, and prints the capture report
// (duration, samples, bytes, 16-bit peak/RMS, raw 24-bit range, saturation).
// Returns false if no capture was running or nothing was captured.
bool stopMicRecording();

// True while this module owns the mic. main.cpp MUST gate
// updateAudioAnalyzer() on this being false -- see the ownership note above.
bool isMicRecordingActive();

// Must be called every loop() iteration. Drains the I2S RX ring into PSRAM
// while recording; no-op otherwise. Bounded per call (see
// MIC_RECORD_MAX_READS_PER_LOOP) so it can never stall loop() and starve the
// once-per-loop speaker feeder. Auto-stops when the buffer is full.
void updateMicRecorder(unsigned long nowMs);

// 'record status': state, captured duration, and remaining capacity.
void printMicRecorderStatus();

// Read-only accessors for the Body<->Display link (LinkManager.cpp). They
// report, never command -- nothing here can change recorder behaviour, so the
// physically validated capture path is untouched by having a second observer.
// While recording this returns the live elapsed capture; once stopped it holds
// the final captured length, so the touchscreen shows a real figure rather
// than counting locally and hoping it matches.
uint32_t micRecordedSeconds();
bool micHaveRecording();

// --- Playback: 'record play [gain]' ---

// Plays the most recent capture (from EITHER 'record stop' or the legacy
// blocking 'recordtest') through the existing PCM_CLIP scheduler at the
// current normal speaker volume. Always scales from the pristine raw capture,
// never from a previously-scaled copy, so repeated calls at different gains
// never re-record and never compound rounding. At gain 1.0 the raw buffer is
// played directly and no scratch copy is allocated at all. Refuses (prints
// why) if nothing is recorded, or while a capture is in progress.
bool startMicRecordPlayback(float gain);

// --- Legacy blocking diagnostic (superseded, retained for A/B) ---

// 'recordtest': blocks for ~5s capturing raw mic samples, then prints the same
// report as 'record stop'. Superseded by 'record start'/'record stop'; kept
// deliberately during bring-up so a suspect non-blocking capture can be
// compared against a known-good blocking one. Shares the same PSRAM buffer and
// the same playback path -- it is not a second implementation.
bool startMicRecordTest();
