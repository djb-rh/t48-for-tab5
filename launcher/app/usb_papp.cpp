// minipro's USB layer (usb.h) and the burner's usbdev:: on P4 Launcher's USB host interface (USBH, Tabulous5's
// launcher patch 6): src/core/usb_esp.cpp does the same on ESP-IDF's host stack directly.
//
// A watcher thread looks at the bus whenever it changes (USBH's generation), opens the first T48, One ROM or
// USB serial device it finds and claims its interface, and closes it when it goes. minipro's thread and the
// One ROM code transfer through it; g_lock keeps the watcher from closing the device under a transfer.
//
// A serial device (for the ESP flasher, usb_serial.h) also gets a reader thread: it waits on the bulk IN endpoint
// for ever, a packet at a time, and fills a ring that the port's read() empties. Reading with a timeout
// instead would abandon a transfer each time nothing came, and an abandoned transfer can take a packet with it.

#include "../../src/core/usb_esp.h"
#include "../../src/core/usb_serial.h"
#include "../../src/espflash/usb_bridge.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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
uint32_t g_pb_synced_gen = 0;   // the One ROM attach whose data toggles picoboot() has brought into step
int g_last_err = 0;              // the launcher's result for the last failed transfer
char g_onerom_serial[48] = "";
uint8_t g_intf = 0;
uint8_t g_pb_out = 0x03, g_pb_in = 0x83;
LogFn g_log = nullptr;
std::string g_trace;
Stats g_stats[4];
uint8_t g_skip[8] = {};   // addresses already found not to be ours
int g_skips = 0;

bool skipped(uint8_t addr) {
  for (int i = 0; i < g_skips; i++)
    if (g_skip[i] == addr) return true;
  return false;
}
void skip(uint8_t addr) {
  if (skipped(addr)) return;
  g_skip[g_skips < 8 ? g_skips++ : 7] = addr;
}

// ---- a serial device ----------------------------------------------------------
volatile bool g_serial = false;
volatile uint32_t g_serial_gen = 0;
espflash::UsbDeviceInfo g_ser_dev;
espflash::SerialLayout g_ser;
char g_ser_product[48] = "";
papp_thread_t *g_reader = nullptr;
volatile bool g_reader_stop = false;
papp_mutex_t *g_ring_lock = nullptr;
papp_sem_t *g_ring_data = nullptr;
constexpr size_t kRing = 8192;
uint8_t g_ring[kRing];
size_t g_ring_head = 0, g_ring_len = 0;   // head: the next byte out
uint32_t g_ring_dropped = 0;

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

void ringClear() {
  papp_if_thrd()->mutex_lock(g_ring_lock, PAPP_WAIT_FOREVER);
  g_ring_head = g_ring_len = 0;
  papp_if_thrd()->mutex_unlock(g_ring_lock);
}

void ringPush(const uint8_t *p, size_t n) {
  if (!n) return;
  papp_if_thrd()->mutex_lock(g_ring_lock, PAPP_WAIT_FOREVER);
  for (size_t i = 0; i < n; i++) {
    if (g_ring_len == kRing) {   // nobody is reading (a board chattering at boot): the oldest goes
      g_ring_head = (g_ring_head + 1) % kRing;
      g_ring_len--;
      g_ring_dropped++;
    }
    g_ring[(g_ring_head + g_ring_len) % kRing] = p[i];
    g_ring_len++;
  }
  papp_if_thrd()->mutex_unlock(g_ring_lock);
  papp_if_thrd()->sem_give(g_ring_data);
}

size_t ringPop(uint8_t *out, size_t max) {
  papp_if_thrd()->mutex_lock(g_ring_lock, PAPP_WAIT_FOREVER);
  const size_t n = g_ring_len < max ? g_ring_len : max;
  for (size_t i = 0; i < n; i++) out[i] = g_ring[(g_ring_head + i) % kRing];
  g_ring_head = (g_ring_head + n) % kRing;
  g_ring_len -= n;
  papp_if_thrd()->mutex_unlock(g_ring_lock);
  return n;
}

