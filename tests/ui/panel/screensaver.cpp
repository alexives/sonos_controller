// The photos that the Panel shows when nobody touches it. album.cpp has the
// requests for the list of photos.
#include "esphome/components/light/light_state.h"
#include "esphome/components/logger/logger.h"
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/application.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <set>

#include "speakers.h"

#include "chip.h"
#include "icloud.h"
#include "pictures.h"
#include "test_web.h"

using namespace panel;
using namespace esphome;
using chip::WebReply;
using chip::WebRequest;

namespace {

constexpr uint32_t SECOND = 1000, MINUTE = 60 * SECOND, HOUR = 60 * MINUTE;
constexpr int64_t EXPIRED = 410;  // the status of an address that is too old

// ---- The album: each photo has one color, so a test can tell which one shows ----

const std::vector<uint32_t> COLORS{0xC02020, 0x20A040, 0x2040C0, 0xC0A020};

// http, because the test has no TLS for pictures. The tests of the requests
// have the real form of an address.
std::string url(size_t i, const std::string &list = "a") {
  return "http://photos.example.com/" + list + std::to_string(i) + ".jpg";
}

// An album of `n` photos that fill the screen. `list` is a part of their
// addresses: iCloud gives new ones each time.
void serve(chip::WebServer &web, size_t n, const std::string &list = "a", size_t first_color = 0) {
  std::vector<std::string> urls;
  for (size_t i = 0; i < n; i++) {
    urls.push_back(url(i, list));
    web.on(urls.back(), {.type = "image/jpeg", .body = pictures::jpeg(48, 80, COLORS[first_color + i])});
  }
  icloud::serve(web, urls);
}

void set(const std::function<void(panel_settings::Values &)> &fn) {
  t->on_main([&] { panel_settings::global_panel_settings->change(fn); });
}

// ---- What the screen shows ----

struct Photo {
  bool on = false, loaded = false;  // the photos cover the page; there is one to show
  int x = 0, y = 0, w = 0, h = 0;
  int color = -1;  // the number in COLORS
};

int color_number(const lv_image_dsc_t *image) {
  const size_t at = image->header.h / 2 * image->header.stride + image->header.w / 2 * 2;
  const uint16_t c = image->data[at] | image->data[at + 1] << 8;
  const int rgb[3] = {c >> 11 << 3, (c >> 5 & 63) << 2, (c & 31) << 3};
  for (size_t i = 0; i < COLORS.size(); i++) {
    bool same = true;
    for (int part = 0; part < 3; part++)
      same = same && abs(rgb[part] - int(COLORS[i] >> (16 - 8 * part) & 255)) <= 12;
    if (same)
      return i;
  }
  return -1;
}

lv_obj_t *find_image(lv_obj_t *in) {
  if (lv_obj_check_type(in, &lv_image_class))
    return in;
  for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++)
    if (auto *found = find_image(lv_obj_get_child(in, i)))
      return found;
  return nullptr;
}

Photo photo() {
  Photo p;
  t->on_main([&] {
    // The only image over the pages.
    lv_obj_t *image = find_image(lv_layer_top());
    p.on = !lv_obj_has_flag(lv_obj_get_parent(image), LV_OBJ_FLAG_HIDDEN);
    p.loaded = !lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN);
    if (!p.on || !p.loaded)
      return;
    lv_obj_update_layout(image);
    lv_area_t a;
    lv_obj_get_coords(image, &a);
    p.x = a.x1, p.y = a.y1, p.w = lv_area_get_width(&a), p.h = lv_area_get_height(&a);
    p.color = color_number(static_cast<const lv_image_dsc_t *>(lv_image_get_src(image)));
  });
  return p;
}

bool photos_on() { return photo().on; }

float brightness() {
  float b = 0;
  t->on_main([&] { b = App.get_lights()[0]->remote_values.get_brightness(); });
  return b;
}

// ---- Time ----

// The UI ran at least once with the new time when this returns.
void pass(uint32_t ms) {
  chip::pass(ms);
  // The UI looks each 100 ms. The first pass of the main loop can be half over.
  for (int i = 0; i < 2; i++)
    t->on_main([] {});
}

