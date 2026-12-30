// The one clock of the Sonos core: milliseconds that never go back.
#pragma once

#include <chrono>
#include <cstdint>

#ifndef ESP_PLATFORM
#include <atomic>
#endif

namespace sonos_core {

#ifndef ESP_PLATFORM
// Tests set this to move the time by hand. Not in the firmware.
inline std::atomic<int64_t (*)()> clock_for_test{nullptr};
#endif

inline int64_t now_ms() {
#ifndef ESP_PLATFORM
  if (auto fn = clock_for_test.load())
    return fn();
#endif
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace sonos_core
