// ESP-IDF's heap_caps on the launcher: an app's heap is PSRAM already, so the capabilities are ignored. Real
// functions (not inline), because the One ROM library (Rust) calls heap_caps_aligned_alloc and heap_caps_free.
#pragma once
#include <stddef.h>
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DMA (1 << 3)
#ifdef __cplusplus
extern "C" {
#endif
void *heap_caps_malloc(size_t n, unsigned caps);
void *heap_caps_calloc(size_t n, size_t m, unsigned caps);
void *heap_caps_aligned_alloc(size_t align, size_t n, unsigned caps);
void heap_caps_free(void *p);
size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
#ifdef __cplusplus
}
#endif
