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
// 224, not 96: the worst-case STATUS payload (after stripping "STATUS "
// and the trailing newline) now runs to ~190 chars with the Phase 1
// hardware-readiness fields added -- verified with python3 -c
// "print(len(...))" rather than guessing; 96 would have silently
// truncated it.
char lastStatus[224] = "";
bool bodyLightsOn = false;
bool bodyLightsIsKnown = false;
char ledMode[16] = "";
bool ledModeIsKnown = false;
uint8_t bodyBrightness = 0;
bool bodyBrightnessIsKnown = false;
uint8_t speakerVolume = 0;         // last CONFIRMED speaker volume from the Body
bool speakerVolumeIsKnown = false;
String recordState = "";           // last CONFIRMED recorder state from the Body
bool recordStateIsKnown = false;   // never report a state we were not told
uint32_t recordSeconds = 0;        // Body's real captured length, not a local clock
bool recordRefused = false;        // one-shot: set on ERR RECORD, cleared when read
bool audioLedOn = false;
bool audioLedIsKnown = false;
bool audioMotorOn = false;
bool audioMotorIsKnown = false;
uint8_t micSensitivity = 0;
bool micSensitivityIsKnown = false;
uint8_t micLevel = 0;
bool micLevelIsKnown = false;
bool bodyLedsReady = false;
bool bodyLedsReadyIsKnown = false;
bool bodyMicReady = false;
bool bodyMicReadyIsKnown = false;
bool bodySpeakerReady = false;
bool bodySpeakerReadyIsKnown = false;
bool bodyMotorReady = false;
bool bodyMotorReadyIsKnown = false;
bool bodyBootIsComplete = false;
bool bodyBootCompleteIsKnown = false;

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

