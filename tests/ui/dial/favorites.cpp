// The Dial's favorites.
#include <atomic>

#include "speakers.h"

#include "esphome/components/sonos/clock.h"

using namespace dial;

namespace {

fake::Favorite radio(const std::string &id, const std::string &title) {
  return {"FV:2/" + id, title, "x-sonosapi-stream:s" + id + "?sid=254", "instantPlay", "", "Radio",
          "/getaa?fav=" + id};
}

// The household gets these favorites; false when the UI did not read them.
bool favorites(const std::vector<fake::Favorite> &list) {
  if (!t->quiet())
    return false;
  t->net.set_favorites(HOUSE, list);
  return t->until([&] {
    size_t n = 0;
    t->on_main([&] { n = esphome::dial_art::global_dial_art->favorite_urls.size(); });
    return n == list.size();
  });
}

// The url of a favorite's picture, as the UI asks for it.
std::string art(size_t i) {
  std::string out;
  t->on_main([&] { out = esphome::dial_art::global_dial_art->favorite_urls.at(i); });
  return out;
}

bool three() { return favorites({radio("1", "Morning"), radio("2", "Evening"), radio("3", "Night")}); }

// The name and the number under the big tile.
bool at(const std::string &name, const std::string &count) {
  return t->until([&] { return t->shown("Favorites") == 1 && t->shown(name) == 1 && t->shown(count) == 1; });
}

UI_TEST(favorites_list_wraps_around) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  t->turn(-1);
  CHECK(at("Morning", "1 of 4"));
  // Settings is one step back from the first.
  t->turn(-1);
  CHECK(at("Settings", "4 of 4"));
  t->turn(1);
  CHECK(at("Morning", "1 of 4"));
  t->turn(6);
  CHECK(at("Night", "3 of 4"));
  t->turn(-7);
  CHECK(at("Settings", "4 of 4"));
  // The ring does not change the volume here.
  settle();
  CHECK(t->net.get(K).volume == 20 && t->net.get(K).count("SetVolume") == 0);
}

UI_TEST(favorites_press_plays) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  t->press();
  CHECK(see("Starting Evening"));
  CHECK(color_of("Starting Evening") == WHITE);
  CHECK(t->shown("Favorites") == 0);
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s2?sid=254" && t->net.get(K).state == "PLAYING"; }));
  // The note goes, and the station shows.
  t->advance(4000);
  CHECK(gone("Starting Evening"));
}

UI_TEST(favorites_tap_plays) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  // Above the big tile: nothing.
  t->tap(120, 30);
  settle();
  CHECK(t->shown("Favorites") == 1);
  t->tap(120, 100);
  CHECK(see("Starting Morning"));
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s1?sid=254"; }));
}

UI_TEST(favorites_go_back) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  // Only a swipe down leaves the list.
  swipe_left();
  swipe_right();
  swipe_up();
  settle();
  CHECK(at("Morning", "1 of 4"));
  CHECK(t->net.get(K).count("Next") == 0 && t->net.get(K).count("Previous") == 0);
  swipe_down();
  CHECK(see("Kitchen + 1"));
  CHECK(t->shown("Favorites") == 0);
  // It opens at the first one again.
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  swipe_down();
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
}

UI_TEST(favorites_closes_by_itself) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->advance(6000);
  settle();
  CHECK(t->shown("Favorites") == 1);
  // Each input starts the 8 s again.
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  t->advance(6000);
  settle();
  CHECK(t->shown("Favorites") == 1);
  t->advance(2100);
  CHECK(see("Kitchen + 1"));
  CHECK(t->shown("Favorites") == 0);
  CHECK(t->net.get(K).count("SetAVTransportURI") == 0);
}

