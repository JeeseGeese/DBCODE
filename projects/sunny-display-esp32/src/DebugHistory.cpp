#include "DebugHistory.h"

#include <string.h>

namespace {
DebugEntry ring[DEBUG_HISTORY_CAPACITY];
int count = 0;   // entries currently held (<= capacity)
int head = 0;    // index of the next slot to write
}  // namespace

void debugLog(DbgSource source, DbgSeverity severity, uint32_t uptimeSec, const char *msg) {
  DebugEntry &e = ring[head];
  e.uptimeSec = uptimeSec;
  e.source = source;
  e.severity = severity;
  if (msg) {
    strncpy(e.msg, msg, DEBUG_MSG_MAX - 1);
    e.msg[DEBUG_MSG_MAX - 1] = '\0';
  } else {
    e.msg[0] = '\0';
  }
  head = (head + 1) % DEBUG_HISTORY_CAPACITY;
  if (count < DEBUG_HISTORY_CAPACITY) count++;
}

int debugHistoryCount() { return count; }

const DebugEntry *debugHistoryItem(int index) {
  if (index < 0 || index >= count) return nullptr;
  // index 0 = newest -> walk backwards from the most recently written slot
  int slot = (head - 1 - index + 2 * DEBUG_HISTORY_CAPACITY) % DEBUG_HISTORY_CAPACITY;
  return &ring[slot];
}

void debugHistoryClear() { count = 0; head = 0; }

const char *debugSourceName(DbgSource s) {
  switch (s) {
    case DbgSource::System:  return "SYSTEM";
    case DbgSource::Display: return "DISPLAY";
    case DbgSource::Body:    return "BODY";
    case DbgSource::Link:    return "LINK";
    case DbgSource::Audio:   return "AUDIO";
  }
  return "?";
}

const char *debugSeverityName(DbgSeverity s) {
  switch (s) {
    case DbgSeverity::Info:  return "INFO";
    case DbgSeverity::Warn:  return "WARN";
    case DbgSeverity::Error: return "ERROR";
  }
  return "?";
}
