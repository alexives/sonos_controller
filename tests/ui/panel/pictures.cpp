// The pictures of the Panel while a server is slow, wrong or not there: album
// art, favorites and photos. All addresses here are made up.
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/panel_settings/panel_settings.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <memory>
#include <thread>

#include "chip.h"
#include "icloud.h"
#include "log.h"
#include "pictures.h"
#include "speakers.h"
#include "test_web.h"

using namespace panel;
using namespace esphome;
using chip::WebReply;
using chip::WebRequest;

namespace {

constexpr uint32_t SECOND = 1000, MINUTE = 60 * SECOND;
constexpr uint32_t RED = 0xC02020, GREEN = 0x20A040, BLUE = 0x2040C0;

// ---- What the server does ----

// Holds replies back. It opens at the end of the test: make it after the
// server, which waits for all of its replies.
class Gate {
 public:
  ~Gate() { this->open(); }
  void open() { *this->open_ = true; }
  std::function<WebReply(const WebRequest &)> before(WebReply reply) {
    return [open = this->open_, reply = std::move(reply)](const WebRequest &) {
      while (!*open)
        // real time: a server that hangs until the test lets it go
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      return reply;
    };
  }

 private:
  std::shared_ptr<std::atomic<bool>> open_ = std::make_shared<std::atomic<bool>>(false);
};

WebReply jpeg(int w, int h, uint32_t color) { return {.type = "image/jpeg", .body = pictures::jpeg(w, h, color)}; }
WebReply png(uint32_t color) { return {.type = "image/png", .body = pictures::png(8, 8, color)}; }
WebReply redirect(const std::string &to) { return {.status = 302, .headers = {{"Location", to}}}; }

// Servers that take very long or do not end.
struct Server {
  const char *name;
  std::function<void(chip::WebServer &, Gate &, const std::string &part, WebReply)> set;
};
const std::vector<Server> SLOW_SERVERS{
    {"no answer", [](auto &web, auto &gate, auto &part, WebReply r) { web.on(part, gate.before(std::move(r))); }},
    {"stops in the middle",
     [](auto &web, auto &, auto &part, WebReply r) {
       r.stop_after = r.body.size() / 2;
       r.hang = true;
       web.on(part, r);
     }},
    {"one byte at a time",
     [](auto &web, auto &, auto &part, WebReply r) {
       r.part = 1;
       r.part_delay_ms = 100;
       web.on(part, r);
     }},
};

// ---- What the Panel shows ----

lv_obj_t *find_picture(lv_obj_t *in, int w, int h) {
  if (lv_obj_has_flag(in, LV_OBJ_FLAG_HIDDEN))
    return nullptr;
  if (lv_obj_check_type(in, &lv_image_class)) {
    const auto *dsc = static_cast<const lv_image_dsc_t *>(lv_image_get_src(in));
    if (dsc != nullptr && dsc->data != nullptr && dsc->header.w == w && dsc->header.h == h)
      return in;
  }
  for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++)
    if (auto *found = find_picture(lv_obj_get_child(in, i), w, h))
      return found;
  return nullptr;
}

bool near(const lv_obj_t *image, uint32_t rgb) {
  if (image == nullptr)
    return false;
  const auto *dsc = static_cast<const lv_image_dsc_t *>(lv_image_get_src(const_cast<lv_obj_t *>(image)));
  const uint8_t *px = dsc->data + dsc->header.h / 2 * dsc->header.stride + dsc->header.w / 2 * 2;
  const uint16_t c = px[0] | px[1] << 8;
  const int part[3] = {c >> 11 << 3, (c >> 5 & 63) << 2, (c & 31) << 3};
  for (int i = 0; i < 3; i++)
    if (abs(part[i] - int(rgb >> (16 - 8 * i) & 255)) > 12)
      return false;
  return true;
}

bool art_is(uint32_t rgb) {
  bool ok = false;
  t->on_main([&] { ok = near(find_picture(lv_screen_active(), 256, 256), rgb); });
  return ok;
}
bool art_on() {
  bool on = false;
  t->on_main([&] { on = find_picture(lv_screen_active(), 256, 256) != nullptr; });
  return on;
}

lv_obj_t *find_label(lv_obj_t *in, const std::string &text) {
  if (lv_obj_check_type(in, &lv_label_class) && text == lv_label_get_text(in))
    return in;
  for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++)
    if (auto *found = find_label(lv_obj_get_child(in, i), text))
      return found;
  return nullptr;
}

bool favorite_is(const std::string &title, uint32_t rgb) {
  bool ok = false;
  t->on_main([&] {
    auto *label = find_label(lv_screen_active(), title);
    ok = label != nullptr && near(find_picture(lv_obj_get_parent(label), 56, 56), rgb);
  });
  return ok;
}
bool all_are(const std::string &list, int n, uint32_t rgb) {
  for (int i = 1; i <= n; i++)
    if (!favorite_is(list + std::to_string(i), rgb))
      return false;
  return true;
}

// The photo is in RAM, also while the page covers it.
bool photo_is(uint32_t rgb) {
  bool ok = false;
  t->on_main([&] {
    std::function<lv_obj_t *(lv_obj_t *)> image = [&](lv_obj_t *in) -> lv_obj_t * {
      if (lv_obj_check_type(in, &lv_image_class))
        return in;
      for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++)
        if (auto *found = image(lv_obj_get_child(in, i)))
          return found;
      return nullptr;
    };
    auto *found = image(lv_layer_top());
    ok = found != nullptr && !lv_obj_has_flag(found, LV_OBJ_FLAG_HIDDEN) && near(found, rgb);
  });
  return ok;
}

