# T48 + One ROM on P4 Launcher

The burner as an app for [P4 Launcher](https://github.com/giltal/ESP32_P4_Launcher) (`/sd/apps/t48/t48.papp`), for a
Tab5 that runs the launcher instead of this firmware. The burner's own code (`src/app`, `src/core`, minipro and
onerom-ffi) is built as it is; this folder adds:

- `app/main.cpp`: the app's entry and loop, with the Multitool's launcher kit (mtkit) for keys and the gamepad.
- `app/burner_launcher.cpp`: start-up and the main loop. The launcher has mounted the card (`/sd`), owns Wi-Fi
  (its Settings) and the USB port's power, so the burner does none of
  that. Charging pauses for each job, as in the firmware, through the launcher's PWR interface (patch 8). The
  Wi-Fi button opens the launcher's network picker.
- `app/web_papp.cpp`: the firmware's browser file manager for `/burner` (same page, same `/api` calls: list,
  get, put in 16 KB pieces, zips unpacked, delete, mkdir, rename, use, state, One ROM notes), served by the app
  over the launcher's NET sockets while it runs: `http://<the IP in the header>/`, or `:8080` (shown in the
  header) when the launcher's own file manager still holds port 80. One thread, one request at a time.
- `app/usb_papp.cpp`: the T48 and One ROM over the launcher's USB host interface.
- `app/keyboard.cpp`: keys from the launcher (a USB keyboard, or the clip-on Tab5 Keyboard).
- `shim/`: the Arduino and ESP-IDF calls the burner makes (FreeRTOS, CRC-32, SHA-256, heap, inflate).
- `icon/`: the launcher icon (`make_icon.py` draws it).

The shared code has three small launcher hooks: SD paths start with `BURNER_SD` (`/sdcard` in the firmware),
One ROM downloads use the launcher's HTTPS client under `T48_LAUNCHER`, and the screens tell the gamepad where
their buttons and list selections are (`ui::targets`).

## Gamepad

The D-pad or stick moves a highlight over the buttons, the on-screen keys and a list's selected row. **A**
presses (on a list it opens the selection, like Enter). On a list, Up/Down move the selection and Left/Right
leave it for the buttons. **B** is Esc (back), **X** Enter, **Y** Backspace, **L/R** Page Up/Down.
**Select+Start** is the launcher's HOME.

## Needs

A P4 Launcher (v0.32.0) with Tabulous5's launcher patches 5 to 8 (`launcher/patches` in Tabulous5):
5 the clip-on keyboard, 6 USB host for apps, 7 folders for apps, 8 battery charging. Without 6 the app runs but
never finds a programmer; without 7 the image picker is empty; without 8 charging is not paused for jobs (and a
stock launcher never charges the Tab5 anyway).

The card wants the same `burner/` folder as the firmware's (the part library in `burner/db`, images in
`burner/images`); settings go in `burner/prefs`. The USB port runs at full speed under the launcher (it keeps
it there so hubs work), so big reads take longer than in the firmware.

## Building

    launcher/build.py        # -> ~/Developer/p4-launcher-test/build/t48/t48.papp

Wants Tabulous5's `launcher` branch (`TABULOUS5_DIR`), the Multitool's launcher branch (`MULTITOOL_DIR`), P4
Launcher cloned in the work folder (`TAB5_LAUNCHER_WORK`), ESP-IDF 5.5's environment, Python with pyelftools,
and rustup with the `riscv32imafc-unknown-none-elf` target. `third_party/minipro` must be checked out.
