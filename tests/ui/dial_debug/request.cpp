// GET /ui of a development build.
#include <cstdint>

#include "chip.h"
#include "speakers.h"

#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/components/wifi/wifi_component.h"

using namespace dial;
using esphome::web_server_base::TestReply;

namespace {

TestReply get(const std::string &url) {
  return esphome::web_server_base::global_web_server_base->request({.url = url});
}

// GET /ui?<query>, which the Dial takes on its main loop.
bool ui(const std::string &query) {
  const auto r = get("/ui?" + query);
  return r.status == 200 && r.body == "ok\n";
}

UI_TEST(ui_request) {
  CHECK(home());
  CHECK(ui("turn=1"));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(see("First"));
  CHECK(ui("turn=-2"));
  CHECK(t->until([] { return t->net.get(K).volume == 18; }));
  // Another page, and another method.
  CHECK(get("/uix?turn=1").status == 0);
  CHECK(esphome::web_server_base::global_web_server_base->request({.method = "POST", .url = "/ui"}).status == 0);
}

UI_TEST(ui_input) {
  CHECK(home());
  CHECK(ui("press=1"));
  CHECK(see(PAUSE_ICON));
  CHECK(ui("tap=120,100"));
  CHECK(gone(PAUSE_ICON));
  CHECK(ui("swipe=up"));
  CHECK(see("Favorites"));
  CHECK(ui("swipe=down"));
  CHECK(see("First"));
  CHECK(ui("swipe=left"));
  CHECK(see("Cannot skip here"));
  t->advance(4000);
  CHECK(see("Ann"));
  CHECK(ui("swipe=right"));
  CHECK(see("Cannot skip here"));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).count("Play") == 1);
}

UI_TEST(ui_bad_values) {
  CHECK(home());
  for (const char *q : {"turn=abc", "tap=abc", "tap=5", "swipe=sideways", "swipe=", "max=0", "max=101", "max=300",
                        "max=-1", "max=abc", "demo=nonsense", "nothing=1"}) {
    CHECK(ui(q));
  }
  // The last one, so that all the others are done.
  CHECK(ui("turn=1"));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  settle();
  CHECK(t->shown_part("skip") == 0 && t->shown("First") == 1 && t->shown("Favorites") == 0);
  CHECK(t->net.get(K).count("Next") == 0 && t->net.get(K).count("Pause") == 0);
  uint8_t max = 0;
  t->on_main([&] { max = esphome::panel_settings::global_panel_settings->max_volume(); });
  CHECK(max == 100);
}

UI_TEST(ui_max) {
  CHECK(home());
  CHECK(ui("max=24"));
  CHECK(ui("turn=5"));
  CHECK(t->until([] { return t->shown("24") == 2 && t->net.get(K).volume == 24; }));
  uint8_t max = 0;
  t->on_main([&] { max = esphome::panel_settings::global_panel_settings->max_volume(); });
  CHECK(max == 24);
}

UI_TEST(ui_room) {
  CHECK(home());
  CHECK(ui("room=Bath"));
  CHECK(see("Bath + 1"));
  CHECK(see("40"));
  CHECK(ui("turn=1"));
  CHECK(t->until([] { return t->net.get(B).volume == 42; }));
  CHECK(t->net.get(K).volume == 20);
  // A name that no room has: the Dial's own room again.
  CHECK(ui("room=Attic"));
  CHECK(see("Kitchen + 1"));
}

UI_TEST(ui_dry_run) {
  CHECK(home());
  CHECK(ui("dry=1"));
  CHECK(ui("turn=2"));
  CHECK(t->until([] { return t->shown("24") == 2; }));
  CHECK(ui("press=1"));
  CHECK(ui("swipe=up"));
  CHECK(ui("swipe=down"));
  CHECK(ui("demo=alarm"));
  CHECK(see("Snooze"));
  CHECK(ui("press=1"));
  CHECK(ui("tap=120,193"));
  settle();
  const auto s = t->net.get(K);
  CHECK(s.volume == 20 && s.state == "PLAYING");
  CHECK(s.count("SetVolume") + s.count("Pause") + s.count("SnoozeAlarm") + s.count("Stop") == 0);
  CHECK(ui("demo="));
  CHECK(gone("Snooze"));
  playing([](fake::Speaker &s) { s.queue.push_back({"Second", "Bob", "LP", "x-sonos-http:2"}); });
  CHECK(t->quiet());
  CHECK(ui("swipe=left"));
  settle();
  CHECK(t->net.get(K).count("Next") == 0 && t->shown("First") == 1);
  // It ends by itself after 10 minutes.
  t->advance(590000);
  CHECK(ui("turn=1"));
  CHECK(see("Kitchen + 1"));
  settle();
  CHECK(t->net.get(K).volume == 20);
  t->advance(11000);
  // The number of the dry turns goes first.
  CHECK(t->until([] { return t->shown("22") == 0; }));
  CHECK(ui("turn=1"));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  // Or when it is told.
  CHECK(ui("dry=1"));
  CHECK(ui("dry=0"));
  CHECK(ui("turn=1"));
  CHECK(t->until([] { return t->net.get(K).volume == 24; }));
}

