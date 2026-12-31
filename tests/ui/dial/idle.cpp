// The Dial's clock, when nothing plays and nobody touches it.
#include "speakers.h"

using namespace dial;

namespace {

// Thursday 2026-01-15, 09:41 UTC: the clock of the tests.
constexpr time_t NOW = 1768470060;

bool paused() {
  t->press();
  return see(PAUSE_ICON);
}

bool clock_shows() {
  return t->until([] { return t->shown("9:41") == 1 && t->shown("Thursday, Jan 15") == 1 && t->shown("First") == 0; });
}

UI_TEST(clock_when_nothing_plays) {
  CHECK(home());
  CHECK(paused());
  t->advance(117000);
  settle();
  CHECK(t->shown("First") == 1 && brightness() == 1.0f);
  t->advance(3100);
  CHECK(clock_shows());
  CHECK(brightness() > 0.1f && brightness() < 0.2f);
  // run.py compares it with dial/clock.png.
  t->picture("clock");
  t->set_time(NOW + 60);
  t->advance(1000);
  CHECK(see("9:42"));
  // Sunday, Mar 1, 21:05: the clock has 12 hours.
  t->set_time(1772399100);
  t->advance(1000);
  CHECK(see("9:05"));
  CHECK(see("Sunday, Mar 1"));
}

UI_TEST(no_clock_while_music_plays) {
  CHECK(home());
  t->advance(600000);
  settle();
  CHECK(t->shown("First") == 1 && brightness() == 1.0f);
}

UI_TEST(clock_settings) {
  CHECK(home());
  CHECK(paused());
  change([](auto &v) { v.dim_after_s = 0; });
  t->advance(600000);
  settle();
  CHECK(t->shown("First") == 1);
  change([](auto &v) { v.dim_after_s = 30; });
  CHECK(clock_shows());
}

UI_TEST(no_clock_without_the_time) {
  CHECK(home());
  CHECK(paused());
  t->set_time(0);
  t->advance(600000);
  settle();
  CHECK(t->shown("First") == 1 && brightness() == 1.0f);
  t->set_time(NOW);
  CHECK(clock_shows());
}

UI_TEST(clock_press_and_ring) {
  CHECK(home());
  CHECK(paused());
  t->advance(121000);
  CHECK(clock_shows());
  // A press plays at once.
  t->press();
  CHECK(see("First"));
  CHECK(t->until([] { return t->net.get(K).state == "PLAYING" && brightness() == 1.0f; }));
  CHECK(gone(PAUSE_ICON));
  CHECK(paused());
  t->advance(121000);
  CHECK(clock_shows());
  // The ring changes the volume and shows home.
  t->turn(1);
  CHECK(t->until([] { return t->shown("22") == 2 && t->net.get(K).volume == 22; }));
  CHECK(t->until([] { return brightness() == 1.0f; }));
}

UI_TEST(clock_touch) {
  CHECK(home());
  CHECK(paused());
  t->advance(121000);
  CHECK(clock_shows());
  // A tap only wakes it.
  t->tap(120, 100);
  CHECK(see("First"));
  settle();
  CHECK(t->net.get(K).count("Play") == 0);
  t->advance(121000);
  CHECK(clock_shows());
  swipe_up();
  CHECK(see("Favorites"));
}

}  // namespace
