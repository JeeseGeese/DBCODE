#pragma once

#include <Arduino.h>

// LINK HARDWARE layer -- PLANNED / NOT YET WIRED. Sole owner of a second,
// independent hardware UART (Serial1) for the future touchscreen-ESP32
// link, remapped via the ESP32-S3's GPIO matrix onto two pins confirmed
// free against docs/current/GPIO_MAP.md's reserved-pin table (LED=4,
// buttons=10/11/17/5, I2S=6/7/15/16, motor=8/9), boot-strapping pins
// (0/3/45/46), native USB-OTG pins (19/20, unused by this board's
// CH343-bridged USB-C but avoided per that same doc's caution), the
// CH343-bridged UART0 console (default GPIO43/44), and the N16R8 octal
// PSRAM/flash-reserved range (26-37 -- see
// docs/lessons/n16r8-reserved-flash-psram-pins.md). See
// docs/current/... link-architecture note for the chosen pair (RX=12,
// TX=13) and the matching display-side pins.
//
// This board must remain fully standalone: physical buttons, LEDs,
// motor, and audio all continue to work with zero dependency on this
// link. No existing control path is touched by this module -- it only
// READS existing state accessors (Controls.h/LedEffects.h) to answer
// GET_STATUS, and does not yet perform any command (LED/motor/audio
// changes) -- see the V1 "first milestone is transport-only" note.

// Starts Serial1 @ 115200, remapped to RX=12/TX=13. Safe to call even if
// nothing is physically connected. Call once from setup(), after
// Controls/LedEffects are initialized (GET_STATUS reads their state).
void initLinkManager();

// Non-blocking line parser -- call every loop() iteration. Responds to
// "PING" with "PONG", and to "GET_STATUS" with a compact "STATUS ..."
// line built from EXISTING read-only accessors (no duplicated state).
void updateLinkManager(unsigned long nowMs);
