// The main screen, the chip and file pickers, and the two small dialogs.
// The hex editor is in hexedit.cpp, Wi-Fi in wifi_screen.cpp.

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <dirent.h>
#include <esp_rom_crc.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "app.h"
#include "esp.h"
#include "paths.h"
#include "host.h"
#include "onerom.h"
#include "parts.h"
#include "runner.h"
#include "settings.h"
#include "ui.h"
#include "zipx.h"

namespace burner {
namespace app {

using namespace ui;
using keyboard::Key;
using keyboard::Special;

namespace {

Image g_image;
int g_part = -1;
Status g_status;

bool isLogic() { return g_part >= 0 && !strcmp(parts::row(g_part).kind, "Logic"); }

std::string partName() { return g_part >= 0 ? parts::row(g_part).name : ""; }

// The arguments every job starts with: the part and its one-part database.
std::vector<std::string> baseArgs() {
  return {"-p", partName(), "--infoic", parts::kSelInfoic, "--logicic", parts::kSelLogicic};
}

void goKnown();
void goSlots();
void goMatches(const std::vector<int> &rows, int start, const std::string &banner);
void goTypes(const std::string &board);
void editNotes(const std::string &serial);

// How a search box invites you, when typing means opening the on-screen keys.
const char *searchVerb() { return keyboard::present() || keysUp() ? "Type" : "Tap here to type"; }

bool fileExists(const std::string &p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0;
}

// ============================================================================
// Main screen
// ============================================================================

enum Btn {
  kChoosePart = 1, kInfo, kChooseImage, kHex,
  kBlank, kRead, kWrite, kVerify, kErase, kId, kLogic,
  kOptSize, kOptErase, kOptVerify, kOptId, kWifi,
  // One ROM mode
  kOrNotes, kOrType, kOrProgram, kOrRead, kOrVerify, kOrInfo, kOrFirmware, kOrIdentify,
  kOrFit, kOrCs1, kOrCs2, kOrCs3, kKnown,
  // ESP mode
  kEspDetect, kEspRestart, kEspFlash, kEspVerify, kEspBaud, kEspOptVerify, kEspOptRestart, kEspOffset,
  kHome,   // inside a launcher (host.h)
};

// One ROM mode: a One ROM on the USB-A port turns the main screen into its
// programmer (the T48 and a One ROM share the port, one at a time).
bool orMode() { return onerom::present(); }

// ESP mode: a USB serial adapter or an Espressif chip's own USB port there makes it the ESP flasher. Which of
// the three is on the port decides the screen: kT48 when nothing else is.
enum Mode { kT48 = 0, kOneRom, kEsp };
Mode modeNow() { return onerom::present() ? kOneRom : esp::present() ? kEsp : kT48; }

std::string orBoard() {
  const auto in = onerom::info();
  return in.board.empty() ? "fire-28-c" : in.board;
}

class MainScreen : public Screen {
 public:
  void draw() override {
    buttons_.clear();
    mode_ = modeNow();
    drawHeader();
    drawPanels();
    drawLog(true);
  }

  void drawPanels() {
    if (mode_ == kOneRom) {
      drawOneRom();
      drawImage();
      drawOrActions();
    } else if (mode_ == kEsp) {
      drawEsp();
      drawImage();
      drawEspActions();
    } else {
      drawChip();
      drawImage();
      drawActions();
    }
  }

  void tick() override {
    if (lookup_.done) {
      lookup_.done = false;
      suggest();
      if (current() != this) return;
    }
    const auto st = runner::status();
    if (st.seq != seq_) {
      seq_ = st.seq;
      if (st.busy != was_busy_) {
        was_busy_ = st.busy;
        d().startWrite();
        drawPanels();
        d().endWrite();
        if (!st.busy) finished(st);
        if (current() != this) return;   // a dialog opened: do not paint over it
      }
      d().startWrite();
      drawLog();
      d().endWrite();
    }
    const uint32_t now = millis();
    if (now - header_ms_ > 1000) {
      header_ms_ = now;
      const std::string h = headerKey();
      // A chip reset through its own USB port leaves the bus and comes back while its job runs: the ESP
      // screen stays until the job is over.
      if (modeNow() != mode_ && !(mode_ == kEsp && busy())) {
        draw();   // a One ROM or an ESP board came or went: the other layout
      } else if (h != header_) {
        // The T48 or One ROM coming or going changes which actions are possible.
        d().startWrite();
        drawHeader();
        drawPanels();
        d().endWrite();
      }
    }
  }

  void key(const Key &k) override {
    if (k.special != Special::None || k.ctrl) return;
    const char c = toupper((unsigned char)k.ch);
    if (c == 'K') return press(kKnown);
    if (mode_ == kEsp) {
      switch (c) {
        case 'F': press(kChooseImage); break;
        case 'H': press(kHex); break;
        case 'W': press(kEspFlash); break;
        case 'V': press(kEspVerify); break;
        case 'I': press(kEspDetect); break;
        case 'R': press(kEspRestart); break;
        case 'N': press(kWifi); break;
        case '1': press(kEspBaud); break;
        case '2': press(kEspOptVerify); break;
        case '3': press(kEspOptRestart); break;
        case '4': press(kEspOffset); break;
      }
      return;
    }
    if (mode_ == kOneRom) {
      switch (c) {
        case 'O': press(kOrNotes); break;
        case 'P': press(kOrType); break;
        case 'F': press(kChooseImage); break;
        case 'H': press(kHex); break;
        case 'W': press(kOrProgram); break;
        case 'R': press(kOrRead); break;
        case 'V': press(kOrVerify); break;
        case 'I': press(kOrInfo); break;
        case 'U': press(kOrFirmware); break;
        case 'D': press(kOrIdentify); break;
        case 'N': press(kWifi); break;
        case '1': press(kOrFit); break;
        case '2': press(kOrCs1); break;
        case '3': press(kOrCs2); break;
        case '4': press(kOrCs3); break;
      }
      return;
    }
    switch (c) {
      case 'P': press(kChoosePart); break;
      case 'D': press(kInfo); break;
      case 'F': press(kChooseImage); break;
      case 'H': press(kHex); break;
      case 'B': press(isLogic() ? -1 : kBlank); break;
      case 'R': press(kRead); break;
      case 'W': press(kWrite); break;
      case 'V': press(kVerify); break;
      case 'E': press(kErase); break;
      case 'I': press(kId); break;
      case 'T': press(kLogic); break;
      case 'N': press(kWifi); break;
      case '1': press(kOptSize); break;
      case '2': press(kOptErase); break;
      case '3': press(kOptVerify); break;
      case '4': press(kOptId); break;
    }
  }

  void tap(int x, int y) override {
    if (y < 56 && x > 900) {
      press(kWifi);
      return;
    }
    press(hit(buttons_, x, y));
  }

  // A job finished whose result the screen acts on (a read sets the image).
  std::string read_target_;

 private:
  uint32_t seq_ = 0;
  bool was_busy_ = false;
  Mode mode_ = kT48;           // which of the three screens is drawn
  uint32_t header_ms_ = 0;
  std::string header_;
  std::vector<Button> buttons_;

  bool busy() { return runner::busy(); }

  std::string headerKey() {
    char b[200];
    const Status &s = g_status;
    const auto in = onerom::info();
    snprintf(b, sizeof(b), "%d|%d|%llu|%s|%d|%d|%d|%d|%u|%d|%s|%s", s.t48, s.sd, (unsigned long long)(s.sd_free >> 20),
             s.wifi.c_str(), s.battery, s.charging, orMode(), onerom::bootloader(), (unsigned)onerom::generation(),
             in.valid, in.version.c_str(), onerom::latestFirmware().c_str());
    const auto e = esp::info();
    return std::string(b) + "|" + e.usb_id + "|" + e.chip + "|" + e.mac + "|" + std::to_string(esp::generation());
  }

  void drawHeader() {
    header_ = headerKey();
    const Status &s = g_status;
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    if (host::hosted()) {
      // Inside the launcher: Home, then the app's own name.
      Button h = mk(kHome, 8, 6, 96, 44, BURNER_HOME_LABEL, "");
      h.enabled = !busy();
      addButton(h);
      text(124, 14, "T48 + One ROM", Font::Body, kText, kPanel);
    } else {
      text(20, 14, "T48 for Tab5", Font::Body, kText, kPanel);
    }
    int x = 560;
    auto item = [&](const char *label, const std::string &value, uint32_t color) {
      text(x, 18, label, Font::Small, kDim, kPanel);
      x += textWidth(label, Font::Small) + 8;
      text(x, 18, value, Font::Small, color, kPanel);
      x += textWidth(value.c_str(), Font::Small) + 30;
    };
    if (mode_ == kOneRom) item("One ROM", onerom::bootloader() ? "stopped" : "connected", kGood);
    else if (mode_ == kEsp) item("ESP board", esp::present() ? "connected" : "restarting", kGood);
    else item("T48", s.t48 ? "connected" : "not found", s.t48 ? kGood : kBad);
    item("SD", !s.sd ? "missing" : s.sd_free ? bytesText(s.sd_free) + " free" : "ready", s.sd ? kText : kBad);
    item("Wi-Fi", s.wifi, s.wifi == "off" ? kDim : kText);
    char bat[24];
    if (s.battery >= 0) snprintf(bat, sizeof(bat), "%d%%%s", s.battery, s.charging ? " +" : "");
    else snprintf(bat, sizeof(bat), "--");
    text(W - 20, 18, bat, Font::Small, kText, kPanel, 2);
  }

  Button mk(int id, int x, int y, int w, int h, const char *label, const char *key) {
    Button b;
    b.id = id;
    b.x = x;
    b.y = y;
    b.w = w;
    b.h = h;
    b.label = label;
    b.key = key;
    return b;
  }

  void addButton(const Button &b) {
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(), [&](const Button &o) { return o.id == b.id; }),
                   buttons_.end());
    buttons_.push_back(b);
    drawButton(b);
  }

  void drawChip() {
    panel(16, 72, 608, 196, kPanel);
    text(36, 86, "CHIP", Font::Small, kDim, kPanel);
    if (g_part >= 0) {
      const auto &r = parts::row(g_part);
      text(36, 112, fit(r.name, Font::Big, 568), Font::Big, kText, kPanel);
      text(36, 160, fit(std::string(r.maker) + "  |  " + r.kind + "  |  " + parts::sizeText(r), Font::Body, 568),
           Font::Body, kDim, kPanel);
    } else {
      text(36, 112, parts::loaded() ? "No chip chosen" : "No part library", Font::Big, kDim, kPanel);
    }
    Button a = mk(kChoosePart, 36, 200, 280, 56, "Choose chip", "P");
    a.enabled = !busy() && parts::loaded();
    addButton(a);
    Button b = mk(kInfo, 330, 200, 274, 56, "Chip info", "D");
    b.enabled = !busy() && g_part >= 0;
    addButton(b);
  }

