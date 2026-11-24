// T48 + One ROM on P4 Launcher: the app's entry. The burner's own code runs unchanged in burner::setup() and
// burner::loop() (launcher/app/burner_launcher.cpp); around each pass, the Multitool's launcher kit (mtkit)
// reads the launcher's keys and gamepad and draws the gamepad's highlight.
//
// Gamepad: the D-pad or stick moves the highlight over the buttons, the on-screen keys and a list's selected
// row; A presses (on a list: opens, as Enter); on a list, Up/Down move its selection. B is Esc, X Enter,
// Y Backspace, L/R Page Up/Down. Select+Start is the launcher's HOME.
//
// For tests, arguments script the app: keys=MS:TEXT,...  types TEXT (\n Enter, \e Esc, \b Backspace,
// \t Tab) MS after the start; taps=MS:X:Y,...  taps there; esp=fake shows the ESP screen with no board.
#include <M5Unified.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "../../src/app/burner.h"
#include "../../src/app/ui.h"
#include "../../src/core/usb_serial.h"
#include "Tab5Multitool.h"
#include "mtkit.h"
#include "papp/papp.h"
#include "web_papp.h"

namespace m5compat {
bool begin();
bool update();
void end();
void repaint();
}  // namespace m5compat

extern "C" {
extern const papp_manifest_t __papp_manifest;
}
PAPP_MANIFEST(.id = "multitool.t48", .name = "T48 + One ROM", .version = PAPP_APP_VERSION, .main_stack = 65536);

namespace {

void targets(std::vector<mtkit::Rect> &out) {
  std::vector<burner::ui::Target> ts;
  burner::ui::targets(&ts);
  for (const auto &t : ts) {
    mtkit::Rect r;
    r.x = t.x;
    r.y = t.y;
    r.w = t.w;
    r.h = t.h;
    r.list = t.list;
    out.push_back(r);
  }
}

struct Keys {
  uint32_t at;
  char text[48];
};
Keys g_keys[16];
int g_keyN = 0, g_keyNext = 0;
struct Tap {
  uint32_t at;
  int x, y;
};
Tap g_taps[32];
int g_tapN = 0, g_tapNext = 0;
uint32_t g_t0 = 0;

void loadKeys(const char *s) {
  while (*s && g_keyN < 16) {
    unsigned at = 0;
    int used = 0;
    if (sscanf(s, "%u:%n", &at, &used) < 1 || !used) break;
    s += used;
    char *o = g_keys[g_keyN].text;
    int n = 0;
    while (*s && *s != ',' && n < 47) {
      char c = *s++;
      if (c == '\\' && *s) {
        const char e = *s++;
        c = e == 'n' ? '\n' : e == 'b' ? 8 : e == 'e' ? 27 : e == 't' ? '\t' : e;
      }
      o[n++] = c;
    }
    o[n] = 0;
    g_keys[g_keyN++].at = at;
    if (*s == ',') s++;
  }
}

void loadTaps(const char *s) {
  while (*s && g_tapN < 32) {
    unsigned at = 0;
    int x = 0, y = 0, used = 0;
    if (sscanf(s, "%u:%d:%d%n", &at, &x, &y, &used) < 3) break;
    g_taps[g_tapN++] = {at, x, y};
    s += used;
    if (*s == ',') s++;
  }
}

void typeChar(char c) {
  using namespace t5m;
  uint8_t u = 0;
  bool shift = false;
  if (c == '\n') u = key::Enter;
  else if (c == 8) u = key::Backspace;
  else if (c == 27) u = key::Escape;
  else if (c == '\t') u = key::Tab;
  else if (!asciiToUsage(c, &u, &shift)) return;
  mtkit::typeKey(u, shift ? mod::LShift : 0);
}

void playScript(uint32_t now) {
  const uint32_t t = now - g_t0;
  while (g_keyNext < g_keyN && t >= g_keys[g_keyNext].at) {
    for (const char *c = g_keys[g_keyNext].text; *c; c++) typeChar(*c);
    papp_log("T48: typed \"%s\" by itself\n", g_keys[g_keyNext].text);
    g_keyNext++;
  }
  while (g_tapNext < g_tapN && t >= g_taps[g_tapNext].at) {
    burner::ui::injectTap(g_taps[g_tapNext].x, g_taps[g_tapNext].y);
    papp_log("T48: tapped %d,%d by itself\n", g_taps[g_tapNext].x, g_taps[g_tapNext].y);
    g_tapNext++;
  }
}

}  // namespace

int main(int argc, char **argv) {
  bool fake_esp = false;
  for (int i = 1; i < argc; i++) {
    if (!strncmp(argv[i], "keys=", 5)) loadKeys(argv[i] + 5);
    else if (!strncmp(argv[i], "taps=", 5)) loadTaps(argv[i] + 5);
    else if (!strcmp(argv[i], "esp=fake")) fake_esp = true;
  }
  if (!m5compat::begin()) return 1;
  M5.Display.setRotation(3);
  mtkit::Config cfg;
  cfg.targets = targets;
  using namespace t5m;
  cfg.keys = {key::Escape, key::Enter, key::Backspace, key::PageUp, key::PageDown, 0};
  mtkit::begin(cfg);
  burner::setup();
  if (fake_esp) usbdev::fakeSerialForTests();
  g_t0 = millis();
  while (m5compat::update()) {
    const uint32_t now = millis();
    mtkit::beforeApp(now);
    playScript(now);
    burner::loop();
    mtkit::afterApp();
  }
  burner::webserv::end();
  papp_log("T48: back to the launcher\n");
  m5compat::end();
  return 0;
}