void touch() {
  // Between the widgets of the home page.
  t->tap(3, 400);
  t->on_main([] {});
}

// From home, with the link just set, to the first photo in RAM. The time with
// no touch starts here.
bool album_ready() {
  if (!panel::home())
    return false;
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);  // the album waits 20 s for the WiFi
  // The order is random. After a bad photo the next one comes in 3 s.
  const bool loaded = t->until([] {
    pass(SECOND);
    return photo().loaded;
  });
  touch();
  return loaded && !photos_on();
}

// Waits until the server sent all, and the UI has it.
bool at_rest(chip::WebServer &web) {
  const bool idle = t->until([&] { return web.idle(); });
  for (int i = 0; i < 4; i++)
    t->on_main([] {});
  return idle;
}

bool open_photos(chip::WebServer &web) {
  pass(121 * SECOND);
  return photos_on() && at_rest(web);
}

// ---- When they show ----

UI_TEST(photos_after_the_idle_time) {
  chip::WebServer web;
  serve(web, 2);
  CHECK(album_ready());
  pass(115 * SECOND);
  CHECK(!photos_on());
  touch();  // the time starts again
  pass(115 * SECOND);
  CHECK(!photos_on());
  pass(6 * SECOND);
  CHECK(photos_on() && see("9:41") && see("AM"));
  // They come in place of the dim screen.
  pass(10 * MINUTE);
  CHECK(photos_on() && brightness() == 1.0f);
}

UI_TEST(photos_after_another_time) {
  chip::WebServer web;
  serve(web, 1);
  set([](auto &v) { v.photos_after_s = 600; });
  CHECK(album_ready());
  pass(590 * SECOND);
  CHECK(!photos_on() && brightness() == 1.0f);
  pass(11 * SECOND);
  CHECK(photos_on());
}

UI_TEST(photos_need_a_link) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(panel::home());
  pass(30 * SECOND);
  pass(10 * MINUTE);
  CHECK(!photos_on() && web.count("icloud.com") == 0);
  CHECK(brightness() < 0.5f);
  // A link, but "never".
  set([](auto &v) {
    v.album_link = icloud::LINK;
    v.photos_after_s = 0;
  });
  pass(10 * MINUTE);
  CHECK(!photos_on() && web.count("icloud.com") == 0);
}

UI_TEST(photos_not_on_the_setup_page) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready());
  t->on_main([] {
    wifi::global_wifi_component->connected = false;
    wifi::global_wifi_component->ap_active = true;
  });
  CHECK(see("Sonos Setup"));
  pass(10 * MINUTE);
  CHECK(!photos_on() && t->shown("Sonos Setup") == 1);
}

// ---- What they show ----

UI_TEST(photos_portrait) {
  chip::WebServer web;
  // Light at the bottom: the clock must be easy to read there too.
  icloud::serve(web, {url(0)});
  web.on(url(0), {.type = "image/jpeg", .body = pictures::jpeg(480, 800, [](int bx, int by) -> uint32_t {
                    return (bx / 10 + by / 10) % 2 ? 0xE8E0D0 : 0x88B0D8;
                  })});
  CHECK(album_ready() && open_photos(web));
  const Photo p = photo();
  CHECK(p.x == 0 && p.y == 0 && p.w == 480 && p.h == 800);
  CHECK(see("Kitchen + Bath \u00B7 Second"));
  t->picture("photos_portrait");
}

// The whole photo, with dark bands above and below.
UI_TEST(photos_landscape) {
  chip::WebServer web;
  icloud::serve(web, {url(0)});
  web.on(url(0), {.type = "image/jpeg", .body = pictures::jpeg(640, 480, [](int bx, int by) -> uint32_t {
                    return (bx / 10 + by / 10) % 2 ? 0xE8E0D0 : 0x88B0D8;
                  })});
  CHECK(album_ready() && open_photos(web));
  const Photo p = photo();
  CHECK(p.x == 0 && p.y == 220 && p.w == 480 && p.h == 360);
  t->on_main([] { wifi::global_wifi_component->connected = false; });
  CHECK(see("Offline"));
  t->picture("photos_landscape");
}

