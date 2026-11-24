// An ESP32-family board on the USB-A port, through its USB serial adapter or the chip's own USB port: which
// chip it is, and writing firmware from the card to its flash through the ROM bootloader (src/espflash, the same
// conversation as "esptool --no-stub write-flash").
//
// What gets written is the chosen image: a single .bin (where it goes is worked out from what it is, or set
// by hand), or a package, which is an ESP Web Tools manifest (any .json) with its .bin files beside it:
//
//   /sdcard/burner/images/wled/manifest.json   { "name": ..., "builds": [ { "chipFamily": "ESP32-S3",
//   /sdcard/burner/images/wled/*.bin               "parts": [ { "path": "x.bin", "offset": 0 }, ... ] } ] }
//
// The jobs run in the runner's task (runner::startFn); they report through runner::note and runner::setPhase
// and return 0 on success. Only the P4 Launcher build has the port (usb_serial.h): the firmware's present()
// is always false.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace burner {
namespace esp {

// ---- state the UI reads (any task) ----
bool present();                  // a serial adapter or an Espressif USB port is on the port
uint32_t generation();           // changes on every attach

struct Info {
  std::string adapter;           // "CP210x", "CH34x", "FTDI", "CDC-ACM", "USB-Serial/JTAG"
  std::string product;           // the USB device's own name
  std::string usb_id;            // "10c4:ea60"
  bool direct = false;           // the chip's own USB port: the baud rate means nothing
  bool probed = false;           // a chip has answered since this was plugged in
  std::string chip;              // "ESP32-S3"
  std::string mac;               // "aa:bb:cc:dd:ee:ff", or "" where it could not be read
};
Info info();

// ---- what a chosen file would write ----
struct Part {
  std::string path;              // as the manifest gives it (beside the manifest), or the file itself
  uint32_t offset = 0, size = 0;
};
struct Plan {
  bool ok = false;               // it can be flashed as it stands
  bool package = false;          // a manifest and its parts; otherwise one .bin
  std::string title;             // the package's name and version, or the file's name
  std::string what;              // one line: what it is and for which chips
  std::string why;               // when !ok
  bool auto_offset = false;      // a .bin whose offset was worked out, not set by hand
  std::vector<Part> parts;       // a package: of the build for the chip that answered, else of its first
  std::string build;             // the chip family those parts are for ("*": any)
  uint32_t total = 0;
};
// Cheap enough to call when drawing: the answer is kept until the file, the offset setting or the chip changes.
Plan plan(const std::string &path);
std::string sizeText(uint32_t bytes);   // "316 KB", "1.4 MB"
// "bootloader.bin @ 0x0, partitions.bin @ 0x8000, ..." for the screen.
std::string partsText(const Plan &p);

// ---- jobs (runner task) ----
int jobDetect();                                   // which chip answers; it runs again afterwards
int jobFlash(const std::string &path);             // erase, write, verify, restart (settings::Esp)
int jobVerify(const std::string &path);            // compare the flash with the file(s); writes nothing
int jobRestart();                                  // a reset pulse: the board runs its firmware

// Called from the UI loop: forgets the chip when the board is unplugged.
void tick();

}  // namespace esp
}  // namespace burner
