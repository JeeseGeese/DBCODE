#include "LinkManager.h"

namespace {
// Heartbeat cadence and the timeout it must comfortably clear (2+ missed
// beats before declaring the link down, so one dropped byte doesn't
// flicker the UI) -- not a leftover test interval, a permanent, modest
// keepalive: see the header comment for why an idle-but-healthy link
// still needs to prove itself periodically.
constexpr uint32_t HEARTBEAT_MS = 3000;
constexpr uint32_t LINK_TIMEOUT_MS = 8000;

bool linkEverSeen = false;
uint32_t lastRxMs = 0;
uint32_t lastHeartbeatMs = 0;
char lastStatus[96] = "";
bool bodyLightsOn = false;
bool bodyLightsIsKnown = false;
char ledMode[16] = "";
bool ledModeIsKnown = false;
uint8_t bodyBrightness = 0;
bool bodyBrightnessIsKnown = false;
bool audioLedOn = false;
bool audioLedIsKnown = false;
bool audioMotorOn = false;
bool audioMotorIsKnown = false;

// Extracts "<FIELD>=0" / "<FIELD>=1" (e.g. "AUDIO_LED=") from a STATUS
// payload. Shared by the two audio-component fields -- same shape as
// parseBodyLightsField, generalized since there are now two of these.
bool parseBinaryField(const String &statusRest, const char *field, bool *out) {
  int idx = statusRest.indexOf(field);
  if (idx < 0) return false;
  int valIdx = idx + strlen(field);
  if (valIdx >= (int)statusRest.length()) return false;
  char c = statusRest[valIdx];
  if (c != '0' && c != '1') return false;
  *out = (c == '1');
  return true;
}

void markLinked() {
  linkEverSeen = true;
  lastRxMs = millis();
}

// Extracts "BODY_LIGHTS=0" / "BODY_LIGHTS=1" from a STATUS payload (the
// substring after "STATUS "). Absent field leaves cached state untouched
// rather than guessing.
void parseBodyLightsField(const String &statusRest) {
  int idx = statusRest.indexOf("BODY_LIGHTS=");
  if (idx < 0) return;
  char c = statusRest[idx + 12];
  bodyLightsOn = (c == '1');
  bodyLightsIsKnown = true;
}

// Extracts "LED_MODE=<NAME>" (terminated by the next space or end of
// string) from a STATUS payload. Absent field leaves cached state
// untouched rather than guessing.
void parseLedModeField(const String &statusRest) {
  int idx = statusRest.indexOf("LED_MODE=");
  if (idx < 0) return;
  int start = idx + 9;
  int end = statusRest.indexOf(' ', start);
  if (end < 0) end = statusRest.length();
  String name = statusRest.substring(start, end);
  snprintf(ledMode, sizeof(ledMode), "%s", name.c_str());
  ledModeIsKnown = true;
  Serial.printf("[UI] status sync LED_MODE=%s\n", ledMode);
}

// Extracts "BRIGHTNESS=<0-3 digits>" from a STATUS payload. Bounded,
// digits-only parse (no atoi on untrusted input); absent/malformed field
// leaves cached state untouched.
void parseBrightnessField(const String &statusRest) {
  int idx = statusRest.indexOf("BRIGHTNESS=");
  if (idx < 0) return;
  int start = idx + 11;
  uint16_t v = 0;
  int i = start;
  for (; i < (int)statusRest.length() && i < start + 3; i++) {
    char c = statusRest[i];
    if (c < '0' || c > '9') break;
    v = v * 10 + (c - '0');
  }
  if (i == start || v > 100) return;  // no digits found, or out of any sane range
  bodyBrightness = (uint8_t)v;
  bodyBrightnessIsKnown = true;
}
}  // namespace

void initLinkManager() {
  Serial.println(F("[LINK] using UART0/Serial (shared with USB console + P2 \"Serial Port\" connector)"));
  sendLinkGetStatus();  // one attempt at boot; harmless no-op if nothing is connected yet
}

void updateLinkManager(unsigned long nowMs) {
  if (nowMs - lastHeartbeatMs >= HEARTBEAT_MS) {
    lastHeartbeatMs = nowMs;
    sendLinkPing();
  }
}