// ---- Steps ----

// Use home() before a new list of favorites. The controller only notes the
// first event of a speaker: a list that changes between its first read and
// that event comes with the next full read, minutes later.

// Says which one of a list failed.
bool said(bool ok, const std::string &what) {
  if (!ok)
    printf("  not as it should be: %s\n", what.c_str());
  return ok;
}

fake::Favorite favorite(const std::string &title, const std::string &art) {
  return {"FV:2/" + title, title, "x-sonosapi-stream:" + title, "instantPlay", "", "Radio", art};
}
// "<list>1", "<list>2" and so on.
std::vector<fake::Favorite> favorites(const std::string &list, int n) {
  std::vector<fake::Favorite> out;
  for (int i = 1; i <= n; i++)
    out.push_back(favorite(list + std::to_string(i), "http://" + list + ".example.com/" + std::to_string(i) + ".png"));
  return out;
}

void set_link() {
  t->on_main([] {
    panel_settings::global_panel_settings->change([](auto &v) { v.album_link = icloud::LINK; });
  });
}

// Time goes on while a server works, faster than on the wall.
void pass(uint32_t ms) {
  chip::pass(ms);
  for (int i = 0; i < 4; i++)
    t->on_main([] {});
}

bool loads() { return chip::tasks == 1; }
bool ended() {
  return t->until([] { return chip::tasks == 0; });
}

// The longest time that the main loop did not answer, in one second.
// real time: not looked at yet
int longest_stop_ms() {
  using Clock = std::chrono::steady_clock;
  int longest = 0;
  for (const auto end = Clock::now() + std::chrono::seconds(1); Clock::now() < end;) {
    const auto start = Clock::now();
    t->on_main([] {});
    longest = std::max<int>(longest, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
  }
  return longest;
}

// On home, while a picture loads: a tap reaches the speaker, and the picture
// still loads after that.
bool home_reacts() {
  const auto is = [](const char *state) {
    return t->until([&] { return t->net.get(K).state == state; });
  };
  return t->until(loads) && longest_stop_ms() < 500 && tap(PAUSE) && is("PAUSED_PLAYBACK") && tap(PLAY) &&
         is("PLAYING") && loads();
}

// ---- A slow server and a touch ----

UI_TEST(pictures_touch_while_home_art_loads) {
  for (const auto &server : SLOW_SERVERS) {
    printf("  %s\n", server.name);
    chip::WebServer web;
    Gate gate;
    web.on("x-sonos-http:1", jpeg(256, 256, GREEN));
    server.set(web, gate, "x-sonos-http:3", jpeg(256, 256, RED));
    t->net.play_track(K, 2);
    CHECK(see("Third") && t->until([&] { return web.count("x-sonos-http:3") == 1; }));
    CHECK(home_reacts() && !art_on());
    // Another song does not wait for the end of it.
    t->net.play_track(K, 0);
    CHECK(see("First") && t->until([] { return art_is(GREEN); }));
    CHECK(ended() && web.count("x-sonos-http:3") == 1);
  }
}

UI_TEST(pictures_touch_while_a_favorite_loads) {
  CHECK(home());
  int n = 0;
  for (const auto &server : SLOW_SERVERS) {
    printf("  %s\n", server.name);
    chip::WebServer web;
    Gate gate;
    const std::string list = "slow" + std::to_string(++n) + "-";
    server.set(web, gate, list + ".example.com/1.png", png(RED));
    web.on(list + ".example.com/2.png", png(GREEN));
    t->net.set_favorites(HOUSE, favorites(list, 2));
    CHECK(tap("Favorites") && see(list + "1"));
    CHECK(t->until([&] { return web.count("/1.png") == 1; }) && t->until(loads));
    CHECK(longest_stop_ms() < 500);
    CHECK(tap(list + "2") && t->until([&] { return t->net.get(K).uri == "x-sonosapi-stream:" + list + "2"; }));
    CHECK(see("Groups") && loads() && web.count("/2.png") == 0);
    // It may take 30 s. The next one follows.
    pass(31 * SECOND);
    CHECK(t->until([&] { return web.count("/2.png") == 1; }) && ended());
    CHECK(tap("Favorites") && t->until([&] { return favorite_is(list + "2", GREEN); }));
    CHECK(!favorite_is(list + "1", RED) && web.count("/1.png") == 1);
    CHECK(tap("Home") && see("Groups"));
  }
}

UI_TEST(pictures_touch_while_a_photo_loads) {
  chip::WebServer web;
  Gate gate;
  CHECK(home());
  const std::string slow = "http://photos.example.com/slow.jpg";
  icloud::serve(web, {slow});
  SLOW_SERVERS[1].set(web, gate, slow, jpeg(48, 80, RED));
  set_link();
  pass(21 * SECOND);
  CHECK(t->until([&] {
    pass(SECOND);
    return web.count(slow) == 1;
  }));
  CHECK(home_reacts() && !photo_is(RED));
  // No answer at all, after the time limit.
  web.on(slow, gate.before(jpeg(48, 80, RED)));
  pass(121 * SECOND);
  CHECK(t->until([&] {
    pass(SECOND);
    return web.count(slow) == 2;
  }));
  CHECK(home_reacts() && !photo_is(RED));
  gate.open();
  CHECK(t->until([] { return photo_is(RED); }) && ended());
}

// The connection itself takes long. Nothing can end that wait, but only the
// task has it.
UI_TEST(pictures_touch_while_a_server_does_not_connect) {
  chip::WebServer web;
  web.on("x-sonos-http", jpeg(256, 256, GREEN));
  CHECK(see("Second") && t->until([] { return art_is(GREEN); }) && ended());
  chip::http_connect_ms = 5000;
  t->net.play_track(K, 2);
  CHECK(see("Third") && home_reacts());
  CHECK(web.count("x-sonos-http:3") == 0);
  chip::http_connect_ms = 0;
  CHECK(t->until([] { return art_is(GREEN); }));
}

// More than 10 s for the whole picture, with data all the time.
UI_TEST(pictures_from_a_slow_but_good_server) {
  chip::WebServer web;
  const auto slowly = [](WebReply r) {
    r.part = r.body.size() / 20 + 1;
    r.part_delay_ms = 100;
    return r;
  };
  const auto wait = [](const std::function<bool()> &shows) {
    for (int i = 0; i < 15; i++) {
      pass(SECOND);
      // real time: not looked at yet
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (shows())
        return false;  // too early for this test
    }
    return t->until(shows);
  };
  web.on("x-sonos-http:3", slowly(jpeg(256, 256, RED)));
  CHECK(home());
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return web.count("x-sonos-http:3") == 1; }) && wait([] { return art_is(RED); }));

  web.on("slow.example.com", slowly(jpeg(256, 256, GREEN)));
  t->net.set_favorites(HOUSE, favorites("slow", 1));
  CHECK(tap("Favorites") && see("slow1"));
  CHECK(t->until([&] { return web.count("slow.example.com") == 1; }));
  CHECK(wait([] { return favorite_is("slow1", GREEN); }));

  const std::string url = "http://photos.example.com/1.jpg";
  icloud::serve(web, {url});
  web.on(url, slowly(jpeg(48, 80, BLUE)));
  set_link();
  CHECK(t->until([&] {
    pass(SECOND);
    return web.count(url) == 1;
  }));
  CHECK(wait([] { return photo_is(BLUE); }) && web.count(url) == 1);
}

