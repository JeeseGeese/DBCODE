#pragma once

// TEMPORARY diagnostic (not part of the normal boot/link protocol): proves
// Sunny can record real microphone audio and play it back through the
// EXISTING proven PCM playback scheduler, before any touchscreen Record/
// Playback UI or Raspberry Pi work. See 'recordtest'/'playrecording' in
// Controls.cpp. Reads the SAME shared full-duplex I2S_NUM_0 port
// AudioAnalyzer.cpp already reads from (no new I2S driver, no
// reconfiguration) and writes through SpeakerTest.h's startSpeakerPlayBuffer()
// (no new playback engine). Never runs automatically -- explicit commands
// only. Does not touch Mic Sensitivity, AudioFeatures, or the Audio Reactive
// path in any way; captures the raw microphone PCM stream directly.

// 'recordtest': allocates a ~5s PSRAM buffer (first call only; reused after)
// and blocks for ~5s capturing raw mic samples (same bounded, operator-
// triggered blocking precedent as 'hardwaretest run'/'micretest run').
// Prints duration/sample count/bytes/PSRAM allocation/raw peak+RMS/whether
// saturation occurred. Returns false only on PSRAM allocation failure or a
// completely empty capture.
bool startMicRecordTest();

// 'playrecording [gain]': plays the buffer captured by the most recent
// 'recordtest', scaled by `gain` (1.0 = unmodified raw), through the
// existing PCM_CLIP scheduler, at the current normal speaker volume.
// Always scales from the pristine raw capture (never a previously-scaled
// copy), so repeated calls at different gains never re-record and never
// compound rounding -- see MicRecorder.cpp's own comment. Prints the
// resulting peak/RMS before playing. Refuses (prints why) if no recording
// exists yet.
bool startMicRecordPlayback(float gain);
