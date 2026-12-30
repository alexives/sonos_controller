// Plain malloc: the test has no PSRAM.
#pragma once
#include <cstddef>
#include <cstdlib>
constexpr int MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_SPIRAM = 4;
inline void *heap_caps_malloc(size_t n, int) { return malloc(n); }
inline void *heap_caps_realloc(void *p, size_t n, int) { return realloc(p, n); }
inline void heap_caps_free(void *p) { free(p); }
inline size_t heap_caps_get_free_size(int) { return 1 << 20; }
inline size_t heap_caps_get_largest_free_block(int) { return 1 << 20; }