// ---- What goes first ----

// The favorite was not bad, so it does not wait for an hour.
UI_TEST(pictures_home_art_before_a_favorite) {
  chip::WebServer web;
  Gate gate;
  web.on("x-sonos-http:3", jpeg(256, 256, GREEN));
  web.on("fav.example.com", gate.before(png(RED)));
  CHECK(home());
  t->net.set_favorites(HOUSE, favorites("fav", 1));
  CHECK(tap("Favorites") && t->until([&] { return web.count("fav.example.com") == 1; }));
  CHECK(tap("Home") && see("Second") && loads());
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return web.count("fav.example.com") == 2; }));
  CHECK(web.count("x-sonos-http:3") == 1);
  CHECK(see("Third") && t->until([] { return art_is(GREEN); }));
  gate.open();
  CHECK(tap("Favorites") && t->until([] { return favorite_is("fav1", RED); }));
}

UI_TEST(pictures_album_list_before_the_next_favorite) {
  chip::WebServer web;
  Gate gate;
  web.on("fav.example.com/1.png", gate.before(png(RED)));
  web.on("fav.example.com/2.png", png(GREEN));
  icloud::serve(web, {});
  CHECK(home());
  // Only one https connection at a time, so the order is sure.
  t->net.set_favorites(HOUSE, {favorite("fav1", "http://fav.example.com/1.png"),
                               favorite("fav2", "https://fav.example.com/2.png")});
  pass(21 * SECOND);
  CHECK(tap("Favorites") && t->until([&] { return web.count("/1.png") == 1; }));
  set_link();
  pass(SECOND);
  CHECK(web.count(icloud::RESOLVE) == 0);  // one at a time
  gate.open();
  CHECK(t->until([] { return favorite_is("fav2", GREEN); }) && favorite_is("fav1", RED));
  int list = -1, second = -1, i = 0;
  for (const auto &r : web.requests()) {
    if (r.url.find(icloud::RESOLVE) != std::string::npos && list < 0)
      list = i;
    if (r.url.find("/2.png") != std::string::npos)
      second = i;
    i++;
  }
  CHECK(list >= 0 && list < second);
}

// ---- A picture that is out of date while it decodes ----

// The task stands still in the middle of the JPEG.
bool in_decode(chip::WebServer &web, const std::string &part) {
  return t->until([&] { return web.count(part) == 1 && web.idle(); }) && loads();
}

UI_TEST(pictures_home_art_changes_while_it_decodes) {
  chip::WebServer web;
  Gate gate;
  web.on("x-sonos-http:3", jpeg(1024, 1024, RED));
  web.on("x-sonos-http:1", gate.before(jpeg(256, 256, GREEN)));
  CHECK(home());
  chip::hold_delay = true;
  t->net.play_track(K, 2);
  CHECK(in_decode(web, "x-sonos-http:3"));
  t->net.play_track(K, 0);
  CHECK(see("First"));
  settle();
  CHECK(loads() && web.count("x-sonos-http:1") == 0 && !art_on());
  chip::hold_delay = false;
  CHECK(t->until([&] { return web.count("x-sonos-http:1") == 1; }));
  settle();
  CHECK(!art_on());
  gate.open();
  CHECK(t->until([] { return art_is(GREEN); }));
}