UI_TEST(ui_demo) {
  CHECK(home());
  CHECK(ui("demo=alarm"));
  CHECK(see("7:00"));
  CHECK(see("Kitchen alarm"));
  CHECK(ui("demo=offline"));
  CHECK(see("Kitchen is offline"));
  CHECK(ui("demo=nothing"));
  CHECK(see("Nothing playing"));
  CHECK(see("Swipe up to pick"));
  CHECK(ui("demo=paused"));
  CHECK(see(PAUSE_ICON));
  CHECK(see("First"));
  CHECK(ui("demo=group"));
  CHECK(see("Kitchen + 2"));
  CHECK(ui("demo=idle"));
  CHECK(see("9:41"));
  CHECK(ui("demo=setup"));
  CHECK(see("Scan to set\nup the WiFi"));
  CHECK(ui("demo=noroom"));
  CHECK(see("Scan to choose\nthe room"));
  // The room's state is read as none, not only the screen chosen.
  settle();
  CHECK(t->shown("Scan to choose\nthe room") == 1);
  CHECK(ui("demo="));
  CHECK(see("Kitchen + 1"));
  CHECK(see("First"));
  CHECK(t->net.get(K).state == "PLAYING" && t->net.get(K).volume == 20);
}

// A room alone with a fixed volume, shown as a group: it has no group volume,
// so it gets one to draw.
UI_TEST(ui_demo_group_of_one) {
  CHECK(home());
  t->net.leave(B);
  CHECK(t->until([] { return t->shown_part("Kitchen") == 0; }));
  t->net.with(K, [](fake::Speaker &s) { s.fixed = true; });
  t->net.set_volume(K, 20);
  CHECK(gone("20"));
  CHECK(ui("demo=group"));
  CHECK(see("Kitchen + 2"));
  CHECK(ui("tap=120,30"));
  CHECK(see("All 3 rooms"));
  CHECK(ring(31, MINT));
  CHECK(t->shown("All 3 rooms") == 1);
}

// The clock with no time yet: it draws nothing.
UI_TEST(ui_demo_clock_without_the_time) {
  CHECK(home());
  t->set_time(0);
  CHECK(ui("demo=idle"));
  CHECK(t->until([] { return brightness() < 0.2f && t->shown("First") == 0; }));
  CHECK(t->shown_part(":") == 0);
}

// ---- Screen shots ----

// Rows y to y + 15 of the screen; empty when there are none.
std::vector<uint16_t> shot(const std::string &y) {
  const auto r = get("/ui?shot=" + y);
  std::vector<uint16_t> out;
  if (r.status != 200 || r.type != "application/octet-stream" || r.body.size() != 240 * 16 * 2)
    return out;
  // The high byte comes first.
  for (size_t i = 0; i < r.body.size(); i += 2)
    out.push_back(static_cast<uint8_t>(r.body[i]) << 8 | static_cast<uint8_t>(r.body[i + 1]));
  return out;
}

constexpr uint16_t rgb565(uint32_t c) { return ((c >> 19) << 11) | (((c >> 10) & 0x3F) << 5) | ((c >> 3) & 0x1F); }

UI_TEST(ui_shot) {
  CHECK(home());
  CHECK(ui("demo=alarm"));
  CHECK(see("Snooze"));
  const uint16_t page = rgb565(0x0E1433), stop = rgb565(TRACK);
  // Pixel (x, y) of a strip that starts at row top.
  auto at = [](const std::vector<uint16_t> &px, int x, int y, int top) { return px[(y - top) * 240 + x]; };
  const auto first = shot("0");
  CHECK(!first.empty());
  CHECK(at(first, 0, 0, 0) == page && at(first, 239, 15, 0) == page);
  // The Stop button, at rows 171 to 214 from x 62 to 177.
  const auto button = shot("180");
  CHECK(!button.empty());
  CHECK(at(button, 10, 185, 180) == page && at(button, 75, 185, 180) == stop && at(button, 230, 195, 180) == page);
  // The last strip that fits.
  CHECK(!shot("224").empty());
  // A row with no strip is refused at once, with no wait for the display.
  const int waits = chip::semaphore_waits;
  CHECK(waits > 0);  // the strips above waited for it
  CHECK(get("/ui?shot=225").status == 500 && get("/ui?shot=-1").status == 500);
  CHECK(chip::semaphore_waits == waits);
  CHECK(get("/ui?shot=999").body == "no picture");
}

// The display takes nothing: the request ends with an error, and the next one works.
UI_TEST(ui_shot_with_no_drawing) {
  CHECK(home());
  auto drawing = [](bool on) { t->on_main([&] { lv_display_enable_invalidation(lv_display_get_default(), on); }); };
  CHECK(!shot("0").empty());
  drawing(false);
  CHECK(get("/ui?shot=0").status == 500);
  drawing(true);
  CHECK(!shot("0").empty());
}

}  // namespace
