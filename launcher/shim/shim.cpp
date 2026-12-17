// The burner's shims on the P4 Launcher: see include/. FreeRTOS tasks become launcher threads; a task that
// ends is joined the next time one is made (the launcher wants every thread joined to free its slot).
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/sha256.h>

#include <cstdlib>
#include <cstring>

#include "papp/papp.h"

EspShim ESP;
void EspShim::restart() { papp_exit(0); }

// ---- heap ----

// The caps are passed on: MALLOC_CAP_SPIRAM asks the launcher for PSRAM. Without that, the launcher's default
// puts blocks under 1 KB in internal RAM, and the One ROM library's thousands of small JSON blocks (its global
// allocator asks for SPIRAM) filled internal RAM until the launcher's own allocations failed and it aborted
// (seen on 0.43 parsing a 124 KB releases.json: 7,200 blocks, 1.5 MB). papp_alloc memory goes back with free().
namespace {
uint32_t pappCaps(unsigned caps) {
  if (caps & MALLOC_CAP_SPIRAM) return PAPP_MEM_LARGE;
  if (caps & MALLOC_CAP_INTERNAL) return PAPP_MEM_FAST;
  return PAPP_MEM_ANY;
}
}  // namespace

extern "C" {
void *heap_caps_aligned_alloc(size_t align, size_t n, unsigned caps) {
  return papp_alloc(n ? n : 1, pappCaps(caps), align < sizeof(void *) ? sizeof(void *) : align);
}
void *heap_caps_malloc(size_t n, unsigned caps) { return heap_caps_aligned_alloc(sizeof(void *), n, caps); }
void *heap_caps_calloc(size_t n, size_t m, unsigned caps) {
  if (m && n > SIZE_MAX / m) return nullptr;
  void *p = heap_caps_aligned_alloc(sizeof(void *), n * m, caps);
  if (p) memset(p, 0, n * m);
  return p;
}
void heap_caps_free(void *p) { free(p); }
size_t heap_caps_get_free_size(unsigned) { return 0; }
size_t heap_caps_get_largest_free_block(unsigned) { return 0; }
}

// ---- CRC-32 and SHA-256 ----

extern "C" uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len) {
  static uint32_t table[256];
  if (!table[1]) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
  }
  crc = ~crc;
  while (len--) crc = table[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

namespace {
uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
const uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
void block(uint32_t h[8], const uint8_t *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    const uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
  for (int i = 0; i < 64; i++) {
    const uint32_t t1 = k + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
    const uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
    k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}
}  // namespace

extern "C" int mbedtls_sha256(const unsigned char *in, size_t n, unsigned char out[32], int is224) {
  if (is224) return -1;
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  size_t i = 0;
  for (; i + 64 <= n; i += 64) block(h, in + i);
  uint8_t tail[128] = {};
  const size_t r = n - i;
  memcpy(tail, in + i, r);
  tail[r] = 0x80;
  const size_t tl = r + 9 <= 64 ? 64 : 128;
  const uint64_t bits = (uint64_t)n * 8;
  for (int k = 0; k < 8; k++) tail[tl - 1 - k] = (uint8_t)(bits >> (8 * k));
  block(h, tail);
  if (tl == 128) block(h, tail + 64);
  for (int k = 0; k < 8; k++) {
    out[4 * k] = h[k] >> 24; out[4 * k + 1] = h[k] >> 16; out[4 * k + 2] = h[k] >> 8; out[4 * k + 3] = h[k];
  }
  return 0;
}

// ---- FreeRTOS ----

struct shim_sem {
  papp_mutex_t *m = nullptr;   // a mutex, or
  papp_sem_t *s = nullptr;     // a binary semaphore
};

namespace {
const papp_if_thrd_t *T() { return papp_if_thrd(); }

struct Task {
  TaskFunction_t fn;
  void *arg;
};
constexpr int kTasks = 12;
papp_thread_t *g_threads[kTasks];
volatile bool g_ended[kTasks];

int run(void *p) {
  Task t = *(Task *)p;
  delete (Task *)p;
  t.fn(t.arg);   // a task that returns (FreeRTOS forbids it) ends here too
  return 0;
}

// Threads that have ended, joined, so their slots come free.
void reap() {
  for (int i = 0; i < kTasks; i++)
    if (g_threads[i] && g_ended[i] && T()->thread_join(g_threads[i], 0, nullptr)) {
      g_threads[i] = nullptr;
      g_ended[i] = false;
    }
}

int slotOfSelf() {
  papp_thread_t *me = T()->thread_self();
  for (int i = 0; i < kTasks; i++)
    if (g_threads[i] == me) return i;
  return -1;
}
}  // namespace

extern "C" {
void vTaskDelay(TickType_t ticks) { papp_delay_ms(ticks ? ticks : 1); }

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           unsigned prio, TaskHandle_t *out, int core, uint32_t caps) {
  reap();
  int slot = -1;
  for (int i = 0; i < kTasks && slot < 0; i++)
    if (!g_threads[i]) slot = i;
  if (slot < 0) return pdFALSE;
  papp_thread_cfg_t cfg = {};
  cfg.name = name;
  cfg.stack_size = stack;
  cfg.prio = prio >= 5 ? PAPP_PRIO_HIGH : prio >= 2 ? PAPP_PRIO_NORMAL : PAPP_PRIO_LOW;
  cfg.core = (int8_t)core;
  cfg.flags = (caps & MALLOC_CAP_SPIRAM) ? PAPP_THREAD_STACK_PSRAM : 0;
  g_ended[slot] = false;
  papp_thread_t *t = T()->thread_create(&cfg, run, new Task{fn, arg});
  if (!t) return pdFALSE;
  g_threads[slot] = t;
  if (out) *out = t;
  return pdPASS;
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, unsigned prio,
                                   TaskHandle_t *out, int core) {
  return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, out, core, 0);
}

void vTaskDeleteWithCaps(TaskHandle_t) {
  const int i = slotOfSelf();
  if (i >= 0) g_ended[i] = true;
  T()->thread_exit(0);
}
void vTaskDelete(TaskHandle_t t) { vTaskDeleteWithCaps(t); }

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
  auto *s = new shim_sem;
  s->m = T()->mutex_create(false);
  return s;
}
SemaphoreHandle_t xSemaphoreCreateBinary(void) {
  auto *s = new shim_sem;
  s->s = T()->sem_create(0, 1);
  return s;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks) {
  return s->m ? T()->mutex_lock(s->m, ticks) : T()->sem_take(s->s, ticks);
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
  if (s->m) T()->mutex_unlock(s->m);
  else T()->sem_give(s->s);
  return pdTRUE;
}
void vSemaphoreDelete(SemaphoreHandle_t s) {
  if (s->m) T()->mutex_destroy(s->m);
  if (s->s) T()->sem_destroy(s->s);
  delete s;
}
}
