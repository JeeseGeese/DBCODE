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

bool isBodyLinked() { return linkEverSeen && (millis() - lastRxMs) < LINK_TIMEOUT_MS; }

bool isBodyLightsOn() { return bodyLightsOn; }
bool bodyLightsKnown() { return bodyLightsIsKnown; }

const char *lastBodyStatus() { return lastStatus; }