// Extracts "MIC_SENSITIVITY=<1-3 digits>" from a STATUS payload -- same
// bounded, digits-only shape as parseBrightnessField() above (1-100
// range; a bare 0 is rejected, matching the body's own 1-100 range).
void parseMicSensitivityField(const String &statusRest) {
  int idx = statusRest.indexOf("MIC_SENSITIVITY=");
  if (idx < 0) return;
  // "MIC_SENSITIVITY=" is exactly 16 chars (verified: python3 -c
  // "print(len(...))" -- this off-by-one class of bug already bit STATE
  // LED_MODE once; double-checking rather than trusting manual counting).
  int start = idx + 16;
  uint16_t v = 0;
  int i = start;
  for (; i < (int)statusRest.length() && i < start + 3; i++) {
    char c = statusRest[i];
    if (c < '0' || c > '9') break;
    v = v * 10 + (c - '0');
  }
  if (i == start || v < 1 || v > 100) return;
  micSensitivity = (uint8_t)v;
  micSensitivityIsKnown = true;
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
    parseMicSensitivityField(rest);
    if (parseBinaryField(rest, "AUDIO_LED=", &audioLedOn)) audioLedIsKnown = true;
    if (parseBinaryField(rest, "AUDIO_MOTOR=", &audioMotorOn)) audioMotorIsKnown = true;
    if (parseBinaryField(rest, "LEDS_READY=", &bodyLedsReady)) bodyLedsReadyIsKnown = true;
    if (parseBinaryField(rest, "MIC_READY=", &bodyMicReady)) bodyMicReadyIsKnown = true;
    if (parseBinaryField(rest, "SPEAKER_READY=", &bodySpeakerReady)) bodySpeakerReadyIsKnown = true;
    if (parseBinaryField(rest, "MOTOR_READY=", &bodyMotorReady)) bodyMotorReadyIsKnown = true;
    if (parseBinaryField(rest, "BOOT_COMPLETE=", &bodyBootIsComplete)) bodyBootCompleteIsKnown = true;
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
  if (line.startsWith("STATE MIC_SENSITIVITY ")) {
    // "STATE MIC_SENSITIVITY " is exactly 22 chars (verified: python3 -c
    // "print(len(...))" -- same off-by-one precaution as STATE BRIGHTNESS).
    uint16_t v = 0;
    bool any = false;
    for (int i = 22; i < (int)line.length() && i < 25; i++) {
      char c = line[i];
      if (c < '0' || c > '9') break;
      v = v * 10 + (c - '0');
      any = true;
    }
    if (any && v >= 1 && v <= 100) {
      micSensitivity = (uint8_t)v;
      micSensitivityIsKnown = true;
      Serial.printf("[LINK] RX STATE MIC_SENSITIVITY %u\n", (unsigned)micSensitivity);
    } else {
      Serial.printf("[LINK] RX STATE MIC_SENSITIVITY (malformed) %s\n", line.c_str());
    }
    markLinked();
    return true;
  }
  if (line.startsWith("MIC_LEVEL ")) {
    // Read-only telemetry, NOT a "STATE ..." line -- see the protocol doc
    // comment in LinkManager.h. "MIC_LEVEL " is exactly 10 chars
    // (verified). Deliberately does NOT call markLinked() on its own
    // separate cadence concern -- it already does via the shared
    // link-alive check below like every other recognized line, so a
    // steady stream of MIC_LEVEL updates alone is enough to prove the
    // link is healthy even if nothing else changes.
    uint16_t v = 0;
    bool any = false;
    for (int i = 10; i < (int)line.length() && i < 13; i++) {
      char c = line[i];
      if (c < '0' || c > '9') break;
      v = v * 10 + (c - '0');
      any = true;
    }
    if (any && v <= 100) {
      micLevel = (uint8_t)v;
      micLevelIsKnown = true;
    }
    markLinked();
    return true;
  }
  if (line.startsWith("STATE SPEAKER_VOLUME ")) {
    speakerVolume = (uint8_t)line.substring(21).toInt();
    speakerVolumeIsKnown = true;
    Serial.printf("[LINK] RX STATE SPEAKER_VOLUME %u\n", (unsigned)speakerVolume);
    markLinked();
    return true;
  }
  if (line.startsWith("STATE RECORD_SECS ")) {
    recordSeconds = (uint32_t)line.substring(18).toInt();
    Serial.printf("[LINK] RX STATE RECORD_SECS %lu\n", (unsigned long)recordSeconds);
    markLinked();
    return true;
  }
  if (line.startsWith("STATE RECORD ")) {
    recordState = line.substring(13);
    recordState.trim();
    recordStateIsKnown = true;
    Serial.printf("[LINK] RX STATE RECORD %s\n", recordState.c_str());
    markLinked();
    return true;
  }
  if (line.startsWith("ERR RECORD")) {
    // One-shot edge only. The Body always follows a refusal with the TRUE
    // state, so this exists purely to let the UI say "that was refused" --
    // never to infer what the recorder is actually doing.
    recordRefused = true;
    Serial.printf("[LINK] RX %s\n", line.c_str());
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
  // Hardware-readiness STATE lines -- Body-only source, "1"/"0" not
  // "ON"/"OFF" (matches how the body actually sends them; see
  // LinkManager.h's protocol comment for what each field proves).
  if (line == "STATE LEDS_READY 1" || line == "STATE LEDS_READY 0") {
    bodyLedsReady = line.endsWith("1");
    bodyLedsReadyIsKnown = true;
    Serial.printf("[LINK] RX STATE LEDS_READY %d\n", bodyLedsReady ? 1 : 0);
    markLinked();
    return true;
  }
  if (line == "STATE MIC_READY 1" || line == "STATE MIC_READY 0") {
    bodyMicReady = line.endsWith("1");
    bodyMicReadyIsKnown = true;
    Serial.printf("[LINK] RX STATE MIC_READY %d\n", bodyMicReady ? 1 : 0);
    markLinked();
    return true;
  }
  if (line == "STATE SPEAKER_READY 1" || line == "STATE SPEAKER_READY 0") {
    bodySpeakerReady = line.endsWith("1");
    bodySpeakerReadyIsKnown = true;
    Serial.printf("[LINK] RX STATE SPEAKER_READY %d\n", bodySpeakerReady ? 1 : 0);
    markLinked();
    return true;
  }
  if (line == "STATE MOTOR_READY 1" || line == "STATE MOTOR_READY 0") {
    bodyMotorReady = line.endsWith("1");
    bodyMotorReadyIsKnown = true;
    Serial.printf("[LINK] RX STATE MOTOR_READY %d\n", bodyMotorReady ? 1 : 0);
    markLinked();
    return true;
  }
  if (line == "STATE BOOT_COMPLETE 1" || line == "STATE BOOT_COMPLETE 0") {
    bodyBootIsComplete = line.endsWith("1");
    bodyBootCompleteIsKnown = true;
    Serial.printf("[LINK] RX STATE BOOT_COMPLETE %d\n", bodyBootIsComplete ? 1 : 0);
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

void sendMicSensitivityCommand(uint8_t pct) {
  Serial.printf("MIC_SENSITIVITY %u\n", (unsigned)pct);
  Serial.printf("[LINK] TX MIC_SENSITIVITY %u\n", (unsigned)pct);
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

uint8_t currentMicSensitivity() { return micSensitivity; }
bool micSensitivityKnown() { return micSensitivityIsKnown; }

uint8_t currentMicLevel() { return micLevel; }
bool micLevelKnown() { return micLevelIsKnown; }

bool isBodyLedsReady() { return bodyLedsReady; }
bool bodyLedsReadyKnown() { return bodyLedsReadyIsKnown; }
bool isBodyMicReady() { return bodyMicReady; }
bool bodyMicReadyKnown() { return bodyMicReadyIsKnown; }
bool isBodySpeakerReady() { return bodySpeakerReady; }
bool bodySpeakerReadyKnown() { return bodySpeakerReadyIsKnown; }
bool isBodyMotorReady() { return bodyMotorReady; }
bool bodyMotorReadyKnown() { return bodyMotorReadyIsKnown; }
bool isBodyBootComplete() { return bodyBootIsComplete; }
bool bodyBootCompleteKnown() { return bodyBootCompleteIsKnown; }

const char *lastBodyStatus() { return lastStatus; }

void sendRecordCommand(const char *action) {
  Serial.printf("RECORD %s\n", action);  // Serial IS the link on this board (P2 = UART0)
  Serial.printf("[LINK] TX RECORD %s\n", action);
}

const char *bodyRecordState() { return recordState.c_str(); }
bool bodyRecordStateKnown() { return recordStateIsKnown; }
uint32_t bodyRecordSeconds() { return recordSeconds; }

bool consumeRecordRefused() {
  bool was = recordRefused;
  recordRefused = false;
  return was;
}

void sendSpeakerVolumeCommand(uint8_t percent) {
  if (percent > 100) percent = 100;
  Serial.printf("SPEAKER_VOLUME %u\n", (unsigned)percent);  // Serial IS the link on this board (P2 = UART0)
  Serial.printf("[LINK] TX SPEAKER_VOLUME %u\n", (unsigned)percent);
}

uint8_t bodySpeakerVolume() { return speakerVolume; }
bool bodySpeakerVolumeKnown() { return speakerVolumeIsKnown; }