UI_TEST(favorites_art) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  // Without pictures: a tile with an icon for each, and the cog for Settings.
  CHECK(images().empty());
  CHECK(t->shown(MUSIC_ICON) == 2 && t->shown(COG_ICON) == 1);
  const std::string first = art(0), second = art(1);
  give_picture(first, 0xF800);
  give_picture(second, 0x07E0);
  CHECK(t->until([] { return images().size() == 2; }));
  // The one in the middle, and the next one at the right edge.
  for (const auto &[x, src] : images()) {
    CHECK(x == 72 || x == 192);
    CHECK(src == picture_of(x == 72 ? first : second));
  }
  CHECK(t->shown(MUSIC_ICON) == 0 && t->shown(COG_ICON) == 1);
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  CHECK(t->until([] { return images().size() == 2 && t->shown(MUSIC_ICON) == 1; }));
  for (const auto &[x, src] : images()) {
    CHECK(x == 72 || x == -4);
    CHECK(src == picture_of(x == 72 ? second : first));
  }
  // run.py compares it with dial/favorites.png.
  t->picture("favorites");
}

// With one favorite or none, the same item would be on both sides.
UI_TEST(favorites_short_list) {
  CHECK(home());
  CHECK(favorites({radio("1", "Morning")}));
  swipe_up();
  CHECK(at("Morning", "1 of 2"));
  // The big tile, and Settings on the right only.
  CHECK(t->shown(MUSIC_ICON) == 1 && t->shown(COG_ICON) == 1);
  CHECK(t->find(COG_ICON).size() == 1 && t->find(COG_ICON)[0].x > 180);
  t->turn(1);
  CHECK(at("Settings", "2 of 2"));
  CHECK(t->find(MUSIC_ICON).size() == 1 && t->find(MUSIC_ICON)[0].x > 180);
  swipe_down();
  CHECK(see("Kitchen + 1"));
  t->net.set_favorites(HOUSE, {});
  CHECK(t->until([] {
    bool none = false;
    t->on_main([&] { none = esphome::dial_art::global_dial_art->favorite_urls.empty(); });
    return none;
  }));
  swipe_up();
  CHECK(at("Settings", "1 of 1"));
  CHECK(t->shown(MUSIC_ICON) == 0 && t->shown(COG_ICON) == 1);
}

UI_TEST(favorites_change_while_open) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(2);
  CHECK(at("Night", "3 of 4"));
  // The one on the screen goes away: the screen shows what is there now.
  t->net.set_favorites(HOUSE, {radio("1", "Morning"), radio("2", "Evening")});
  CHECK(at("Settings", "3 of 3"));
  CHECK(t->shown("Night") == 0);
  t->net.set_favorites(HOUSE, {});
  CHECK(at("Settings", "1 of 1"));
  t->press();
  CHECK(see("Scan for settings"));
}

// Another app changes the list: a press plays what was on the screen before.
UI_TEST(favorites_change_then_press) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(1);
  CHECK(at("Evening", "2 of 4"));
  t->net.set_favorites(HOUSE, {radio("4", "Noon"), radio("3", "Night"), radio("1", "Morning"), radio("2", "Evening")});
  CHECK(at("Evening", "4 of 5"));
  t->press();
  CHECK(see("Starting Evening"));
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s2?sid=254"; }));
}

// Settings stays too, and one that is gone gives its place to the next one.
UI_TEST(favorites_change_at_settings) {
  CHECK(home());
  CHECK(three());
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  t->turn(-1);
  CHECK(at("Settings", "4 of 4"));
  CHECK(favorites({radio("1", "Morning"), radio("2", "Evening"), radio("3", "Night"), radio("4", "Noon")}));
  CHECK(at("Settings", "5 of 5"));
  t->turn(2);
  CHECK(at("Evening", "2 of 5"));
  CHECK(favorites({radio("1", "Morning"), radio("3", "Night"), radio("4", "Noon")}));
  CHECK(at("Night", "2 of 4"));
  CHECK(favorites({radio("3", "Night"), radio("1", "Morning"), radio("2", "Evening"), radio("4", "Noon")}));
  CHECK(at("Night", "1 of 5"));
  t->turn(-1);
  t->press();
  CHECK(see("Scan for settings"));
}

UI_TEST(favorites_hidden_one) {
  CHECK(home());
  CHECK(three());
  change([](auto &v) { v.hidden_favorites = {"x-sonosapi-stream:s2?sid=254"}; });
  swipe_up();
  CHECK(at("Morning", "1 of 3"));
  t->turn(1);
  CHECK(at("Night", "2 of 3"));
}

