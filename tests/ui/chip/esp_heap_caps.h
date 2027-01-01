// Plain malloc: the test has no PSRAM. chip.h says how much is free.
#pragma once
#include <cstddef>
#include <cstdlib>
#include "chip.h"
constexpr int MALLOC_CAP_8BIT = 1, MALLOC_CAP_INTERNAL = 2, MALLOC_CAP_DMA = 4, MALLOC_CAP_SPIRAM = 8;
inline bool test_no_room(size_t n) { return chip::no_memory || n > chip::largest_malloc; }
inline void *heap_caps_malloc(size_t n, int) {
  void *p = test_no_room(n) ? nullptr : malloc(n);
  chip::heap_blocks += p != nullptr;
  return p;
}
inline void *heap_caps_realloc(void *p, size_t n, int) {
  void *q = test_no_room(n) ? nullptr : realloc(p, n);
  chip::heap_blocks += p == nullptr && q != nullptr;
  return q;
}
inline void heap_caps_free(void *p) {
  chip::heap_blocks -= p != nullptr;
  free(p);
}
inline size_t heap_caps_get_free_size(int caps) {
  return (caps & MALLOC_CAP_SPIRAM) != 0 ? chip::free_psram : chip::free_heap;
}
inline size_t heap_caps_get_minimum_free_size(int) { return chip::lowest_heap; }
inline size_t heap_caps_get_largest_free_block(int) { return chip::largest_block; }
