#include "HardwareState.h"

namespace {
bool ledsReady = false;
bool motorBringupReady = false;
bool bodyBootComplete = false;
}  // namespace

void setLedsReady(bool ready) { ledsReady = ready; }
bool isLedsReady() { return ledsReady; }

void setMotorBringupReady(bool ready) { motorBringupReady = ready; }
bool isMotorBringupReady() { return motorBringupReady; }

void setBodyBootComplete(bool complete) { bodyBootComplete = complete; }
bool isBodyBootComplete() { return bodyBootComplete; }
