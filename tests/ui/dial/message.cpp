// The Dial with no room to show: no WiFi, no speakers, a room that is offline.
#include <atomic>

#include "speakers.h"

#include "esphome/components/sonos/clock.h"
#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"

using namespace dial;
using namespace esphome;

namespace {

// The clock of the controller, so that the test can move it.
std::atomic<int64_t> skipped{0};
int64_t moved_clock() {
  using namespace std::chrono;
  // real time: the clock of the controller runs, and the test can move it forward
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + skipped;
}

// The Dial's room no longer answers, until the screen says so.
bool goes_offline(const std::string &message) {
  t->net.with(K, [](fake::Speaker &s) { s.dead = true; });
  for (int i = 0; i < 100 && t->shown(message) == 0; i++) {
    skipped += 5000;
    // real time: not looked at yet
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return see(message);
}

UI_TEST(wifi_lost) {
  CHECK(home());
  chip::online = false;
  // A short loss does not change the screen.
  t->advance(3500);
  settle();
  CHECK(t->shown("No WiFi") == 0 && t->shown("First") == 1);
  t->advance(1600);
  CHECK(see("No WiFi"));
  CHECK(see("Trying again") && t->shown("First") == 0);
  // No favorites without a network.
  swipe_up();
  t->press();
  settle();
  CHECK(t->shown("No WiFi") == 1 && t->shown("Favorites") == 0);
  CHECK(t->net.get(K).count("Pause") == 0);
  chip::online = true;
  CHECK(gone("No WiFi"));
  // Home, not a list that the swipe opened under the message.
  CHECK(t->shown("First") == 1 && t->shown("Favorites") == 0);
}

// add_speakers() takes the network away before the start.
UI_TEST(connecting) {
  CHECK(see("Sonos Dial"));
  CHECK(see("Connecting to the WiFi"));
  t->advance(60000);
  settle();
  CHECK(t->shown("Connecting to the WiFi") == 1);
  chip::online = true;
  CHECK(see("First"));
}

// add_speakers() lets no speaker answer.
UI_TEST(no_speakers) {
  CHECK(see("Looking for speakers"));
  CHECK(see("This takes a few seconds"));
  settle();
  CHECK(t->shown("Looking for speakers") == 1);
  // Settings is still there.
  swipe_up();
  CHECK(see("1 of 1"));
  CHECK(t->shown("Settings") == 1);
  t->press();
  CHECK(see("Scan for settings"));
}

UI_TEST(room_that_is_not_there) {
  CHECK(home());
  change([](auto &v) { v.default_room = "RINCON_Z"; });
  CHECK(see("Looking for speakers"));
  t->turn(1);
  t->press();
  t->tap(120, 100);
  settle();
  CHECK(t->shown("Looking for speakers") == 1);
  CHECK(t->net.get(K).count("Pause") == 0 && t->net.get(K).count("SetVolume") == 0);
}

UI_TEST(room_offline) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  CHECK(t->quiet());
  t->net.rename(K, "The Upstairs Reading Room");
  CHECK(t->until([] { return t->shown_part("The U") == 1; }));
  CHECK(goes_offline("The Upstairs Reading Room is offline"));
  CHECK(t->shown("Trying again") == 1 && t->shown("First") == 0);
  // The second line of the title does not cover the line under it.
  CHECK(t->find("Trying again").size() == 1 && t->find("Trying again")[0].y > 180);
  // run.py compares it with dial/offline.png.
  t->picture("offline");
  t->press();
  t->turn(1);
  settle();
  CHECK(t->shown("Trying again") == 1);
  // Settings, and nothing plays in a room that is away.
  swipe_up();
  CHECK(see("Favorites"));
  swipe_down();
  CHECK(see("Trying again"));
  t->net.with(K, [](fake::Speaker &s) { s.dead = false; });
  for (int i = 0; i < 100 && t->shown("Trying again") != 0; i++) {
    skipped += 5000;
    // real time: not looked at yet
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(t->until([] { return t->shown_part("The U") == 1 && t->shown("Trying again") == 0; }));
}

UI_TEST(favorite_in_a_room_that_is_offline) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  CHECK(t->quiet());
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Morning", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", ""}});
  CHECK(t->quiet());
  CHECK(goes_offline("Kitchen is offline"));
  CHECK(t->find("Trying again")[0].y < 180);
  swipe_up();
  CHECK(see("Morning"));
  // A command would wait while the speaker traffic is held, and go out when
  // the speaker answers again.
  std::function<bool(bool)> hold;
  t->on_main([&] { hold = esphome::dial_art::global_dial_art->hold; });
  CHECK(hold(true));
  t->press();
  CHECK(see("Kitchen is offline"));
  t->net.with(K, [](fake::Speaker &s) { s.dead = false; });
  CHECK(hold(false));
  settle();
  CHECK(t->net.get(K).count("SetAVTransportURI") == 0 && t->shown_part("Starting") == 0);
}

// A name that needs more than two lines does not hide what is wrong.
UI_TEST(room_offline_very_long_name) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  const std::string name = "The upstairs reading room at the far end of the house";
  t->net.rename(K, name);
  CHECK(t->until([&] {
    const auto s = t->sonos()->controller().snapshot();
    return s.room(K) != nullptr && s.room(K)->label == name;
  }));
  CHECK(goes_offline("Offline, trying again"));
  CHECK(t->shown_part("The upstairs reading") == 1 && t->shown("Trying again") == 0);
  t->picture("offline_long_name");
}

}  // namespace
