#pragma once

#include <Arduino.h>
#include "Config.h"

// Snapshot of the current audio analysis state, recomputed once per
// analysis window (~MIC_PRINT_INTERVAL_MS). Overlays read this; they never
// touch the I2S/capture internals directly.
struct AudioFeatures {
  float rms;                // raw DC-corrected RMS, this window
  float normalized;         // 0..1 against the adaptive noise floor / AUDIO_MAX_RMS ceiling
  float envelope;           // attack/release-smoothed `normalized`
  float transientStrength;  // normalized units/second rise rate of `envelope`
  float lowFrequencyEnergy; // 0..1 low-frequency proxy (see AUDIO_BASS_* in Config.h) -- not true FFT bass
  bool clap;                // edge-triggered, cooldown-gated: a sharp loud event just happened
  bool transient;           // edge-triggered, cooldown-gated: a fast envelope rise just happened
  // BEGIN HARDWARE TEST SUPPORT -- exposes the peak magnitude already
  // computed internally each window (previously computed, never stored).
  // Remove this field + its one assignment in AudioAnalyzer.cpp alongside
  // HardwareTest.h/.cpp when the hardware test is removed.
  float peak; // raw DC-corrected peak sample magnitude, this window
  // END HARDWARE TEST SUPPORT
};

// Verifies the shared full-duplex I2S bus (see include/SharedI2S.h,
// I2S_NUM_0, 16kHz, 32-bit-per-slot, stereo RIGHT_LEFT) is ready and sets
// up microphone processing state -- does NOT install or configure the I2S
// driver itself; call initSharedI2S() first. Extracts only the mic's
// active slot (Config.h's MIC_I2S_SLOT_INDEX) from each stereo RX frame,
// preserving the original 24-bit-left-justified sample interpretation.
// Prints its own success/failure diagnostics. Returns true on success.
bool initAudioAnalyzer();

// Must be called every loop() iteration, unconditionally (including while
// muted) -- this is what keeps I2S capture and AudioFeatures fresh
// regardless of what's being rendered.
void updateAudioAnalyzer();

// isMicReady() proves the I2S driver initialized (set inside
// initAudioAnalyzer()) UNTIL runMicQuickCheck() is called -- after that,
// it also requires real non-zero samples having actually been observed.
// See runMicQuickCheck()'s own comment.
bool isMicReady();
const AudioFeatures &getAudioFeatures();
float getNoiseFloorEstimate();

// Short (bounded, ~MIC_QUICK_CHECK_MS) BLOCKING read loop -- part of
// Sunny's normal-boot short self-check (see the boot-architecture
// redesign), NOT a replacement for the deeper HardwareTest/MicRetest
// diagnostics (still available on demand, see main.cpp's service
// commands). Upgrades isMicReady()'s claim from "I2S initialized" to
// "I2S initialized AND real non-zero samples were actually observed" --
// if no non-zero sample arrives within the window, downgrades micReady
// to false (with a one-line WARNING) rather than leaving a false claim.
// Call once, after initAudioAnalyzer() has already succeeded.
void runMicQuickCheck();

// Mic Sensitivity -- a SOFTWARE mapping from measured RMS into
// AudioFeatures.normalized, not analog microphone gain (the INMP441 is
// digital). Rescales the effective normalization ceiling (AUDIO_MAX_RMS)
// only; the adaptive noise floor is untouched, so raising sensitivity
// never eliminates ambient-noise rejection, and AUDIO_CLAP_THRESHOLD
// (an absolute RMS value) is completely unaffected -- clap detection
// stays exactly as sensitive regardless of this setting. 1-100 (not
// 0-100: 0 would read as "off/broken" when it's really just "extremely
// insensitive but still active"). 50 is the default and reproduces the
// original AUDIO_MAX_RMS-only mapping exactly, so adding this control
// does not change Sunny's already-validated boot-time behavior. Session-
// only -- resets to 50 on reboot, no NVS persistence yet. This is the ONE
// canonical mic-sensitivity value: the Audio Reactive LED overlay and
// MusicMotorController both already read AudioFeatures.normalized/
// .envelope (derived from the same computeFeatures() calculation this
// affects), so they share this setting automatically -- no separate
// per-consumer sensitivity value exists or should be added.
void setMicSensitivityPercent(uint8_t percent);  // out-of-range input is clamped, not rejected
uint8_t getMicSensitivityPercent();

// Gates the throttled '[MIC] rms=... floorAdj=... sens=... norm=...'
// calibration line (~1 per analysis window, ~8Hz -- see
// MIC_PRINT_INTERVAL_MS) -- for physically calibrating the sensitivity
// mapping against real festival/home/quiet-room measurements. Independent
// of setAudioLogEnabled()'s heartbeat/fault-warning gate above.
void setMicDiagEnabled(bool enabled);
bool isMicDiagEnabled();

// Full diagnostic dump: current AudioFeatures plus the active tuning
// constants. Used by Button4 double-press, the 'd' serial command, and
// folded into 'status'. Always prints when called -- this is a deliberate,
// on-demand pull, not the continuous background output gated below, so it
// is NOT affected by setAudioLogEnabled().
void printAudioDiagnostics();

// Gates the CONTINUOUS/repeating audio output only: the periodic [AUDIO]
// rms/env heartbeat and the mic fault-check WARN/HINT messages (samples
// stuck/saturated/zero, I2S reads returning 0 repeatedly) -- these are what
// make the serial monitor hard to read during normal operation. Does NOT
// affect: I2S init success/error banners (one-time, always print),
// microphone sampling, envelope/RMS computation, audio-reactive LED
// rendering, or on-demand dumps (printAudioDiagnostics()/'status') --
// those are separate concepts (see main.cpp's '7' command comment).
// Defaults to disabled (quiet) -- see initAudioAnalyzer().
void setAudioLogEnabled(bool enabled);
bool isAudioLogEnabled();