UI_TEST(pictures_home_art_goes_away_while_it_decodes) {
  chip::WebServer web;
  web.on("x-sonos-http:3", jpeg(1024, 1024, RED));
  CHECK(home());
  chip::hold_delay = true;
  t->net.play_track(K, 2);
  CHECK(in_decode(web, "x-sonos-http:3"));
  // Office plays nothing.
  CHECK(tap("Groups") && see("Group all") && tap("Kitchen + Bath") && gone("Group all"));
  CHECK(tap("Office") && see("Group all") && tap("Home") && see("Groups") && see("Office"));
  settle();
  chip::hold_delay = false;
  CHECK(ended());
  settle();
  CHECK(!art_on());
  // Back again, the picture loads.
  CHECK(tap("Groups") && see("Group all") && tap("Office") && gone("Group all"));
  CHECK(tap("Kitchen + Bath") && see("Group all") && tap("Home") && see("Third"));
  CHECK(t->until([] { return art_is(RED); }) && web.count("x-sonos-http:3") == 2);
}

// A new link: nothing of the old album may show.
UI_TEST(pictures_photo_of_an_old_link_while_it_decodes) {
  chip::WebServer web;
  const std::string url = "http://photos.example.com/1.jpg";
  icloud::serve(web, {url});
  web.on(url, jpeg(480, 800, RED));
  CHECK(home());
  chip::hold_delay = true;
  set_link();
  CHECK(t->until([&] {
    pass(SECOND);
    return web.count(url) == 1;
  }));
  CHECK(in_decode(web, url));
  t->on_main([] { panel_settings::global_panel_settings->change([](auto &v) { v.album_link = ""; }); });
  settle();
  chip::hold_delay = false;
  CHECK(ended());
  settle();
  CHECK(!photo_is(RED));
}

// ---- The 70 images of the favorites ----

// All of them load, some each second: the wait is for a part of the list.
bool fills(const std::string &list, int from, int to, uint32_t rgb) {
  for (int i = from; i <= to; i++)
    if (!t->until([&] { return favorite_is(list + std::to_string(i), rgb); }))
      return false;
  return true;
}
// The numbers in the addresses, in the order in which the server got them.
std::vector<int> numbers(chip::WebServer &web, const std::string &list) {
  std::vector<int> out;
  const std::string host = list + ".example.com/";
  for (const auto &r : web.requests())
    if (const size_t at = r.url.find(host); at != std::string::npos)
      out.push_back(atoi(r.url.c_str() + at + host.size()));
  return out;
}

UI_TEST(pictures_of_many_other_favorites) {
  chip::WebServer web;
  web.on("old.example.com", png(RED));
  web.on("new.example.com", png(GREEN));
  web.on("third.example.com", png(BLUE));
  auto favs = favorites("old", 40);
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && fills("old", 1, 40, RED));
  // Half of them go. The others stay, and nobody asks for them again.
  const auto more = favorites("new", 40);
  std::copy(more.begin(), more.begin() + 20, favs.begin());
  t->net.set_favorites(HOUSE, favs);
  CHECK(see("new20") && fills("new", 1, 20, GREEN) && fills("old", 21, 40, RED));
  CHECK(web.count("old.example.com") == 40 && web.count("new.example.com") == 20);
  // More than 70 since the start.
  t->net.set_favorites(HOUSE, more);
  CHECK(see("new40") && fills("new", 1, 40, GREEN));
  t->net.set_favorites(HOUSE, favorites("third", 40));
  CHECK(see("third40") && fills("third", 1, 40, BLUE));
  CHECK(web.count("example.com") == 120);
}

// The places go by the order of the list.
UI_TEST(pictures_of_more_favorites_than_images) {
  chip::WebServer web;
  web.on("many.example.com", png(RED));
  auto favs = favorites("many", 75);
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && fills("many", 1, 70, RED) && ended());
  settle();
  CHECK(!favorite_is("many71", RED) && !favorite_is("many75", RED) && web.count("many.example.com") == 70);
  // From the end to the top: the one that is number 71 now gives its place.
  std::rotate(favs.begin(), favs.end() - 1, favs.end());
  t->net.set_favorites(HOUSE, favs);
  CHECK(t->until([] { return favorite_is("many75", RED); }));
  CHECK(!favorite_is("many70", RED) && fills("many", 1, 69, RED) && web.count("many.example.com") == 71);
  // One goes away: the next one after the others gets its place.
  favs.erase(favs.begin() + 1);
  t->net.set_favorites(HOUSE, favs);
  CHECK(gone("many1") && t->until([] { return favorite_is("many70", RED); }));
  settle();
  CHECK(!favorite_is("many71", RED) && web.count("many.example.com") == 72);
}