bool handleLinkLine(const String &line) {
  if (line == "PONG") {
    Serial.println(F("[LINK] RX PONG"));
    markLinked();
    return true;
  }
  if (line == "PING") {  // symmetry: answer a body-initiated ping too
    Serial.println(F("[LINK] RX PING"));
    Serial.print(F("PONG\n"));
    Serial.println(F("[LINK] TX PONG"));
    markLinked();
    return true;
  }
  if (line.startsWith("STATUS ")) {
    String rest = line.substring(7);
    Serial.printf("[LINK] RX STATUS %s\n", rest.c_str());
    snprintf(lastStatus, sizeof(lastStatus), "%s", rest.c_str());
    parseBodyLightsField(rest);
    parseLedModeField(rest);
    parseBrightnessField(rest);
    if (parseBinaryField(rest, "AUDIO_LED=", &audioLedOn)) audioLedIsKnown = true;
    if (parseBinaryField(rest, "AUDIO_MOTOR=", &audioMotorOn)) audioMotorIsKnown = true;
    markLinked();
    return true;
  }
  if (line == "STATE BODY_LIGHTS ON" || line == "STATE BODY_LIGHTS OFF") {
    bodyLightsOn = line.endsWith("ON");
    bodyLightsIsKnown = true;
    Serial.printf("[LINK] RX STATE BODY_LIGHTS %s\n", bodyLightsOn ? "ON" : "OFF");
    markLinked();
    return true;
  }
  if (line.startsWith("STATE LED_MODE ")) {
    // "STATE LED_MODE " is exactly 15 chars (verified: S-T-A-T-E,sp,
    // L-E-D-_-M-O-D-E,sp = 5+1+8+1) -- substring(16) previously chopped
    // the mode name's first letter (e.g. "AURORA" -> "URORA"), so it
    // never matched any of the 9 canonical names and no card ever
    // highlighted, even though the body-confirmed state itself was
    // correct. Root cause of the "LEDs change but nothing highlights" bug.
    String name = line.substring(15);
    snprintf(ledMode, sizeof(ledMode), "%s", name.c_str());
    ledModeIsKnown = true;
    Serial.printf("[LINK] RX STATE LED_MODE %s\n", ledMode);
    markLinked();
    return true;
  }
  if (line.startsWith("STATE BRIGHTNESS ")) {
    // "STATE BRIGHTNESS " is exactly 17 chars (verified precisely --
    // this exact off-by-one class of bug already bit STATE LED_MODE once;
    // double-checking here rather than trusting manual counting again).
    uint16_t v = 0;
    bool any = false;
    for (int i = 17; i < (int)line.length() && i < 20; i++) {
      char c = line[i];
      if (c < '0' || c > '9') break;
      v = v * 10 + (c - '0');
      any = true;
    }
    if (any && v <= 100) {
      bodyBrightness = (uint8_t)v;
      bodyBrightnessIsKnown = true;
      Serial.printf("[LINK] RX STATE BRIGHTNESS %u\n", (unsigned)bodyBrightness);
    } else {
      Serial.printf("[LINK] RX STATE BRIGHTNESS (malformed) %s\n", line.c_str());
    }
    markLinked();
    return true;
  }
  if (line == "STATE AUDIO_LED ON" || line == "STATE AUDIO_LED OFF") {
    audioLedOn = line.endsWith("ON");
    audioLedIsKnown = true;
    Serial.printf("[LINK] RX STATE AUDIO_LED %s\n", audioLedOn ? "ON" : "OFF");
    markLinked();
    return true;
  }
  if (line == "STATE AUDIO_MOTOR ON" || line == "STATE AUDIO_MOTOR OFF") {
    audioMotorOn = line.endsWith("ON");
    audioMotorIsKnown = true;
    Serial.printf("[LINK] RX STATE AUDIO_MOTOR %s\n", audioMotorOn ? "ON" : "OFF");
    markLinked();
    return true;
  }
  if (line.startsWith("ERR")) {
    Serial.printf("[LINK] RX %s\n", line.c_str());
    markLinked();  // body is still there and answering, just rejected the request
    return true;
  }
  return false;
}

void sendLinkPing() {
  Serial.print(F("PING\n"));
  Serial.println(F("[LINK] TX PING"));
}

void sendLinkGetStatus() {
  Serial.print(F("GET_STATUS\n"));
  Serial.println(F("[LINK] TX GET_STATUS"));
}

void sendBodyLightsCommand(bool on) {
  Serial.print(on ? F("BODY_LIGHTS ON\n") : F("BODY_LIGHTS OFF\n"));
  Serial.printf("[LINK] TX BODY_LIGHTS %s\n", on ? "ON" : "OFF");
}

void sendLedModeCommand(const char *name) {
  Serial.printf("LED_MODE %s\n", name);
  Serial.printf("[LINK] TX LED_MODE %s\n", name);
}

void sendBodyBrightnessCommand(uint8_t pct) {
  Serial.printf("BODY_BRIGHTNESS %u\n", (unsigned)pct);
  Serial.printf("[LINK] TX BODY_BRIGHTNESS %u\n", (unsigned)pct);
}

void sendAudioLedCommand(bool on) {
  Serial.print(on ? F("AUDIO_LED ON\n") : F("AUDIO_LED OFF\n"));
  Serial.printf("[LINK] TX AUDIO_LED %s\n", on ? "ON" : "OFF");
}

void sendAudioMotorCommand(bool on) {
  Serial.print(on ? F("AUDIO_MOTOR ON\n") : F("AUDIO_MOTOR OFF\n"));
  Serial.printf("[LINK] TX AUDIO_MOTOR %s\n", on ? "ON" : "OFF");
}

bool isBodyLinked() { return linkEverSeen && (millis() - lastRxMs) < LINK_TIMEOUT_MS; }

bool isBodyLightsOn() { return bodyLightsOn; }
bool bodyLightsKnown() { return bodyLightsIsKnown; }

const char *currentLedMode() { return ledMode; }
bool ledModeKnown() { return ledModeIsKnown; }

uint8_t currentBodyBrightness() { return bodyBrightness; }
bool bodyBrightnessKnown() { return bodyBrightnessIsKnown; }

bool isAudioLedOn() { return audioLedOn; }
bool audioLedKnown() { return audioLedIsKnown; }

bool isAudioMotorOn() { return audioMotorOn; }
bool audioMotorKnown() { return audioMotorIsKnown; }

const char *lastBodyStatus() { return lastStatus; }