UI_TEST(photos_change_each_minute) {
  chip::WebServer web;
  serve(web, 3);
  CHECK(album_ready() && web.count("photos.example.com") == 1);
  CHECK(open_photos(web));
  // The second one at once, then one each minute. Each of the three shows
  // once before one comes again.
  std::vector<int> colors;
  for (int asked = 2; asked <= 7; asked++) {
    CHECK(t->until([&] { return web.count("photos.example.com") == asked; }));
    const std::string last = web.requests().back().url;
    int color = 0;
    while (url(color) != last && color < 3)
      color++;
    CHECK(t->until([&] { return photo().color == color; }));
    colors.push_back(color);
    pass(50 * SECOND);
    CHECK(web.count("photos.example.com") == asked);
    pass(11 * SECOND);
  }
  CHECK(std::set<int>(colors.begin() + 2, colors.begin() + 5).size() == 3 && colors[2] == colors[5]);
  CHECK(photos_on());
}

// Not in the order of the album.
UI_TEST(photos_in_a_random_order) {
  chip::WebServer web;
  std::vector<std::string> urls;
  for (size_t i = 0; i < 40; i++)
    urls.push_back(url(i));
  icloud::serve(web, urls);
  web.on("photos.example.com", {.type = "image/jpeg", .body = pictures::jpeg(48, 80, COLORS[0])});
  CHECK(album_ready() && open_photos(web));
  for (int i = 0; i < 4; i++) {
    pass(61 * SECOND);
    CHECK(at_rest(web));
  }
  std::vector<std::string> asked;
  for (const auto &r : web.requests())
    if (r.url.find("photos.example.com") != std::string::npos)
      asked.push_back(r.url);
  CHECK(asked.size() == 6 && std::set<std::string>(asked.begin(), asked.end()).size() == 6);
  CHECK(!std::equal(asked.begin(), asked.end(), urls.begin()));
}

UI_TEST(photos_only_one) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready() && open_photos(web));
  for (int i = 0; i < 3; i++)
    pass(61 * SECOND);
  // It stays: no need to load it again.
  CHECK(photo().color == 0 && web.count("photos.example.com") == 1);
}

UI_TEST(photos_clock) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready() && open_photos(web) && see("9:41") && see("AM"));
  t->set_time(1768470060 + 60);
  CHECK(see("9:42"));
  t->set_time(1768470060 + 3 * 3600);  // 12:41
  CHECK(see("12:41") && see("PM") && gone("AM"));
  t->set_time(1768470060 + 14 * 3600 + 24 * 60);  // 0:05
  CHECK(see("12:05") && see("AM") && gone("PM"));
}

UI_TEST(photos_say_what_plays) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready() && open_photos(web));
  CHECK(see("Kitchen + Bath \u00B7 Second"));
  t->net.play_track(K, 2);
  CHECK(see("Kitchen + Bath \u00B7 Third") && gone("Kitchen + Bath \u00B7 Second"));
  t->on_main([] { t->sonos()->controller().pause(K); });
  CHECK(t->until([] { return t->shown_part("Kitchen + Bath \u00B7") == 0; }));
  CHECK(t->net.get(K).state == "PAUSED_PLAYBACK" && photos_on());
}

UI_TEST(photos_say_nothing_for_an_idle_room) {
  chip::WebServer web;
  serve(web, 1);
  set([](auto &v) { v.return_timeout_s = 0; });
  CHECK(album_ready());
  CHECK(tap("Groups") && see("Group all") && tap("Office") && tap("Home") && see("Nothing playing"));
  CHECK(open_photos(web) && t->shown_part("\u00B7") == 0);
}

UI_TEST(photos_offline_mark) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready() && open_photos(web) && t->shown("Offline") == 0);
  t->on_main([] {
    chip::online = false;
    wifi::global_wifi_component->connected = false;
  });
  CHECK(see("Offline") && photos_on());
  // The Sonos worker rests too: a speaker gets no reply to its event. The
  // worker can still be in its last step for the first ones.
  t->net.take_stats();
  size_t song = 1;
  CHECK(t->until([&] {
    song = 3 - song;
    t->net.play_track(K, song);
    return t->until([] { return t->net.idle(); }) && t->net.take_stats().lost != 0;
  }));
  t->on_main([] {
    chip::online = true;
    wifi::global_wifi_component->connected = true;
  });
  CHECK(gone("Offline") && photos_on());
  // With the WiFi back, the line follows the speakers again.
  t->net.play_track(K, 0);
  CHECK(see("Kitchen + Bath \u00B7 First"));
}