// The same with the order that the user sets: the list of the speakers stays.
UI_TEST(pictures_in_the_order_of_the_user) {
  chip::WebServer web;
  web.on("many.example.com", png(RED));
  auto favs = favorites("many", 75);
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && fills("many", 1, 70, RED) && ended());
  settle();
  CHECK(!favorite_is("many75", RED) && web.count("many.example.com") == 70);
  std::rotate(favs.begin(), favs.end() - 1, favs.end());
  t->on_main([&] {
    panel_settings::global_panel_settings->change([&](auto &v) {
      for (const auto &f : favs)
        v.favorite_order.push_back(f.uri);
    });
  });
  CHECK(t->until([] { return favorite_is("many75", RED); }) && ended());
  settle();
  // The others after the first 70 have the note.
  CHECK(!favorite_is("many70", RED) && fills("many", 1, 69, RED) && t->shown("\U000F0387") == 5);
  CHECK(web.count("many.example.com") == 71 && web.count("/75.png") == 1);
}

UI_TEST(pictures_load_in_the_order_of_the_page) {
  chip::WebServer web;
  Gate gate;
  web.on("page.example.com", png(RED));
  web.on("other.example.com", png(GREEN));
  web.on("other.example.com/1.png", gate.before(png(GREEN)));
  CHECK(home());
  t->net.set_favorites(HOUSE, favorites("page", 25));
  CHECK(tap("Favorites") && fills("page", 1, 25, RED));
  auto order = numbers(web, "page");
  CHECK(order.size() == 25 && std::is_sorted(order.begin(), order.end()));
  // Those on the screen first, here the end of the page.
  t->net.set_favorites(HOUSE, favorites("other", 25));
  CHECK(see("other25") && t->until([&] { return web.count("other.example.com") == 1; }));
  for (int i = 0; i < 20 && t->find("other25").empty(); i++)
    t->drag(240, 650, 240, 200);
  CHECK(!t->find("other25").empty() && t->find("other2").empty());
  settle();
  gate.open();
  CHECK(fills("other", 1, 25, GREEN));
  order = numbers(web, "other");
  CHECK(order.size() == 25 && order[0] == 1);
  const auto at = [&](int n) { return std::find(order.begin(), order.end(), n) - order.begin(); };
  CHECK(at(25) < at(2) && at(24) < at(2) && at(2) < at(3) && at(3) < at(10));
}

// The picture that loads belongs to a favorite that goes away.
UI_TEST(pictures_image_for_another_favorite_while_it_loads) {
  CHECK(home());
  for (const bool decodes : {false, true}) {
    const std::string old = decodes ? "olda" : "oldb", other = decodes ? "newa" : "newb";
    printf("  while it %s\n", decodes ? "decodes" : "downloads");
    chip::WebServer web;
    Gate gate;
    web.on(other + ".example.com", png(GREEN));
    if (decodes)
      web.on(old + ".example.com/1.png", jpeg(1024, 1024, RED));
    else
      web.on(old + ".example.com/1.png", gate.before(png(RED)));
    chip::hold_delay = decodes;
    // As many as there are images: each one changes.
    t->net.set_favorites(HOUSE, favorites(old, 70));
    CHECK(tap("Favorites") && see(old + "70"));
    CHECK(t->until([&] { return web.count("/1.png") == 1; }) && t->until(loads));
    if (decodes)
      CHECK(in_decode(web, old + ".example.com/1.png"));
    t->net.set_favorites(HOUSE, favorites(other, 70));
    CHECK(see(other + "70"));
    settle();
    chip::hold_delay = false;
    bool wrong = false;
    CHECK(t->until([&] {
      for (int i = 1; i <= 10; i++)
        wrong = wrong || favorite_is(other + std::to_string(i), RED);
      return all_are(other, 10, GREEN);
    }));
    CHECK(!wrong && web.count(old + ".example.com") == 1 && tap("Home") && see("Groups"));
  }
}

// ---- Redirects, lengths and TLS ----

UI_TEST(pictures_by_other_ways) {
  chip::WebServer web;
  const std::string longest = "http://b.example.com/" + std::string(1800, 'x') + ".png";
  web.on("a.example.com/dir/relative", redirect("next.png?size=1"));
  web.on("a.example.com/dir/next.png?size=1", png(GREEN));
  web.on("a.example.com/dir/root", redirect("/root.png"));
  web.on("a.example.com/root.png", png(GREEN));
  web.on("a.example.com/dir/host", redirect("//b.example.com/host.png"));
  web.on("b.example.com/host.png", png(GREEN));
  web.on("a.example.com/dir/long", redirect(longest));
  web.on(longest, png(GREEN));
  web.on("a.example.com/dir/secure", redirect("https://b.example.com/secure.png"));
  web.on("https://b.example.com/secure.png", png(GREEN));
  auto reply = png(GREEN);
  reply.framing = WebReply::CHUNKED;
  reply.part = 50;
  web.on("a.example.com/chunked", reply);
  reply.framing = WebReply::UNTIL_CLOSE;
  web.on("a.example.com/open", reply);
  // Larger than the first buffer for a file with no length.
  reply.part = WebReply::ALL;
  reply.body = pictures::png(200, 200, GREEN);
  web.on("a.example.com/large", reply);
  web.on("https://a.example.com/tls", png(GREEN));
  chip::tls_steps = 5;
  std::vector<fake::Favorite> favs;
  const std::vector<std::string> urls{"http://a.example.com/dir/relative", "http://a.example.com/dir/root",
                                      "http://a.example.com/dir/host",     "http://a.example.com/dir/long",
                                      "http://a.example.com/dir/secure",   "http://a.example.com/chunked",
                                      "http://a.example.com/open",         "http://a.example.com/large",
                                      "https://a.example.com/tls"};
  for (const auto &url : urls)
    favs.push_back(favorite("way" + std::to_string(favs.size() + 1), url));
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && see("way9"));
  for (size_t i = 1; i <= urls.size(); i++)
    CHECK(said(t->until([&] { return favorite_is("way" + std::to_string(i), GREEN); }), urls[i - 1]));
  CHECK(chip::tls_steps == 0);
}

