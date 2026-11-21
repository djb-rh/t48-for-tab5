// The burner's keyboard on P4 Launcher: keys come from the launcher (a USB keyboard, or the clip-on Tab5
// Keyboard with Tabulous5's launcher patch 5) through the Multitool's launcher kit (mtkit), which also types
// keys for the gamepad. src/app/keyboard.cpp reads the clip-on keyboard over I2C itself instead.
#include "../../src/app/keyboard.h"

#include <Tab5Multitool.h>

#include "mtkit.h"

namespace burner {
namespace keyboard {
namespace {

constexpr int kQueue = 32;
Key g_queue[kQueue];
int g_head = 0, g_tail = 0;
uint32_t g_keys = 0;
bool g_pretend_absent = false;

void push(const Key &k) {
  g_keys++;
  const int next = (g_head + 1) % kQueue;
  if (next == g_tail) return;
  g_queue[g_head] = k;
  g_head = next;
}

char usageToChar(uint8_t code, bool shift) {
  if (code >= 0x04 && code <= 0x1D) {
    const char c = (char)('a' + (code - 0x04));
    return shift ? (char)(c - 32) : c;
  }
  if (code >= 0x1E && code <= 0x27) {
    static const char plain[] = "1234567890", shifted[] = "!@#$%^&*()";
    return shift ? shifted[code - 0x1E] : plain[code - 0x1E];
  }
  struct Pair {
    uint8_t code;
    char plain, shifted;
  };
  static const Pair kPairs[] = {
      {0x2C, ' ', ' '}, {0x2D, '-', '_'},  {0x2E, '=', '+'}, {0x2F, '[', '{'}, {0x30, ']', '}'}, {0x31, '\\', '|'},
      {0x33, ';', ':'}, {0x34, '\'', '"'}, {0x35, '`', '~'}, {0x36, ',', '<'}, {0x37, '.', '>'}, {0x38, '/', '?'},
      {0x54, '/', '/'}, {0x55, '*', '*'},  {0x56, '-', '-'}, {0x57, '+', '+'}, {0x63, '.', '.'},   // keypad
  };
  for (const Pair &p : kPairs)
    if (p.code == code) return shift ? p.shifted : p.plain;
  if (code >= 0x59 && code <= 0x62) return "1234567890"[code - 0x59];   // keypad digits
  return 0;
}

Special usageToSpecial(uint8_t code) {
  switch (code) {
    case 0x28: case 0x58: return Special::Enter;
    case 0x2A: return Special::Backspace;
    case 0x29: return Special::Escape;
    case 0x2B: return Special::Tab;
    case 0x4C: return Special::Delete;
    case 0x4F: return Special::Right;
    case 0x50: return Special::Left;
    case 0x51: return Special::Down;
    case 0x52: return Special::Up;
    case 0x4A: return Special::Home;
    case 0x4B: return Special::PageUp;
    case 0x4D: return Special::End;
    case 0x4E: return Special::PageDown;
    default: return Special::None;
  }
}

}  // namespace

void begin() {}

void tick(uint32_t) {
  t5m::KeyEvent e;
  while (mtkit::keyboard().next(&e)) {
    if (!e.down || !e.usage) continue;
    Key k;
    k.ctrl = (e.mods & 0x11) != 0;
    k.alt = (e.mods & 0x44) != 0;
    k.special = usageToSpecial(e.usage);
    if (k.special == Special::None) {
      k.ch = usageToChar(e.usage, (e.mods & 0x22) != 0);
      if (!k.ch) continue;
    }
    push(k);
  }
}

bool present() { return !g_pretend_absent && mtkit::keyboardPresent(); }
void pretendAbsent(bool absent) { g_pretend_absent = absent; }

bool take(Key *out) {
  if (g_head == g_tail) return false;
  *out = g_queue[g_tail];
  g_tail = (g_tail + 1) % kQueue;
  return true;
}

void flush() { g_tail = g_head; }
uint32_t keyCount() { return g_keys; }
void inject(const Key &k) { push(k); }
void dumpLog() {}

}  // namespace keyboard
}  // namespace burner
