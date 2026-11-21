// What the burner uses of Arduino, on the P4 Launcher: millis/delay and Serial (to the launcher's log) are
// m5compat's; the rest is here. ESP.restart() leaves the app.
#pragma once
#include <M5Unified.h>
#include <cstdarg>
struct EspShim {
  void restart();
};
extern EspShim ESP;