// The lookup of the name can take most of the time.
UI_TEST(pictures_after_a_slow_name_lookup) {
  chip::WebServer web;
  web.on("https://slow.example.com", png(GREEN));
  CHECK(home());
  chip::http_connect_ms = 2000;
  chip::tls_steps = 3;
  t->net.set_favorites(HOUSE, {favorite("slow", "https://slow.example.com/1.png")});
  CHECK(tap("Favorites") && see("slow") && t->until(loads));
  pass(12 * SECOND);
  CHECK(loads() && web.count("slow.example.com") == 0);
  CHECK(t->until([] { return favorite_is("slow", GREEN); }));
}

// The second connection ends too, not only the first one.
UI_TEST(pictures_stop_after_a_redirect) {
  chip::WebServer web;
  Gate gate;
  web.on("x-sonos-http:3", redirect("http://b.example.com/held.jpg"));
  web.on("b.example.com/held.jpg", gate.before(jpeg(256, 256, RED)));
  web.on("x-sonos-http:1", jpeg(256, 256, GREEN));
  CHECK(home());
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return web.count("held.jpg") == 1; }));
  t->net.play_track(K, 0);
  CHECK(see("First") && t->until([] { return art_is(GREEN); }));
}

// The handshake goes on without an end.
UI_TEST(pictures_with_no_end_of_the_handshake) {
  chip::WebServer web;
  auto &log = *new Log;
  web.on("https://a.example.com", png(RED));
  web.on("https://b.example.com", png(GREEN));
  web.on("x-sonos-http:3", jpeg(256, 256, GREEN));
  chip::tls_steps = INT_MAX;
  CHECK(home());
  t->net.set_favorites(HOUSE, {favorite("one", "https://a.example.com/1"), favorite("two", "https://b.example.com/2")});
  CHECK(tap("Favorites") && see("two") && t->until(loads));
  CHECK(longest_stop_ms() < 500 && loads());
  // Home art ends it.
  CHECK(tap("Home") && see("Second") && loads());
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return web.count("x-sonos-http:3") == 1; }));
  settle();
  // So does the time limit.
  CHECK(t->until(loads));
  pass(31 * SECOND);
  CHECK(t->until([&] { return log.count("not complete after 30 s (a.example.com)") == 1; }));
  chip::tls_steps = 0;
  CHECK(tap("Favorites") && t->until([] { return favorite_is("two", GREEN); }) && !favorite_is("one", RED));
}

// ---- What a JPEG holds besides the picture ----

std::string segment(int marker, const std::string &data) {
  const size_t n = data.size() + 2;
  return std::string{char(0xFF), char(marker), char(n >> 8), char(n)} + data;
}
// What a camera writes: how it was held, and a small picture of the photo.
std::string exif() {
  const std::string small = pictures::jpeg(16, 16, BLUE);
  std::string tiff("MM\0*\0\0\0\x08\0\x01", 10);
  tiff += std::string("\x01\x12\0\x03\0\0\0\x01\0\x06\0\0\0\0\0\x1A", 16);  // orientation; the next list is at 26
  tiff += std::string("\0\x02\x02\x01\0\x04\0\0\0\x01\0\0\0\x38\x02\x02\0\x04\0\0\0\x01", 22);
  tiff += std::string{0, 0, char(small.size() >> 8), char(small.size()), 0, 0, 0, 0};
  return segment(0xE1, std::string("Exif\0\0", 6) + tiff + small);
}

std::string art_pixels() {
  std::string out;
  t->on_main([&] {
    auto *image = find_picture(lv_screen_active(), 256, 256);
    if (image == nullptr)
      return;
    const auto *dsc = static_cast<const lv_image_dsc_t *>(lv_image_get_src(image));
    out.assign(reinterpret_cast<const char *>(dsc->data), dsc->header.h * dsc->header.stride);
  });
  return out;
}

// All of it goes, and the pixels stay the same.
UI_TEST(pictures_jpeg_with_metadata) {
  chip::WebServer web;
  const std::string plain = pictures::jpeg(256, 256, [](int bx, int by) { return 0x102030u + bx * 0x060000 + by * 0x0600; });
  const std::string start = plain.substr(0, 2), rest = plain.substr(2);
  // The tables are one segment of 69 bytes, and the frame follows.
  const std::vector<std::string> files{
      start + exif() + rest,
      start + segment(0xE0, std::string("JFIF\0\1\1\0\0\1\0\1\0\0", 14)) + segment(0xFE, std::string(60000, 'x')) +
          segment(0xE2, std::string(65000, 'y')) + rest,
      start + rest.substr(0, 69) + exif() + std::string(3, char(0xFF)) + rest.substr(69),
  };
  web.on("x-sonos-http:1", {.type = "image/jpeg", .body = plain});
  CHECK(home());
  t->net.play_track(K, 0);
  std::string pixels;
  CHECK(see("First") && t->until([&] { return !(pixels = art_pixels()).empty(); }));
  for (const auto &file : files) {
    web.on("x-sonos-http:3", {.type = "image/jpeg", .body = file});
    t->net.play_track(K, 2);
    CHECK(see("Third") && t->until([&] { return art_on(); }));
    CHECK(art_pixels() == pixels);
    t->net.play_track(K, 0);
    CHECK(see("First") && t->until([&] { return art_on(); }));
  }
}