std::string uri(int n) { return "x-sonosapi-stream:s" + std::to_string(n) + "?sid=254"; }

// The order of the user: at once in an open list, and each with its picture.
UI_TEST(favorites_order) {
  CHECK(home());
  CHECK(three());
  const std::string morning = art(0), night = art(2);
  give_picture(morning, 0xF800);
  give_picture(night, 0x001F);
  swipe_up();
  CHECK(at("Morning", "1 of 4"));
  change([](auto &v) { v.favorite_order = {uri(3), uri(1), uri(2)}; });
  // The one under the finger stays.
  CHECK(at("Morning", "2 of 4"));
  t->turn(-1);
  CHECK(at("Night", "1 of 4"));
  CHECK(art(0) == night && art(1) == morning);
  CHECK(t->until([] { return images().size() == 2; }));
  for (const auto &[x, src] : images())
    CHECK(src == picture_of(x == 72 ? night : morning));
  t->picture("favorites_order");
  t->turn(2);
  CHECK(at("Evening", "3 of 4"));
  t->press();
  CHECK(t->until([] { return t->net.get(K).uri == uri(2); }));
}

// A new one is the last, and a hidden one has its place again.
UI_TEST(favorites_order_new_and_hidden) {
  CHECK(home());
  CHECK(three());
  change([](auto &v) { v.favorite_order = {uri(3), uri(2), uri(1)}; });
  CHECK(favorites({radio("4", "Noon"), radio("1", "Morning"), radio("2", "Evening"), radio("3", "Night")}));
  change([](auto &v) { v.hidden_favorites = {uri(2)}; });
  swipe_up();
  CHECK(at("Night", "1 of 4"));
  t->turn(1);
  CHECK(at("Morning", "2 of 4"));
  t->turn(1);
  CHECK(at("Noon", "3 of 4"));
  change([](auto &v) { v.hidden_favorites.clear(); });
  CHECK(at("Noon", "4 of 5"));
  t->turn(-2);
  CHECK(at("Evening", "2 of 5"));
}

UI_TEST(favorites_order_of_seventy) {
  CHECK(home());
  std::vector<fake::Favorite> list;
  for (int i = 1; i <= 70; i++)
    list.push_back(radio(std::to_string(i), "Fav " + std::to_string(i)));
  CHECK(favorites(list));
  change([](auto &v) {
    for (int i = 70; i > 0; i--)
      v.favorite_order.push_back(uri(i));
  });
  swipe_up();
  CHECK(at("Fav 70", "1 of 71"));
  t->turn(-2);
  CHECK(at("Fav 1", "70 of 71"));
}

UI_TEST(art_loads_while_in_use) {
  static std::atomic<int64_t> skipped{0};  // of the clock of the controller
  // real time: the clock of the controller runs, and the test can move it forward
  sonos_core::clock_for_test = []() -> int64_t {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + skipped;
  };
  CHECK(home());
  auto in_use = [] {
    bool on = false;
    t->on_main([&] { on = esphome::dial_art::global_dial_art->in_use; });
    return on;
  };
  CHECK(!in_use());
  t->turn(1);
  CHECK(t->until(in_use));
  t->advance(28000);
  settle();
  CHECK(in_use());
  t->advance(2100);
  CHECK(t->until([&] { return !in_use(); }));
  // Nor while a full read has more to ask.
  t->net.options.reply_delay_ms = 50;
  skipped += 300000;
  CHECK(t->until(in_use));
  t->net.options.reply_delay_ms = 0;
  CHECK(t->until([&] { return !in_use(); }));
  // The download of the art can stop the speaker traffic for a moment.
  bool held = false;
  std::function<bool(bool)> hold;
  t->on_main([&] { hold = esphome::dial_art::global_dial_art->hold; });
  CHECK(static_cast<bool>(hold));
  held = hold(true);
  CHECK(held);
  t->net.take_stats();
  t->on_main([] { t->sonos()->controller().pause(K); });
  settle();
  CHECK(t->net.get(K).count("Pause") == 0);
  CHECK(hold(false));
  CHECK(t->until([] { return t->net.get(K).count("Pause") == 1; }));
}

}  // namespace
