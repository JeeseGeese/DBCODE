#pragma once
#include <stddef.h>
#include <stdint.h>

// DEBUG HISTORY -- a small, fixed-size RAM ring of MEANINGFUL events, for
// answering "what actually went wrong recently?" on the device itself.
//
// Deliberately NOT a serial-log mirror. High-frequency traffic (PING/PONG,
// MIC_LEVEL telemetry, slider drags, touch coordinates, LED refreshes, animation
// frames, repeated status snapshots) must never be logged here -- it would push
// the one entry that mattered off the end within seconds.
//
// RAM-only by design. No microSD writes, no persistence, no dynamic allocation:
// the whole ring is a static array, and the oldest entry rolls off when full.
// Richer/persistent logging belongs to the future Raspberry Pi, not to a
// display controller whose contiguous heap is already the binding constraint.
//
// Pure logic -- no LVGL, no Serial -- same pattern as UIState.h/AudioUiState.h,
// so it can be reasoned about (and host-tested) without hardware.

// Mixed case deliberately: Arduino.h #defines DISPLAY (0x1) and SERIAL (0x0)
// as macros, which would mangle all-caps enumerators.
enum class DbgSource : uint8_t { System, Display, Body, Link, Audio };
// Mixed case deliberately: Arduino.h #defines ERROR (and friends) as macros,
// which would mangle all-caps enumerators.
enum class DbgSeverity : uint8_t { Info, Warn, Error };

constexpr int DEBUG_HISTORY_CAPACITY = 32;
constexpr size_t DEBUG_MSG_MAX = 38;

struct DebugEntry {
  uint32_t uptimeSec;    // elapsed since boot -- Sunny has no RTC and must not gain one for this
  DbgSource source;
  DbgSeverity severity;
  char msg[DEBUG_MSG_MAX];
};

// Appends one event. Truncates msg to DEBUG_MSG_MAX-1. Oldest rolls off.
void debugLog(DbgSource source, DbgSeverity severity, uint32_t uptimeSec, const char *msg);

int debugHistoryCount();
// index 0 = NEWEST. Returns nullptr when out of range.
const DebugEntry *debugHistoryItem(int index);
void debugHistoryClear();

const char *debugSourceName(DbgSource s);
const char *debugSeverityName(DbgSeverity s);
