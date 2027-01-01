// The Panel's home screen, without its volume (volume.cpp).
#include <cstdlib>
#include <functional>

#include "esphome/components/lvgl/lvgl_esphome.h"

#include "speakers.h"

using namespace panel;

namespace {

UI_TEST(home) {
  CHECK(panel::home());
  CHECK(see("Playing") && see("9:41 AM"));
  // run.py compares it with panel/home.png.
  t->picture("home");
}

UI_TEST(home_play_and_pause) {
  CHECK(panel::home());
  CHECK(t->shown(PAUSE) == 1 && t->shown(PLAY) == 0);
  CHECK(tap(PAUSE));
  CHECK(see(PLAY) && gone(PAUSE) && see("Paused"));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).state == "PAUSED_PLAYBACK");
  CHECK(tap(PLAY));
  CHECK(see(PAUSE) && gone(PLAY) && see("Playing"));
  CHECK(t->net.get(K).count("Play") == 1 && t->net.get(K).state == "PLAYING");
  // Another room must not take a command.
  CHECK(t->net.get(D).count("Stop") == 0 && t->net.get(D).state == "PLAYING");
}

UI_TEST(home_next_and_previous) {
  CHECK(panel::home());
  CHECK(tap(NEXT));
  CHECK(see("Third") && see("Cat") && gone("Second"));
  // The last song has no next.
  CHECK(gone(NEXT) && t->shown(PREV) == 1);
  CHECK(tap(PREV));
  CHECK(see("Second") && see(NEXT));
  CHECK(tap(PREV));
  CHECK(see("First") && see("Ann") && gone(PREV));
  CHECK(t->net.get(K).count("Next") == 1 && t->net.get(K).count("Previous") == 2 && t->net.get(K).track == 0);
}

UI_TEST(home_play_modes) {
  CHECK(panel::home());
  CHECK(tap("Shuffle"));
  CHECK(t->until([] { return t->net.get(K).play_mode == "SHUFFLE_NOREPEAT"; }));
  CHECK(tap("Shuffle"));
  CHECK(t->until([] { return t->net.get(K).play_mode == "NORMAL"; }));
  CHECK(tap("Crossfade"));
  CHECK(t->until([] { return t->net.get(K).crossfade; }));
  // Off, all, one, off.
  CHECK(tap("Repeat"));
  CHECK(t->until([] { return t->net.get(K).play_mode == "REPEAT_ALL"; }));
  CHECK(t->shown("Repeat") == 1);
  CHECK(tap("Repeat"));
  CHECK(see("Repeat one") && see(REPEAT_ONE));
  CHECK(t->net.get(K).play_mode == "REPEAT_ONE");
  CHECK(tap("Repeat one"));
  CHECK(see("Repeat") && t->net.get(K).play_mode == "NORMAL");
}

// What another app does shows here too.
UI_TEST(home_follows_the_speakers) {
  CHECK(panel::home());
  t->net.play_track(K, 2);
  CHECK(see("Third") && see("Cat"));
  t->net.rename(K, "Cook");
  CHECK(see("Cook + Bath"));
  t->net.leave(B);
  CHECK(see("Cook") && gone("Cook + Bath"));
}

UI_TEST(home_says_when_a_command_fails) {
  CHECK(panel::home());
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "Pause";
  });
  CHECK(tap(PAUSE));
  CHECK(t->until([] { return t->shown_part("Did not work: ") == 1; }));
  CHECK(t->shown(PAUSE) == 1 && t->net.get(K).state == "PLAYING");
}

// Where the message on top of the page is.
bool message(const std::string &start, lv_area_t &at) {
  bool found = false;
  t->on_main([&] {
    lv_obj_update_layout(lv_layer_top());
    std::function<void(lv_obj_t *)> look = [&](lv_obj_t *o) {
      if (lv_obj_check_type(o, &lv_label_class) && lv_obj_is_visible(o) &&
          std::string(lv_label_get_text(o)).rfind(start, 0) == 0) {
        lv_obj_get_coords(lv_obj_get_parent(o), &at);
        found = true;
      }
      for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        look(lv_obj_get_child(o, i));
    };
    look(lv_layer_top());
  });
  return found;
}

void office_has_fixed_volume() {
  t->net.with(O, [](fake::Speaker &s) { s.fixed = true; });
}

// A long room name does not move the start of the message off the screen.
UI_TEST_WITH_START(home_long_message_shows_its_start, office_has_fixed_volume) {
  CHECK(panel::home());
  t->net.rename(O, "The office at the far end of the house, above the garage");
  CHECK(t->until([] {
    const auto s = t->sonos()->controller().snapshot();
    const auto *r = s.room(O);
    return r != nullptr && r->label.size() > 40 && r->fixed_volume;
  }));
  t->on_main([] { t->sonos()->controller().set_room_volume(O, 20); });
  lv_area_t at{};
  CHECK(t->until([&] { return message("Did not work: The office", at); }));
  CHECK(at.x1 >= 8 && at.x2 <= 471);
  CHECK(at.y2 - at.y1 < 60);  // one line
  t->picture("long_message");
}

// A short one is no wider than its text.
UI_TEST(home_short_message) {
  CHECK(panel::home() && panel::tap("Favorites") && panel::tap("News radio"));
  lv_area_t at{};
  CHECK(t->until([&] { return message("Playing News radio", at); }));
  CHECK(at.x2 - at.x1 > 120 && at.x2 - at.x1 < 240);
  CHECK(std::abs((at.x1 + at.x2) / 2 - 240) <= 1);
}

// A stream cannot pause: the button stops it.
UI_TEST(home_stream_stops) {
  CHECK(select("Den"));
  CHECK(see("Playing") && t->shown(NEXT) == 0 && t->shown(PREV) == 0 && t->shown("Shuffle") == 0);
  CHECK(tap(PAUSE));
  CHECK(t->until([] { return t->net.get(D).state == "STOPPED"; }));
  CHECK(t->net.get(D).count("Stop") == 1 && t->net.get(D).count("Pause") == 0);
  CHECK(t->net.get(K).state == "PLAYING");
}

UI_TEST(home_idle_room) {
  CHECK(select("Office"));
  CHECK(see("Nothing playing") && see("Pick a favorite to start") && see("Play a favorite"));
  CHECK(t->shown(PLAY) == 0 && t->shown(PAUSE) == 0);
  t->picture("home_idle");
  CHECK(tap("Play a favorite"));
  CHECK(see("Plays on Office"));
}

}  // namespace
