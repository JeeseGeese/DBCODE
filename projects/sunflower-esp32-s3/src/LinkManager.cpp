#include "LinkManager.h"

#include "Controls.h"
#include "LedEffects.h"

// LINK layer -- Sunny body <-> touchscreen communication. Physically
// validated 2026-08-17: 32/32 PING/PONG, 8/8 GET_STATUS, zero desyncs,
// with the touchscreen powered ONLY via its P2 "Serial Port" connector
// (its USB-C fully disconnected). See docs/... link-architecture note
// for the full wiring/validation record: touchscreen P2 pin1=+5V (from
// Sunny's regulated rail)/pin2=GND/pin3=TXD0->here RX(12)/pin4=RXD0<-
// here TX(13). This board's own USB-C may stay connected for
// power/debugging throughout -- only the TOUCHSCREEN side has the
// USB-vs-P2 mutual-exclusion rule (its CH340 shares UART0 with P2).
//
// BODY_LIGHTS ON/OFF reuses the EXISTING mute state (Controls.h's
// setMuted()/isMuted()) -- the same flag the physical Mute button
// (GPIO11) flips via toggleMute(). No second LED-enable state exists;
// "lights on" == !isMuted(). This module never writes muted directly --
// only through the exported setMuted() API, same as MotorPowerGuard
// does today.

namespace {
constexpr int LINK_PIN_RX = 12;  // touchscreen TX -> here
constexpr int LINK_PIN_TX = 13;  // here -> touchscreen TX
constexpr uint32_t LINK_BAUD = 115200;

char lineBuf[96];
size_t lineLen = 0;

// Last Body Lights state actually PUSHED to the touchscreen (distinct
// from isMuted() itself) -- lets updateLinkManager() notice a change
// from ANY source (a BODY_LIGHTS command just applied, the physical
// Mute button, MotorPowerGuard saving/restoring mute) and push exactly
// one "STATE BODY_LIGHTS ..." line per real change, never duplicated,
// never missed. Starts desynced from isMuted()'s actual boot value so
// the very first loop() tick sends an initial STATE line.
bool lastPushedLightsOn = true;
bool everPushed = false;

// Mirrors the enum names in LedEffects.h's BaseEffect verbatim (Phase 6:
// "use the terminology/state model already present in the body firmware
// wherever possible") -- kept local to this file rather than added to
// LedEffects.h, since it exists purely to serialize state for the link,
// not as a general-purpose utility.
const char *baseEffectName(BaseEffect e) {
  switch (e) {
    case BaseEffect::PETAL_BREATHE: return "PETAL_BREATHE";
    case BaseEffect::COLOR_WAVE: return "COLOR_WAVE";
    case BaseEffect::SUNSET_SPIN: return "SUNSET_SPIN";
    case BaseEffect::RAINBOW_FLOW: return "RAINBOW_FLOW";
    case BaseEffect::SPARKLE_BLOOM: return "SPARKLE_BLOOM";
    case BaseEffect::FIREFLY_GARDEN: return "FIREFLY_GARDEN";
    case BaseEffect::AURORA: return "AURORA";
    case BaseEffect::SOLAR_FLARE: return "SOLAR_FLARE";
    case BaseEffect::AUTO_SHOWCASE: return "AUTO_SHOWCASE";
    default: return "UNKNOWN";
  }
}

void sendStatus() {
  char msg[112];
  snprintf(msg, sizeof(msg), "STATUS BODY_LIGHTS=%d LED_MODE=%s MUTED=%d AUDIO_MODE=%d BRIGHTNESS=%u\n",
           isMuted() ? 0 : 1, baseEffectName(getCurrentBaseEffect()), isMuted() ? 1 : 0,
           isUserAudioModeEnabled() ? 1 : 0, (unsigned)getBrightnessPercent());
  Serial1.print(msg);
  Serial.printf("[LINK] TX %s", msg);  // msg already ends in \n
}

void sendBodyLightsState() {
  bool on = !isMuted();
  Serial1.print(on ? F("STATE BODY_LIGHTS ON\n") : F("STATE BODY_LIGHTS OFF\n"));
  Serial.printf("[LINK] STATE BODY_LIGHTS %s\n", on ? "ON" : "OFF");
  lastPushedLightsOn = on;
  everPushed = true;
}

void handleLine(const char *line) {
  if (strcmp(line, "PING") == 0) {
    Serial.println(F("[LINK] RX PING"));
    Serial1.print(F("PONG\n"));
    Serial.println(F("[LINK] TX PONG"));
  } else if (strcmp(line, "PONG") == 0) {
    Serial.println(F("[LINK] RX PONG"));
  } else if (strcmp(line, "GET_STATUS") == 0) {
    Serial.println(F("[LINK] RX GET_STATUS"));
    sendStatus();
  } else if (strcmp(line, "BODY_LIGHTS ON") == 0) {
    Serial.println(F("[LINK] RX BODY_LIGHTS ON"));
    setMuted(false);  // same call the physical Mute button/MotorPowerGuard use
  } else if (strcmp(line, "BODY_LIGHTS OFF") == 0) {
    Serial.println(F("[LINK] RX BODY_LIGHTS OFF"));
    setMuted(true);
  } else if (strncmp(line, "BODY_LIGHTS", 11) == 0) {
    Serial.printf("[LINK] RX %s\n", line);
    Serial1.print(F("ERR unrecognized BODY_LIGHTS argument\n"));
    Serial.println(F("[LINK] TX ERR unrecognized BODY_LIGHTS argument"));
  } else if (line[0] != '\0') {
    Serial.printf("[LINK] RX (unrecognized) %s\n", line);
  }
  // Note: BODY_LIGHTS ON/OFF does NOT reply here -- updateLinkManager()'s
  // change-detection (below) notices the resulting isMuted() flip on the
  // very next tick and pushes the one authoritative "STATE ..." line,
  // the same path a physical button press takes. Single code path,
  // never duplicated.
}
}  // namespace

void initLinkManager() {
  Serial1.begin(LINK_BAUD, SERIAL_8N1, LINK_PIN_RX, LINK_PIN_TX);
  Serial.printf("[LINK] UART1 ready (RX=GPIO%d TX=GPIO%d @ %lu baud)\n", LINK_PIN_RX, LINK_PIN_TX,
                (unsigned long)LINK_BAUD);
}

void updateLinkManager(unsigned long nowMs) {
  while (Serial1.available()) {
    char c = (char)Serial1.read();
    if (c == '\n' || c == '\r') {
      if (lineLen > 0) {
        lineBuf[lineLen] = '\0';
        handleLine(lineBuf);
        lineLen = 0;
      }
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = c;
    }
  }
  // Unsolicited push on ANY real change (physical button, MotorPowerGuard,
  // or a BODY_LIGHTS command just applied above) -- so a stale touchscreen
  // toggle never lingers, regardless of what changed the real state.
  if (!everPushed || (!isMuted()) != lastPushedLightsOn) sendBodyLightsState();
  (void)nowMs;
}
