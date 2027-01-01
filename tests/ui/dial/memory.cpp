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

bool no_memory(size_t, size_t) { return false; }

sonos_core::GiveUp given_up() { return t->sonos()->controller().given_up(); }

esphome::dial_art::DialArt &art() { return *esphome::dial_art::global_dial_art; }
bool home_off() {
  bool off = false;
  t->on_main([&] { off = art().home_off; });
  return off;
}
size_t favorites_asked() {
  size_t n = 0;
  t->on_main([&] { n = art().favorite_urls.size(); });
  return n;
}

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

// The pictures go first and the rest of the list after them; the room and what
// it plays stay. All comes back without a restart.
UI_TEST(short_of_ram) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  CHECK(t->quiet());
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Morning", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", "/getaa?fav=1"}});
  CHECK(t->until([] { return favorites_asked() == 1; }));
  std::string url;
  CHECK(t->until([&] {
    t->on_main([&] { url = art().home_url; });
    return !url.empty();
  }));
  give_picture(url, 0xF800);
  CHECK(t->until([] { return images().size() == 1 && t->shown(MUSIC_ICON) == 0; }));

  sonos_core::memory_for_test = no_memory;
  t->net.rename(K, "Cookhouse");
  CHECK(t->until([] {
    skipped += 500;
    return given_up() == sonos_core::GiveUp::GROUP_ROOMS;
  }));
  CHECK(see("Cookhouse + 1"));
  CHECK(t->until(home_off) && t->until([] { return favorites_asked() == 0; }));
  CHECK(images().empty() && t->shown(MUSIC_ICON) == 1);
  CHECK(t->shown("First") == 1 && t->shown("Ann") == 1 && t->shown_part("emory") == 0);
  t->turn(1);
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  t->press();
  CHECK(t->until([] { return t->net.get(K).state == "PAUSED_PLAYBACK"; }));
  CHECK(t->shown_part("emory") == 0);

  sonos_core::memory_for_test = nullptr;
  CHECK(t->until([] {
    skipped += 2000;
    return given_up() == sonos_core::GiveUp::NOTHING;
  }));
  CHECK(t->until([] { return !home_off() && images().size() == 1; }));
  CHECK(t->until([] { return favorites_asked() == 1; }));
  CHECK(t->shown("Cookhouse + 1") == 1);
}

// add_speakers() takes the RAM away before the first read.
UI_TEST(short_of_ram_at_start) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(t->until([] {
    skipped += 500;
    return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1;
  }));
  CHECK(t->shown_part("emory") == 0 && t->until(home_off));
  t->turn(1);
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
}

// Only a part of the favorites fits: the number says that there are more.
UI_TEST(favorites_that_do_not_fit) {
  CHECK(home());
  CHECK(t->quiet());
  sonos_core::memory_for_test = [](size_t block, size_t) { return block <= 8 * sizeof(sonos_core::Favorite); };
  std::vector<fake::Favorite> list;
  for (int i = 0; i < 20; i++)
    list.push_back({"FV:2/" + std::to_string(i), "Fav " + std::to_string(i), "x-sonosapi-stream:s" + std::to_string(i)});
  t->net.set_favorites(HOUSE, list);
  CHECK(t->until([] {
    const auto view = t->sonos()->controller().view(K);
    return view.favorites.size() == 8 && view.favorites_more == 12;
  }));
  settle();
  swipe_up();
  CHECK(see("Fav 0"));
  CHECK(see("1 of 9+"));
  sonos_core::memory_for_test = nullptr;
}

// ---- The selection in a list that is short of RAM ----

// The list with two favorites, Den's turntable, Kitchen's TV and Settings.
// add_speakers() gives a test the inputs by its name.
bool open_list() {
  sonos_core::clock_for_test = moved_clock;
  if (!home() || !t->quiet())
    return false;
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Morning", "x-sonosapi-stream:s1"}, {"FV:2/2", "Evening", "x-sonosapi-stream:s2"}});
  const bool all = t->until([] {
    const auto v = t->sonos()->controller().view(K);
    return v.favorites.size() == 2 && v.inputs.size() == 2 && !v.list_short;
  });
  swipe_up();
  return all && see("Morning") && see("1 of 5");
}

// Waits for these numbers of favorites and inputs. `pass`: time passes at each
// look; too much of it, and the controller only renews its subscriptions.
bool has(size_t favorites, size_t inputs, int pass = 2000) {
  return t->until([&] {
    skipped += pass;
    const auto v = t->sonos()->controller().view(K);
    return v.favorites.size() == favorites && v.inputs.size() == inputs;
  });
}

// No RAM for the favorites, and enough for all else.
bool no_favorites(size_t block, size_t) { return block != 8 * sizeof(sonos_core::Favorite); }
// The same for the inputs.
bool no_inputs(size_t block, size_t) { return block != 512; }

// The favorites are away for a moment, and the inputs stay.
UI_TEST(inputs_keep_a_favorite_selected) {
  CHECK(open_list());
  t->turn(1);
  CHECK(see("Evening") && see("2 of 5"));
  sonos_core::memory_for_test = no_favorites;
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Morning", "x-sonosapi-stream:s1"}, {"FV:2/2", "Evening", "x-sonosapi-stream:s2"},
                               {"FV:2/3", "Night", "x-sonosapi-stream:s3"}});
  CHECK(has(0, 2) && gone("Evening"));
  sonos_core::memory_for_test = nullptr;
  CHECK(has(3, 2) && see("Evening") && see("2 of 6"));
  t->press();
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s2"; }));
}

// All of it goes, and the favorites are back before the inputs.
UI_TEST(inputs_stay_selected) {
  CHECK(open_list());
  t->turn(2);
  CHECK(see("Turntable") && see("3 of 5"));
  sonos_core::memory_for_test = no_memory;
  t->net.rename(K, "Cookhouse");
  CHECK(has(0, 0) && gone("Turntable"));
  sonos_core::memory_for_test = no_inputs;
  CHECK(has(2, 0) && see("Morning") && see("1 of 3+"));
  sonos_core::memory_for_test = nullptr;
  skipped += 301000;  // they are asked again after 5 minutes
  CHECK(has(2, 2, 0) && see("Turntable") && see("4 of 5"));  // after the TV of Cookhouse
  t->press();
  CHECK(t->until([] { return t->net.get(K).uri == "x-rincon-stream:RINCON_D"; }));
}

// The controller hears of a picture that loads: that is no reason to give something up.
UI_TEST(picture_loads) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  CHECK(t->quiet());
  art().loads = true;
  settle();
  sonos_core::memory_for_test = no_memory;
  skipped += 301000;  // a full read is due
  // real time: nothing may happen in this time
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  CHECK(given_up() == sonos_core::GiveUp::NOTHING && !home_off());
  art().loads = false;
  CHECK(t->until([] {
    skipped += 500;
    return given_up() >= sonos_core::GiveUp::ALBUM_ART && home_off();
  }));
  sonos_core::memory_for_test = nullptr;
}

}  // namespace