// Less than 256 bytes in all.
UI_TEST(pictures_small_jpeg) {
  chip::WebServer web;
  web.on("small.example.com", jpeg(8, 8, GREEN));
  CHECK(home());
  t->net.set_favorites(HOUSE, favorites("small", 1));
  CHECK(tap("Favorites") && t->until([] { return favorite_is("small1", GREEN); }));
}

UI_TEST(pictures_jpeg_with_a_header_that_does_not_fit) {
  chip::WebServer web;
  auto &log = *new Log;
  const std::string good = pictures::jpeg(64, 64, RED), start = good.substr(0, 2), rest = good.substr(2);
  const size_t frame = good.find("\xFF\xC0");
  std::string long_frame = good, short_frame = good, many_parts = good;
  long_frame[frame + 3]++;
  short_frame[frame + 3]--;
  many_parts[frame + 9] = 9;
  const std::vector<std::string> files{
      start + segment(0xDB, std::string(1200, 8)) + rest, start + segment(0xC4, std::string(1200, 0)) + rest,
      long_frame, short_frame, many_parts, good.substr(0, frame + 6), good.substr(0, 30) + std::string(300, 'x')};
  std::vector<fake::Favorite> favs = favorites("file", files.size());
  for (size_t i = 0; i < files.size(); i++)
    web.on("file.example.com/" + std::to_string(i + 1) + ".png", {.type = "image/jpeg", .body = files[i]});
  web.on("good.example.com", {.type = "image/jpeg", .body = good});
  favs.push_back(favorites("good", 1)[0]);
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && t->until([] { return favorite_is("good1", RED); }));
  CHECK(log.count("bad JPEG header (file.example.com)") == int(files.size()));
}

// ---- Failures, and what the log says ----

// The address of a picture can open it for everybody, so only its host is in
// the log.
UI_TEST(pictures_addresses_stay_out_of_the_log) {
  chip::WebServer web;
  auto &log = *new Log;
  struct Case {
    std::string url, says;
    WebReply reply;
  };
  auto cut = png(RED), huge = png(RED), broken_png = png(RED);
  cut.stop_after = 40;
  huge.length = 17 << 20;
  broken_png.body.replace(41, 8, "########");
  const std::vector<Case> cases{
      {"http://a1.example.com/SECRET?key=SECRET", "HTTP 403 (a1.example.com)", {.status = 403}},
      {"http://user:SECRET@a2.example.com:8080/SECRET", "HTTP 404 (a2.example.com)", {.status = 404}},
      {"ftp://a3.example.com/SECRET", "bad address (bad address)", {}},
      {"http://a4.example.com:port/SECRET", "bad address (bad address)", {}},
      {"https://a5.example.com/SECRET", "redirect from https to http (a5.example.com)",
       redirect("http://b.example.com/SECRET")},
      {"http://a6.example.com/SECRET", "redirect to a bad address (a6.example.com)", redirect("ftp://b.example.com/SECRET")},
      {"http://a7.example.com/SECRET", "redirect to nowhere (a7.example.com)", {.status = 302}},
      {"http://a8.example.com/SECRET", "too many redirects (a8.example.com)", redirect("/SECRET")},
      {"http://a9.example.com/SECRET", "the download stopped (a9.example.com)", cut},
      {"http://a10.example.com/SECRET", "larger than 16 MB (a10.example.com)", huge},
      {"http://a11.example.com/SECRET", "not a JPEG or PNG (a11.example.com)", {.type = "image/png", .body = "SECRET"}},
      {"http://a12.example.com/SECRET", "bad JPEG header (a12.example.com)",
       {.type = "image/jpeg", .body = "\xFF\xD8" + std::string(400, 'x')}},
      {"http://a13.example.com/SECRET", "bad PNG (a13.example.com)", broken_png},
      // With their long side as the tile, the short one is 0.
      {"http://a14.example.com/SECRET", "bad size (a14.example.com)",
       {.type = "image/png", .body = pictures::png(600, 8, RED)}},
      {"http://a15.example.com/SECRET", "bad size (a15.example.com)", jpeg(8, 600, RED)},
      {"http://a16.example.com/SECRET", "bad size (a16.example.com)",
       {.type = "image/png", .body = pictures::png(8, 0, RED)}},
  };
  std::vector<fake::Favorite> favs;
  for (const auto &c : cases) {
    favs.push_back(favorite("case" + std::to_string(favs.size() + 1), c.url));
    const std::string host = "a" + std::to_string(favs.size()) + ".example.com";
    web.on(host, c.reply);
  }
  web.on("x-sonos-http:3", {.status = 403});
  CHECK(home());
  t->net.set_favorites(HOUSE, favs);
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return log.count("Album art failed: HTTP 403 (10.0.0.1)") == 1; }));
  CHECK(tap("Favorites") && see("case16"));
  for (const auto &c : cases)
    CHECK(said(t->until([&] { return log.count("Favorite art failed: " + c.says) >= 1; }), c.says));
  CHECK(log.count("Favorite art failed") == int(cases.size()));
  CHECK(web.count("a8.example.com") == 6 && web.count("b.example.com") == 0);

  const std::string photo = "https://photos.example.com/SECRET.jpg?key=SECRET";
  icloud::serve(web, {photo});
  web.on("photos.example.com", {.status = 403});
  set_link();
  CHECK(t->until([&] {
    pass(SECOND);
    return log.count("Photo download failed: HTTP 403") >= 1;
  }));
  CHECK(log.count("SECRET") == 0 && log.count("getaa") == 0 && log.count("photos.example.com") == 0);
}

