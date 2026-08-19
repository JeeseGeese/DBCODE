#include "BootSequence.h"

#include <Arduino.h>

#include "AudioAnalyzer.h"
#include "HardwareState.h"
#include "MotorDriver.h"

namespace {
enum class Stage { MIC_CHECK, MOTOR_CHECK, DONE };
Stage stage = Stage::DONE;  // isBootSequenceComplete() defaults true until startBootSequence() runs
bool started = false;
}  // namespace

void startBootSequence(unsigned long now) {
  (void)now;
  stage = Stage::MIC_CHECK;
  started = true;
}

void updateBootSequence(unsigned long now) {
  (void)now;
  if (!started || stage == Stage::DONE) return;

  switch (stage) {
    case Stage::MIC_CHECK:
      runMicQuickCheck();  // bounded ~MIC_QUICK_CHECK_MS blocking; upgrades/confirms MIC_READY
      stage = Stage::MOTOR_CHECK;
      break;

    case Stage::MOTOR_CHECK:
      // Small one-shot startup verification: confirms the DRV8833 responds
      // in both directions, then leaves the motor stopped until commanded
      // by future application code. Open-loop -- no current sense/encoder
      // -- so this proves the commands were issued without a firmware-
      // level error, not that the motor physically moved (see
      // HardwareState.h).
      motorForwardMs(250);
      delay(250);
      motorReverseMs(250);
      setMotorBringupReady(true);
      Serial.println(F("[MOTOR] Initialization successful."));
      Serial.println(F("[MOTOR] Serial commands: 'f' = forward, 'k' = stop (single key, no Enter needed)"));
      stage = Stage::DONE;
      setBodyBootComplete(true);
      Serial.println(F("[SYSTEM] Ready"));
      Serial.println(F("[SYSTEM] Deep diagnostics available on demand: 'hardwaretest run' / 'micretest run'"));
      break;

    case Stage::DONE:
      break;
  }
}

bool isBootSequenceComplete() { return stage == Stage::DONE; }
