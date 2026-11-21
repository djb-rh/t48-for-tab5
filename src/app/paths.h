// Where the SD card is mounted: /sdcard in the firmware, /sd under P4 Launcher (its build defines BURNER_SD).
#pragma once
#ifndef BURNER_SD
#define BURNER_SD "/sdcard"
#endif

// The hosted Home button: back to the Multitool's home screen ("Home"), or out of the app under P4 Launcher
// (launcher/build.py defines it as "Exit").
#ifndef BURNER_HOME_LABEL
#define BURNER_HOME_LABEL "Home"
#endif
