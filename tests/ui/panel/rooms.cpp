// What a room can be, other than one that plays a queue, and what happens when
// the household changes while a page is open.
#include "speakers.h"

#include <atomic>
#include <chrono>
#include <cstring>

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/sonos/clock.h"
#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"
#include "test_web.h"

using namespace panel;
using namespace esphome;

namespace {

const char *const TV = "\U000F0502", *const LINE_IN = "\U000F1542", *const OFFLINE = "\U000F05AA";

// The clock of the Sonos part, moved forward by hand.
std::atomic<int64_t> later{0};
int64_t core_clock() {
  using namespace std::chrono;
  // real time: the clock of the controller runs, and the test can move it forward
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + later;
}

void plays(const std::string &uuid, const std::string &uri, const std::string &state) {
  t->net.with(uuid, [&](fake::Speaker &s) {
    s.uri = uri;
    s.state = state;
  });
}

UI_TEST(room_with_tv) {
  plays(O, "x-sonos-htastream:" + O + ":spdif", "PLAYING");
  CHECK(select("Office"));
  CHECK(t->until([] { return t->shown("TV") == 2; }));  // the chip and the title
  CHECK(t->shown("Office") == 2);                        // the name, and under the title
  CHECK(t->shown("Shuffle") == 0 && t->shown(NEXT) == 0 && t->shown("Play a favorite") == 0);
  CHECK(tap("Groups") && see("Playing \u00B7 TV"));
}

UI_TEST(room_with_line_in) {
  plays(O, "x-rincon-stream:" + O, "PLAYING");
  CHECK(select("Office"));
  CHECK(t->until([] { return t->shown("Line-in") == 2; }));
  CHECK(t->shown("Shuffle") == 0 && t->shown(PAUSE) == 1);
  CHECK(tap(PAUSE));
  CHECK(see("Nothing playing"));
  CHECK(t->net.get(O).count("Stop") == 1 && t->net.get(O).state == "STOPPED");
}

UI_TEST(room_offline) {
  sonos_core::clock_for_test = core_clock;
  CHECK(select("Den"));
  t->net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(tap(PAUSE));
  CHECK(t->until([] { return t->shown_part("Did not work: ") == 1; }));
  // A second time with no answer, some seconds later.
  later += 6000;
  CHECK(see("Den is offline"));
  CHECK(see("Offline") && see("Check that it has power and WiFi.") && see(OFFLINE));
  CHECK(t->shown(PAUSE) == 0 && t->shown(PLAY) == 0 && t->shown("15") == 0);
  CHECK(tap("Groups") && see("Group all") && see("Offline"));
  // It has no player buttons and no volume there either.
  CHECK(t->shown(PAUSE) == 0 && t->shown(PLAY) == 0 && t->shown("Volume") == 0);
}

UI_TEST(no_speakers) {
  CHECK(panel::home());
  t->on_main([] { t->sonos()->controller().set_hidden_rooms({K, B, D, O, S}); });
  CHECK(see("Looking for speakers"));
  CHECK(see("Searching") && see("This takes a few seconds."));
  CHECK(t->shown(PAUSE) == 0 && t->shown("30") == 0 && t->shown("Play a favorite") == 0);
  CHECK(tap("Favorites"));
  CHECK(see("No speakers found") && gone("Jazz radio"));
  CHECK(tap("Home") && tap("Groups"));
  CHECK(see("Home") && gone("Kitchen + Bath"));
  // They come back.
  CHECK(tap("Home"));
  t->on_main([] { t->sonos()->controller().set_hidden_rooms({}); });
  CHECK(see("Kitchen + Bath") && see("Second"));
}

UI_TEST(long_names_and_emoji) {
  CHECK(panel::home());
  t->net.with(K, [](fake::Speaker &s) {
    s.queue[1] = {"A song with a title that is much too long for one line of this screen",
                  "And an artist with a name that does not end where the screen ends", "LP", "x-sonos-http:2"};
  });
  t->net.play_track(K, 1);
  t->net.rename(K, "\U0001F373 The Kitchen at the far end of the house");
  t->net.rename(B, "Bath \U0001F6C1 upstairs");
  CHECK(t->until([] { return t->shown_part("The Kitchen at the far") == 1; }));
  CHECK(t->until([] { return t->shown_part("A song with a title") >= 1; }));
  // The emoji is not in the fonts, so it is not on the screen.
  CHECK(t->shown_part("\U0001F373") == 0 && t->shown_part("\U0001F6C1") == 0);
  t->picture("long_names");
}

// A long title is cut in the message, between two letters and not inside one.
UI_TEST(long_favorite_in_the_message) {
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Gr\u00FC\u00DFe aus M\u00FCnchen am\u00FCsiert alle G\u00E4ste", "x-sonosapi-stream:s1",
                                "instantPlay", "", "Radio", ""}});
  CHECK(panel::home() && tap("Favorites"));
  CHECK(t->until([] { return t->shown_part("M\u00FCnchen") == 1; }));
  const auto at = t->find("Radio");
  CHECK(at.size() == 1);
  if (at.size() != 1)
    return;
  t->tap(at[0].x, at[0].y);
  // 24 bytes would end in the middle of the second "u with dots".
  CHECK(see("Playing Gr\u00FC\u00DFe aus M\u00FCnchen am\u2026"));
}

