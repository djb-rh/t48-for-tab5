// The burner's ui.h names M5GFX for M5.Display's type: m5compat's display is a LovyanGFX sprite.
#pragma once
#include <M5Unified.h>
// M5GFX itself is defined on the command line (build.py: -DM5GFX=m5::Display_Class), since ui.h names it
// having included only M5Unified.h.