// ---- How they end ----

UI_TEST(photos_first_touch_only_closes) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(album_ready());
  const auto pause = t->find(PAUSE);
  CHECK(pause.size() == 1 && open_photos(web));
  if (pause.size() != 1)
    return;
  t->tap(pause[0].x, pause[0].y);
  CHECK(t->until([] { return !photos_on(); }));
  CHECK(t->quiet() && t->net.get(K).count("Pause") == 0 && t->net.get(K).state == "PLAYING");
  // The next one is for the button.
  t->tap(pause[0].x, pause[0].y);
  CHECK(see(PLAY) && t->net.get(K).count("Pause") == 1);
  // And the time starts again.
  pass(115 * SECOND);
  CHECK(!photos_on());
  pass(6 * SECOND);
  CHECK(photos_on());
}

UI_TEST(photos_close_to_home) {
  chip::WebServer web;
  serve(web, 1);
  set([](auto &v) { v.return_timeout_s = 0; });
  CHECK(album_ready() && tap("Favorites") && see("Jazz radio"));
  CHECK(open_photos(web));
  touch();
  CHECK(t->until([] { return !photos_on(); }));
  CHECK(see("Groups") && gone("Jazz radio"));
}

UI_TEST(photos_close_for_an_alarm) {
  chip::WebServer web;
  serve(web, 1);
  t->net.set_alarms(HOUSE, {{"7", "07:30:00", D}});
  CHECK(album_ready() && open_photos(web) && t->shown("Snooze") == 0);
  t->net.start_alarm(D, "7");
  CHECK(see("Snooze") && !photos_on());
  CHECK(see("7:30") && see("Den"));
  // It stays for as long as it rings.
  pass(10 * MINUTE);
  CHECK(!photos_on() && t->shown("Snooze") == 1);
  t->net.end_alarm(D);
  CHECK(gone("Snooze") && t->until(photos_on));
}

UI_TEST(photos_and_an_alarm_that_the_user_stops) {
  chip::WebServer web;
  serve(web, 1);
  t->net.set_alarms(HOUSE, {{"7", "07:30:00", D}});
  CHECK(album_ready() && open_photos(web));
  t->net.start_alarm(D, "7");
  CHECK(tap("Stop") && gone("Snooze"));
  CHECK(t->until([] { return !t->net.get(D).alarm; }));
  // That was a touch.
  CHECK(!photos_on() && see("Groups"));
}

// ---- The list ----

// The addresses of the photos are good for about 2 hours.
UI_TEST(photos_new_list_after_two_hours) {
  chip::WebServer web;
  serve(web, 2);
  CHECK(album_ready() && web.count(icloud::RESOLVE) == 1);
  pass(HOUR + 58 * MINUTE);
  CHECK(photos_on() && web.count(icloud::RESOLVE) == 1);
  CHECK(web.count("photos.example.com") == 2);
  serve(web, 2, "b", 2);
  pass(2 * MINUTE);
  CHECK(t->until([&] { return web.count(icloud::QUERY) == 2 && web.idle(); }));
  // The new addresses from here on.
  const int old = web.count("photos.example.com/a");
  CHECK(t->until([&] {
    pass(61 * SECOND);
    return web.count("photos.example.com/b") >= 2;
  }));
  CHECK(t->until([] { return photo().color >= 2; }));
  CHECK(web.count("photos.example.com/a") <= old + 1 && web.count(icloud::RESOLVE) == 2);
}

UI_TEST(photos_list_waits_for_wifi) {
  chip::WebServer web;
  serve(web, 1);
  CHECK(panel::home());
  t->on_main([] { chip::online = false; });
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(HOUR);
  CHECK(web.count(icloud::RESOLVE) == 0);
  t->on_main([] { chip::online = true; });
  pass(200);
  pass(19 * SECOND);
  CHECK(web.count(icloud::RESOLVE) == 0);
  pass(2 * SECOND);
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 1; }));
}

