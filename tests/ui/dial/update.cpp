// The Dial while it installs new firmware (dial_update).
#include "speakers.h"

using namespace dial;

namespace {

UI_TEST(install_shows_how_far_it_is) {
  CHECK(home());
  updating = 0;
  CHECK(see("Updating 0%"));
  updating = 43;
  CHECK(see("Updating 43%"));
  CHECK(see("Keep it plugged in") && t->shown("First") == 0);
  // run.py compares it with dial/updating.png.
  t->picture("updating");
  // It failed: home again.
  updating = -1;
  CHECK(see("First") && t->shown_part("Updating") == 0);
}

// The Sonos task waits for the install, so a command would come much later.
UI_TEST(install_takes_no_input) {
  CHECK(home());
  updating = 10;
  CHECK(see("Updating 10%"));
  bool in_use = true;
  t->on_main([&] {
    in_use = false;
    esphome::dial_art::global_dial_art->in_use = false;
  });
  t->press();
  t->turn(3);
  t->tap(120, 100);
  swipe_up();
  t->on_main([&] { in_use = esphome::dial_art::global_dial_art->in_use; });
  CHECK(!in_use && t->shown("Updating 10%") == 1);
  updating = -1;
  CHECK(see("First") && t->shown("Favorites") == 0);
  // A press after it is the first command that the room gets.
  t->press();
  CHECK(t->until([] { return t->net.get(K).count("Pause") == 1; }));
  CHECK(t->net.get(K).count("SetVolume") == 0 && t->net.get(K).count("Play") == 0);
}

UI_TEST(install_at_night_stays_dim) {
  CHECK(home());
  t->press();
  CHECK(see(PAUSE_ICON));
  t->advance(121000);
  CHECK(t->until([] { return t->shown("9:41") == 1 && brightness() < 0.2f; }));
  updating = 5;
  CHECK(see("Updating 5%"));
  CHECK(brightness() < 0.2f);
}

UI_TEST(install_by_day_is_bright) {
  CHECK(home());
  updating = 5;
  CHECK(see("Updating 5%"));
  CHECK(brightness() == 1.0f);
}

}  // namespace
