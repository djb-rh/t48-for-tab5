// An ESP32-family board on the USB-A port (see esp.h).

#include "esp.h"

#ifndef T48_LAUNCHER

// The firmware has no USB serial port yet (usb_serial.h is the P4 Launcher build's): nothing is ever there.
namespace burner {
namespace esp {
bool present() { return false; }
uint32_t generation() { return 0; }
Info info() { return Info(); }
Plan plan(const std::string &) { return Plan(); }
std::string partsText(const Plan &) { return ""; }
std::string sizeText(uint32_t) { return ""; }
int jobDetect() { return 1; }
int jobFlash(const std::string &) { return 1; }
int jobVerify(const std::string &) { return 1; }
int jobRestart() { return 1; }
void tick() {}
}  // namespace esp
}  // namespace burner

#else

#include <Arduino.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>

#include "../core/usb_serial.h"
#include "../espflash/flash_job.h"
#include "../espflash/manifest.h"
#include "app.h"
#include "runner.h"
#include "settings.h"

namespace burner {
namespace esp {

using namespace espflash;

namespace {

// What the last job learned about the board that is plugged in now.
uint32_t g_gen = 0;
bool g_probed = false;
std::string g_chip, g_mac;

int fail(const std::string &why) {
  runner::note("Error: %s", why.c_str());
  return 1;
}

std::string dirOf(const std::string &path) {
  const size_t s = path.rfind('/');
  return s == std::string::npos ? "." : path.substr(0, s);
}

bool endsWith(const std::string &s, const char *tail) {
  const size_t n = strlen(tail);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; i++)
    if (tolower((unsigned char)s[s.size() - n + i]) != tail[i]) return false;
  return true;
}

bool fileSize(const std::string &path, uint32_t *size) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) return false;
  *size = (uint32_t)st.st_size;
  return true;
}

bool readAll(const std::string &path, std::string *out, size_t max) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return false;
  out->clear();
  char b[1024];
  size_t n;
  while ((n = fread(b, 1, sizeof(b), f)) > 0 && out->size() < max) out->append(b, n);
  fclose(f);
  return true;
}

std::string hex(uint32_t v) {
  char b[16];
  snprintf(b, sizeof(b), "0x%X", (unsigned)v);
  return b;
}

// The chip an image header names (esp_image_header_t: 0xE9, then the chip id at byte 12), or nullptr.
const ChipInfo *imageChip(const uint8_t *h) {
  if (h[0] != 0xE9) return nullptr;
  const uint16_t id = (uint16_t)(h[12] | h[13] << 8);
  static const ChipId kAll[] = {ChipId::Esp32,   ChipId::Esp32S2, ChipId::Esp32S3,  ChipId::Esp32C2, ChipId::Esp32C3,
                                ChipId::Esp32C5, ChipId::Esp32C6, ChipId::Esp32C61, ChipId::Esp32H2, ChipId::Esp32P4};
  for (ChipId c : kAll) {
    const ChipInfo *ci = chipInfo(c);
    if (ci && ci->imageChipId == id) return ci;
  }
  return nullptr;
}

// What a lone .bin is, from its first bytes, and so where it belongs:
//   a whole flash ("merged" or "factory" image): a partition table at 0x8000 inside it     -> 0x0
//   an application: an image header and the app description's magic word at 0x20           -> 0x10000
//   a bootloader: an image header without one                                              -> the chip's place for it
//   a partition table: it starts with AA 50                                                -> 0x8000
struct BinKind {
  bool known = false;
  uint32_t offset = 0;
  std::string what;    // "Application for ESP32-S3"
};