// The log says when a list came back: there is nothing on the screen.
class Log {
 public:
  Log() {
    t->on_main([this] {
      logger::global_logger->add_log_callback(
          this, [](void *self, uint8_t level, const char *tag, const char *message, size_t len) {
            // base.yaml hides these: online_image has the address in them.
            if (level >= ESPHOME_LOG_LEVEL_DEBUG && strcmp(tag, "online_image") == 0)
              return;
            auto *log = static_cast<Log *>(self);
            std::lock_guard<std::mutex> guard(log->lock_);
            log->text_.append(message, len).append("\n");
          });
    });
  }
  int count(const std::string &part) {
    std::lock_guard<std::mutex> guard(this->lock_);
    int n = 0;
    for (size_t at = 0; (at = this->text_.find(part, at)) != std::string::npos; at += part.size())
      n++;
    return n;
  }

 private:
  std::mutex lock_;
  std::string text_;
};

UI_TEST(photos_list_again_after_a_failure) {
  chip::WebServer web;
  web.on(icloud::RESOLVE, {.status = 500});
  auto &log = *new Log;  // the logger has no way to take it back
  CHECK(panel::home());
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);
  // After 1 minute, then 2, 4, and so on.
  int asked = 1;
  for (uint32_t minutes : {1, 2, 4, 8, 16, 32, 64, 120, 120}) {
    CHECK(t->until([&] { return log.count("Photo album: Album not reachable") == asked; }));
    pass(minutes * MINUTE - 5 * SECOND);
    CHECK(web.count(icloud::RESOLVE) == asked);
    pass(6 * SECOND);
    asked++;
    CHECK(t->until([&] { return web.count(icloud::RESOLVE) == asked; }));
  }
  // No photo: the screen dims as with no link.
  CHECK(!photos_on() && brightness() < 0.5f);
  CHECK(t->until([&] { return log.count("Photo album: Album not reachable") == asked; }));
  serve(web, 1);
  pass(121 * MINUTE);
  CHECK(t->until(photos_on));

  // After a good list, and for a new link, the first wait is 1 minute again.
  const auto next_after_a_minute = [&](int asked) {
    CHECK(t->until([&] { return log.count("Photo album: Album not reachable") == asked - 1; }));
    pass(55 * SECOND);
    CHECK(web.count(icloud::RESOLVE) == asked);
    pass(6 * SECOND);
    CHECK(t->until([&] { return web.count(icloud::RESOLVE) == asked + 1; }));
    CHECK(t->until([&] { return log.count("Photo album: Album not reachable") == asked; }));
  };
  asked++;  // the good one, which is not in the log as a failure
  web.on(icloud::RESOLVE, {.status = 500});
  pass(121 * MINUTE);
  asked++;
  next_after_a_minute(asked);
  asked++;
  set([](auto &v) { v.album_link = "https://photos.icloud.com/shared/album/OtherAlbum"; });
  asked++;
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == asked; }));
  next_after_a_minute(asked);
}

// With no memory for the task.
UI_TEST(photos_list_again_with_no_task) {
  chip::WebServer web;
  serve(web, 1);
  chip::no_task = true;
  CHECK(panel::home());
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);
  pass(SECOND);
  chip::no_task = false;
  pass(50 * SECOND);
  CHECK(web.count(icloud::RESOLVE) == 0);
  pass(11 * SECOND);
  CHECK(t->until([] { return photo().loaded; }));
}

UI_TEST(photos_of_an_empty_album) {
  chip::WebServer web;
  serve(web, 0);
  CHECK(panel::home());
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);
  CHECK(t->until([&] { return web.count(icloud::QUERY) == 1 && web.idle(); }));
  pass(10 * MINUTE);
  CHECK(!photos_on() && brightness() < 0.5f && t->shown("Groups") == 1);
}

// ---- Photos that do not load ----