  void drawImage() {
    panel(16, 284, 608, 196, kPanel);
    text(36, 298, mode_ == kEsp ? "FIRMWARE" : "IMAGE", Font::Small, kDim, kPanel);
    if (!g_image.path.empty()) {
      std::string name = baseName(g_image.path);
      std::string line;
      uint32_t color = kDim;
      if (!g_image.ok) {
        line = "missing from the card";
        color = kBad;
      } else if (mode_ == kEsp) {
        // A package shows under its own name; either way the line says what would be written.
        const auto pl = esp::plan(g_image.path);
        name = pl.title;
        line = pl.what.empty() ? pl.why : pl.what;   // the WRITES lines say why not
        color = pl.ok ? kDim : kWarn;
      } else {
        char b[64];
        snprintf(b, sizeof(b), "%s  |  CRC32 %08lX", bytesText(g_image.size).c_str(), (unsigned long)g_image.crc);
        line = b;
        if (mode_ == kOneRom) {
          const auto ct = onerom::chipType(settings::get().onerom.type);
          if (ct.ok && g_image.size > ct.size) {
            line += "  |  larger than a " + settings::get().onerom.type;
            color = kWarn;
          } else if (ct.ok && g_image.size < ct.size) {
            line += settings::get().onerom.fit ? "  |  smaller: fitted" : "  |  smaller than a " + settings::get().onerom.type;
            color = settings::get().onerom.fit ? kDim : kWarn;
          }
        } else if (g_part >= 0 && !isLogic() && parts::row(g_part).size != g_image.size) {
          line += "  |  size differs";
          color = kWarn;
        }
      }
      text(36, 324, fit(name, Font::Big, 568), Font::Big, g_image.ok ? kText : kBad, kPanel);
      text(36, 372, fit(line, Font::Body, 568), Font::Body, color, kPanel);
    } else {
      text(36, 324, "No image chosen", Font::Big, kDim, kPanel);
    }
    Button a = mk(kChooseImage, 36, 412, 280, 56, "Choose image", "F");
    a.enabled = !busy();
    addButton(a);
    Button b = mk(kHex, 330, 412, 274, 56, "Hex edit", "H");
    b.enabled = !busy() && g_image.ok;
    addButton(b);
  }

  // ---- One ROM mode -----------------------------------------------------------

  void drawOneRom() {
    panel(16, 72, 608, 196, kPanel);
    text(36, 86, "ONE ROM", Font::Small, kDim, kPanel);
    const std::string ser = onerom::serial();
    text(604, 86, ser, Font::Small, kFaint, kPanel, 2);
    text(36, 112, fit(onerom::displayName(ser), Font::Big, 568), Font::Big, kText, kPanel);
    const auto in = onerom::info();
    std::string line;
    uint32_t color = kDim;
    if (onerom::bootloader() && in.board.empty()) {
      line = "Stopped (bootloader)";
    } else if (!in.valid) {
      line = "Reading...";
    } else {
      line = in.board.empty() ? "Board unknown" : onerom::boardLabel(in.board);
      line += "  |  firmware " + (in.version.empty() ? std::string("?") : in.version);
      const std::string latest = onerom::latestFirmware();
      if (!latest.empty() && !in.version.empty() && latest != in.version) {
        line += " (" + latest + " out)";
        color = kWarn;
      }
      int roms = 0;
      for (const auto &sl : in.slots) roms += !sl.plugin;
      for (const auto &sl : in.slots)
        if (!sl.plugin && sl.active) line += "  |  " + sl.type;
      if (roms > 1) line += "  |  " + std::to_string(roms) + " slots";
    }
    text(36, 160, fit(line, Font::Body, 568), Font::Body, color, kPanel);
    Button a = mk(kOrNotes, 36, 200, 280, 56, "Name & notes", "O");
    a.enabled = !busy();
    addButton(a);
    type_label_ = "Type: " + settings::get().onerom.type;
    Button b = mk(kOrType, 330, 200, 274, 56, type_label_.c_str(), "P");
    b.enabled = !busy();
    addButton(b);
  }

  void drawOrActions() {
    const bool can = !busy() && onerom::present();
    const bool img = g_image.ok;
    const int cw = 196, ch = 92;
    const int xs[3] = {640, 854, 1068};
    struct A { int id; const char *label, *key; bool en; bool danger; };
    const A acts[6] = {
        {kOrProgram, "Program", "W", can && img, true},
        {kOrRead, "Read", "R", can, false},
        {kOrVerify, "Verify", "V", can && img, false},
        {kOrInfo, "Info", "I", can, false},
        {kOrFirmware, "Firmware", "U", can, true},
        {kOrIdentify, "Identify", "D", can, false},
    };
    for (int i = 0; i < 6; i++) {
      Button b = mk(acts[i].id, xs[i % 3], 72 + (i / 3) * (ch + 12), cw, ch, acts[i].label, acts[i].key);
      b.enabled = acts[i].en;
      b.danger = acts[i].danger;
      addButton(b);
    }

    d().fillRect(640, 284, 624, 196, kBg);
    text(640, 290, "SLOT", Font::Small, kDim, kBg);
    const auto &o = settings::get().onerom;
    const auto ct = onerom::chipType(o.type);
    static const char *kFit[3] = {"Fit: no", "Fit: repeat", "Fit: pad"};
    static const char *kLvl[3] = {"low", "high", "any"};
    opt_labels_[0] = kFit[o.fit % 3];
    for (int i = 0; i < 3; i++) {
      if (i < (int)ct.config_lines.size()) {
        std::string n = ct.config_lines[i];
        for (auto &ch2 : n) ch2 = toupper((unsigned char)ch2);
        opt_labels_[i + 1] = n + ": " + kLvl[o.cs[i] % 3];
      } else {
        opt_labels_[i + 1] = "--";
      }
    }
    const int ids[4] = {kOrFit, kOrCs1, kOrCs2, kOrCs3};
    const char *keys[4] = {"1", "2", "3", "4"};
    for (int i = 0; i < 4; i++) {
      Button b = mk(ids[i], 640 + i * 158, 318, 150, 66, opt_labels_[i].c_str(), keys[i]);
      b.toggle = false;
      b.enabled = !busy() && (i == 0 || i - 1 < (int)ct.config_lines.size());
      addButton(b);
    }
    text(640, 398, "NOTES", Font::Small, kDim, kBg);
    onerom::Notes n;
    onerom::loadNotes(onerom::serial(), &n);
    std::string notes = n.notes;
    for (auto &c : notes)
      if (c == '\n' || c == '\r') c = ' ';
    if (notes.empty()) notes = n.image.empty() ? "None yet: O adds a name and notes" : "Last programmed with " + n.image;
    // Two lines, broken at a space.
    std::string l1 = notes, l2;
    if (textWidth(notes.c_str(), Font::Small) > 620) {
      size_t cut = notes.size();
      while (cut > 0 && textWidth(notes.substr(0, cut).c_str(), Font::Small) > 620) cut = notes.rfind(' ', cut - 1);
      if (cut == 0 || cut == std::string::npos) cut = notes.size() / 2;
      l1 = notes.substr(0, cut);
      l2 = notes.substr(cut + 1);
    }
    text(640, 422, fit(l1, Font::Small, 620), Font::Small, n.notes.empty() ? kFaint : kText, kBg);
    text(640, 448, fit(l2, Font::Small, 620), Font::Small, kText, kBg);
  }

  // ---- ESP mode ---------------------------------------------------------------

  void drawEsp() {
    panel(16, 72, 608, 196, kPanel);
    text(36, 86, "ESP BOARD", Font::Small, kDim, kPanel);
    const auto in = esp::info();
    text(604, 86, in.usb_id, Font::Small, kFaint, kPanel, 2);
    std::string big, line;
    if (in.probed) {
      big = in.chip;
      line = in.adapter + (in.mac.empty() ? "" : "  |  MAC " + in.mac);
    } else {
      big = in.direct ? "Espressif USB port" : in.adapter.empty() ? std::string("Restarting...") : in.adapter + " adapter";
      line = in.product.empty() ? "Detect asks the chip what it is" : in.product;
    }
    text(36, 112, fit(big, Font::Big, 568), Font::Big, kText, kPanel);
    text(36, 160, fit(line, Font::Body, 568), Font::Body, kDim, kPanel);
    const bool can = !busy() && esp::present();
    Button a = mk(kEspDetect, 36, 200, 280, 56, "Detect chip", "I");
    a.enabled = can;
    addButton(a);
    Button b = mk(kEspRestart, 330, 200, 274, 56, "Restart board", "R");
    b.enabled = can;
    addButton(b);
  }

  // s over two lines of max_w pixels, broken at a space or a comma.
  void twoLines(const std::string &s, int max_w, std::string *l1, std::string *l2, Font f = Font::Small) {
    *l1 = s;
    l2->clear();
    if (textWidth(s.c_str(), f) <= max_w) return;
    size_t cut = s.size();
    while (cut > 0 && cut != std::string::npos && textWidth(s.substr(0, cut).c_str(), f) > max_w)
      cut = s.rfind(' ', cut - 1);
    if (cut == 0 || cut == std::string::npos) cut = s.size() / 2;
    *l1 = s.substr(0, cut);
    *l2 = s.substr(cut + 1);
  }

  void drawEspActions() {
    const bool can = !busy() && esp::present();
    const esp::Plan pl = g_image.ok ? esp::plan(g_image.path) : esp::Plan();
    Button f = mk(kEspFlash, 640, 72, 410, 92, "Flash", "W");
    f.enabled = can && pl.ok;
    f.danger = true;
    addButton(f);
    Button v = mk(kEspVerify, 1068, 72, 196, 92, "Verify", "V");
    v.enabled = can && pl.ok;
    addButton(v);

    // What Flash would write, where.
    d().fillRect(640, 176, 624, 108, kBg);
    text(640, 182, "WRITES", Font::Small, kDim, kBg);
    std::string l1, l2;
    uint32_t color = kText;
    if (g_image.path.empty()) {
      l1 = "Choose a .bin, or a package's manifest.json";
      color = kFaint;
    } else if (!pl.ok) {
      twoLines(pl.why.empty() ? std::string("Nothing") : pl.why, 620, &l1, &l2);
      color = kWarn;
    } else {
      std::string t = esp::partsText(pl);
      if (pl.package && pl.build != "*") t = pl.build + ": " + t;
      twoLines(t, 620, &l1, &l2);
    }
    text(640, 208, fit(l1, Font::Small, 620), Font::Small, color, kBg);
    text(640, 234, fit(l2, Font::Small, 620), Font::Small, color, kBg);

    d().fillRect(640, 284, 624, 196, kBg);
    text(640, 290, "OPTIONS", Font::Small, kDim, kBg);
    const auto &o = settings::get().esp;
    const auto in = esp::info();
    opt_labels_[0] = in.direct ? std::string("No baud") : std::to_string(o.baud);
    opt_labels_[1] = "Verify";
    opt_labels_[2] = "Restart";
    opt_labels_[3] = o.offset.empty() ? std::string("At: auto") : "At: " + o.offset;
    const int ids[4] = {kEspBaud, kEspOptVerify, kEspOptRestart, kEspOffset};
    const char *keys[4] = {"1", "2", "3", "4"};
    for (int i = 0; i < 4; i++) {
      Button b = mk(ids[i], 640 + i * 158, 318, 150, 66, opt_labels_[i].c_str(), keys[i]);
      b.toggle = i == 1 || i == 2;
      b.on = i == 1 ? o.verify : i == 2 ? o.restart : false;
      b.enabled = !busy() && !(i == 0 && in.direct) && !(i == 3 && pl.package);
      addButton(b);
    }
    text(640, 404, fit("No answer? Hold the board's BOOT button, then press Flash.", Font::Small, 620),
         Font::Small, kDim, kBg);
    text(640, 432, fit(in.direct ? "This is the chip's own USB port: there is no baud rate to set."
                                 : "A package is a manifest.json with its .bin files beside it.", Font::Small, 620),
         Font::Small, kFaint, kBg);
  }

