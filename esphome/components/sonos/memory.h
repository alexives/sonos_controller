// Whether the RAM has room for a large step. A failed allocation restarts the
// chip, so ask first, and keep the old state when the answer is no.
#pragma once

#include <cstddef>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#else
#include <atomic>
#endif

namespace sonos_core {

#ifndef ESP_PLATFORM
// Tests set this to be short of RAM. Not in the firmware.
inline std::atomic<bool (*)(size_t block, size_t total)> memory_for_test{nullptr};
#endif

// `block`: the largest single block of the step, `total`: all that it needs.
// Some RAM stays free for what the other tasks do at the same time.
inline bool memory_free(size_t block, size_t total) {
#ifdef ESP_PLATFORM
  return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) > block + 1024 &&
         heap_caps_get_free_size(MALLOC_CAP_8BIT) > total + 8192;
#else
  auto fn = memory_for_test.load();
  return fn == nullptr || fn(block, total);
#endif
}

}  // namespace sonos_core
