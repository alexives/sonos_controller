// The line-in and TV inputs of the speakers, on the Favorites page.
// add_speakers() gives Den a turntable, Kitchen a TV, and Office and Shop (in
// the other system) a line-in with the name from the factory.
#include "speakers.h"

#include <functional>

#include "esphome/components/panel_settings/panel_settings.h"

using namespace panel;

namespace {

const char *const TV_ICON = "\U000F0502", *const LINE_IN_ICON = "\U000F0025";
const std::string LINE_IN = "x-rincon-stream:", TV = "x-sonos-htastream:" + K + ":spdif";

void change(const std::function<void(esphome::panel_settings::Values &)> &fn) {
  t->on_main([&] { esphome::panel_settings::global_panel_settings->change(fn); });
}

// These tiles are on the screen in this order.
bool in_order(const std::vector<std::string> &names) {
  return t->until([&] {
    Point last{-1, -1};
    for (const auto &name : names) {
      const auto at = t->find(name);
      if (at.size() != 1)
        return false;
      // Titles of one row can differ in height, so a row is 100 pixels here.
      const int row = at[0].y / 100, before = last.y / 100;
      if (last.y >= 0 && (row < before || (row == before && at[0].x <= last.x)))
        return false;
      last = at[0];
    }
    return true;
  });
}

UI_TEST(inputs_list) {
  CHECK(home() && tap("Favorites") && see("Turntable"));
  CHECK(in_order({"Jazz radio", "Morning mix", "News radio", "Turntable", "TV", "Office"}));
  CHECK(t->shown("Line-in \xC2\xB7 Den") == 1 && t->shown("Line-in") == 1 && t->shown("Shop") == 0);
  CHECK(t->shown(LINE_IN_ICON) == 2 && t->shown(TV_ICON) == 1);
  t->picture("inputs");
}

// The group plays it with no change of the rooms in it, and its queue stays.
UI_TEST(inputs_play_line_in) {
  CHECK(home() && tap("Favorites") && tap("Turntable"));
  CHECK(see("Playing Turntable"));
  CHECK(t->until([] { return t->net.get(K).uri == LINE_IN + D && t->net.get(K).state == "PLAYING"; }));
  CHECK(see("Groups") && see("Turntable") && gone("Second"));
  t->picture("inputs_home");
  const auto k = t->net.get(K);
  CHECK(k.queue.size() == 3 && k.count("RemoveAllTracksFromQueue") == 0);
  CHECK(t->net.get(D).uri == "x-sonosapi-stream:s1" && t->net.get(D).coordinator == D && t->net.get(B).coordinator == K);
  // The mark is in place of "Line-in · Den".
  CHECK(tap("Favorites") && see("Playing") && gone("Line-in \xC2\xB7 Den"));
}

UI_TEST(inputs_play_tv) {
  CHECK(home() && tap("Favorites") && tap("TV"));
  CHECK(t->until([] { return t->net.get(K).uri == TV; }));
  CHECK(see("Groups") && gone("Second"));
}

UI_TEST(inputs_play_refused) {
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "SetAVTransportURI";
  });
  CHECK(home() && tap("Favorites") && tap("Turntable"));
  CHECK(t->until([] { return t->net.get(K).count("SetAVTransportURI") == 1; }));
  // Home shows what the speaker still plays.
  CHECK(see("Groups") && see("Second") && see(PAUSE));
  CHECK(t->net.get(K).uri == "x-rincon-queue:" + K + "#0");
}

// The TV is there only for the group that its soundbar leads.
UI_TEST(inputs_tv_of_its_group) {
  CHECK(select("Den") && tap("Favorites") && see("Plays on Den"));
  CHECK(see("Turntable") && see("Office") && t->shown("TV") == 0);
}

UI_TEST(inputs_order_and_hidden) {
  CHECK(home() && tap("Favorites") && see("Turntable"));
  change([](auto &v) { v.favorite_order = {LINE_IN + D, "x-sonosapi-stream:s1", TV, "x-sonosapi-stream:s3"}; });
  CHECK(in_order({"Turntable", "Jazz radio", "TV", "News radio", "Morning mix", "Office"}));
  change([](auto &v) { v.hidden_favorites = {LINE_IN + D, TV}; });
  CHECK(in_order({"Jazz radio", "News radio", "Morning mix", "Office"}) && gone("Turntable") && gone("TV"));
  change([](auto &v) { v.hidden_favorites.clear(); });
  CHECK(in_order({"Turntable", "Jazz radio", "TV", "News radio"}));
  CHECK(tap("TV") && t->until([] { return t->net.get(K).uri == TV; }));
}

// A new name in the Sonos app shows at once.
UI_TEST(inputs_new_name) {
  CHECK(home() && tap("Favorites") && see("Turntable") && t->quiet());
  t->net.name_input(D, "Tape deck");
  CHECK(see("Tape deck") && gone("Turntable"));
}

// All 32 rooms of a system, 30 of them with a line-in.
UI_TEST(inputs_large_home) {
  CHECK(home());
  // One speaker after the other, which can take longer than until() waits.
  auto all = [] { return t->sonos()->snapshot().inputs_for(K).size() == 31; };
  CHECK(t->until(all) || t->until(all) || t->until(all) || t->until(all));
  CHECK(tap("Favorites") && see("Room 10") && see("Room 37"));
  CHECK(t->shown(LINE_IN_ICON) == 30 && t->shown(TV_ICON) == 1);
  CHECK(t->shown("Jazz radio") == 1);
  CHECK(tap("Home") && see("Groups"));
}

}  // namespace
