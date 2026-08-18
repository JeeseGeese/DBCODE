#pragma once

// Canonical Body hardware-readiness state -- Phase 1 of the diagnostic
// architecture (see docs/current/AUDIO_ANALYSIS.md-style living docs for
// the full audit). Deliberately tiny: only the fields that had NO existing
// real signal anywhere else in the firmware. Mic readiness already has
// AudioAnalyzer.h's isMicReady(); Speaker readiness already has
// SpeakerTest.h's isSpeakerReady() -- both reused directly by LinkManager,
// never duplicated here.
//
// LEDS_READY genuinely proves: Adafruit_NeoPixel::begin() returned true
// (GPIO/RMT output peripheral configured). WS2812 has no feedback line --
// this does NOT prove any LED physically lit or responded.
//
// MOTOR_READY genuinely proves: the boot-time forward/reverse DRV8833
// bring-up check (see main.cpp's setup()) issued its commands without a
// firmware-level error. The DRV8833/motor path is open-loop -- no current
// sense, no encoder -- so this does NOT prove the motor physically moved.
//
// BOOT_COMPLETE genuinely proves: setup() reached its existing
// "[SYSTEM] Ready" point. Timing is UNCHANGED by this phase -- still
// ~56-59s including the existing HardwareTest/MicRetest diagnostics.
void setLedsReady(bool ready);
bool isLedsReady();

void setMotorBringupReady(bool ready);
bool isMotorBringupReady();

void setBodyBootComplete(bool complete);
bool isBodyBootComplete();