  void espFlash() {
    const auto pl = esp::plan(g_image.path);
    const auto in = esp::info();
    std::string body = "Write " + pl.title + " (" + esp::sizeText(pl.total) + ") to the " +
                       (in.probed ? in.chip : std::string("board on the USB port")) + "?";
    std::string l1, l2;
    twoLines(esp::partsText(pl), 900, &l1, &l2, Font::Body);
    body += "\n" + l1 + (l2.empty() ? "" : "\n" + l2);
    body += "\n\nWhat those parts of its flash hold now is erased.";
    const std::string path = g_image.path;
    confirm("Flash the board", body, "Flash", [path](bool y) {
      goMain();
      if (y) runner::startFn([path] { return esp::jobFlash(path); }, "Flash");
    });
  }

  void espOffset() {
    prompt("Where a single .bin goes in the flash (0x10000, 0x0, 64K). Empty: worked out from the file",
           settings::get().esp.offset, [](bool ok, const std::string &t) {
             if (ok) {
               std::string v;
               for (char c : t)
                 if (!isspace((unsigned char)c)) v += c;
               settings::get().esp.offset = v;
               settings::save();
             }
             goMain();
           });
  }

  void espOption(int id) {
    auto &o = settings::get().esp;
    if (id == kEspBaud) {
      static const uint32_t kBauds[4] = {115200, 230400, 460800, 921600};
      int at = 3;
      for (int i = 0; i < 4; i++)
        if (kBauds[i] == o.baud) at = i;
      o.baud = kBauds[(at + 1) % 4];
    } else if (id == kEspOptVerify) {
      o.verify = !o.verify;
    } else {
      o.restart = !o.restart;
    }
    settings::save();
    d().startWrite();
    drawEspActions();
    d().endWrite();
  }

  std::string type_label_;
  std::string opt_labels_[4];

  void drawActions() {
    const bool can = !busy() && g_part >= 0 && g_status.t48;
    const bool logic = isLogic();
    const bool img = g_image.ok;
    const int cw = 196, ch = 92;
    const int xs[3] = {640, 854, 1068};
    struct A { int id; const char *label, *key; bool en; bool danger; };
    const A acts[6] = {
        logic ? A{kLogic, "Logic test", "T", can, false} : A{kBlank, "Blank", "B", can, false},
        {kRead, "Read", "R", can && !logic, false},
        {kWrite, "Write", "W", can && !logic && img, true},
        {kVerify, "Verify", "V", can && !logic && img, false},
        {kErase, "Erase", "E", can && !logic, true},
        {kId, "Chip ID", "I", can && !logic, false},
    };
    // A logic part hides Blank; drop whichever of the pair is not showing.
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                  [](const Button &o) { return o.id == kBlank || o.id == kLogic; }),
                   buttons_.end());
    for (int i = 0; i < 6; i++) {
      Button b = mk(acts[i].id, xs[i % 3], 72 + (i / 3) * (ch + 12), cw, ch, acts[i].label, acts[i].key);
      b.enabled = acts[i].en;
      b.danger = acts[i].danger;
      addButton(b);
    }

