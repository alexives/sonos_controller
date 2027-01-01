// Each action of GET /ui.
#include "speakers.h"

#include <chrono>
#include <thread>

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/web_server_base/web_server_base.h"

#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"
#include "pictures.h"
#include "test_web.h"

using namespace panel;
using namespace esphome;

namespace {

web_server_base::TestReply get(const std::string &url) {
  return web_server_base::global_web_server_base->request({.url = url});
}

void ui(const std::string &query) {
  const auto r = get("/ui?" + query);
  CHECK(r.status == 200 && r.body == "ok\n");
}

// The lines of /ui?events since the last call, gathered until `line` is one of
// them.
std::string log;
bool logged(const std::string &line) {
  return t->until([&] {
    log += get("/ui?events=1").body;
    return log.find(line) != std::string::npos;
  });
}

// A finger of /ui on the label, once it stands still: a list can still scroll,
// and a finger on a moving list only stops it.
bool press(const std::string &label) {
  std::vector<Point> at;
  const bool still = t->until([&] {
    const auto before = t->find(label);
    // real time: looks again until the label stands still
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    at = t->find(label);
    return !at.empty() && !before.empty() && at[0].x == before[0].x && at[0].y == before[0].y;
  });
  if (!still)
    return false;
  ui("tap=" + std::to_string(at[0].x) + "," + std::to_string(at[0].y));
  return true;
}

// What a speaker was told: not what it was asked, or to send events.
size_t commands(const std::string &uuid) {
  size_t n = 0;
  for (const auto &call : t->net.get(uuid).calls)
    n += call.rfind("Get", 0) != 0 && call.rfind("List", 0) != 0 && call.rfind("Browse", 0) != 0 &&
         call.find("SUBSCRIBE") == std::string::npos && call != "description";
  return n;
}

// The handler comes with the first pass of the UI.
bool ready() { return panel::home(); }

UI_TEST(ui_pages) {
  CHECK(ready());
  ui("page=2");
  CHECK(see("Jazz radio"));
  ui("page=3");
  CHECK(see("The code signs you in, so you do not need the password."));
  ui("page=1");
  CHECK(see("Office") && see("Kitchen + Bath"));
  ui("page=0");
  CHECK(see("Favorites") && see("Groups") && gone("Office"));
  // The setup page leaves again at once while the panel has its WiFi.
  t->on_main([] { wifi::global_wifi_component->connected = false; });
  ui("page=4");
  CHECK(see("Set up this panel"));
}

// Values that mean nothing: the screen and the speakers stay as they are.
UI_TEST(ui_bad_values) {
  CHECK(ready());
  // Only a GET is for /ui.
  CHECK(web_server_base::global_web_server_base->request({.method = "POST", .url = "/ui"}).status == 0);
  for (const char *q : {"row=99", "row=-1", "tap=here", "tap=5", "drag=1,2,3", "room=Attic", "saver=1", "nothing=1"})
    ui(q);
  settle();
  CHECK(t->shown("Kitchen + Bath") == 1 && t->shown(PAUSE) == 1 && commands(K) == 0);
  ui("page=1");
  CHECK(see("Office"));
  ui("row=99");
  settle();
  CHECK(t->shown("Group all") == 0 && t->shown("Office") == 1);
}

UI_TEST(ui_rows) {
  CHECK(ready());
  ui("page=1");
  CHECK(see("Office"));
  ui("row=2");  // Den, Kitchen + Bath, Office
  CHECK(see("Add speakers"));
  ui("add=1");
  CHECK(see("Add to Office") && see("Done"));
  ui("add=1");
  CHECK(gone("Add to Office"));
  CHECK(logged("event row 2\n") && logged("event add_toggle 0\n"));
}

UI_TEST(ui_room) {
  CHECK(ready());
  ui("room=Office");
  CHECK(see("Office") && see("Nothing playing"));
}

UI_TEST(ui_toast) {
  CHECK(ready());
  ui("toast=Hello+there");
  CHECK(see("Hello there"));
}

UI_TEST(ui_alarm_preview) {
  CHECK(ready());
  ui("alarm=1");
  CHECK(see("Snooze") && see("7:00") && see("AM") && see("Kitchen + Bath"));
  ui("alarm=0");
  CHECK(gone("Snooze"));
  CHECK(t->net.get(K).count("Stop") == 0 && t->net.get(K).count("SnoozeAlarm") == 0);
}

// The states that are hard to get from real speakers.
UI_TEST(ui_demo_states) {
  CHECK(ready());
  ui("demo=tv");
  CHECK(t->until([] { return t->shown("TV") == 2; }));
  ui("demo=linein");
  CHECK(see("Turntable") && see("Line-in") && gone("TV"));
  ui("demo=offline");
  CHECK(see("Kitchen is offline") && see("Offline"));
  ui("demo=noart");
  CHECK(t->until([] { return t->shown("Song with no art") >= 1; }));
  CHECK(see("Test artist"));
  ui("demo=artfail");
  CHECK(t->until([] { return t->shown("Song with broken art") >= 1; }));
  CHECK(see(NO_ART));
  ui("demo=");
  CHECK(see("Second") && gone("Song with broken art"));
  CHECK(commands(K) == 0);
}

UI_TEST(ui_demo_group) {
  CHECK(ready());
  ui("demo=group");
  ui("page=1");
  // One more room in the group, on the screen only.
  CHECK(see("Kitchen + 2"));
  CHECK(t->net.get(D).coordinator == D && commands(D) == 0);
}

UI_TEST(ui_tap) {
  CHECK(ready());
  CHECK(press(PAUSE));
  CHECK(see(PLAY) && t->net.get(K).state == "PAUSED_PLAYBACK");
  CHECK(logged("press tap ") && logged("event play 0\n"));
}

// A tap goes to what is on top, as a finger does.
UI_TEST(ui_tap_under_the_alarm) {
  CHECK(ready());
  const auto at = t->find(PAUSE);
  CHECK(at.size() == 1);
  if (at.size() != 1)
    return;
  ui("alarm=1");
  CHECK(see("Snooze"));
  ui("tap=" + std::to_string(at[0].x) + "," + std::to_string(at[0].y));
  CHECK(logged("press tap "));
  settle();
  CHECK(log.find("event play") == std::string::npos && t->net.get(K).state == "PLAYING");
}

UI_TEST(ui_drag) {
  CHECK(ready());
  const auto number = t->find("30");
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  // From the knob at 30 % of the track to 60 %.
  const std::string y = std::to_string(number[0].y);
  ui("drag=165," + y + ",270," + y);
  CHECK(logged("event slider_up 0\n"));
  CHECK(t->until([] { return t->net.get(K).volume > 30 && t->net.get(B).volume > 60; }));
  CHECK(log.find("event vol_press 0\n") != std::string::npos && log.find("event vol 0\n") != std::string::npos);
}

// In a dry run every button says what it would send, and sends nothing.
UI_TEST(ui_dry_run) {
  CHECK(ready());
  ui("dry=1");
  const std::pair<const char *, const char *> home_buttons[] = {
      {PAUSE, "pause"}, {NEXT, "next"},         {PREV, "previous"},
      {"Shuffle", "shuffle"}, {"Repeat", "repeat"}, {"Crossfade", "crossfade"}};
  for (const auto &[label, what] : home_buttons) {
    CHECK(press(label));
    CHECK(logged(std::string("would send ") + what + "\n"));
  }
  const auto number = t->find("30");
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  const std::string y = std::to_string(number[0].y);
  ui("drag=165," + y + ",270," + y);
  CHECK(logged("would send begin_group_volume\n") && logged("would send group_volume\n"));

  ui("page=1");
  CHECK(see("Office"));
  ui("row=1");
  CHECK(see("Remove"));
  const std::pair<const char *, const char *> group_buttons[] = {
      {PAUSE, "pause"}, {NEXT, "next"}, {PREV, "previous"}, {"Remove", "leave"}};
  for (const auto &[label, what] : group_buttons) {
    log.clear();
    CHECK(press(label));
    CHECK(logged(std::string("would send ") + what + "\n"));
  }
  const auto group = t->find("Group volume"), bath = t->find("40");
  CHECK(group.size() == 1 && bath.size() == 1);
  if (group.size() != 1 || bath.size() != 1)
    return;
  log.clear();
  ui("drag=223," + std::to_string(group[0].y) + ",300," + std::to_string(group[0].y));
  CHECK(logged("would send begin_group_volume\n") && logged("would send group_volume\n"));
  ui("drag=184," + std::to_string(bath[0].y) + ",280," + std::to_string(bath[0].y));
  CHECK(logged("would send room_volume\n"));
  CHECK(press("Group all"));
  CHECK(logged("would send group_all\n"));
  ui("add=1");
  CHECK(see("Done"));
  // The list is longer than the screen.
  ui("drag=240,700,240,200");
  // The finger takes most of a second, and holds still at first.
  settle();
  settle();
  settle();
  CHECK(press("+ Add"));
  CHECK(logged("would send join\n"));
  ui("page=2");
  CHECK(press("News radio"));
  CHECK(logged("would send play_favorite\n"));

  CHECK(see("Groups"));
  t->net.start_alarm(K, "99");
  CHECK(press("Snooze"));
  CHECK(logged("would send snooze\n"));
  CHECK(press("Stop"));
  CHECK(logged("would send stop_alarm\n"));
  settle();
  CHECK(commands(K) == 0 && commands(B) == 0 && commands(D) == 0 && commands(O) == 0);
  CHECK(t->net.get(K).state == "PLAYING" && t->net.get(K).volume == 20 && t->net.get(B).volume == 40);
}

// A dry run ends by itself, and with dry=0.
UI_TEST(ui_dry_run_ends) {
  CHECK(ready());
  ui("dry=1");
  settle();  // the ten minutes start when the UI takes the request
  chip::pass(590000);
  ui("page=0");
  CHECK(press(PAUSE));
  CHECK(logged("would send pause\n"));
  CHECK(t->net.get(K).state == "PLAYING");
  chip::pass(11000);
  ui("page=0");
  CHECK(press(PAUSE));
  CHECK(t->until([] { return t->net.get(K).state == "PAUSED_PLAYBACK"; }));
  ui("dry=1");
  ui("dry=0");
  CHECK(press(PLAY));
  CHECK(t->until([] { return t->net.get(K).state == "PLAYING"; }));
}

// The screensaver actions, with one test picture in place of an album.
UI_TEST(ui_photo_and_saver) {
  chip::WebServer web;
  web.on("/p.jpg", {.type = "image/jpeg", .body = pictures::jpeg(480, 800, [](int, int) { return 0x3366FF; })});
  CHECK(ready());
  ui("saver=1");
  CHECK(logged("saver off photos=0 shown=0\n"));
  // A photo that does not load: no screensaver.
  ui("photo=http://192.0.2.1/none.jpg");
  ui("saver=1");
  CHECK(logged("saver off photos=1 shown=0\n"));
  ui("photo=http://192.0.2.1/p.jpg");
  CHECK(t->until([&] { return web.count("/p.jpg") == 1; }));
  // The request came; the photo shows a little later.
  CHECK(t->until([] {
    ui("saver=1");
    log += get("/ui?events=1").body;
    return log.find("saver on photos=1 shown=1\n") != std::string::npos;
  }));
  ui("saver=0");
  CHECK(logged("saver off photos=1 shown=1\n"));
  ui("saver=1");
  CHECK(logged("saver on "));
  log.clear();
  ui("photo=");
  ui("saver=1");
  CHECK(logged("saver off photos=0 shown=0\n"));
}

// How long no finger was on the screen.
UI_TEST(ui_idle) {
  CHECK(ready());
  chip::pass(100000);
  const auto r = get("/ui?idle=1");
  unsigned ms = 0;
  CHECK(r.status == 200 && sscanf(r.body.c_str(), "idle %u ms", &ms) == 1 && ms >= 100000);
  ui("tap=5,5");
  CHECK(logged("press tap 5,5\n"));
  CHECK(t->until([] {
    unsigned now = 100000;
    sscanf(get("/ui?idle=1").body.c_str(), "idle %u ms", &now);
    return now < 10000;
  }));
}

// Each line comes once.
UI_TEST(ui_events) {
  CHECK(ready());
  CHECK(logged("boot: no last room\n"));
  CHECK(logged("save last room RINCON_K\n"));
  CHECK(get("/ui?events=1").body.find("boot:") == std::string::npos);
  // The oldest lines go when nobody reads them.
  for (int i = 0; i < 80; i++)
    ui("tap=5," + std::to_string(i));
  CHECK(t->until([] {
    log += get("/ui?events=1").body;
    return log.find("press tap 5,79\n") != std::string::npos;
  }));
}

UI_TEST(ui_secrets) {
  CHECK(ready());
  CHECK(get("/ui?token=1").body == "test");
  CHECK(get("/ui?password=1").body == "test-password");
}

UI_TEST(ui_factory_reset) {
  CHECK(ready());
  // Only with "yes".
  ui("factory_reset=1");
  settle();
  CHECK(chip::nvs_erased == 0 && chip::restarts == 0);
  ui("factory_reset=yes");
  CHECK(t->until([] { return chip::restarts == 1; }));
  CHECK(chip::nvs_erased == 1);
}

}  // namespace