// The reader: one packet per transfer (a transfer for more would wait for a short packet or a full buffer).
// It ends when the device is closed or unplugged, or the app is leaving; the watcher joins it before it opens
// anything else, so it never reads a device that took this one's place.
int reader(void *arg) {
  papp_usb_dev_t *d = (papp_usb_dev_t *)arg;
  const uint8_t ep = g_ser.bulkIn;
  const size_t mps = g_ser.bulkInMax >= 8 && g_ser.bulkInMax <= 512 ? g_ser.bulkInMax : 64;
  const bool ftdi = g_ser.kind == espflash::BridgeKind::Ftdi;
  static uint8_t buf[512];
  int errors = 0;
  while (!g_reader_stop) {
    const int r = U->transfer(d, ep, buf, mps, 0);
    if (r > 0) {
      errors = 0;
      const size_t n = ftdi ? espflash::ftdiStripStatus(buf, (size_t)r, mps) : (size_t)r;
      ringPush(buf, n);
    } else if (r == PAPP_E_IO && !g_reader_stop && ++errors <= 5) {
      U->clear_halt(d, ep);   // a stall or a bad packet: start the endpoint again
      papp_delay_ms(20);
    } else if (r < 0) {
      break;                  // closed, unplugged, leaving
    }
  }
  papp_if_thrd()->sem_give(g_ring_data);   // wake a read() that is waiting: the port is gone
  return 0;
}

// Runs a list of the bridge's control requests. A CH34x says which version it is in the first one it answers.
bool serialRequests(papp_usb_dev_t *d, const std::vector<espflash::ControlRequest> &reqs) {
  for (const auto &r : reqs) {
    uint8_t data[8];
    memcpy(data, r.data, sizeof(data));
    const int got = U->control(d, r.bmRequestType, r.bRequest, r.wValue, r.wIndex, r.wLength ? data : nullptr, r.wLength, kTimeoutMs);
    if (got < 0) {
      log("usb: serial request %02x failed (%d)", r.bRequest, got);
      return false;
    }
    if (g_ser.kind == espflash::BridgeKind::Ch34x && r.in() && r.bRequest == 0x5F && got >= 1) g_ser.ch34xVersion = data[0];
  }
  return true;
}

// Whether a device might be a serial one: the adapter makers, or a CDC or composite class. (A keyboard or a
// pad is neither, so the launcher's own devices are never opened.)
bool maybeSerial(const papp_usb_info_t &i) {
  return i.vid == espflash::VID_SILABS || i.vid == espflash::VID_WCH || i.vid == espflash::VID_FTDI ||
         i.vid == espflash::VID_ESPRESSIF || i.dev_class == 0x02 || i.dev_class == 0xEF;
}

// d is open: a serial device's interfaces claimed and its bridge set to 115200 8N1 with DTR and RTS released
// (so plugging a board in does not reset it), and the reader started. False: not one, or it would not answer.
bool openSerial(papp_usb_dev_t *d, const papp_usb_info_t &i) {
  static uint8_t cfg[1024];
  const int total = U->config_descriptor(d, cfg, sizeof(cfg));
  if (total <= 0) return false;
  espflash::UsbDeviceInfo dev;
  dev.vid = i.vid;
  dev.pid = i.pid;
  dev.bcdDevice = i.bcd_device;
  dev.deviceClass = i.dev_class;
  espflash::SerialLayout l;
  if (!espflash::parseSerialLayout(dev, cfg, (size_t)total < sizeof(cfg) ? (size_t)total : sizeof(cfg), l)) return false;
  if (U->claim(d, l.dataIface, 0) != 0) {
    log("usb: %04x:%04x: its serial interface is taken", i.vid, i.pid);
    return false;
  }
  if (l.ctrlIface != l.dataIface) U->claim(d, l.ctrlIface, 0);   // CDC's control interface: nothing is read from it
  g_ser_dev = dev;
  g_ser = l;
  snprintf(g_ser_product, sizeof(g_ser_product), "%s", i.product);
  if (!serialRequests(d, espflash::bridgeInitRequests(g_ser)) ||
      !serialRequests(d, espflash::bridgeBaudRequests(g_ser, 115200)) ||
      !serialRequests(d, espflash::bridgeLineRequests(g_ser, false, false))) {
    log("usb: %04x:%04x (%s) would not be set up", i.vid, i.pid, espflash::bridgeName(l.kind));
    return false;
  }
  ringClear();
  g_reader_stop = false;
  papp_thread_cfg_t tc = {};
  tc.name = "usbserial";
  tc.stack_size = 8192;
  tc.prio = PAPP_PRIO_NORMAL;
  tc.core = -1;
  g_reader = papp_if_thrd()->thread_create(&tc, reader, d);
  if (!g_reader) {
    log("usb: no thread for the serial reader");
    return false;
  }
  return true;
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
  const bool was_onerom = g_onerom, was_serial = g_serial;
  g_claimed = false;
  g_onerom = false;
  g_serial = false;
  g_reader_stop = true;
  U->close(g_dev);   // releases the interface, and ends the reader's wait
  if (g_reader) {
    papp_if_thrd()->thread_join(g_reader, 3000, nullptr);
    g_reader = nullptr;
  }
  g_dev = nullptr;
  log("usb: %s detached", was_serial ? "serial device" : was_onerom ? "One ROM" : "programmer");
}

