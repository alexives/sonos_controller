// The line-in and TV inputs of the speakers in the Dial's favorites.
// add_speakers() gives Den a turntable, Kitchen a TV, and Office in the other
// system a line-in.
#include "speakers.h"

using namespace dial;

namespace {

const std::string D = "RINCON_D";
const std::string LINE_IN = "x-rincon-stream:" + D, TV = "x-sonos-htastream:" + K + ":spdif";

std::string uri(const std::string &id) { return "x-sonosapi-stream:s" + id; }
fake::Favorite radio(const std::string &id, const std::string &title) { return {"FV:2/" + id, title, uri(id)}; }

// The name and the number under the big tile.
bool at(const std::string &name, const std::string &count) {
  return t->until([&] { return t->shown("Favorites") == 1 && t->shown(name) == 1 && t->shown(count) == 1; });
}

// The list is open, with two favorites and the inputs in it.
bool open(size_t rows = 4) {
  if (!home() || !t->quiet())
    return false;
  t->net.set_favorites(HOUSE, {radio("1", "Morning"), radio("2", "Evening")});
  auto all = [rows] {
    size_t n = 0;
    t->sonos()->controller().read([&n](const sonos_core::State &s) { n = s.favorites.size() + s.inputs_for(K).size(); });
    return n == rows;
  };
  // One speaker after the other: in a large home this can take longer than
  // until() waits.
  if (!t->until(all) && !t->until(all) && !t->until(all) && !t->until(all))
    return false;
  swipe_up();
  return at("Morning", "1 of " + std::to_string(rows + 1));
}

UI_TEST(inputs_list) {
  CHECK(open());
  t->turn(2);
  CHECK(at("Turntable", "3 of 5"));
  CHECK(t->shown(LINE_IN_ICON) == 1 && t->shown(TV_ICON) == 1 && t->shown(MUSIC_ICON) == 1);
  t->picture("inputs");
  t->turn(1);
  CHECK(at("TV", "4 of 5"));
  t->turn(1);
  CHECK(at("Settings", "5 of 5"));
}

UI_TEST(inputs_play_line_in) {
  CHECK(open());
  t->turn(2);
  CHECK(at("Turntable", "3 of 5"));
  t->press();
  CHECK(see("Starting Turntable"));
  CHECK(t->until([] { return t->net.get(K).uri == LINE_IN && t->net.get(K).state == "PLAYING"; }));
  const auto k = t->net.get(K);
  CHECK(k.queue.size() == 1 && k.count("RemoveAllTracksFromQueue") == 0 && t->net.get(D).coordinator == D);
  t->advance(4000);
  CHECK(gone("Starting Turntable") && see("Turntable"));
  t->picture("inputs_home");
}

UI_TEST(inputs_play_tv) {
  CHECK(open());
  t->turn(3);
  CHECK(at("TV", "4 of 5"));
  t->press();
  CHECK(see("Starting TV") && t->until([] { return t->net.get(K).uri == TV; }));
}

UI_TEST(inputs_play_refused) {
  CHECK(open());
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "SetAVTransportURI";
  });
  t->turn(2);
  CHECK(at("Turntable", "3 of 5"));
  t->press();
  CHECK(see("That did not work") && see("First"));
}

UI_TEST(inputs_order_and_hidden) {
  CHECK(open());
  // The one under the finger stays.
  t->turn(2);
  CHECK(at("Turntable", "3 of 5"));
  change([](auto &v) { v.favorite_order = {LINE_IN, uri("2"), TV, uri("1")}; });
  CHECK(at("Turntable", "1 of 5"));
  t->turn(1);
  CHECK(at("Evening", "2 of 5"));
  t->turn(1);
  CHECK(at("TV", "3 of 5"));
  change([](auto &v) { v.favorite_order = {uri("2"), LINE_IN, uri("1"), TV}; });
  CHECK(at("TV", "4 of 5"));
  change([](auto &v) { v.hidden_favorites = {LINE_IN}; });
  CHECK(at("TV", "3 of 4"));
  t->press();
  CHECK(t->until([] { return t->net.get(K).uri == TV; }));
}

UI_TEST(inputs_large_home) {
  CHECK(open(33));
  t->turn(4);
  CHECK(at("Room 10", "5 of 34"));
  t->turn(28);
  CHECK(at("Room 38", "33 of 34"));
}

}  // namespace
