// minipro's USB layer (usb.h) and the burner's usbdev:: on P4 Launcher's USB host interface (USBH, Tabulous5's
// launcher patch 6): src/core/usb_esp.cpp does the same on ESP-IDF's host stack directly.
//
// A watcher thread looks at the bus whenever it changes (USBH's generation), opens the first T48 or One ROM it
// finds and claims its interface, and closes it when it goes. minipro's thread and the One ROM code transfer
// through it; g_lock keeps the watcher from closing the device under a transfer.

#include "../../src/core/usb_esp.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "papp/papp.h"

extern "C" {
#include "../../third_party/minipro/src/usb.h"
}

namespace usbdev {
namespace {

constexpr uint16_t kVid = 0xA466, kPid = 0x0A53;   // TL866II+ / T48 / T56
bool isOneRom(uint16_t v, uint16_t p) {
  return (v == 0x1209 && (p == 0xF540 || p == 0xF542)) || (v == 0x2E8A && p == 0x000F);
}
constexpr uint32_t kTimeoutMs = 5000;         // usb_nix.c MP_USBTIMEOUT
constexpr uint32_t kReadTimeoutMs = 360000;   // usb_nix.c MP_USB_READ_TIMEOUT

const papp_if_usbh_t *U = nullptr;
papp_mutex_t *g_lock = nullptr;
papp_usb_dev_t *g_dev = nullptr;
volatile bool g_claimed = false;
volatile bool g_onerom = false, g_onerom_boot = false;
volatile uint32_t g_onerom_gen = 0;
char g_onerom_serial[48] = "";
uint8_t g_intf = 0;
uint8_t g_pb_out = 0x03, g_pb_in = 0x83;
LogFn g_log = nullptr;
std::string g_trace;
Stats g_stats[4];
uint8_t g_skip = 0;   // an address already found not to be ours

void log(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (g_trace.size() < 16384) g_trace += std::string(buf) + "\n";
  papp_log("%s\n", buf);
  if (g_log) g_log(buf);
}

void lock() { papp_if_thrd()->mutex_lock(g_lock, PAPP_WAIT_FOREVER); }
void unlock() { papp_if_thrd()->mutex_unlock(g_lock); }

int statIndex(uint8_t ep) {
  switch (ep) {
    case 0x01: return 0;
    case 0x81: return 1;
    case 0x02: return 2;
    case 0x82: return 3;
  }
  return -1;
}

// The bulk endpoints of interface `want` (One ROM's picoboot pair; the T48's are fixed).
void readEndpoints(uint8_t want) {
  uint8_t cfg[512];
  const int total = U->config_descriptor(g_dev, cfg, sizeof(cfg));
  bool in = false;
  for (int off = 0; off + 2 <= total && off < (int)sizeof(cfg) && cfg[off]; off += cfg[off]) {
    const uint8_t *p = cfg + off;
    if (p[1] == 4) in = p[2] == want && p[3] == 0;
    else if (p[1] == 5 && in && (p[3] & 3) == 2) (p[2] & 0x80 ? g_pb_in : g_pb_out) = p[2];
  }
}

void closeDevice() {
  if (!g_dev) return;
  const bool was_onerom = g_onerom;
  g_claimed = false;
  g_onerom = false;
  U->close(g_dev);   // releases the interface
  g_dev = nullptr;
  log("usb: %s detached", was_onerom ? "One ROM" : "programmer");
}

void openDevice(const papp_usb_info_t &i) {
  const bool onerom = isOneRom(i.vid, i.pid);
  if (!onerom && (i.vid != kVid || i.pid != kPid)) {
    // Under the launcher a pad or keyboard on the port is ordinary: noted in its log only, once.
    if (g_skip != i.addr) papp_log("usb: %04x:%04x (%s) is not an XGecu programmer or a One ROM\n", i.vid, i.pid, i.product);
    g_skip = i.addr;
    return;
  }
  int err = 0;
  papp_usb_dev_t *d = U->open(i.addr, &err);
  if (!d) {
    log("usb: opening address %u failed (%d)", i.addr, err);
    return;
  }
  g_dev = d;
  // picoboot is interface 1 when there are several (0 in a bare bootloader).
  g_intf = onerom && i.num_interfaces > 1 ? 1 : 0;
  if (onerom) {
    g_onerom_boot = i.pid == 0x000F || i.pid == 0xF540;
    snprintf(g_onerom_serial, sizeof(g_onerom_serial), "%s", i.serial);
    readEndpoints(g_intf);
  }
  if (U->claim(d, g_intf, 0) != 0) {
    log("usb: claiming interface %u failed", g_intf);
    U->close(d);
    g_dev = nullptr;
    return;
  }
  g_onerom = onerom;
  g_claimed = true;
  if (onerom) g_onerom_gen++;
  log("usb: %s attached, %s speed", onerom ? "One ROM" : "programmer", i.speed == 2 ? "high" : "full");
}

int watcher(void *) {
  uint32_t gen = 0;
  bool first = true;
  while (!papp_exit_requested()) {
    const uint32_t now = U->generation();
    if (first || now != gen) {
      first = false;
      gen = now;
      papp_delay_ms(150);   // let a new device finish enumerating
      lock();
      if (g_dev && U->gone(g_dev)) closeDevice();
      if (!g_dev) {
        papp_usb_info_t devs[4];
        const int n = U->list(devs, 4);
        for (int k = 0; k < n && !g_dev; k++) openDevice(devs[k]);
      }
      unlock();
    } else if (g_dev && U->gone(g_dev)) {
      lock();
      closeDevice();
      unlock();
    }
    papp_delay_ms(50);
  }
  return 0;
}

// One bulk transfer, blocking the caller. 0, or -1 on any failure.
int transfer(uint8_t ep, uint8_t *buf, size_t len, int *got, uint32_t timeout_ms) {
  *got = 0;
  lock();
  if (!g_claimed || !g_dev) {
    unlock();
    return -1;
  }
  const int64_t t0 = papp_time_us();
  const int r = U->transfer(g_dev, ep, buf, len, timeout_ms);
  unlock();
  if (r < 0) {
    log("usb: EP %02x %s (%d)", ep, r == PAPP_E_TIMEOUT ? "timed out" : r == PAPP_E_RESET ? "device gone" : "failed", r);
    if (r == PAPP_E_IO) {
      lock();
      if (g_dev) U->clear_halt(g_dev, ep);
      unlock();
    }
    return -1;
  }
  const uint32_t us = (uint32_t)(papp_time_us() - t0);
  const int si = statIndex(ep);
  if (si >= 0) {
    g_stats[si].count++;
    g_stats[si].us += us;
    if (us > g_stats[si].max_us) g_stats[si].max_us = us;
  }
  *got = r;
  return 0;
}

int control(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *data, uint16_t len) {
  lock();
  const int r = g_dev ? U->control(g_dev, type, req, value, index, data, len, kTimeoutMs) : -1;
  unlock();
  return r < 0 ? -1 : 0;
}

// After a stall: the command's status, then picoboot's INTERFACE_RESET and the halts cleared on both ends,
// and the interface claimed again so the host's data toggles start over with the device's.
void picobootRecover() {
  uint8_t st[16] = {};
  if (control(0xC1, 0x42, 0, g_intf, st, 16) == 0)
    log("pb: status token %u code %u cmd %02x busy %u", st[0] | st[1] << 8, st[4], st[8], st[9]);
  lock();
  if (g_dev) {
    U->clear_halt(g_dev, g_pb_out);
    U->clear_halt(g_dev, g_pb_in);
  }
  unlock();
  control(0x41, 0x41, 0, g_intf, nullptr, 0);   // picoboot INTERFACE_RESET
  for (uint8_t ep : {g_pb_out, g_pb_in}) control(0x02, 0x01, 0, ep, nullptr, 0);   // CLEAR_FEATURE(HALT)
  lock();
  if (g_dev && (U->release(g_dev, g_intf) != 0 || U->claim(g_dev, g_intf, 0) != 0))
    log("pb: could not claim the interface again");
  unlock();
}

}  // namespace

void begin(LogFn log_fn) {
  g_log = log_fn;
  U = papp_usbh();
  if (!U) {
    log("usb: this launcher has no USB host interface for apps (Tabulous5's launcher patch 6)");
    return;
  }
  g_lock = papp_if_thrd()->mutex_create(false);
  papp_thread_cfg_t cfg = {};
  cfg.name = "usbwatch";
  cfg.stack_size = 8192;
  cfg.prio = PAPP_PRIO_NORMAL;
  cfg.core = -1;
  papp_if_thrd()->thread_create(&cfg, watcher, nullptr);   // runs until the app ends
}

void powerPort(bool) {}   // the launcher keeps the port powered

bool attached() { return g_claimed && !g_onerom; }
bool oneRomAttached() { return g_claimed && g_onerom; }
bool oneRomBootloader() { return oneRomAttached() && g_onerom_boot; }
uint32_t oneRomGeneration() { return g_onerom_gen; }
std::string oneRomSerial() { return oneRomAttached() ? g_onerom_serial : ""; }

int picoboot(uint8_t cmd_id, const void *args, uint8_t args_len, uint8_t *data, uint32_t len, uint32_t magic) {
  if (!oneRomAttached()) return -1;
  static uint32_t token = 1;
  uint8_t c[32] = {};
  const uint32_t tok = token++;
  memcpy(c, &magic, 4);
  memcpy(c + 4, &tok, 4);
  c[8] = cmd_id;
  c[9] = args_len;
  memcpy(c + 12, &len, 4);
  if (args_len) memcpy(c + 16, args, args_len);
  int got = 0;
  const bool in = cmd_id & 0x80;
  int rc = 0;
  uint8_t z[64];
  int data_got = 0;
  if (transfer(g_pb_out, c, 32, &got, kTimeoutMs)) rc = -2;
  else if (len && transfer(in ? g_pb_in : g_pb_out, data, len, &data_got, kTimeoutMs)) rc = -3;
  else if (transfer(in && len ? g_pb_out : g_pb_in, z, 0, &got, kTimeoutMs)) rc = -4;   // ack
  if (rc == 0 && in && len && data_got != (int)len) log("pb: short read %d/%u", data_got, (unsigned)len);
  if (rc) picobootRecover();
  return rc;
}

std::string trace() { return g_trace; }
void resetStats() { memset(g_stats, 0, sizeof(g_stats)); }
Stats stats(int i) { return g_stats[i]; }

}  // namespace usbdev