UI_TEST(photos_skip_a_bad_one) {
  chip::WebServer web;
  serve(web, 2);
  // A file that is no JPEG, whatever its type says.
  web.on(url(1), {.type = "image/jpeg", .body = "ftypheic"});
  CHECK(album_ready() && open_photos(web));
  // The next one comes 3 s after a bad one, and the good one stays until then.
  // Six bad ones, but never five in a row: the photos stay on.
  for (int i = 0; i < 12; i++) {
    CHECK(photo().color == 0);
    const int asked = web.count("photos.example.com");
    const bool bad = web.requests().back().url == url(1);
    pass(2 * SECOND);
    CHECK(web.count("photos.example.com") == asked);
    pass((bad ? 2 : 59) * SECOND);
    CHECK(web.count("photos.example.com") == asked + 1 && at_rest(web));
  }
  CHECK(web.count(url(1)) >= 6 && photos_on());
}

UI_TEST(photos_end_after_five_bad_ones) {
  chip::WebServer web;
  serve(web, 2);
  CHECK(album_ready() && open_photos(web));
  CHECK(web.count("photos.example.com") == 2);
  web.on("photos.example.com", {.status = EXPIRED});
  pass(61 * SECOND);
  for (int bad = 1; bad < 5; bad++) {
    CHECK(photos_on() && web.count("photos.example.com") == 2 + bad);
    pass(4 * SECOND);
  }
  CHECK(!photos_on() && web.count("photos.example.com") == 7);
  // Not again before the next list, and the screen dims.
  pass(10 * MINUTE);
  CHECK(!photos_on() && brightness() < 0.5f && web.count("photos.example.com") == 7);
  CHECK(web.count(icloud::RESOLVE) == 1);
  serve(web, 2, "b", 2);
  pass(2 * HOUR);
  CHECK(t->until([&] { return web.count(icloud::QUERY) == 2 && web.idle(); }));
  pass(MINUTE + SECOND);
  CHECK(t->until([] { return photo().color >= 2; }));
}

// Old addresses that fail: a new list before the 2 hours are over.
UI_TEST(photos_new_list_for_old_addresses) {
  chip::WebServer web;
  serve(web, 2);
  CHECK(album_ready() && open_photos(web));
  CHECK(web.count("photos.example.com") == 2);
  web.on("photos.example.com/a", {.status = EXPIRED});
  // Two failures in the first 90 minutes: the list stays.
  pass(61 * SECOND);
  pass(4 * SECOND);
  CHECK(web.count("photos.example.com") == 4 && web.count(icloud::RESOLVE) == 1);
  web.on(url(0), {.type = "image/jpeg", .body = pictures::jpeg(48, 80, COLORS[0])});
  web.on(url(1), {.type = "image/jpeg", .body = pictures::jpeg(48, 80, COLORS[1])});
  pass(4 * SECOND);  // a good one: the count starts again
  CHECK(web.count("photos.example.com") == 5 && at_rest(web));
  serve(web, 2, "b", 2);
  web.on("photos.example.com/a", {.status = EXPIRED});
  pass(95 * MINUTE);
  CHECK(web.count("photos.example.com/a") == 6 && web.count(icloud::RESOLVE) == 1);
  pass(4 * SECOND);
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 2; }));
  CHECK(t->until([&] {
    pass(4 * SECOND);
    return photo().color >= 2;
  }));
}

// ---- Another link ----

UI_TEST(photos_of_another_link) {
  chip::WebServer web;
  serve(web, 2);
  CHECK(album_ready() && open_photos(web));
  serve(web, 2, "b", 2);
  set([](auto &v) { v.album_link = "https://photos.icloud.com/shared/album/OtherAlbum"; });
  // At once: the old photos may be the reason for the change.
  CHECK(t->until([] { return !photos_on() && !photo().loaded; }));
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 2; }));
  CHECK(web.requests().back().body.find("TestAlbum") == std::string::npos);
  CHECK(t->until([&] { return web.count(icloud::QUERY) == 2; }) && at_rest(web));
  // Its first photo comes a minute after the last one.
  CHECK(t->until([] {
    pass(10 * SECOND);
    return photo().loaded;
  }));
  pass(121 * SECOND);
  CHECK(t->until([] { return photo().color >= 2; }));
  // No link.
  const size_t asked = web.requests().size();
  set([](auto &v) { v.album_link.clear(); });
  CHECK(t->until([] { return !photos_on() && !photo().loaded; }));
  pass(3 * HOUR);
  CHECK(!photos_on() && web.requests().size() == asked);
}