BinKind classify(const std::string &path) {
  BinKind k;
  static uint8_t h[0x8002];
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return k;
  const size_t n = fread(h, 1, sizeof(h), f);
  fclose(f);
  if (n < 24) return k;
  auto forChip = [](const ChipInfo *c) { return c ? std::string(" for ") + c->family : std::string(); };
  if (n >= 0x8002 && h[0x8000] == 0xAA && h[0x8001] == 0x50) {
    const ChipInfo *c = nullptr;
    for (uint32_t at : {0x0u, 0x1000u, 0x2000u})
      if (!c && h[at] == 0xE9) c = imageChip(h + at);
    k.known = true;
    k.offset = 0;
    k.what = "Whole flash image" + forChip(c);
  } else if (h[0] == 0xE9) {
    const ChipInfo *c = imageChip(h);
    const bool app = n >= 0x24 && h[0x20] == 0x32 && h[0x21] == 0x54 && h[0x22] == 0xCD && h[0x23] == 0xAB;
    if (app) {
      k.known = true;
      k.offset = 0x10000;
      k.what = "Application" + forChip(c);
    } else if (c) {
      k.known = true;
      k.offset = c->bootloaderOffset;
      k.what = "Bootloader" + forChip(c);
    }
  } else if (h[0] == 0xAA && h[1] == 0x50) {
    k.known = true;
    k.offset = 0x8000;
    k.what = "Partition table";
  }
  return k;
}

// The manifest a job runs from: the package's own, or one made for a lone .bin.
bool loadManifest(const std::string &path, Manifest *m, std::string *dir, std::string *why, bool *auto_offset,
                  std::string *what) {
  *dir = dirOf(path);
  if (auto_offset) *auto_offset = false;
  if (endsWith(path, ".json")) {
    std::string json;
    if (!readAll(path, &json, 256 * 1024)) {
      *why = "cannot read " + app::baseName(path);
      return false;
    }
    std::string err;
    if (!parseManifest(json.data(), json.size(), *m, err)) {
      *why = app::baseName(path) + " is not a firmware manifest (" + err + ")";
      return false;
    }
    return true;
  }
  ManifestPart part;
  part.path = app::baseName(path);
  const std::string &set = settings::get().esp.offset;
  const BinKind k = classify(path);
  if (what) *what = k.what;
  if (!set.empty()) {
    if (!parseOffset(set, part.offset)) {
      *why = "the offset \"" + set + "\" is not a number";
      return false;
    }
  } else if (k.known) {
    part.offset = k.offset;
    if (auto_offset) *auto_offset = true;
  } else {
    *why = "not an ESP image: set the offset to say where it goes";
    return false;
  }
  ManifestBuild b;
  b.chipFamily = "*";
  b.parts.push_back(part);
  m->name = part.path;
  m->builds.push_back(b);
  return true;
}

bool isUrl(const std::string &p) { return p.compare(0, 7, "http://") == 0 || p.compare(0, 8, "https://") == 0; }

class StdioReader : public FileReader {
 public:
  explicit StdioReader(FILE *f) : f_(f) {
    fseek(f_, 0, SEEK_END);
    size_ = (uint32_t)ftell(f_);
    fseek(f_, 0, SEEK_SET);
  }
  ~StdioReader() override { fclose(f_); }
  uint32_t size() override { return size_; }
  int read(uint8_t *buf, size_t len) override { return (int)fread(buf, 1, len, f_); }

 private:
  FILE *f_;
  uint32_t size_ = 0;
};

class DirSource : public FileSource {
 public:
  explicit DirSource(std::string dir) : dir_(std::move(dir)) {}
  std::unique_ptr<FileReader> open(const std::string &path) override {
    if (isUrl(path)) return nullptr;
    FILE *f = fopen((dir_ + "/" + path).c_str(), "rb");
    if (!f) return nullptr;
    return std::unique_ptr<FileReader>(new StdioReader(f));
  }

 private:
  std::string dir_;
};

class Ports : public PortProvider {
 public:
  SerialPort *acquire(uint32_t timeout_ms) override {
    const uint32_t t0 = millis();
    for (;;) {
      if (usbdev::serialAttached()) return &usbdev::serialPort();
      if (millis() - t0 >= timeout_ms) return nullptr;
      delay(10);
    }
  }
};

class Ticks : public Clock {
 public:
  uint32_t millis() override { return ::millis(); }
  void delayMs(uint32_t ms) override { delay(ms); }
};

