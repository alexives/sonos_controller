// The Dial with many rooms, and with too little RAM for the room list. The
// Dial has no PSRAM, so what its screen reads must not grow with the home.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <new>

#include "esphome/components/sonos/clock.h"
#include "esphome/components/sonos/memory.h"

#include "speakers.h"

using namespace dial;

namespace {

// The largest block that this thread asked for.
thread_local size_t largest_block = 0;

}  // namespace

void *operator new(size_t size) {
  largest_block = std::max(largest_block, size);
  void *p = malloc(size);
  if (p == nullptr)
    abort();
  return p;
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

namespace {

// Moves the clock of the controller; the UI has its own.
std::atomic<int64_t> skipped{0};
int64_t moved_clock() {
  using namespace std::chrono;
  // real time: the clock of the controller runs, and the test can move it forward
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + skipped;
}

std::atomic<bool> asked{false};
bool no_memory(size_t, size_t) {
  asked = true;
  return false;
}

const char *const LOW = "Low on memory";

// ---- Checks ----

UI_TEST(large_home) {
  CHECK(t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1; }));
  CHECK(t->quiet());
  t->on_main([] { largest_block = 0; });
  t->net.play_track(K, 1);
  CHECK(t->until([] { return t->shown("Second") == 1; }));
  size_t block = 0;
  t->on_main([&] { block = largest_block; });
  // A list of the 34 rooms alone has more than 6 KB.
  printf("    largest block on the main loop: %zu bytes\n", block);
  CHECK(block > 0 && block < 4096);
}

// real time: not looked at yet
UI_TEST(low_memory) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("Ann") == 1; }));
  CHECK(t->quiet());
  sonos_core::memory_for_test = no_memory;
  t->net.rename(K, "Cookhouse");
  CHECK(t->until([] { return asked.load(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  // The old name stays, and a short time without RAM says nothing.
  skipped += 25000;
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  CHECK(t->shown("Kitchen + 1") == 1 && t->shown("Ann") == 1 && t->shown(LOW) == 0);
  skipped += 6000;
  CHECK(t->until([] { return t->shown(LOW) == 1; }));
  CHECK(t->shown("Kitchen + 1") == 1 && t->shown("First") == 1 && t->shown("Ann") == 0);
  // run.py compares it with dial/low_memory.png.
  t->picture("low_memory");
  // The room works, and home says it only for some seconds.
  t->turn(1);
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(t->until([] { return t->shown("Ann") == 1 && t->shown(LOW) == 0; }));
  CHECK(t->shown("Kitchen + 1") == 1);
  sonos_core::memory_for_test = nullptr;
  skipped += 60000;
  CHECK(t->until([] { return t->shown("Cookhouse + 1") == 1; }));
  CHECK(t->shown(LOW) == 0);
}

// add_speakers() takes the RAM away before the first read.
UI_TEST(low_memory_at_start) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(t->until([] { return t->shown("Looking for speakers") == 1; }));
  CHECK(t->shown(LOW) == 0);
  // real time: not looked at yet
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  skipped += 31000;
  CHECK(t->until([] { return t->shown(LOW) == 1 && t->shown("Trying again") == 1; }));
  CHECK(t->shown("Looking for speakers") == 0);
  t->picture("low_memory_at_start");
  sonos_core::memory_for_test = nullptr;
  skipped += 60000;
  CHECK(t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1; }));
  CHECK(t->shown(LOW) == 0);
}

}  // namespace