void openDevice(const papp_usb_info_t &i) {
  const bool onerom = isOneRom(i.vid, i.pid);
  const bool t48 = i.vid == kVid && i.pid == kPid;
  if (skipped(i.addr)) return;
  if (!onerom && !t48 && !maybeSerial(i)) {
    // Under the launcher a pad or keyboard on the port is ordinary: noted in its log only, once.
    papp_log("usb: %04x:%04x (%s) is not an XGecu programmer, a One ROM or a serial device\n", i.vid, i.pid, i.product);
    skip(i.addr);
    return;
  }
  int err = 0;
  papp_usb_dev_t *d = U->open(i.addr, &err);
  if (!d) {
    log("usb: opening address %u failed (%d)", i.addr, err);
    return;
  }
  if (!onerom && !t48) {
    if (!openSerial(d, i)) {
      papp_log("usb: %04x:%04x (%s) is not a serial device this app knows\n", i.vid, i.pid, i.product);
      U->close(d);
      skip(i.addr);
      return;
    }
    g_dev = d;
    g_serial = true;
    g_claimed = true;
    g_serial_gen++;
    log("usb: %s attached (%04x:%04x %s)", espflash::bridgeName(g_ser.kind), i.vid, i.pid, i.product);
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
      papp_usb_info_t devs[4];
      const int n = U->list(devs, 4);
      // An address is forgotten once nothing has it, so the next device to get it is looked at afresh.
      for (int s = 0; s < g_skips;) {
        bool there = false;
        for (int k = 0; k < n; k++) there |= devs[k].addr == g_skip[s];
        if (there) s++;
        else g_skip[s] = g_skip[--g_skips];
      }
      for (int k = 0; k < n && !g_dev; k++) openDevice(devs[k]);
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
    g_last_err = r;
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

// After a failed transfer: the command's status, then picoboot's INTERFACE_RESET to start its state machine over.
// Only a stall also needs the halts cleared and the interface claimed again: CLEAR_FEATURE puts the device's
// data toggle back to DATA0, and a new claim does the same for the host's. A timeout must not re-claim. On the
// launcher the One ROM stays enumerated between app sessions while each session's pipes start at DATA0, so an
// IN toggle can start out of step; the host then drops the read's first packet as a repeat and times out one
// packet short, which by then has brought both ends back into step. Re-claiming there undid that and every
// retry failed the same way (seen on a Fire 32 B on launcher 0.43).
void picobootRecover() {
  const bool stalled = g_last_err == PAPP_E_IO;
  uint8_t st[16] = {};
  if (control(0xC1, 0x42, 0, g_intf, st, 16) == 0)
    log("pb: status token %u code %u cmd %02x busy %u", st[0] | st[1] << 8, st[4], st[8], st[9]);
  if (stalled) {
    lock();
    if (g_dev) {
      U->clear_halt(g_dev, g_pb_out);
      U->clear_halt(g_dev, g_pb_in);
    }
    unlock();
  }
  control(0x41, 0x41, 0, g_intf, nullptr, 0);   // picoboot INTERFACE_RESET
  if (!stalled) return;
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
  g_ring_lock = papp_if_thrd()->mutex_create(false);
  g_ring_data = papp_if_thrd()->sem_create(0, 1);
  papp_thread_cfg_t cfg = {};
  cfg.name = "usbwatch";
  cfg.stack_size = 8192;
  cfg.prio = PAPP_PRIO_NORMAL;
  cfg.core = -1;
  papp_if_thrd()->thread_create(&cfg, watcher, nullptr);   // runs until the app ends
}

void powerPort(bool) {}   // the launcher keeps the port powered

bool attached() { return g_claimed && !g_onerom && !g_serial; }
bool oneRomAttached() { return g_claimed && g_onerom; }
bool oneRomBootloader() { return oneRomAttached() && g_onerom_boot; }
uint32_t oneRomGeneration() { return g_onerom_gen; }
std::string oneRomSerial() { return oneRomAttached() ? g_onerom_serial : ""; }

// ---- the serial port (usb_serial.h) ---------------------------------------------

bool serialAttached() { return g_claimed && g_serial; }
uint32_t serialGeneration() { return g_serial_gen; }

SerialDevice serialDevice() {
  SerialDevice s;
  if (!serialAttached()) return s;
  s.vid = g_ser_dev.vid;
  s.pid = g_ser_dev.pid;
  s.product = g_ser_product;
  s.bridge = espflash::bridgeName(g_ser.kind);
  s.espressif = g_ser_dev.vid == espflash::VID_ESPRESSIF;
  s.usb_jtag = s.espressif && g_ser_dev.pid == espflash::PID_USB_JTAG_SERIAL;
  return s;
}

namespace {

class Port : public espflash::SerialPort {
 public:
  bool write(const uint8_t *data, size_t len) override {
    while (len) {
      const size_t n = len > 4096 ? 4096 : len;
      lock();
      const int r = serialAttached() && g_dev ? U->transfer(g_dev, g_ser.bulkOut, (void *)data, n, kTimeoutMs) : -1;
      unlock();
      if (r != (int)n) {
        if (r != -1) log("usb: serial write failed (%d of %u)", r, (unsigned)n);
        return false;
      }
      data += n;
      len -= n;
    }
    return true;
  }

  int read(uint8_t *buf, size_t max, uint32_t timeout_ms) override {
    const int64_t end = papp_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
      const size_t n = ringPop(buf, max);
      if (n) return (int)n;
      if (!serialAttached()) return -1;
      const int64_t left = end - papp_time_us();
      if (left <= 0) return 0;
      papp_if_thrd()->sem_take(g_ring_data, left > 50000 ? 50 : (uint32_t)(left / 1000) + 1);
    }
  }

  void flushInput() override { ringClear(); }

  bool setBaud(uint32_t baud) override {
    if (!baudMatters()) return true;
    const auto reqs = espflash::bridgeBaudRequests(g_ser, baud);
    return !reqs.empty() && requests(reqs);
  }

  bool setDtrRts(bool dtr, bool rts) override { return requests(espflash::bridgeLineRequests(g_ser, dtr, rts)); }

  espflash::ResetStyle resetStyle() const override { return espflash::resetStyleFor(g_ser_dev, g_ser); }

  // An Espressif chip's own USB port has no UART behind it: the baud rate means nothing there.
  bool baudMatters() const override { return g_ser_dev.vid != espflash::VID_ESPRESSIF; }

 private:
  bool requests(const std::vector<espflash::ControlRequest> &reqs) {
    lock();
    const bool ok = serialAttached() && g_dev && serialRequests(g_dev, reqs);
    unlock();
    return ok;
  }
};

Port g_port;

}  // namespace

espflash::SerialPort &serialPort() { return g_port; }

// For tests of the ESP screen with nothing plugged in (the app's esp=fake argument): a CP2102 that is not
// there, so every transfer fails.
void fakeSerialForTests() {
  g_ser_dev = espflash::UsbDeviceInfo();
  g_ser_dev.vid = espflash::VID_SILABS;
  g_ser_dev.pid = 0xEA60;
  g_ser = espflash::SerialLayout();
  g_ser.kind = espflash::BridgeKind::Cp210x;
  snprintf(g_ser_product, sizeof(g_ser_product), "CP2102 USB to UART Bridge Controller");
  g_serial = true;
  g_claimed = true;
  g_serial_gen++;
}

namespace {
int picobootOnce(uint8_t cmd_id, const void *args, uint8_t args_len, uint8_t *data, uint32_t len, uint32_t magic,
                 uint32_t timeout_ms);

// The first command after an attach: one 64-byte read with a short timeout. In step, it just works; out of step,
// the host drops its only packet, which brings the IN toggles into step, and it times out (or a refused read
// stalls, which the stall recovery resets on both ends). Either way the real commands that follow are in step.
void syncToggles() {
  const uint32_t gen = g_onerom_gen;
  if (g_pb_synced_gen == gen) return;
  g_pb_synced_gen = gen;
  uint8_t b[64];
  const uint32_t a[2] = {0x10000000, sizeof(b)};   // the start of flash
  if (picobootOnce(0x84, a, 8, b, sizeof(b), kPicobootMagic, 300)) log("pb: brought the data toggles into step");
}
}  // namespace

int picoboot(uint8_t cmd_id, const void *args, uint8_t args_len, uint8_t *data, uint32_t len, uint32_t magic) {
  if (!oneRomAttached()) return -1;
  syncToggles();
  return picobootOnce(cmd_id, args, args_len, data, len, magic, kTimeoutMs);
}

namespace {
int picobootOnce(uint8_t cmd_id, const void *args, uint8_t args_len, uint8_t *data, uint32_t len, uint32_t magic,
                 uint32_t timeout_ms) {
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
  else if (len && transfer(in ? g_pb_in : g_pb_out, data, len, &data_got, timeout_ms)) rc = -3;
  else if (transfer(in && len ? g_pb_out : g_pb_in, z, 0, &got, kTimeoutMs)) rc = -4;   // ack
  if (rc == 0 && in && len && data_got != (int)len) log("pb: short read %d/%u", data_got, (unsigned)len);
  if (rc) picobootRecover();
  return rc;
}
}  // namespace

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