// A new link while the list of the old one is on its way.
UI_TEST(photos_of_another_link_in_a_request) {
  chip::WebServer web;
  serve(web, 1);
  std::atomic<bool> go{false};
  web.on(icloud::RESOLVE, [&](const WebRequest &r) {
    if (r.body.find("TestAlbum") != std::string::npos)
      t->until([&] { return go.load(); });
    return WebReply{.body = icloud::resolved()};
  });
  CHECK(panel::home());
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 1; }));
  set([](auto &v) { v.album_link = "https://photos.icloud.com/shared/album/OtherAlbum"; });
  pass(SECOND);
  CHECK(web.count(icloud::RESOLVE) == 1);  // one at a time
  web.on(icloud::QUERY, [&](const WebRequest &) {
    const bool other = web.count(icloud::RESOLVE) == 2;
    return WebReply{.body = icloud::jpegs({url(0, other ? "b" : "a")})};
  });
  web.on(url(0, "b"), {.type = "image/jpeg", .body = pictures::jpeg(48, 80, COLORS[2])});
  go = true;
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 2; }));
  CHECK(t->until([&] {
    pass(5 * SECOND);
    return photo().loaded || photos_on();
  }));
  pass(121 * SECOND);
  CHECK(photo().color == 2 && web.count(url(0, "a")) == 0);
}

// The same, but the new link has no album.
UI_TEST(photos_of_a_link_that_is_gone) {
  chip::WebServer web;
  serve(web, 1);
  std::atomic<bool> go{false};
  web.on(icloud::RESOLVE, [&](const WebRequest &r) {
    if (r.body.find("TestAlbum") == std::string::npos)
      return WebReply{.status = 404};
    t->until([&] { return go.load(); });
    return WebReply{.body = icloud::resolved()};
  });
  CHECK(panel::home());
  set([](auto &v) { v.album_link = icloud::LINK; });
  pass(21 * SECOND);
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 1; }));
  set([](auto &v) { v.album_link = "https://photos.icloud.com/shared/album/OtherAlbum"; });
  pass(SECOND);
  go = true;
  CHECK(t->until([&] { return web.count(icloud::RESOLVE) == 2; }) && at_rest(web));
  for (int i = 0; i < 5; i++)
    pass(61 * SECOND);
  CHECK(!photos_on() && web.count("photos.example.com") == 0);
}

// ---- The log ----

// The link and the addresses open the photos of a family. This is about our
// own lines. When the server refuses a photo, http_request of ESPHome logs the
// start of its address as an error (up to 255 characters on the chip): no
// photo here gets an HTTP error.
UI_TEST(photos_stay_out_of_the_log) {
  chip::WebServer web;
  auto &log = *new Log;
  serve(web, 2);
  web.on(url(1), {.type = "image/jpeg", .body = "ftypheic"});
  CHECK(album_ready() && open_photos(web));
  for (int i = 0; i < 4; i++) {
    pass(61 * SECOND);
    CHECK(at_rest(web));
  }
  int failed = 0;
  for (const char *step : {icloud::QUERY, icloud::ZONE, icloud::RESOLVE}) {
    web.on(step, {.status = 500});
    pass(121 * MINUTE);
    failed++;
    CHECK(t->until([&] { return log.count("; again in ") == failed; }));
  }
  // So that the test sees the log at all.
  CHECK(t->until([&] { return log.count("Photo album: Album not reachable") >= 1; }));
  CHECK(log.count("Photo album: 2 photos") >= 1 && log.count("Photo download failed") >= 1);
  for (const std::string &secret : {std::string("TestAlbum"), icloud::KEY, icloud::KEY_IN_URL,
                                    std::string("photos.example.com"), std::string("owner@example.com")})
    CHECK(log.count(secret) == 0);
}

}  // namespace