// ---- minipro's usb.h --------------------------------------------------------

extern "C" {

void *usb_open(uint8_t verbose) {
  static int cookie;
  for (int i = 0; i < 300 && !usbdev::attached(); i++) papp_delay_ms(10);
  if (!usbdev::attached()) {
    if (verbose) fprintf(stderr, "No programmer found.\n");
    return nullptr;
  }
  return &cookie;
}

int usb_close(void *) { return 0; }   // the device stays open between runs

int minipro_get_devices_count(uint8_t version) {
  return usbdev::attached() && version == 5 /* MP_TL866IIPLUS */ ? 1 : 0;
}

int msg_send(void *, uint8_t *buffer, size_t size) {
  int got = 0;
  if (usbdev::transfer(0x01, buffer, size, &got, usbdev::kTimeoutMs)) return EXIT_FAILURE;
  if (got != (int)size) {
    fprintf(stderr, "IO error: expected %u bytes but %d bytes transferred\n", (unsigned)size, got);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

int msg_recv(void *, uint8_t *buffer, size_t size) {
  int got = 0;
  return usbdev::transfer(0x81, buffer, size, &got, usbdev::kReadTimeoutMs) ? EXIT_FAILURE : EXIT_SUCCESS;
}

int status_recv(void *, uint8_t *, size_t) { return EXIT_FAILURE; }   // EP 83 is a T76 thing

int write_payload2(void *, uint8_t *buffer, size_t length, size_t limit) {
  if (limit && length > limit) {
    fprintf(stderr, "write_payload2: split transfers are not implemented\n");
    return EXIT_FAILURE;
  }
  int got = 0;
  if (usbdev::transfer(0x02, buffer, length, &got, usbdev::kTimeoutMs)) return EXIT_FAILURE;
  if (got != (int)length) {
    fprintf(stderr, "write_payload2: short write %d/%u\n", got, (unsigned)length);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

int read_payload2(void *, uint8_t *buffer, size_t length, size_t limit) {
  if (limit && length >= limit && length != 64) {
    fprintf(stderr, "read_payload2: split transfers are not implemented\n");
    return EXIT_FAILURE;
  }
  int got = 0;
  return usbdev::transfer(0x82, buffer, length, &got, usbdev::kTimeoutMs) ? EXIT_FAILURE : EXIT_SUCCESS;
}

}  // extern "C"
