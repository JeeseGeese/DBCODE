#pragma once

// Non-blocking normal-boot self-check sequencer (2026-08 boot-architecture
// redesign -- see docs/current/AUDIO_ANALYSIS.md-style living docs / the
// diagnostic-architecture audit for the full rationale). Runs from
// loop(), NOT setup(): setup() now only does the always-instant essential
// hardware init (motor pin low, Serial, LED strip begin, I2S bus, mic I2S
// init, speaker init, controls, link init) and returns almost
// immediately, so updateLinkManager() starts servicing UART right away
// instead of the link being completely dark for ~56-59s like before.
//
// This sequencer then advances through the two remaining short self-
// checks (mic sample verification, motor bring-up) ONE STAGE PER
// updateBootSequence() CALL -- each stage's own bounded blocking work
// (the ~MIC_QUICK_CHECK_MS mic check, the ~750ms motor forward/reverse
// check) still blocks for its own short duration, but control returns to
// loop() BETWEEN stages, so updateLinkManager() genuinely observes and
// pushes each readiness flag (via the existing STATE change-detection
// pattern -- no new UART message family needed) as it flips, not all at
// once at the end.
//
// The deep HardwareTest/MicRetest diagnostics are deliberately NOT part
// of this sequence -- they are valuable service/engineering tools, kept
// fully intact, but no longer auto-run during normal boot. See main.cpp's
// 'hardwaretest run'/'micretest run' serial commands to invoke them on
// demand, any time after normal boot completes.
void startBootSequence(unsigned long now);

// Call once per loop() iteration, unconditionally -- no-op once the
// sequence has already completed (isBootSequenceComplete() true).
void updateBootSequence(unsigned long now);

bool isBootSequenceComplete();
