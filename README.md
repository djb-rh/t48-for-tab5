# T48 for Tab5

A stand-alone EPROM/flash programmer: an [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5)
with or without its clip-on keyboard, drives an [XGecu T48](http://www.xgecu.com/) plugged
into the Tab5's USB-A port. Pick a chip, pick an image, and blank check, read,
write, verify or erase without a computer. ROM images live on the Tab5's SD
card and move on and off it through a file manager in your browser.

Programming is done by [minipro](https://gitlab.com/DavidGriffith/minipro),
compiled unchanged and running on the Tab5 itself; only its USB layer is
replaced, so it behaves exactly as it does on a desktop.

It also programs **[One ROM](https://onerom.org)** (the RP2350 "Fire" boards)
over USB, with no T48: plug a One ROM into the same USB-A port with a
USB-A to USB-C cable (one that carries data) and the main screen becomes a One
ROM programmer working from the same images. See [One ROM](#one-rom).

It also runs as an **app for [P4 Launcher](https://github.com/giltal/ESP32_P4_Launcher)**, for a Tab5 that
runs the launcher instead of this firmware. See [On P4 Launcher](#on-p4-launcher).

![Main screen](docs/main.png)

## What it does

- **Every T48 part minipro knows** (about 30,000 names): type part of a name,
  arrows and Enter to pick. Memory parts get blank check, read, write,
  verify, erase and chip ID; logic parts get minipro's logic test.
- **A sign you can read across the room** when a job ends: a red STOP sign
  if a blank check, read, write, verify, erase or chip ID fails, a green GOOD
  square if it passed.

  ![A failed job: STOP](docs/result-stop.png)
- **Wrong chip in the socket?** When the chip ID doesn't match the part you
  chose, the ID is looked up in the whole library (parts programmed the same
  way) and you're offered the match, or a list to pick from when several
  parts share the ID (same package first; type to narrow it). An ID of 0000 or
  FFFF means no chip answered: check its orientation and the lever.
- **Write options** as toggles: size mismatch OK, skip erase, skip verify,
  ignore chip ID mismatch.
- **Hex editor** for the chosen image: 16 bytes a row with ASCII, type over
  bytes on either side, go to an address, find hex bytes or text, undo, save
  or save as; changed bytes are highlighted and the CRC32 is always shown.
- **Browser file manager** for the card: drag-and-drop upload, download,
  rename, folders, delete, and "Burn this" to make a file the image to write.
- **Zip files unpack themselves:** an uploaded `.zip` is extracted into a
  folder of the same name (a single top folder inside it and macOS
  `__MACOSX` clutter are dropped) and removed; on the Tab5, choosing a `.zip`
  in the image picker offers to extract it. Stored and deflate, CRC-checked.
- **README viewer:** a `README.md` (or `.txt`) in a folder opens in a reader
  from the image picker (M, or pick the file); Markdown gets headings, lists
  and code blocks, plain text a monospaced font so column tables line up.
  The browser shows them with a View button.
- **Wi-Fi setup with no computer:** with no network saved (or one it cannot
  join), the Tab5 opens an open `T48-for-Tab5-XXXX` hotspot whose captive
  portal pops up on a phone to pick a network and type its password. The
  Wi-Fi screen shows a QR code for it.
- Reads and writes run at the same speed as minipro on a Mac (a 27C512 writes
  in about 31 s; nearly all of that is the T48 programming).

![Chip search](docs/chip-search.png)
![Hex editor](docs/hex-editor.png)

## Hardware

- M5Stack Tab5 (ESP32-P4). The M5Stack Tab5 Keyboard is optional: without it,
  on-screen keys come up wherever you type (chip search, file names, One ROM
  notes, hex bytes) and everything else works by touch.
- XGecu T48 in the Tab5's USB-A port. The port is the P4's high-speed USB 2.0
  PHY and its 5 V switch (MT9700) comfortably powers the T48.
- A microSD card formatted **FAT32** (the prebuilt ESP-IDF has exFAT off).
- Optional: a 3D-printed **[base for the Tab5, keyboard and battery](https://makerworld.com/en/models/3400348-m5stack-tab5-keyboard-battery-base#profileId-3871457)**
  (MakerWorld). It screws to the Tab5's four corner inserts and the
  keyboard's two with six M3 countersunk screws, turning the pair into one
  rigid unit that sits flat on the bench, with room underneath for the
  NP-F550 battery to slide out.

![T48 for Tab5 on its printed base, with the T48](docs/base.jpg)

**Battery charging is paused during every job.** While the Tab5's battery
charges, the T48 only sees about 4.4 V; with charging paused it gets 5 V.
The same pause covers the T48's inrush when the port powers up, which once
browned the Tab5 out on a laptop port.

Tested with T48 firmware 00.1.03 and 00.1.39 (the one minipro expects).

## Installing without building anything

Open the **[web installer](https://djb-rh.github.io/t48-for-tab5/)** in Chrome
or Edge on a desktop, connect the Tab5's USB-C port and click Install. Then
unzip `t48-for-tab5-sdcard-v1.4.zip` from
[release v1.4](https://github.com/djb-rh/t48-for-tab5/releases/tag/v1.4) onto a
FAT32 microSD card. That release also has the merged firmware image
(`t48-for-tab5-v1.4.bin`, written at offset 0) for esptool or any other
flasher. (v1.5 is a P4 Launcher app release; the stand-alone firmware is still v1.4.)

## On P4 Launcher

On a Tab5 running [P4 Launcher](https://github.com/giltal/ESP32_P4_Launcher), unzip
`t48-for-tab5-launcher-<version>.zip` from the
[latest release](https://github.com/djb-rh/t48-for-tab5/releases/latest) at the root of the launcher's SD
card: it holds the app (`apps/t48/t48.papp` and its icon) and the chip database (`burner/`). **T48 + One ROM**
then appears on the launcher's home screen. Tested on launcher 0.43.0; use 0.46.0 or newer if the T48 may be
plugged in when the Tab5 starts (older launchers restart in a loop then).

It works as the firmware does, with these differences:

- Wi-Fi is the launcher's: choose a network in its Settings (the Wi-Fi button opens its picker).
- The browser file manager runs while the app does, at the address in its header (`:8080` when the
  launcher's own file manager holds port 80).
- **ESP boards:** plug an ESP32-family board into the USB-A port and the main screen becomes its flasher,
  from a `.bin` or an ESP Web Tools package on the card. See [launcher/README.md](launcher/README.md).

Building it is in [launcher/README.md](launcher/README.md).

## Building and flashing

[PlatformIO](https://platformio.org/) with the pioarduino platform (in
`platformio.ini`):

    git clone --recursive https://github.com/djb-rh/t48-for-tab5
    cd t48-for-tab5
    pio run -e app -t upload

The One ROM image builder is Rust (`onerom-ffi/`), built by a pre-script and
linked in. It needs [rustup](https://rustup.rs) and the P4's target:

    rustup target add riscv32imafc-unknown-none-elf

`cargo test --features std` in `onerom-ffi/` checks its output against images
built by the One ROM CLI (put the reference files in `scratch/onerom`, see
`onerom-ffi/tests/reference.rs`).

The app occupies the first 6 MB of flash (`partitions_app.csv`).

## The SD card

Everything lives under `/burner` on the card:

    burner/db/      the part library
    burner/sel/     minipro's one-part database for the chosen chip
    burner/images/  ROM images: reads land here, writes come from here

Build the part library from minipro's database on a computer, then upload
the four files to `burner/db` with the browser file manager (or copy them to
the card) and restart the Tab5:

    python3 tools/mkparts.py third_party/minipro sd/burner/db

minipro normally parses its whole 19 MB XML database several times per
command. `mkparts.py` splits it into a sorted name index, the raw part
entries and the database skeleton; choosing a part writes a database holding
only that part, which minipro parses in milliseconds.

## Using it

Main screen keys (all are also buttons):

| Key | | Key | |
|---|---|---|---|
| P | choose chip | B | blank check |
| D | chip info | R | read (into `burner/images`) |
| F | choose image | W | write |
| H | hex editor | V | verify |
| N | Wi-Fi | E | erase |
| 1-4 | write options | I | chip ID (T: logic test) |

Write and erase ask first. A read becomes the current image.

Image picker: Enter picks an image (or opens a folder, a README, or offers to
extract a zip), M opens the folder's README, Del deletes, Esc goes back.

Hex editor: arrows, PgUp/PgDn, Home/End, Ctrl+Home/End; hex digits (or text
on the ASCII side; Tab switches sides); Ctrl+G go to, Ctrl+F find (`C3 00 10`
or `"text"`), Ctrl+N next, Ctrl+Z undo, Ctrl+S save, Ctrl+A save as, Esc.

The file manager is at the address shown in the header once the Tab5 is on
Wi-Fi, and at `http://192.168.4.1/files` over the setup hotspot.

## One ROM

A One ROM on the USB-A port (instead of the T48) turns the main screen into
its programmer. The image library, image picker and hex editor are the same;
the chip panel shows the One ROM: its name, board, firmware and what it serves.

| Key | | Key | |
|---|---|---|---|
| O | name and notes | W | program (pick the slot) |
| P | chip type (One ROM's list) | R | read what it serves |
| F | choose image | V | verify what it serves |
| H | hex editor | I | info (slots, newest firmware) |
| 1 | fit a smaller image (repeat / pad) | U | update its firmware |
| 2-4 | select-line polarity (23xx mask ROMs) | D | identify (flash its LED) |
| K | known One ROMs (both modes) | | |

- **Program** builds a One ROM image on the Tab5 from the chosen file and
  chip type, with the newest One ROM firmware for the board and the USB
  plugin (so it stays reachable over USB while it runs), flashes it through
  the RP2350's bootloader, verifies the flash, restarts it and checks that
  it serves the file. About 10 s.
- **Slots**: Program asks which slot: replace one, add one after the others,
  or replace everything with this image alone (Del on a slot removes it).
  The jumpers pick the slot a One ROM serves (slot 0 with none fitted; a
  Fire 28 has four, so sixteen slots). One ROM cannot hand its other slots
  back over USB, so the Tab5 keeps its own record: a copy of every image it
  put in each slot (`burner/onerom/devices/<serial>/`). Before changing one
  slot it rebuilds the rest from that record and compares them byte for byte
  with the One ROM's flash; if they differ (programmed elsewhere since) it
  refuses rather than lose them. A One ROM with a single slot it is serving
  can always be taken over: that slot is read off it live.
- **Firmware** updates the firmware and keeps every slot, the same way.
- **Read** and **Verify** work on the ROM it is serving, live, while it runs.
- **Identify** flashes its status LED for 10 s, to find which one is on the
  end of a cable.
- **Names and notes**: every One ROM is known by its serial (the RP2350's
  chip ID, which never changes). Give it a name and notes (where it is
  fitted, what it is for) and they come up whenever it is plugged in, so a
  board buried in a cabinet with only a USB-C cable hanging out still says
  what it is. They live in `burner/onerom/devices/<serial>.txt`, with when it
  was last seen and programmed and with what, and can be edited in the
  browser page (One ROMs, below the files) as well as on the Tab5.

Images are built by One ROM's own generator ([onerom-gen](https://github.com/piersfinlayson/one-rom),
MIT), compiled for the Tab5 (`onerom-ffi/`), so they are byte-for-byte what
the One ROM CLI builds from the same file. The firmware, the USB plugin and
the release lists come from images.onerom.org over Wi-Fi (TLS checked, the
plugin also by SHA-256) and are kept in `burner/onerom/cache`, so programming
works offline once they have been fetched.

## Development

- `src/app` is the app, `src/core` the USB layer (`usb_esp.cpp`, the ESP32-P4
  host stack in place of minipro's libusb file) and minipro's `main()`
  renamed so it can be called with an argv. `src/spike` and `src/chiptest`
  are the bring-up steps (`pio run -e spike`, `-e chiptest`).
- `tools/release.sh <version>` builds the release files into `dist/` and the
  web installer into `site/`, which is what the `gh-pages` branch serves.
- `tools/tab5.py` drives one serial session (opening the port resets the
  Tab5): console commands, `--key=`, `--tap=`, `--shot=` screenshots,
  `--put=`/`--get=` files. `tools/monitor.py` only listens. The console's
  commands are listed at the top of `src/app/console.cpp`; every job prints
  where its time went over USB.

Lessons from getting here:

- **Internal RAM feeds the Wi-Fi.** The Tab5's radio is an ESP32-C6 behind
  esp_hosted, whose transport needs DMA-capable internal RAM. With minipro's
  48 KB stack and a few file buffers in internal RAM, one upload left 4 KB in
  one piece and the network died for good. They live in PSRAM now.
- **Update the Wi-Fi chip.** The Tab5's C6 shipped with esp-hosted 1.4.1
  while this build's host side is 2.12.13 (v1.2; v1.1 was 2.12.11); the Wi-Fi screen shows both and
  offers "Update Wi-Fi chip" (downloaded from Espressif) when they differ.
- **The C6 link can still wedge** (after a Wi-Fi scan most often, sometimes on
  the first big upload after boot), a known esp-hosted problem on P4 + C6
  boards (espressif/esp-hosted-mcu#184). The station still reports
  "connected", so the firmware pings the router every 10 s and, after 30 s of
  silence, restarts when idle on the main screen (rejoining never helped).
  `/api/wifistate` shows the counters.
- **Uploads go in 16 KB pieces** (`PUT /api/put?path=&offset=&total=`), each
  appended to a `.part` file: one long inbound stream is what wedges the link.
  About 220 KB/s from a browser, which keeps the connection open.
- **minipro's `exit()`** would restart the board (ESP-IDF aborts); it
  `longjmp`s back to the caller instead, which is what makes Chip info work.
- **ESP-IDF logging is off.** With a computer attached but nothing reading
  the USB serial port, log writes from the Wi-Fi stack stalled it and uploads
  intermittently killed the network.
- **Nothing should draw inside minipro's output path.** An early build redrew
  the screen while holding a lock minipro's printing needed, which made reads
  2.5x and writes 30% slower than on a Mac.

## Licence

GPL-3.0-or-later (see [LICENSE](LICENSE)), because it includes minipro, which
is GPL-3.0-or-later. Copyright (C) 2026 Donald Barnes. minipro is copyright
its authors; see `third_party/minipro`. One ROM's generator and firmware
parser (fetched by Cargo, pinned in `onerom-ffi/Cargo.toml`) are MIT,
copyright Piers Finlayson.