// The job's stages on the main screen's progress line, its trace in the log.
class Screen : public JobObserver {
 public:
  void onStage(Stage s, const char *detail) override {
    switch (s) {
      case Stage::Connecting: phase_ = "Connecting"; break;
      case Stage::Detecting: phase_ = "Asking which chip it is"; break;
      case Stage::Preparing: phase_ = std::string(detail) + ": getting its flash ready"; break;
      case Stage::Erasing: phase_ = std::string("Erasing for ") + detail; break;
      case Stage::Writing: phase_ = std::string("Writing ") + detail; break;
      case Stage::Verifying: phase_ = *detail ? std::string("Reading ") + detail : std::string("Verifying"); break;
      case Stage::Resetting: phase_ = "Restarting it"; break;
      default: return;
    }
    // Erasing says nothing until it is done: the bar stays where the writing left it.
    runner::setPhase(phase_, s == Stage::Erasing || s == Stage::Writing || s == Stage::Verifying ? pct_ : -1);
  }
  void onProgress(uint32_t done, uint32_t total) override {
    pct_ = total ? (int)((uint64_t)done * 100 / total) : 0;
    runner::setPhase(phase_, pct_);
  }
  void onLog(const char *line) override {
    // The loader's own trace, in the log pane: every attempt and retry. Its "error:" lines are left out, since
    // the job ends by saying why it failed.
    if (strncmp(line, "error: ", 7) != 0) runner::note("%s", line);
  }

 private:
  std::string phase_;
  int pct_ = 0;
};

void remember(const JobResult &r) {
  if (!r.chip) return;
  g_gen = usbdev::serialGeneration();
  g_chip = r.chip->family;
  if (r.hasMac) {
    char b[24];
    snprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", r.mac[0], r.mac[1], r.mac[2], r.mac[3], r.mac[4], r.mac[5]);
    g_mac = b;
  }
  g_probed = true;
}

bool boardThere(std::string *why) {
  if (usbdev::serialAttached()) return true;
  *why = "no board on the USB port";
  return false;
}

int run(const std::string &path, bool write) {
  std::string why;
  if (!boardThere(&why)) return fail(why);
  Manifest m;
  std::string dir;
  if (!loadManifest(path, &m, &dir, &why, nullptr, nullptr)) return fail(why);
  const auto &s = settings::get().esp;
  JobOptions opt;
  opt.baud = s.baud;
  opt.write = write;
  opt.verify = write ? s.verify : true;
  opt.resetAfter = s.restart;
  DirSource files(dir);
  Ports ports;
  Ticks clock;
  Screen screen;
  const JobResult r = runFlashJob(m, files, ports, clock, screen, opt);
  remember(r);
  if (!r.ok) return fail(r.error);
  if (write)
    runner::note("Wrote %s to the %s in %.1f s%s: OK", sizeText(r.bytesWritten).c_str(), r.chip->family,
                 r.millis / 1000.0f, s.verify ? ", verified" : "");
  else
    runner::note("The %s's flash holds %s: OK", r.chip->family, m.name.empty() ? app::baseName(path).c_str() : m.name.c_str());
  return 0;
}

// plan()'s answer, kept until something it came from changes.
struct Kept {
  std::string key;
  Plan plan;
} g_kept;

}  // namespace

bool present() { return usbdev::serialAttached(); }
uint32_t generation() { return usbdev::serialGeneration(); }

Info info() {
  Info i;
  const auto d = usbdev::serialDevice();
  if (!d.vid) return i;
  i.adapter = d.usb_jtag ? "USB-Serial/JTAG" : d.bridge;
  i.product = d.product;
  char b[16];
  snprintf(b, sizeof(b), "%04x:%04x", d.vid, d.pid);
  i.usb_id = b;
  i.direct = d.espressif;
  if (g_probed && g_gen == usbdev::serialGeneration()) {
    i.probed = true;
    i.chip = g_chip;
    i.mac = g_mac;
  }
  return i;
}

void tick() {
  // A chip that resets over its own USB port comes back as a new attach while a job runs: only an unplug
  // with nothing going on forgets it.
  if (g_probed && !runner::busy() && !usbdev::serialAttached()) {
    g_probed = false;
    g_chip.clear();
    g_mac.clear();
  }
}