    d().fillRect(640, 284, 624, 196, kBg);
    text(640, 290, "WRITE OPTIONS", Font::Small, kDim, kBg);
    auto &o = settings::get().opt;
    struct T { int id; const char *label, *key; bool on; };
    const T ts[4] = {
        {kOptSize, "Size mismatch OK", "1", o.ignore_size},
        {kOptErase, "Skip erase", "2", o.skip_erase},
        {kOptVerify, "Skip verify", "3", o.skip_verify},
        {kOptId, "Ignore ID mismatch", "4", o.ignore_id},
    };
    for (int i = 0; i < 4; i++) {
      Button b = mk(ts[i].id, 640 + (i % 2) * 318, 318 + (i / 2) * 78, 306, 66, ts[i].label, ts[i].key);
      b.toggle = true;
      b.on = ts[i].on;
      b.enabled = !busy();
      addButton(b);
    }
  }

  // The log panel is drawn in full once; after that only what changed is
  // painted, over the old pixels (text with background padding, the bar only
  // growing), because clearing and redrawing it per progress step flickered.
  struct LogView {
    bool valid = false;
    std::string head;
    uint32_t head_color = 0;
    std::string pct;
    int bar_w = -1;
    uint32_t bar_color = 0;
    std::vector<std::string> lines;
    int sign = -1;          // 0 none, 1 GOOD, 2 STOP
  } log_;

  static uint32_t lineColor(const std::string &l) {
    if (l.compare(0, 2, "> ") == 0) return kFaint;
    if (l.find("fail") != std::string::npos || l.find("rror") != std::string::npos ||
        l.find("not found") != std::string::npos || l.find("Invalid") != std::string::npos)
      return kBad;
    if (l.find("OK") != std::string::npos) return kGood;
    return kDim;
  }

  // The jobs whose outcome gets a sign: the ones that touch the chip.
  static bool signedJob(const std::string &t) {
    return t == "Blank check" || t == "Read" || t == "Write" || t == "Verify" || t == "Erase" ||
           t == "Chip ID" || t == "Logic test" || t == "Program" || t == "Firmware" || t == "Flash" || t == "Detect";
  }

  // A road-sign STOP octagon or a green GOOD square, 176 px, right of the log.
  void drawSign(int sign) {
    constexpr int cx = 1150, cy = 600, R = 88;
    d().fillRect(cx - R - 4, cy - R - 4, 2 * R + 8, 2 * R + 8, kPanel);
    if (!sign) return;
    if (sign == 2) {
      auto octagon = [&](int r, uint32_t c) {
        // Flat-topped: corners at 22.5 + 45k degrees.
        int xs[8], ys[8];
        for (int k = 0; k < 8; k++) {
          const float a = (22.5f + 45.0f * k) * 3.14159265f / 180.0f;
          xs[k] = cx + (int)lroundf(r * cosf(a));
          ys[k] = cy + (int)lroundf(r * sinf(a));
        }
        for (int k = 0; k < 8; k++) d().fillTriangle(cx, cy, xs[k], ys[k], xs[(k + 1) % 8], ys[(k + 1) % 8], c);
      };
      octagon(R, 0xFFFFFF);
      octagon(R - 7, 0xC8102E);
      text(cx, cy - fontHeight(Font::Sign) / 2, "STOP", Font::Sign, 0xFFFFFF, 0xC8102E, 1);
    } else {
      // uint32_t: LovyanGFX reads a bare int colour as RGB565.
      constexpr int h = 2 * R - 12;
      constexpr uint32_t kWhite = 0xFFFFFF, kGreen = 0x1E8E3E;
      d().fillRoundRect(cx - h / 2, cy - h / 2, h, h, 14, kWhite);
      d().fillRoundRect(cx - h / 2 + 7, cy - h / 2 + 7, h - 14, h - 14, 10, kGreen);
      text(cx, cy - fontHeight(Font::Sign) / 2, "GOOD", Font::Sign, 0xFFFFFF, 0x1E8E3E, 1);
    }
  }

  void drawLog(bool full = false) {
    // The log takes the left of the panel; the result sign the right.
    constexpr int kBarX = 36, kBarY = 544, kBarW = 990, kBarH = 14, kTextW = 1000;
    if (full || !log_.valid) {
      panel(16, 496, 1248, 208, kPanel);
      progressBar(kBarX, kBarY, kBarW, kBarH, 0, kPanel2);
      log_ = LogView();
      log_.valid = true;
    }
    const auto st = runner::status();
    std::string head;
    uint32_t color = kText;
    char b[120];
    if (st.busy) {
      snprintf(b, sizeof(b), "%s  |  %s", st.title.c_str(), st.phase.c_str());
      head = b;
    } else if (st.finished) {
      if (st.rc == 0) {
        snprintf(b, sizeof(b), "%s finished OK in %.1f s", st.title.c_str(), st.elapsed_ms / 1000.0f);
        color = kGood;
      } else {
        snprintf(b, sizeof(b), "%s FAILED", st.title.c_str());
        color = kBad;
      }
      head = b;
    } else {
      head = "Ready";
      color = kDim;
    }
    head = fit(head, Font::Body, 880);
    if (head != log_.head || color != log_.head_color) {
      text(36, 508, head, Font::Body, color, kPanel, 0, 900);
      log_.head = head;
      log_.head_color = color;
    }
    std::string pct;
    if (st.busy && st.percent >= 0) {
      snprintf(b, sizeof(b), "%d%%", st.percent);
      pct = b;
    }
    if (pct != log_.pct) {
      text(kBarX + kBarW, 508, pct, Font::Body, kText, kPanel, 2, 100);
      log_.pct = pct;
    }
    const int p = st.busy ? (st.percent >= 0 ? st.percent : 0) : (st.finished ? 100 : 0);
    const uint32_t bc = st.busy ? kAccent : (st.finished ? (st.rc ? kBad : kGood) : kPanel2);
    const int w = p <= 0 ? 0 : std::max(kBarH, kBarW * std::min(p, 100) / 100);
    if (bc != log_.bar_color || w < log_.bar_w) {
      progressBar(kBarX, kBarY, kBarW, kBarH, p, bc);   // a new job or a new colour
    } else if (w > log_.bar_w) {
      d().fillRoundRect(kBarX, kBarY, w, kBarH, kBarH / 2, bc);   // only grows: no clearing
    }
    log_.bar_w = w;
    log_.bar_color = bc;
    const auto lines = runner::lines(5);
    for (int i = 0; i < 5; i++) {
      const std::string l = i < (int)lines.size() ? fit(lines[i], Font::Small, kTextW) : "";
      if (i < (int)log_.lines.size() && log_.lines[i] == l) continue;
      text(36, 572 + i * 25, l, Font::Small, lineColor(l), kPanel, 0, kTextW);
    }
    log_.lines.assign(5, "");
    for (int i = 0; i < 5 && i < (int)lines.size(); i++) log_.lines[i] = fit(lines[i], Font::Small, kTextW);
    const int sign = (!st.busy && st.finished && signedJob(st.title)) ? (st.rc == 0 ? 1 : 2) : 0;
    if (sign != log_.sign) {
      drawSign(sign);
      log_.sign = sign;
    }
  }

  void finished(const runner::Status &st) {
    if (!read_target_.empty()) {
      if (st.rc == 0) setImage(read_target_);
      read_target_.clear();
      d().startWrite();
      drawImage();
      d().endWrite();
    }
    if (st.rc != 0 && mode_ == kT48) suggestById();
  }

  // minipro stops with "Invalid Chip ID: expected 0x203D, got 0x9785 (...)"
  // and can only name the chip from its one-part database ("unknown"); look
  // the ID up in the whole library and offer the match.
  void suggestById() {
    unsigned expected = 0, got = 0;
    bool found = false;
    for (const auto &l : runner::lines(12)) {
      const size_t p = l.find("Chip ID");
      if (p != std::string::npos && l.find("expected") != std::string::npos &&
          sscanf(l.c_str() + l.find("expected"), "expected 0x%x, got 0x%x", &expected, &got) == 2)
        found = true;
    }
    if (!found || g_part < 0 || lookup_.busy) return;
    if (got == 0 || got == 0xFFFF || got == 0xFFFFFFFF) {
      runner::note("No chip answered (ID 0x%04X): check it is in the socket the right way round and the lever is down", got);
      return;
    }
    // The library is scanned in a task of its own (the first time takes a
    // few seconds); tick() shows the answer.
    lookup_.got = got;
    lookup_.expected = expected;
    lookup_.like = g_part;
    lookup_.busy = true;
    runner::note("Looking up chip ID 0x%04X in the part library...", got);
    xTaskCreatePinnedToCoreWithCaps(
        [](void *arg) {
          auto *l = (Lookup *)arg;
          l->rows = parts::byChipId(l->got, l->like);
          l->busy = false;
          l->done = true;
          vTaskDeleteWithCaps(nullptr);
        },
        "idlookup", 8192, &lookup_, 2, nullptr, 1, MALLOC_CAP_SPIRAM);
  }

  struct Lookup {
    volatile bool busy = false, done = false;
    unsigned got = 0, expected = 0;
    int like = -1;
    std::vector<int> rows;
  } lookup_;

  void suggest() {
    const auto rows = lookup_.rows;
    const unsigned got = lookup_.got, expected = lookup_.expected;
    if (lookup_.like != g_part) return;   // the chip was changed meanwhile
    if (rows.empty()) {
      runner::note("No part in the library has chip ID 0x%04X", got);
      return;
    }
    // Prefer the same package as the chosen part (@DIP28 for @DIP28).
    const std::string cur = partName();
    const std::string pkg = cur.find('@') == std::string::npos ? "" : cur.substr(cur.find('@'));
    int best = rows[0];
    for (int r : rows) {
      const std::string n = parts::row(r).name;
      if (!pkg.empty() && n.size() > pkg.size() && n.compare(n.size() - pkg.size(), pkg.size(), pkg) == 0) {
        best = r;
        break;
      }
    }
    // One name per part: makers that renamed (SGS-THOMSON, ST) list it twice.
    std::vector<std::string> names;
    for (int r : rows)
      if (std::find(names.begin(), names.end(), parts::row(r).name) == names.end()) names.push_back(parts::row(r).name);
    std::string list;
    for (size_t i = 0; i < names.size() && i < 4; i++) list += (i ? ", " : "") + names[i];
    if (names.size() > 4) list += ", ...";
    char head[96];
    snprintf(head, sizeof(head), "The chip reports ID 0x%04X; %s expects 0x%04X.", got, cur.c_str(), expected);
    runner::note("Chip ID 0x%04X matches %s", got, list.c_str());
    if (rows.size() > 1) {
      char banner[120];
      snprintf(banner, sizeof(banner), "Chip ID 0x%04X (%s expects 0x%04X): %d parts match", got, cur.c_str(), expected,
               (int)rows.size());
      goMatches(rows, best, banner);
      return;
    }
    const auto &b = parts::row(best);
    confirm("Wrong chip selected?",
            std::string(head) + "\nMatching parts: " + list + "\n\nSwitch to " + b.name + " (" + b.maker + ")?",
            "Switch", [best](bool y) {
              if (y) {
                std::string why;
                if (!setPart(best, &why)) runner::note("%s", why.c_str());
              }
              goMain();
            });
  }

  std::vector<std::string> writeFlags() {
    auto &o = settings::get().opt;
    std::vector<std::string> f;
    if (o.ignore_size) f.push_back("-s");
    if (o.skip_erase) f.push_back("-e");
    if (o.skip_verify) f.push_back("-v");
    if (o.ignore_id) f.push_back("-y");
    return f;
  }

  void run(std::vector<std::string> extra, const char *title) {
    auto args = baseArgs();
    args.insert(args.end(), extra.begin(), extra.end());
    runner::start(args, title);
  }

  // A free name for a read: "<chip>.bin", then "<chip>_2.bin" and so on.
  std::string readName() {
    std::string base;
    for (char c : partName()) {
      if (c == '@') break;
      base += (isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '_';
    }
    if (base.empty()) base = "read";
    std::string name = base + ".bin";
    for (int n = 2; fileExists(std::string(kImages) + "/" + name); n++) name = base + "_" + std::to_string(n) + ".bin";
    return name;
  }

  // ---- One ROM actions --------------------------------------------------------

  std::string orRomName() {
    std::string base;
    for (char c : onerom::displayName(onerom::serial()))
      base += (isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '_';
    base += "_" + settings::get().onerom.type;
    std::string name = base + ".bin";
    for (int n = 2; fileExists(std::string(kImages) + "/" + name); n++) name = base + "_" + std::to_string(n) + ".bin";
    return name;
  }

  // The size it serves: the active slot's, or the chosen type's.
  uint32_t orServedSize() {
    for (const auto &s : onerom::info().slots)
      if (!s.plugin && s.active) return s.size;
    return onerom::chipType(settings::get().onerom.type).size;
  }

  void orRead() {
    prompt("Read what the One ROM serves into a file in burner/images", orRomName(),
           [this](bool ok, const std::string &t) {
             goMain();
             if (!ok || t.empty()) return;
             const std::string path = std::string(kImages) + "/" + t;
             const uint32_t n = orServedSize();
             auto go = [this, path, n]() {
               goMain();
               read_target_ = path;
               runner::startFn([path, n] { return onerom::jobRead(path, n); }, "Read");
             };
             if (fileExists(path))
               confirm("Replace file?", baseName(path) + " already exists.", "Replace", [go](bool y) {
                 if (y) go();
                 else goMain();
               });
             else
               go();
           });
  }

  void orFirmware() {
    const auto in = onerom::info();
    const std::string latest = onerom::latestFirmware();
    std::string keep;
    int roms = 0;
    for (const auto &s : in.slots)
      if (!s.plugin) {
        roms++;
        keep = s.type + (s.file.empty() ? "" : " (" + s.file + ")");
      }
    std::string body = onerom::displayName(onerom::serial()) + ": firmware " +
                       (in.version.empty() ? std::string("?") : in.version) + " -> " +
                       (latest.empty() ? std::string("the newest") : latest) + ".";
    if (roms == 1) body += "\nIt keeps serving its " + keep + ".";
    else body += "\nIt keeps its " + std::to_string(roms) + " ROM slots (checked against its flash first).";
    const bool same = !latest.empty() && latest == in.version;
    confirm(same ? "Reinstall firmware" : "Update firmware", body, same ? "Reinstall" : "Update", [](bool y) {
      goMain();
      if (y) runner::startFn([] { return onerom::jobUpdateFirmware(); }, "Firmware");
    });
  }

  void toggle(bool *v) {
    *v = !*v;
    settings::save();
    d().startWrite();
    drawActions();
    d().endWrite();
  }

  void press(int id) {
    if (id < 0) return;
    // Buttons can be pressed by key even when not drawn enabled; check here.
    for (auto &b : buttons_)
      if (b.id == id && !b.enabled) return;
    auto &o = settings::get().opt;
    switch (id) {
      case kChoosePart: goParts(); break;
      case kChooseImage: goFiles(); break;
      case kHex: goHex(); break;
      case kWifi: goWifi(); break;
      case kHome:
        if (busy()) runner::note("Home is there once the job finishes");
        else if (host::hosted()) host::get().home();
        break;
      case kInfo: run({"-q", "t48", "-d", partName()}, "Chip info"); break;   // -q: no "which programmer?" prompt
      case kBlank: run({"-b"}, "Blank check"); break;
      case kId: run({"-D"}, "Chip ID"); break;
      case kLogic: run({"-T"}, "Logic test"); break;
      case kVerify: {
        std::vector<std::string> a = {"-m", g_image.path};
        if (o.ignore_size) a.push_back("-s");
        if (o.ignore_id) a.push_back("-y");
        run(a, "Verify");
        break;
      }
      case kRead:
        prompt("Read the chip into a file in burner/images", readName(), [this](bool ok, const std::string &t) {
          goMain();
          if (!ok || t.empty()) return;
          const std::string path = std::string(kImages) + "/" + t;
          auto go = [this, path]() {
            goMain();
            read_target_ = path;
            std::vector<std::string> a = {"-r", path};
            if (settings::get().opt.ignore_id) a.push_back("-y");
            run(a, "Read");
          };
          if (fileExists(path))
            confirm("Replace file?", baseName(path) + " already exists.", "Replace", [go](bool y) {
              if (y) go();
              else goMain();
            });
          else
            go();
        });
        break;
      case kWrite: {
        std::string body = "Write " + baseName(g_image.path) + " (" + bytesText(g_image.size) + ")\nto " +
                           partName() + " (" + parts::sizeText(parts::row(g_part)) + ")?";
        if (parts::row(g_part).size != g_image.size)
          body += o.ignore_size ? "\n\nThe sizes differ; 'Size mismatch OK' is on."
                                : "\n\nThe sizes differ: minipro will refuse unless\n'Size mismatch OK' is on.";
        confirm("Write chip", body, "Write", [this](bool y) {
          goMain();
          if (!y) return;
          std::vector<std::string> a = {"-w", g_image.path};
          auto f = writeFlags();
          a.insert(a.end(), f.begin(), f.end());
          run(a, "Write");
        });
        break;
      }
      case kErase:
        confirm("Erase chip", "Erase everything on " + partName() + "?", "Erase", [this](bool y) {
          goMain();
          if (y) run({"-E"}, "Erase");
        });
        break;
      case kKnown: goKnown(); break;
      case kOrNotes: editNotes(onerom::serial()); break;
      case kOrType: goTypes(orBoard()); break;
      case kOrInfo: runner::startFn([] {
          const int rc = onerom::jobProbe(false);
          if (rc == 0) onerom::jobCheckUpdates();
          return rc;
        }, "One ROM");
        break;
      case kOrIdentify: runner::startFn([] { return onerom::jobIdentify(); }, "Identify"); break;
      case kOrVerify: {
        const std::string path = g_image.path;
        runner::startFn([path] { return onerom::jobVerify(path); }, "Verify");
        break;
      }
      case kOrRead: orRead(); break;
      case kOrProgram: goSlots(); break;
      case kOrFirmware: orFirmware(); break;
      case kOrFit: {
        auto &r = settings::get().onerom;
        r.fit = (r.fit + 1) % 3;
        settings::save();
        d().startWrite();
        drawImage();
        drawOrActions();
        d().endWrite();
        break;
      }
      case kOrCs1:
      case kOrCs2:
      case kOrCs3: {
        auto &r = settings::get().onerom;
        const int i = id - kOrCs1;
        const auto ct = onerom::chipType(r.type);
        const bool may_ignore = i < (int)ct.may_ignore.size() && ct.may_ignore[i];
        r.cs[i] = (r.cs[i] + 1) % (may_ignore ? 3 : 2);
        settings::save();
        d().startWrite();
        drawOrActions();
        d().endWrite();
        break;
      }
      case kEspDetect: runner::startFn([] { return esp::jobDetect(); }, "Detect"); break;
      case kEspRestart: runner::startFn([] { return esp::jobRestart(); }, "Restart"); break;
      case kEspVerify: {
        const std::string path = g_image.path;
        runner::startFn([path] { return esp::jobVerify(path); }, "Verify");
        break;
      }
      case kEspFlash: espFlash(); break;
      case kEspOffset: espOffset(); break;
      case kEspBaud:
      case kEspOptVerify:
      case kEspOptRestart: espOption(id); break;
      case kOptSize: toggle(&o.ignore_size); break;
      case kOptErase: toggle(&o.skip_erase); break;
      case kOptVerify: toggle(&o.skip_verify); break;
      case kOptId: toggle(&o.ignore_id); break;
    }
  }
};

MainScreen g_main;

// ============================================================================
// Chip picker
// ============================================================================

class PartsScreen : public Screen {
 public:
  // Just these parts (the ones matching a chip's ID), starting on `start`.
  void enterMatches(const std::vector<int> &rows, int start, const std::string &banner) {
    preset_ = rows;
    banner_ = banner;
    query_.clear();
    results_ = rows;
    sel_ = 0;
    top_ = 0;
    openKeys(false);  // a short list: nothing to search for
    for (size_t i = 0; i < results_.size(); i++)
      if (results_[i] == start) sel_ = (int)i;
  }

  void enter() {
    preset_.clear();
    banner_.clear();
    query_.clear();
    openKeys(true, true);
    parts::search(query_, &results_);
    sel_ = 0;
    top_ = 0;
    // Start on the chosen part, if there is one.
    if (g_part >= 0) {
      for (size_t i = 0; i < results_.size(); i++)
        if (results_[i] == g_part) {
          sel_ = (int)i;
          top_ = std::max(0, sel_ - rows() / 2);
        }
    }
  }

  bool wantsKeys() override { return true; }

  void draw() override {
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    text(20, 14, preset_.empty() ? "Choose chip" : "Pick the chip that matches", Font::Body, kText, kPanel);
    text(W - 20, 18, keyboard::present() ? "type to search  |  arrows  |  Enter picks  |  Esc goes back"
                                         : "drag the list  |  tap to pick  |  tap here to go back",
         Font::Small, kDim, kPanel, 2);
    if (sel_ < top_ || sel_ >= top_ + rows()) top_ = std::max(0, sel_ - rows() / 2);
    drawQuery();
    drawList();
  }

  void key(const Key &k) override {
    const int n = (int)results_.size();
    switch (k.special) {
      case Special::Escape: goMain(); return;
      case Special::Enter:
        if (n) choose(results_[sel_]);
        return;
      case Special::Backspace:
        if (!query_.empty()) {
          query_.pop_back();
          research();
        }
        return;
      case Special::Up: move(-1); return;
      case Special::Down: move(1); return;
      case Special::PageUp: move(-rows()); return;
      case Special::PageDown: move(rows()); return;
      case Special::Home: move(-n); return;
      case Special::End: move(n); return;
      default: break;
    }
    if (k.ch >= ' ' && !k.ctrl && query_.size() < 40) {
      query_ += k.ch;
      research();
    }
  }

  void tap(int x, int y) override {
    if (y < 56) {
      goMain();
      return;
    }
    if (y < kListY) {
      if (!keysUp() && !keyboard::present()) {
        openKeys(true, true);
        redraw();
      }
      return;
    }
    if (y >= kListY && y < kListY + rows() * kRowH) {
      const int i = top_ + (y - kListY) / kRowH;
      if (i < (int)results_.size()) choose(results_[i]);
    }
  }

  void drag(int dy) override {
    drag_ += dy;
    int by = 0;
    while (drag_ >= kRowH) { drag_ -= kRowH; by--; }
    while (drag_ <= -kRowH) { drag_ += kRowH; by++; }
    if (!by) return;
    const int n = (int)results_.size();
    top_ = std::max(0, std::min(top_ + by, std::max(0, n - rows())));
    sel_ = std::max(top_, std::min(sel_, top_ + rows() - 1));
    d().startWrite();
    drawList();
    d().endWrite();
  }

 private:
  static constexpr int kListY = 148, kRowH = 50, kAllRows = 11;
  int rows() const { return keysUp() ? (keysTop() - kListY) / kRowH : kAllRows; }
  std::string query_;
  std::vector<int> results_;
  std::vector<int> preset_;      // non-empty: picking among these only
  std::string banner_;
  int sel_ = 0, top_ = 0, drag_ = 0;

  void research() {
    if (!preset_.empty()) {
      results_.clear();
      std::string q;
      for (char c : query_) q += (char)toupper((unsigned char)c);
      for (int r : preset_) {
        std::string n = parts::row(r).name;
        for (auto &c : n) c = toupper((unsigned char)c);
        if (n.find(q) != std::string::npos) results_.push_back(r);
      }
    } else {
      parts::search(query_, &results_);
    }
    sel_ = 0;
    top_ = 0;
    d().startWrite();
    drawQuery();
    drawList();
    d().endWrite();
  }

  void move(int by) {
    const int n = (int)results_.size();
    if (!n) return;
    sel_ = std::max(0, std::min(n - 1, sel_ + by));
    if (sel_ < top_) top_ = sel_;
    if (sel_ >= top_ + rows()) top_ = sel_ - rows() + 1;
    d().startWrite();
    drawList();
    d().endWrite();
  }

  void choose(int row) {
    std::string why;
    if (!setPart(row, &why)) runner::note("%s", why.c_str());
    goMain();
  }

  void drawQuery() {
    panel(16, 72, 1248, 60, kPanel2, kAccent);
    if (query_.empty() && !banner_.empty()) {
      text(36, 88, fit(banner_, Font::Body, 1000), Font::Body, kText, kPanel2);
    } else if (query_.empty()) {
      char b[80];
      snprintf(b, sizeof(b), "%s part of a name (%d parts)", searchVerb(), parts::count());
      text(36, 88, b, Font::Body, kFaint, kPanel2);
    } else {
      text(36, 88, query_ + "_", Font::Body, kText, kPanel2);
    }
    char c[40];
    snprintf(c, sizeof(c), "%d match%s", (int)results_.size(), results_.size() == 1 ? "" : "es");
    text(1244, 90, c, Font::Small, kDim, kPanel2, 2);
  }

  void drawList() {
    listRow(0, 0, 0, 0);   // the gamepad's place in the list, set again below
    d().fillRect(0, kListY, W, rows() * kRowH, kBg);
    for (int r = 0; r < rows(); r++) {
      const int i = top_ + r;
      if (i >= (int)results_.size()) break;
      const auto &p = parts::row(results_[i]);
      const int y = kListY + r * kRowH;
      const bool s = i == sel_;
      const uint32_t bg = s ? kAccentDim : (r % 2 ? kBg : kPanel);
      d().fillRect(16, y, 1248, kRowH - 2, bg);
      if (s) listRow(16, y, 1248, kRowH - 2);
      text(36, y + 12, fit(p.name, Font::Body, 560), Font::Body, kText, bg);
      text(620, y + 15, fit(p.maker, Font::Small, 300), Font::Small, s ? kText : kDim, bg);
      text(940, y + 15, p.kind, Font::Small, s ? kText : kDim, bg);
      text(1244, y + 15, parts::sizeText(p), Font::Small, s ? kText : kDim, bg, 2);
    }
    if (results_.empty()) text(W / 2, kListY + 40, "No parts match", Font::Body, kDim, kBg, 1);
  }
};

PartsScreen g_parts;

// ============================================================================
// Image picker: burner/images and its folders
// ============================================================================

class FilesScreen : public Screen {
 public:
  void enter() {
    if (dir_.empty() || dir_.compare(0, strlen(kImages), kImages) != 0) dir_ = kImages;
    deleting_ = false;
    scan();
  }

  void draw() override {
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    text(20, 14, "Choose image", Font::Body, kText, kPanel);
    text(W - 20, 18, keyboard::present() ? "Enter picks  |  M read me  |  Del deletes  |  Esc goes back"
                     : deleting_         ? "tap a file to delete it"
                                         : "tap to pick  |  tap here to go back",
         Font::Small, deleting_ ? kWarn : kDim, kPanel, 2);
    std::string where = dir_.substr(strlen(BURNER_SD "/"));
    text(36, 72, fit(where, Font::Body, 860), Font::Body, kDim, kBg);
    // What the keys M and Del do, for touch.
    buttons_.clear();
    if (!keyboard::present()) {
      Button del;
      del.id = kDelete; del.x = 1094; del.y = 62; del.w = 170; del.h = 48; del.label = "Delete";
      del.toggle = true; del.on = deleting_; del.danger = true;
      buttons_.push_back(del);
      if (!findReadme(dir_).empty()) {
        Button me;
        me.id = kReadMe; me.x = 914; me.y = 62; me.w = 170; me.h = 48; me.label = "Read me";
        buttons_.push_back(me);
      }
      for (auto &b : buttons_) drawButton(b);
    }
    drawList();
  }

  void key(const Key &k) override {
    const int n = (int)items_.size();
    switch (k.special) {
      case Special::Escape: goMain(); return;
      case Special::Enter:
        if (n) open(sel_);
        return;
      case Special::Backspace:
        if (dir_ != kImages) {
          up();
          return;
        }
        goMain();
        return;
      case Special::None:
        if (!k.ctrl && (k.ch == 'm' || k.ch == 'M')) readMe();
        return;
      case Special::Delete:
        if (n) askDelete(sel_);
        return;
      case Special::Up: move(-1); return;
      case Special::Down: move(1); return;
      case Special::PageUp: move(-kRows); return;
      case Special::PageDown: move(kRows); return;
      case Special::Home: move(-n); return;
      case Special::End: move(n); return;
      default: break;
    }
  }

  void tap(int x, int y) override {
    if (y < 56) {
      goMain();
      return;
    }
    const int id = hit(buttons_, x, y);
    if (id == kReadMe) return readMe();
    if (id == kDelete) {
      deleting_ = !deleting_;
      return redraw();
    }
    if (y >= kListY && y < kListY + kRows * kRowH) {
      const int i = top_ + (y - kListY) / kRowH;
      if (i >= (int)items_.size()) return;
      if (deleting_ && !items_[i].dir) askDelete(i);
      else open(i);
    }
  }

  void drag(int dy) override {
    drag_ += dy;
    int by = 0;
    while (drag_ >= kRowH) { drag_ -= kRowH; by--; }
    while (drag_ <= -kRowH) { drag_ += kRowH; by++; }
    if (!by) return;
    const int n = (int)items_.size();
    top_ = std::max(0, std::min(top_ + by, std::max(0, n - kRows)));
    sel_ = std::max(top_, std::min(sel_, top_ + kRows - 1));
    d().startWrite();
    drawList();
    d().endWrite();
  }

 private:
  struct Item {
    std::string name;
    bool dir;
    uint32_t size;
  };
  static constexpr int kListY = 116, kRowH = 52, kRows = 11;
  enum { kReadMe = 1, kDelete };
  std::string dir_;
  std::vector<Item> items_;
  std::vector<Button> buttons_;
  bool deleting_ = false;  // touch: the next file tapped is to be deleted
  int sel_ = 0, top_ = 0, drag_ = 0;

  void readMe() {
    const std::string r = findReadme(dir_);
    if (!r.empty()) goText(r, [this]() { show(this); });
  }

  void askDelete(int i) {
    if (items_[i].dir) return;
    const std::string p = dir_ + "/" + items_[i].name;
    confirm("Delete file", "Delete " + items_[i].name + " from the card?", "Delete", [p](bool y) {
      if (y) remove(p.c_str());
      goFiles();
    });
  }

  void scan() {
    items_.clear();
    mkdir(BURNER_SD "/burner", 0777);
    mkdir(kImages, 0777);
    if (dir_ != kImages) items_.push_back({"..", true, 0});
    if (DIR *dd = opendir(dir_.c_str())) {
      while (dirent *e = readdir(dd)) {
        if (e->d_name[0] == '.') continue;
        const std::string p = dir_ + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        items_.push_back({e->d_name, S_ISDIR(st.st_mode), (uint32_t)st.st_size});
      }
      closedir(dd);
    }
    std::sort(items_.begin() + (dir_ != kImages ? 1 : 0), items_.end(), [](const Item &a, const Item &b) {
      if (a.dir != b.dir) return a.dir;
      return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    sel_ = 0;
    top_ = 0;
    // Start on the current image when it is in this folder.
    for (size_t i = 0; i < items_.size(); i++)
      if (dir_ + "/" + items_[i].name == g_image.path) {
        sel_ = (int)i;
        top_ = std::max(0, sel_ - kRows / 2);
      }
  }

  void up() {
    dir_ = dir_.substr(0, dir_.rfind('/'));
    scan();
    redraw();
  }

  void open(int i) {
    const Item &it = items_[i];
    if (it.name == "..") {
      up();
    } else if (it.dir) {
      dir_ += "/" + it.name;
      scan();
      redraw();
    } else if (isText(it.name)) {
      goText(dir_ + "/" + it.name, [this]() { show(this); });
    } else if (zipx::isZip(it.name)) {
      const std::string zip = dir_ + "/" + it.name, dest = dir_ + "/" + zipx::stem(it.name);
      confirm("Extract zip", "Extract " + it.name + " into the folder " + zipx::stem(it.name) +
                                 "/?\nThe zip is removed once everything is out.",
              "Extract", [this, zip, dest](bool y) {
                if (y) extract(zip, dest);
                show(this);
              });
    } else {
      setImage(dir_ + "/" + it.name);
      goMain();
    }
  }

  static bool isText(const std::string &n) {
    auto ends = [&](const char *e) {
      const size_t l = strlen(e);
      return n.size() >= l && strcasecmp(n.c_str() + n.size() - l, e) == 0;
    };
    return ends(".md") || ends(".txt") || !strcasecmp(n.c_str(), "README");
  }

  void extract(const std::string &zip, const std::string &dest) {
    d().fillScreen(kBg);
    text(W / 2, 280, "Extracting " + baseName(zip), Font::Big, kText, kBg, 1);
    const auto r = zipx::extract(zip, dest, [](const std::string &name, int i, int n) {
      char b[40];
      snprintf(b, sizeof(b), "%d of %d", i + 1, n);
      text(W / 2, 350, b, Font::Body, kDim, kBg, 1, 400);
      text(W / 2, 390, fit(name, Font::Small, 1100), Font::Small, kDim, kBg, 1, 1200);
    });
    if (r.ok) {
      remove(zip.c_str());
      runner::note("Extracted %d files (%s) into %s/", r.files, bytesText(r.bytes).c_str(), baseName(dest).c_str());
    } else {
      runner::note("Extracting %s failed: %s", baseName(zip).c_str(), r.error.c_str());
    }
    scan();
  }

  void move(int by) {
    const int n = (int)items_.size();
    if (!n) return;
    sel_ = std::max(0, std::min(n - 1, sel_ + by));
    if (sel_ < top_) top_ = sel_;
    if (sel_ >= top_ + kRows) top_ = sel_ - kRows + 1;
    d().startWrite();
    drawList();
    d().endWrite();
  }

  void drawList() {
    listRow(0, 0, 0, 0);   // the gamepad's place in the list, set again below
    d().fillRect(0, kListY, W, kRows * kRowH, kBg);
    for (int r = 0; r < kRows; r++) {
      const int i = top_ + r;
      if (i >= (int)items_.size()) break;
      const Item &it = items_[i];
      const int y = kListY + r * kRowH;
      const bool s = i == sel_;
      const uint32_t bg = s ? kAccentDim : (r % 2 ? kBg : kPanel);
      d().fillRect(16, y, 1248, kRowH - 2, bg);
      if (s) listRow(16, y, 1248, kRowH - 2);
      const char *tag = it.dir ? "DIR" : zipx::isZip(it.name) ? "ZIP" : isText(it.name) ? "TEXT" : "";
      text(36, y + 13, tag, Font::Small, it.dir ? kWarn : kDim, bg);
      text(100, y + 12, fit(it.name, Font::Body, 900), Font::Body, kText, bg);
      if (!it.dir) text(1244, y + 15, bytesText(it.size), Font::Small, s ? kText : kDim, bg, 2);
    }
    if (items_.empty())
      text(W / 2, kListY + 40, "No images yet: read a chip, or upload over Wi-Fi", Font::Body, kDim, kBg, 1);
  }
};

FilesScreen g_files;

// ============================================================================
// Text prompt and confirmation
// ============================================================================

class PromptScreen : public Screen {
 public:
  std::string title, value;
  size_t max_len = 60;
  std::function<void(bool, const std::string &)> done;

  bool wantsKeys() override { return true; }

  void draw() override {
    const int y = top();
    panel(140, y, 1000, 300, kPanel);
    text(180, y + 30, fit(title, Font::Body, 920), Font::Body, kText, kPanel);
    drawField();
    buttons_.clear();
    Button ok;
    ok.id = 1; ok.x = 700; ok.y = y + 210; ok.w = 200; ok.h = 64; ok.label = "OK"; ok.key = "Enter";
    Button no;
    no.id = 2; no.x = 920; no.y = y + 210; no.w = 200; no.h = 64; no.label = "Cancel"; no.key = "Esc";
    buttons_ = {ok, no};
    if (!keyboard::present()) {
      Button clear;  // Del takes one character at a time on the on-screen keys
      clear.id = 3; clear.x = 180; clear.y = y + 210; clear.w = 200; clear.h = 64; clear.label = "Clear";
      buttons_.push_back(clear);
    }
    for (auto &b : buttons_) drawButton(b);
  }

  void key(const Key &k) override {
    if (k.special == Special::Enter) finish(true);
    else if (k.special == Special::Escape) finish(false);
    else if (k.special == Special::Backspace) {
      if (!value.empty()) value.pop_back();
      redrawField();
    } else if (k.ch >= ' ' && !k.ctrl && value.size() < max_len) {
      value += k.ch;
      redrawField();
    }
  }

  void tap(int x, int y) override {
    const int id = hit(buttons_, x, y);
    if (id == 1) finish(true);
    if (id == 2) finish(false);
    if (id == 3) {
      value.clear();
      redrawField();
    }
    if (id < 0 && !keysUp() && !keyboard::present()) {
      openKeys(true);
      redraw();
    }
  }

 private:
  std::vector<Button> buttons_;
  // Moved up out of the way of the on-screen keys.
  int top() const { return keysUp() ? 40 : 180; }
  void drawField() {
    const int y = top() + 90;
    panel(180, y, 920, 64, kPanel2, kAccent);
    // A long value shows its end, where the typing is.
    std::string v = value + "_";
    while (textWidth(v.c_str(), Font::Body) > 880 && v.size() > 1) v.erase(0, 1);
    text(200, y + 18, v, Font::Body, kText, kPanel2);
  }
  void redrawField() {
    d().startWrite();
    drawField();
    d().endWrite();
  }
  void finish(bool ok) {
    auto cb = done;
    const std::string v = value;
    cb(ok, v);
  }
};

PromptScreen g_prompt;

class ConfirmScreen : public Screen {
 public:
  std::string title, body, yes;
  std::function<void(bool)> done;

  void draw() override {
    panel(140, 150, 1000, 380, kPanel);
    text(180, 180, title, Font::Big, kText, kPanel);
    int y = 250;
    size_t start = 0;
    while (start <= body.size()) {
      size_t nl = body.find('\n', start);
      if (nl == std::string::npos) nl = body.size();
      text(180, y, fit(body.substr(start, nl - start), Font::Body, 920), Font::Body, kText, kPanel);
      y += 34;
      start = nl + 1;
    }
    Button ok;
    ok.id = 1; ok.x = 700; ok.y = 440; ok.w = 200; ok.h = 64; ok.label = yes; ok.key = "Enter"; ok.danger = true;
    Button no;
    no.id = 2; no.x = 920; no.y = 440; no.w = 200; no.h = 64; no.label = "Cancel"; no.key = "Esc";
    buttons_ = {ok, no};
    for (auto &b : buttons_) drawButton(b);
  }

  void key(const Key &k) override {
    if (k.special == Special::Enter) done(true);
    else if (k.special == Special::Escape) done(false);
  }

  void tap(int x, int y) override {
    const int id = hit(buttons_, x, y);
    if (id == 1) done(true);
    if (id == 2) done(false);
  }

 private:
  std::vector<Button> buttons_;
};

ConfirmScreen g_confirm;

// ============================================================================
// One ROM chip types (One ROM's own list for the board, not minipro's)
// ============================================================================

class TypesScreen : public Screen {
 public:
  void enter(const std::string &board) {
    board_ = board;
    all_ = onerom::chipTypes(board);
    query_.clear();
    openKeys(true, true);
    research(false);
    const std::string cur = settings::get().onerom.type;
    for (size_t i = 0; i < shown_.size(); i++)
      if (shown_[i] == cur) {
        sel_ = (int)i;
        top_ = std::max(0, sel_ - rows() / 2);
      }
  }

  bool wantsKeys() override { return true; }

  void draw() override {
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    text(20, 14, "One ROM chip type", Font::Body, kText, kPanel);
    text(W - 20, 18, keyboard::present() ? "type to search  |  arrows  |  Enter picks  |  Esc goes back"
                                         : "drag the list  |  tap to pick  |  tap here to go back",
         Font::Small, kDim, kPanel, 2);
    if (sel_ < top_ || sel_ >= top_ + rows()) top_ = std::max(0, sel_ - rows() / 2);
    drawQuery();
    drawList();
  }

  void key(const Key &k) override {
    const int n = (int)shown_.size();
    switch (k.special) {
      case Special::Escape: goMain(); return;
      case Special::Enter:
        if (n) choose(shown_[sel_]);
        return;
      case Special::Backspace:
        if (!query_.empty()) {
          query_.pop_back();
          research(true);
        }
        return;
      case Special::Up: move(-1); return;
      case Special::Down: move(1); return;
      case Special::PageUp: move(-rows()); return;
      case Special::PageDown: move(rows()); return;
      default: break;
    }
    if (k.ch > ' ' && !k.ctrl && query_.size() < 20) {
      query_ += (char)toupper((unsigned char)k.ch);
      research(true);
    }
  }

  void tap(int x, int y) override {
    if (y < 56) return goMain();
    if (y < kListY) {
      if (!keysUp() && !keyboard::present()) {
        openKeys(true, true);
        redraw();
      }
      return;
    }
    if (y >= kListY && y < kListY + rows() * kRowH) {
      const int i = top_ + (y - kListY) / kRowH;
      if (i < (int)shown_.size()) choose(shown_[i]);
    }
  }

  void drag(int dy) override {
    drag_ += dy;
    int by = 0;
    while (drag_ >= kRowH) { drag_ -= kRowH; by--; }
    while (drag_ <= -kRowH) { drag_ += kRowH; by++; }
    if (!by) return;
    const int n = (int)shown_.size();
    top_ = std::max(0, std::min(top_ + by, std::max(0, n - rows())));
    sel_ = std::max(top_, std::min(sel_, top_ + rows() - 1));
    d().startWrite();
    drawList();
    d().endWrite();
  }

 private:
  static constexpr int kListY = 148, kRowH = 50, kAllRows = 11;
  int rows() const { return keysUp() ? (keysTop() - kListY) / kRowH : kAllRows; }
  std::string board_, query_;
  std::vector<std::string> all_, shown_;
  int sel_ = 0, top_ = 0, drag_ = 0;

  void research(bool redraw) {
    shown_.clear();
    for (const auto &t : all_) {
      std::string u = t;
      for (auto &c : u) c = toupper((unsigned char)c);
      if (u.find(query_) != std::string::npos) shown_.push_back(t);
    }
    sel_ = 0;
    top_ = 0;
    if (!redraw) return;
    d().startWrite();
    drawQuery();
    drawList();
    d().endWrite();
  }

  void move(int by) {
    const int n = (int)shown_.size();
    if (!n) return;
    sel_ = std::max(0, std::min(n - 1, sel_ + by));
    if (sel_ < top_) top_ = sel_;
    if (sel_ >= top_ + rows()) top_ = sel_ - rows() + 1;
    d().startWrite();
    drawList();
    d().endWrite();
  }

  void choose(const std::string &t) {
    auto &r = settings::get().onerom;
    if (r.type != t) {
      r.type = t;
      r.cs[0] = r.cs[1] = r.cs[2] = 0;
    }
    settings::save();
    goMain();
  }

  void drawQuery() {
    panel(16, 72, 1248, 60, kPanel2, kAccent);
    if (query_.empty()) {
      text(36, 88, std::string(searchVerb()) + " part of a name (" + std::to_string(all_.size()) + " types for " + onerom::boardLabel(board_) + ")",
           Font::Body, kFaint, kPanel2);
    } else {
      text(36, 88, query_ + "_", Font::Body, kText, kPanel2);
    }
  }

  void drawList() {
    listRow(0, 0, 0, 0);   // the gamepad's place in the list, set again below
    d().fillRect(0, kListY, W, rows() * kRowH, kBg);
    for (int r = 0; r < rows(); r++) {
      const int i = top_ + r;
      if (i >= (int)shown_.size()) break;
      const auto ct = onerom::chipType(shown_[i]);
      const int y = kListY + r * kRowH;
      const bool s = i == sel_;
      const uint32_t bg = s ? kAccentDim : (r % 2 ? kBg : kPanel);
      d().fillRect(16, y, 1248, kRowH - 2, bg);
      if (s) listRow(16, y, 1248, kRowH - 2);
      text(36, y + 12, shown_[i], Font::Body, kText, bg);
      std::string lines;
      for (const auto &l : ct.config_lines) lines += (lines.empty() ? "you set " : ", ") + l;
      text(620, y + 15, lines, Font::Small, s ? kText : kDim, bg);
      text(1244, y + 15, bytesText(ct.size), Font::Small, s ? kText : kDim, bg, 2);
    }
    if (shown_.empty()) text(W / 2, kListY + 40, "No chip types match", Font::Body, kDim, kBg, 1);
  }
};

TypesScreen g_types;

// ============================================================================
// One ROM slots: where Program puts the image
// ============================================================================

class SlotsScreen : public Screen {
 public:
  void enter() {
    rows_.clear();
    const auto in = onerom::info();
    int i = 0;
    for (const auto &sl : in.slots) {
      if (sl.plugin) continue;
      rows_.push_back({i, sl.type, sl.file, sl.active, false});
      i++;
    }
    const int max = onerom::maxSlots(orBoard());
    if (i < max) rows_.push_back({i, "", "", false, true});
    rows_.push_back({-1, "", "", false, false});
    sel_ = 0;
    removing_ = false;
  }

  void draw() override {
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    text(20, 14, "Program into which slot?", Font::Body, kText, kPanel);
    text(W - 20, 18, keyboard::present() ? "arrows  |  Enter programs  |  Del removes a slot  |  Esc goes back"
                     : removing_         ? "tap a slot to remove it"
                                         : "tap to program  |  tap here to go back",
         Font::Small, removing_ ? kWarn : kDim, kPanel, 2);
    const auto &o = settings::get().onerom;
    panel(16, 72, 1248, 60, kPanel2);
    const bool touch = !keyboard::present();
    text(36, 88, fit(baseName(app::image().path) + "  (" + bytesText(app::image().size) + ")  as a " + o.type,
                     Font::Body, touch ? 1020 : 1200), Font::Body, kText, kPanel2);
    remove_ = Button();
    if (touch) {  // what Del does, for touch
      remove_.id = 1; remove_.x = 1086; remove_.y = 78; remove_.w = 170; remove_.h = 48; remove_.label = "Remove";
      remove_.toggle = true; remove_.on = removing_; remove_.danger = true;
      drawButton(remove_);
    }
    drawList();
    text(36, 670, "The jumpers pick the slot it serves: slot 0 with none fitted. Other slots are kept: the Tab5 "
                  "checks them against its record first.", Font::Small, kDim, kBg);
  }

  void key(const Key &k) override {
    switch (k.special) {
      case Special::Escape: goMain(); return;
      case Special::Enter: choose(sel_); return;
      case Special::Up: move(-1); return;
      case Special::Down: move(1); return;
      case Special::Delete:
      case Special::Backspace: removeAt(sel_); return;
      default: return;
    }
  }

  void tap(int x, int y) override {
    if (y < 56) return goMain();
    if (hit({remove_}, x, y) == 1) {
      removing_ = !removing_;
      return redraw();
    }
    if (y >= kListY && y < kListY + (int)rows_.size() * kRowH) {
      const int row = (y - kListY) / kRowH;
      if (removing_) removeAt(row);
      else choose(row);
    }
  }

 private:
  struct Row {
    int slot;              // -1: replace everything
    std::string type, file;
    bool active, add;
  };
  static constexpr int kListY = 148, kRowH = 54;
  std::vector<Row> rows_;
  Button remove_;
  bool removing_ = false;  // touch: the next slot tapped is to be removed
  int sel_ = 0;

  void move(int by) {
    sel_ = std::max(0, std::min((int)rows_.size() - 1, sel_ + by));
    d().startWrite();
    drawList();
    d().endWrite();
  }

  void drawList() {
    listRow(0, 0, 0, 0);   // the gamepad's place in the list, set again below
    d().fillRect(0, kListY, W, 9 * kRowH, kBg);
    const int shown = std::min((int)rows_.size(), 9);
    for (int r = 0; r < shown; r++) {
      const Row &w = rows_[r];
      const int y = kListY + r * kRowH;
      const bool s = r == sel_;
      const uint32_t bg = s ? kAccentDim : (r % 2 ? kBg : kPanel);
      d().fillRect(16, y, 1248, kRowH - 4, bg);
      if (s) listRow(16, y, 1248, kRowH - 4);
      std::string a, b;
      if (w.slot < 0) {
        a = "Replace everything";
        b = "this image alone, in slot 0";
      } else if (w.add) {
        a = "Slot " + std::to_string(w.slot) + ": add";
        b = "a new slot after the others";
      } else {
        a = "Slot " + std::to_string(w.slot) + ": " + w.type;
        b = w.file + (w.active ? "  (serving)" : "");
      }
      text(36, y + 12, a, Font::Body, w.slot < 0 ? kWarn : kText, bg);
      text(460, y + 15, fit(b, Font::Small, 780), Font::Small, s ? kText : kDim, bg);
    }
  }

  void choose(int r) {
    if (r < 0 || r >= (int)rows_.size()) return;
    const Row w = rows_[r];
    const auto &o = settings::get().onerom;
    std::string body = baseName(app::image().path) + " (" + bytesText(app::image().size) + ") as a " + o.type;
    const auto ct = onerom::chipType(o.type);
    if (ct.ok && app::image().size < ct.size && !o.fit) body += "\nThe image is smaller than the chip: set Fit (1) first.";
    std::string title;
    if (w.slot < 0) {
      title = "Replace everything";
      body += "\nas its only slot. Every other slot is erased.";
    } else if (w.add) {
      title = "Add slot " + std::to_string(w.slot);
      body += "\ninto a new slot " + std::to_string(w.slot) + ". The other slots are kept.";
    } else {
      title = "Replace slot " + std::to_string(w.slot);
      body += "\nin place of its " + w.type + " (" + w.file + "). The other slots are kept.";
    }
    body += "\nWith the newest firmware and the USB plugin.";
    const int slot = w.slot;
    confirm(title, body, "Program", [slot](bool y) {
      goMain();
      if (!y) return;
      onerom::Program p;
      const auto &r = settings::get().onerom;
      p.image = app::image().path;
      p.type = r.type;
      for (int i = 0; i < 3; i++) p.cs[i] = r.cs[i];
      p.fit = r.fit;
      runner::startFn([p, slot] { return onerom::jobProgram(p, slot); }, "Program");
    });
  }

  void removeAt(int r) {
    if (r < 0 || r >= (int)rows_.size() || rows_[r].slot < 0 || rows_[r].add) return;
    const Row w = rows_[r];
    const int slot = w.slot;
    confirm("Remove slot " + std::to_string(slot),
            "Remove its " + w.type + " (" + w.file + ")?\nThe slots after it move down one, so their jumper\n"
            "settings change.",
            "Remove", [slot](bool y) {
              goMain();
              if (y) runner::startFn([slot] { return onerom::jobRemoveSlot(slot); }, "Program");
            });
  }
};

SlotsScreen g_slots;

// ============================================================================
// Known One ROMs: every serial there are notes for
// ============================================================================

class KnownScreen : public Screen {
 public:
  void enter() {
    list_ = onerom::known();
    sel_ = 0;
    top_ = 0;
  }

  void draw() override {
    d().fillRect(0, 0, W, 56, kPanel);
    d().drawFastHLine(0, 56, W, kBorder);
    text(20, 14, "Known One ROMs", Font::Body, kText, kPanel);
    text(W - 20, 18, "arrows  |  Enter edits name and notes  |  Esc goes back", Font::Small, kDim, kPanel, 2);
    drawList();
  }

  void key(const Key &k) override {
    switch (k.special) {
      case Special::Escape: goMain(); return;
      case Special::Enter:
        if (!list_.empty()) editNotes(list_[sel_].first);
        return;
      case Special::Up: move(-1); return;
      case Special::Down: move(1); return;
      default: return;
    }
  }

  void tap(int x, int y) override {
    if (y < 56) return goMain();
    if (y >= kListY && y < kListY + kRows * kRowH) {
      const int i = top_ + (y - kListY) / kRowH;
      if (i < (int)list_.size()) editNotes(list_[i].first);
    }
  }

 private:
  static constexpr int kListY = 72, kRowH = 92, kRows = 6;
  std::vector<std::pair<std::string, onerom::Notes>> list_;
  int sel_ = 0, top_ = 0;

  void move(int by) {
    const int n = (int)list_.size();
    if (!n) return;
    sel_ = std::max(0, std::min(n - 1, sel_ + by));
    if (sel_ < top_) top_ = sel_;
    if (sel_ >= top_ + kRows) top_ = sel_ - kRows + 1;
    d().startWrite();
    drawList();
    d().endWrite();
  }

  void drawList() {
    listRow(0, 0, 0, 0);   // the gamepad's place in the list, set again below
    d().fillRect(0, kListY, W, H - kListY, kBg);
    const std::string here = onerom::serial();
    for (int r = 0; r < kRows; r++) {
      const int i = top_ + r;
      if (i >= (int)list_.size()) break;
      const auto &ser = list_[i].first;
      const auto &n = list_[i].second;
      const int y = kListY + r * kRowH;
      const bool s = i == sel_;
      const uint32_t bg = s ? kAccentDim : (r % 2 ? kBg : kPanel);
      d().fillRect(16, y, 1248, kRowH - 4, bg);
      if (s) listRow(16, y, 1248, kRowH - 4);
      text(36, y + 10, fit(n.name.empty() ? "(no name)" : n.name, Font::Body, 700), Font::Body,
           n.name.empty() ? kDim : kText, bg);
      text(1244, y + 14, ser + (ser == here ? "  (connected)" : ""), Font::Small, ser == here ? kGood : kDim, bg, 2);
      std::string l2 = n.seen.empty() ? "" : "seen " + n.seen;
      if (!n.image.empty()) l2 += (l2.empty() ? "" : "  |  ") + n.image + (n.type.empty() ? "" : " as " + n.type);
      if (!n.firmware.empty()) l2 += "  |  firmware " + n.firmware;
      std::string notes = n.notes;
      for (auto &c : notes)
        if (c == '\n' || c == '\r') c = ' ';
      text(36, y + 44, fit(l2, Font::Small, 1200), Font::Small, s ? kText : kDim, bg);
      text(36, y + 66, fit(notes, Font::Small, 1200), Font::Small, s ? kText : kFaint, bg);
    }
    if (list_.empty())
      text(W / 2, kListY + 60, "None yet: a One ROM is remembered when it is plugged in", Font::Body, kDim, kBg, 1);
  }
};

KnownScreen g_known;

uint32_t crcFile(const std::string &path, uint32_t *size, bool *ok) {
  *ok = false;
  *size = 0;
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return 0;
  // PSRAM: internal RAM is what the Wi-Fi transport needs.
  static uint8_t *buf = (uint8_t *)heap_caps_malloc(16384, MALLOC_CAP_SPIRAM);
  uint32_t crc = 0;
  size_t n;
  while ((n = fread(buf, 1, 16384, f)) > 0) {
    crc = esp_rom_crc32_le(crc, buf, n);
    *size += n;
  }
  fclose(f);
  *ok = true;
  return crc;
}

}  // namespace

// ============================================================================

// Uploads land as <name>.part and are renamed when complete; one cut off by
// a restart (the Wi-Fi watchdog, a power loss) leaves its .part behind.
void removePartials(const std::string &dir, int depth) {
  DIR *d = opendir(dir.c_str());
  if (!d) return;
  std::vector<std::string> subdirs;
  while (dirent *e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    const std::string p = dir + "/" + e->d_name;
    const size_t n = strlen(e->d_name);
    if (e->d_type == DT_DIR) subdirs.push_back(p);
    else if (n > 5 && !strcmp(e->d_name + n - 5, ".part")) remove(p.c_str());
  }
  closedir(d);
  if (depth < 4)
    for (auto &s : subdirs) removePartials(s, depth + 1);
}

void begin() {
  mkdir(BURNER_SD "/burner", 0777);
  mkdir(kImages, 0777);
  removePartials(kImages, 0);
  auto &s = settings::get();
  if (parts::loaded() && !s.part_name.empty()) {
    const int r = parts::find(s.part_name.c_str(), s.part_maker.c_str());
    std::string why;
    if (r >= 0 && !setPart(r, &why)) runner::note("%s", why.c_str());
  }
  if (!s.image.empty()) {
    g_image.path = s.image;
    refreshImage();
  }
}

const Image &image() { return g_image; }

void refreshImage() {
  if (g_image.path.empty()) {
    g_image = Image();
    return;
  }
  g_image.crc = crcFile(g_image.path, &g_image.size, &g_image.ok);
}

void setImage(const std::string &path) {
  g_image.path = path;
  refreshImage();
  settings::get().image = path;
  settings::save();
}

int part() { return g_part; }

bool setPart(int row, std::string *why) {
  if (!parts::select(row, why)) return false;
  g_part = row;
  auto &s = settings::get();
  s.part_name = parts::row(row).name;
  s.part_maker = parts::row(row).maker;
  settings::save();
  return true;
}

Status &status() { return g_status; }

void goMain() { show(&g_main); }
bool idleOnMain() { return current() == &g_main && !runner::busy(); }
void goParts() {
  g_parts.enter();
  show(&g_parts);
}
void goFiles() {
  g_files.enter();
  show(&g_files);
}

namespace {

void goKnown() {
  g_known.enter();
  show(&g_known);
}

void goMatches(const std::vector<int> &rows, int start, const std::string &banner) {
  g_parts.enterMatches(rows, start, banner);
  show(&g_parts);
}

void goSlots() {
  g_slots.enter();
  show(&g_slots);
}

void goTypes(const std::string &board) {
  g_types.enter(board);
  show(&g_types);
}

// Name, then notes, for the One ROM with this serial (attached or not).
// Notes are one line here; the .txt in burner/onerom/devices can be edited
// with more from the browser.
void editNotes(const std::string &serial) {
  if (serial.empty()) return;
  onerom::Notes n;
  onerom::loadNotes(serial, &n);
  g_prompt.max_len = 60;
  prompt("Name for One ROM " + serial, n.name, [serial](bool ok, const std::string &name) {
    if (!ok) return goMain();
    onerom::Notes n2;
    onerom::loadNotes(serial, &n2);
    n2.name = name;
    onerom::saveNotes(serial, n2);
    std::string flat = n2.notes;
    for (auto &c : flat)
      if (c == '\n') c = '|';
    g_prompt.max_len = 300;
    prompt("Notes: where it is, what it is for ( | starts a new line)", flat, [serial](bool ok2, const std::string &t) {
      g_prompt.max_len = 60;
      if (ok2) {
        onerom::Notes n3;
        onerom::loadNotes(serial, &n3);
        std::string notes = t;
        for (auto &c : notes)
          if (c == '|') c = '\n';
        n3.notes = notes;
        onerom::saveNotes(serial, n3);
      }
      goMain();
    });
  });
}

}  // namespace

void prompt(const std::string &title, const std::string &initial,
            std::function<void(bool, const std::string &)> done) {
  g_prompt.title = title;
  g_prompt.value = initial;
  g_prompt.done = done;
  openKeys(true);
  show(&g_prompt);
}

void confirm(const std::string &title, const std::string &body, const std::string &yes,
             std::function<void(bool)> done) {
  g_confirm.title = title;
  g_confirm.body = body;
  g_confirm.yes = yes;
  g_confirm.done = done;
  show(&g_confirm);
}

std::string baseName(const std::string &path) {
  const size_t s = path.rfind('/');
  return s == std::string::npos ? path : path.substr(s + 1);
}

std::string bytesText(uint64_t n) {
  char b[40];
  if (n >= 10ull << 30) snprintf(b, sizeof(b), "%.0f GB", n / 1073741824.0);
  else if (n >= 1ull << 30) snprintf(b, sizeof(b), "%.1f GB", n / 1073741824.0);
  else if (n >= 10ull << 20) snprintf(b, sizeof(b), "%.0f MB", n / 1048576.0);
  else if (n >= 1ull << 20) snprintf(b, sizeof(b), "%.1f MB", n / 1048576.0);
  else {
    // Exact below a megabyte: EPROM sizes are what people check against.
    char digits[24];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)n);
    std::string s = digits;
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert(i, ",");
    snprintf(b, sizeof(b), "%s bytes", s.c_str());
  }
  return b;
}

}  // namespace app
}  // namespace burner