// Decoding counts for the time limit too.
UI_TEST(pictures_time_limit_of_a_large_png) {
  chip::WebServer web;
  auto &log = *new Log;
  web.on("x-sonos-http:3", {.type = "image/png", .body = pictures::png(2000, 2000, RED)});
  CHECK(home());
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return web.count("x-sonos-http:3") == 1 && web.idle() && chip::tasks == 0; }));
  CHECK(!art_on());
  pass(121 * SECOND);
  CHECK(t->until([&] { return log.count("Album art failed: not complete after 120 s (10.0.0.1)") == 1; }));
  CHECK(!art_on());
}

// ---- Memory ----

// No memory is not the fault of the picture.
UI_TEST(pictures_again_when_there_is_memory) {
  chip::WebServer web;
  auto &log = *new Log;
  web.on("x-sonos-http", jpeg(256, 256, GREEN));
  CHECK(see("Second") && t->until([] { return art_is(GREEN); }) && ended());
  // None for the file.
  chip::free_psram = 1 << 20;
  t->net.play_track(K, 2);
  CHECK(t->until([&] { return log.count("Album art: no memory") == 1; }));
  chip::free_psram = 32 << 20;
  settle();
  CHECK(web.count("x-sonos-http:3") == 1 && !art_on() && log.count("Album art failed") == 0);
  pass(61 * SECOND);
  CHECK(t->until([] { return art_is(GREEN); }) && web.count("x-sonos-http:3") == 2);
  // None for the task.
  chip::no_task = true;
  t->net.play_track(K, 0);
  CHECK(see("First") && t->until([&] { return log.count("No memory for the picture task") == 1; }));
  settle();
  CHECK(log.count("No memory for the picture task") == 1 && web.count("x-sonos-http:1") == 0);
  chip::no_task = false;
  pass(6 * SECOND);
  CHECK(t->until([] { return art_is(GREEN); }));
  // A favorite waits a minute, not an hour.
  web.on("fav.example.com", png(RED));
  chip::free_psram = 1 << 20;
  t->net.set_favorites(HOUSE, favorites("fav", 1));
  CHECK(tap("Favorites") && t->until([&] { return log.count("Favorite art failed: no memory") == 1; }));
  settle();  // the wait starts just after the line in the log
  chip::free_psram = 32 << 20;
  pass(61 * SECOND);
  CHECK(see("Groups") && tap("Favorites") && t->until([] { return favorite_is("fav1", RED); }));
}

// More photos than a bad album may have in a row.
UI_TEST(pictures_photos_stay_on_with_no_memory) {
  chip::WebServer web;
  auto &log = *new Log;
  std::vector<std::string> urls;
  for (int i = 0; i < 3; i++)
    urls.push_back("http://photos.example.com/" + std::to_string(i) + ".jpg");
  icloud::serve(web, urls);
  web.on("photos.example.com", jpeg(48, 80, BLUE));
  CHECK(home());
  set_link();
  CHECK(t->until([] {
    pass(SECOND);
    return photo_is(BLUE);
  }));
  pass(121 * SECOND);
  CHECK(t->until([&] { return log.count("Photos on") == 1; }) && ended());
  chip::free_psram = 1 << 20;
  for (int i = 1; i <= 7; i++) {
    pass(61 * SECOND);
    CHECK(t->until([&] { return log.count("Photo: no memory") >= i; }) && ended());
    settle();
  }
  CHECK(log.count("Photos off") == 0 && log.count("Photo download failed") == 0 && photo_is(BLUE));
}

// Good and bad pictures leave nothing behind.
UI_TEST(pictures_give_their_memory_back) {
  chip::WebServer web;
  web.on("x-sonos-http:1", jpeg(256, 256, GREEN));
  web.on("x-sonos-http:2", {.status = 404});
  auto cut = jpeg(256, 256, RED);
  cut.stop_after = cut.body.size() / 2;
  web.on("x-sonos-http:3", cut);
  web.on("good.example.com", png(GREEN));
  web.on("bad.example.com", {.type = "image/png", .body = pictures::png(8, 8, RED).substr(0, 50)});
  CHECK(home() && ended());
  const int blocks = chip::heap_blocks;
  for (int round = 0; round < 10; round++) {
    for (int song = 0; song < 3; song++) {
      const int before = web.requests().size();
      t->net.play_track(K, song);
      CHECK(t->until([&] { return int(web.requests().size()) > before; }) && ended());
    }
  }
  auto favs = favorites("good", 10);
  for (const auto &bad : favorites("bad", 10))
    favs.push_back(bad);
  t->net.set_favorites(HOUSE, favs);
  CHECK(tap("Favorites") && t->until([] { return all_are("good", 10, GREEN); }));
  CHECK(t->until([&] { return web.count("bad.example.com") == 10; }) && ended());
  settle();
  CHECK(chip::heap_blocks == blocks && chip::tasks == 0);
}

}  // namespace