Plan plan(const std::string &path) {
  uint32_t size = 0;
  struct stat st;
  const bool there = stat(path.c_str(), &st) == 0;
  char key[64];
  const std::string chip = g_probed ? g_chip : "";
  snprintf(key, sizeof(key), "|%ld|%ld|", there ? (long)st.st_size : -1L, there ? (long)st.st_mtime : 0L);
  const std::string k = path + key + settings::get().esp.offset + "|" + chip;
  if (k == g_kept.key) return g_kept.plan;
  Plan p;
  g_kept.key = k;
  p.package = endsWith(path, ".json");
  p.title = app::baseName(path);
  if (!there || !fileSize(path, &size)) {
    p.why = "missing from the card";
    return g_kept.plan = p;
  }
  Manifest m;
  std::string dir, kind;
  if (!loadManifest(path, &m, &dir, &p.why, &p.auto_offset, &kind)) {
    if (!p.package) p.what = sizeText(size) + "  |  " + (kind.empty() ? std::string("Not an ESP image") : kind);
    return g_kept.plan = p;
  }
  const ManifestBuild *b = nullptr;
  if (!chip.empty()) {
    const ChipInfo *ci = chipByFamily(chip.c_str());
    if (ci) b = m.buildFor(ci->id);
    if (!b) {
      p.why = "no build for the " + chip + " (it has " + m.families() + ")";
      return g_kept.plan = p;
    }
  } else {
    b = &m.builds[0];
  }
  p.build = b->chipFamily;
  p.ok = true;
  for (const auto &mp : b->parts) {
    Part part;
    part.path = mp.path;
    part.offset = mp.offset;
    if (isUrl(mp.path)) {
      p.ok = false;
      p.why = "its parts are web addresses: put the .bin files beside it on the card";
    } else if (!fileSize(dir + "/" + mp.path, &part.size)) {
      p.ok = false;
      p.why = mp.path + " is missing beside it";
    }
    p.total += part.size;
    p.parts.push_back(part);
  }
  if (p.package) {
    if (!m.name.empty()) p.title = m.name + (m.version.empty() ? "" : " " + m.version);
    p.what = std::to_string(p.parts.size()) + (p.parts.size() == 1 ? " part, " : " parts, ") + sizeText(p.total) +
             "  |  " + m.families();
  } else {
    p.what = sizeText(p.total) + "  |  " + (kind.empty() ? std::string("Not an ESP image") : kind);
  }
  return g_kept.plan = p;
}

std::string sizeText(uint32_t n) {
  char b[24];
  if (n < 1024) snprintf(b, sizeof(b), "%u bytes", (unsigned)n);
  else if (n < 1024 * 1024) snprintf(b, sizeof(b), "%u KB", (unsigned)((n + 512) / 1024));
  else snprintf(b, sizeof(b), "%.1f MB", n / 1048576.0f);
  return b;
}

std::string partsText(const Plan &p) {
  std::string s;
  for (const auto &part : p.parts) s += (s.empty() ? "" : ", ") + part.path + " @ " + hex(part.offset);
  return s;
}

int jobDetect() {
  std::string why;
  if (!boardThere(&why)) return fail(why);
  Ports ports;
  Ticks clock;
  Screen screen;
  const JobResult r = runProbe(ports, clock, screen, true);
  remember(r);
  if (!r.ok) return fail(r.error);
  runner::note("It is an %s%s%s: OK", r.chip->family, r.hasMac ? ", MAC address " : "", r.hasMac ? g_mac.c_str() : "");
  if (!r.chip->supported) runner::note("%s cannot be flashed from here yet", r.chip->family);
  return 0;
}

int jobFlash(const std::string &path) { return run(path, true); }
int jobVerify(const std::string &path) { return run(path, false); }

int jobRestart() {
  std::string why;
  if (!boardThere(&why)) return fail(why);
  runner::setPhase("Restarting it");
  SerialPort &port = usbdev::serialPort();
  // RTS is the reset line (EN) on an adapter's auto-reset circuit, and what the chip's own USB port takes
  // for one; DTR (BOOT) stays released so it starts its firmware, not the bootloader.
  if (!port.setDtrRts(false, true)) return fail("the adapter did not take the reset");
  delay(150);
  port.setDtrRts(false, false);
  runner::note("Reset sent: the board is starting its firmware");
  return 0;
}

}  // namespace esp
}  // namespace burner

#endif
