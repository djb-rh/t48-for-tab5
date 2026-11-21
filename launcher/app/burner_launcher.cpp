// T48 + One ROM as a P4 Launcher app: the burner's start-up and main loop (src/app/burner.cpp is the
// firmware's). The launcher has already mounted the card at /sd, owns Wi-Fi (its own file manager serves the
// card) and the USB port's power, and keeps the battery's charging off, so none of that is done here.
#include <M5Unified.h>

#include <sys/stat.h>

#include <cstdio>
#include <cstring>

#include "../../src/app/app.h"
#include "../../src/app/burner.h"
#include "../../src/app/console.h"
#include "../../src/app/host.h"
#include "../../src/app/keyboard.h"
#include "../../src/app/onerom.h"
#include "../../src/app/parts.h"
#include "../../src/app/runner.h"
#include "../../src/app/ui.h"
#include "../../src/core/usb_esp.h"
#include "papp/papp.h"

namespace burner {

namespace {

bool g_blanked = false;

void usbLog(const char *line) { runner::note("%s", line); }

void splash(const char *msg) {
  auto &d = M5.Display;
  d.fillScreen(ui::kBg);
  ui::text(ui::W / 2, 300, "T48 + One ROM", ui::Font::Big, ui::kText, ui::kBg, 1);
  ui::text(ui::W / 2, 370, msg, ui::Font::Body, ui::kDim, ui::kBg, 1);
}

bool cardThere() {
  struct stat st;
  return stat(BURNER_SD, &st) == 0;
}

std::string wifiText() {
  const papp_if_net_t *net = papp_net();
  if (!net) return "off";
  papp_net_info_t i = {};
  net->info(&i);
  if (i.state == PAPP_NET_CONNECTED) {
    char b[20];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", i.ip[0], i.ip[1], i.ip[2], i.ip[3]);
    return b;
  }
  return i.state == PAPP_NET_CONNECTING ? "joining..." : "off";
}

void updateStatus() {
  auto &s = app::status();
  s.t48 = usbdev::attached();
  s.sd = cardThere();
  s.sd_free = 0;   // the launcher does not say
  s.wifi = wifiText();
  s.battery = -1;
  s.charging = false;
}

void home() { papp_exit(0); }

}  // namespace

void blank(bool) {}
bool blanked() { return g_blanked; }

void setup() {
  setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
  tzset();
  host::Config hc;
  hc.home = home;   // hosted: the Home button and title the firmware shows under its own launcher
  host::set(hc);
  splash("Starting...");
  m5compat::repaint();
  runner::begin();
  usbdev::begin(usbLog);
  if (!cardThere()) {
    runner::note("No SD card: the part library and images live on it");
  } else {
    std::string why;
    if (!parts::load(&why)) runner::note("%s", why.c_str());
  }
  app::begin();
  keyboard::begin();
  for (int i = 0; i < 100 && !usbdev::attached(); i++) papp_delay_ms(10);
  updateStatus();
  app::goMain();
}

void loop() {
  const uint32_t now = millis();
  keyboard::tick(now);
  onerom::tick();
  runner::setChargePaused(true);   // the launcher never charges: a job need not wait for it
  static uint32_t status_ms = 0;
  if (now - status_ms > 1000) {
    status_ms = now;
    updateStatus();
  }
  ui::pump();
}

}  // namespace burner

namespace burner {
namespace app {
// The firmware's Wi-Fi screen (joining, a setup hotspot, the browser file manager) is the launcher's own here:
// its Wi-Fi picker, and its file manager for the card.
void goWifi() {
  papp_ui_wifi();
  m5compat::repaint();
  ui::redraw();
}
}  // namespace app
namespace console {
void poll() {}
}  // namespace console
}  // namespace burner