UI_TEST(message_goes_away) {
  CHECK(panel::home() && tap("Favorites") && tap("News radio"));
  CHECK(see("Playing News radio"));
  chip::pass(1000);
  settle();
  CHECK(t->shown("Playing News radio") == 1);
  chip::pass(2000);
  CHECK(gone("Playing News radio"));
}

// A room that joins or leaves while its row is open.
UI_TEST(group_changes_while_open) {
  CHECK(panel::home() && tap("Groups") && see("Remove"));
  t->net.leave(B);
  CHECK(gone("Remove") && see("Volume") && gone("Group volume"));
  t->on_main([] {});
  // The list of rooms to add opens and closes.
  CHECK(tap("Add speakers") && see("Add to Kitchen") && see("Done"));
  CHECK(tap("Done"));
  CHECK(see("Add speakers") && gone("Add to Kitchen"));
  // Another app adds the room again, with the row still open.
  t->net.with(B, [](fake::Speaker &s) { s.coordinator = K; });
  t->net.send_topology(HOUSE);
  CHECK(see("Remove") && see("Group volume") && see("Kitchen + Bath"));
}

// The room that shows is gone: the default room shows in its place.
UI_TEST(selected_room_goes_away) {
  CHECK(select("Office"));
  t->on_main([] { t->sonos()->controller().set_hidden_rooms({O}); });
  CHECK(see("Kitchen + Bath") && gone("Office"));
}

// The room that was picked is written to flash, for the next start.
UI_TEST(selected_room_is_saved) {
  CHECK(select("Office"));
  CHECK(t->until([] {
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    for (const auto &blob : chip::nvs.blobs)
      if (blob.second.size() >= 9 && memcmp(blob.second.data(), "RINCON_O", 9) == 0)
        return true;
    return false;
  }));
}

// Office was picked before the restart.
void office_was_saved() {
  const std::string uuid = O;
  std::vector<uint8_t> saved(48, 0);  // as the UI writes it
  memcpy(saved.data(), uuid.data(), uuid.size());
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  chip::nvs.blobs[fnv1_hash("sonos_ui_last_room")] = saved;
}

void office_was_saved_with_no_default_room() {
  office_was_saved();
  panel_settings::global_panel_settings->change([](auto &v) { v.default_room = ""; });
}

UI_TEST_WITH_START(saved_room_shows_after_a_start, office_was_saved_with_no_default_room) {
  CHECK(see("Office") && see("Nothing playing"));
  settle();
  CHECK(t->shown("Kitchen + Bath") == 0);
}

UI_TEST_WITH_START(default_room_wins_at_a_start, office_was_saved) {
  CHECK(panel::home());
  CHECK(t->shown("Office") == 0);
}

// With no WiFi every picture would fail, so none is asked for.
UI_TEST(favorite_pictures_wait_for_wifi) {
  chip::WebServer web;
  CHECK(panel::home());
  t->on_main([] { chip::online = false; });
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Jazz radio", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", "http://10.0.0.1:1400/cover"}});
  CHECK(tap("Favorites") && see("Jazz radio") && gone("News radio"));
  chip::pass(1000);
  settle();
  CHECK(web.count("/cover") == 0);
  t->on_main([] { chip::online = true; });
  CHECK(t->until([&] { return web.count("/cover") >= 1; }));
}

}  // namespace
