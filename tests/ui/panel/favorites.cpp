// The Favorites page.
#include "speakers.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <thread>

#include <sys/socket.h>
#include <unistd.h>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/panel_settings/panel_settings.h"

using namespace panel;

namespace {

UI_TEST(favorites_list) {
  CHECK(home() && tap("Favorites"));
  CHECK(see("Plays on Kitchen + Bath"));
  CHECK(see("Jazz radio") && see("Morning mix") && see("News radio"));
  CHECK(t->shown("Radio") == 2 && t->shown("Playlist") == 1);
  t->picture("favorites");
  CHECK(tap("Home"));
  CHECK(see("Groups") && gone("Jazz radio"));
}

UI_TEST(favorites_play_stream) {
  CHECK(home() && tap("Favorites") && tap("News radio"));
  CHECK(see("Playing News radio"));
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s3" && t->net.get(K).state == "PLAYING"; }));
  // Home again, with the stream on it.
  CHECK(see("Groups") && gone("Second") && see(PAUSE));
  CHECK(t->net.get(D).uri == "x-sonosapi-stream:s1" && t->net.get(O).uri.empty());
}

UI_TEST(favorites_play_playlist) {
  CHECK(home() && tap("Favorites") && tap("Morning mix"));
  CHECK(see("Song One") && see("Band"));
  CHECK(t->net.get(K).enqueued_uri == "x-rincon-cpcontainer:mix" && t->net.get(K).state == "PLAYING");
}

// The favorites of a row play in that row's room.
UI_TEST(favorites_of_a_row) {
  CHECK(rows() && tap("Office") && see("Group all") && tap("Favorites"));
  CHECK(see("Plays on Office"));
  CHECK(tap("Jazz radio"));
  CHECK(t->until([] { return t->net.get(O).uri == "x-sonosapi-stream:s1" && t->net.get(O).state == "PLAYING"; }));
  CHECK(see("Office") && t->net.get(K).state == "PLAYING" && t->net.get(K).track == 1);
}

UI_TEST(favorites_marks_what_plays) {
  CHECK(select("Den") && tap("Favorites"));
  CHECK(see("Plays on Den"));
  // In place of its "Radio".
  CHECK(see("Playing") && t->shown("Radio") == 1 && t->shown(PLAY) == 1);
}

UI_TEST(favorites_follow_the_house) {
  CHECK(home() && tap("Favorites") && see("Jazz radio"));
  // Den plays the first one: without it Den would change too, and hide a missed event.
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Jazz radio", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", ""},
                               {"FV:2/9", "New one", "x-sonosapi-stream:n", "instantPlay", "", "Radio", ""}});
  CHECK(see("New one") && gone("News radio") && t->shown("Jazz radio") == 1);
}

// The titles on the page in reading order, also those below the screen.
std::vector<std::string> titles(const std::string &start) {
  std::vector<std::pair<std::pair<int, int>, std::string>> found;
  t->on_main([&] {
    std::function<void(lv_obj_t *)> walk = [&](lv_obj_t *o) {
      if (lv_obj_check_type(o, &lv_label_class) && std::string(lv_label_get_text(o)).rfind(start, 0) == 0) {
        lv_area_t a;
        lv_obj_get_coords(lv_obj_get_parent(o), &a);
        found.push_back({{a.y1, a.x1}, lv_label_get_text(o)});
      }
      for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        walk(lv_obj_get_child(o, i));
    };
    walk(lv_screen_active());
  });
  std::sort(found.begin(), found.end());
  std::vector<std::string> out;
  for (auto &f : found)
    out.push_back(f.second);
  return out;
}

void change(const std::function<void(esphome::panel_settings::Values &)> &fn) {
  t->on_main([&] { esphome::panel_settings::global_panel_settings->change(fn); });
}

bool in_order(const std::vector<std::string> &want) {
  return t->until([&] { return titles("Fav ") == want; });
}

// ---- Pictures ----

const char *const NOTE = "\U000F0387";

// One pixel each, which the UI scales to the size of its tile.
#define PNG_START "\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\1\0\0\0\1\x08\2\0\0\0\x90\x77\x53\xde\0\0\0\x0cIDAT"
#define PNG_END "\0\0\0\0IEND\xae\x42\x60\x82"
const std::string RED(PNG_START "\x78\x9c\x63\xf8\xcf\xc0\0\0\x03\x01\x01\0\xc9\xfe\x92\xef" PNG_END, 69);
const std::string BLUE(PNG_START "\x78\x9c\x63\x60\x60\xf8\x0f\0\x01\x03\x01\0\x08\x89\xc2\xec" PNG_END, 69);

// A web server for pictures on 127.0.0.1, which takes one request at a time.
class Pictures {
 public:
  Pictures() : fd_(fake::listen_local(this->port_)) {
    std::thread([this] { this->serve_(); }).detach();
  }

  std::string url(const std::string &path) const { return "http://127.0.0.1:" + std::to_string(this->port_) + path; }
  // Without this a path gives 404.
  void set(const std::string &path, const std::string &type, const std::string &body) {
    std::lock_guard<std::mutex> guard(this->lock_);
    this->files_[path] = {type, body};
  }
  // From now on each reply takes this long.
  void delay(int ms) { this->delay_ms_ = ms; }
  int asked(const std::string &path) {
    std::lock_guard<std::mutex> guard(this->lock_);
    return std::count(this->paths_.begin(), this->paths_.end(), path);
  }
  size_t asked() {
    std::lock_guard<std::mutex> guard(this->lock_);
    return this->paths_.size();
  }
  // The shortest time from the last touch to a request.
  uint32_t least_idle() {
    std::lock_guard<std::mutex> guard(this->lock_);
    return this->least_idle_;
  }
  // The main loop ran between any two requests.
  bool apart() {
    std::lock_guard<std::mutex> guard(this->lock_);
    return std::adjacent_find(this->passes_.begin(), this->passes_.end()) == this->passes_.end();
  }

 protected:
  void serve_() {
    while (true) {
      const int fd = ::accept(this->fd_, nullptr, nullptr);
      if (fd < 0)
        return;
      std::string request;
      char buf[1024];
      while (request.find("\r\n\r\n") == std::string::npos) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0)
          break;
        request.append(buf, n);
      }
      // The fake speakers put "?f=" and the ID of the favorite at the end.
      const size_t from = request.find(' ') + 1;
      const std::string path = request.substr(from, request.find_first_of(" ?", from) - from);
      std::string reply = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      {
        std::lock_guard<std::mutex> guard(this->lock_);
        this->paths_.push_back(path);
        this->passes_.push_back(t->passes());
        // Safe on this thread: the main loop stands until the reply.
        this->least_idle_ = std::min(this->least_idle_, lv_display_get_inactive_time(nullptr));
        const auto file = this->files_.find(path);
        if (file != this->files_.end())
          reply = "HTTP/1.1 200 OK\r\nContent-Type: " + file->second.first +
                  "\r\nContent-Length: " + std::to_string(file->second.second.size()) +
                  "\r\nConnection: close\r\n\r\n" + file->second.second;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(this->delay_ms_));
      fake::send_text(fd, reply);
      ::close(fd);
    }
  }

  uint16_t port_{0};
  int fd_;
  std::atomic<int> delay_ms_{0};
  std::mutex lock_;
  std::map<std::string, std::pair<std::string, std::string>> files_;
  std::vector<std::string> paths_;
  std::vector<uint32_t> passes_;  // t->passes() at each request
  uint32_t least_idle_{UINT32_MAX};
};

// Never deleted: its thread runs until the program ends.
Pictures &pictures() {
  static auto *p = new Pictures;
  return *p;
}

fake::Favorite favorite(int n, const std::string &title, const std::string &art) {
  const std::string id = std::to_string(n);
  return {"FV:2/" + id, title, "x-sonosapi-stream:s" + id, "instantPlay", "", "Radio", art};
}

lv_obj_t *find_type(lv_obj_t *o, const lv_obj_class_t *type, const std::string &text = "") {
  if (lv_obj_check_type(o, type) && (text.empty() || text == lv_label_get_text(o)))
    return o;
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
    lv_obj_t *found = find_type(lv_obj_get_child(o, i), type, text);
    if (found != nullptr)
      return found;
  }
  return nullptr;
}

// The color in the middle of the picture in the tile of a favorite, as
// 0xRRGGBB; -1 when the tile has none.
int color(const std::string &title) {
  int out = -1;
  t->on_main([&] {
    lv_obj_t *label = find_type(lv_screen_active(), &lv_label_class, title);
    lv_obj_t *image = label == nullptr ? nullptr : find_type(lv_obj_get_parent(label), &lv_image_class);
    if (image == nullptr)
      return;
    const auto *dsc = static_cast<const lv_image_dsc_t *>(lv_image_get_src(image));
    if (dsc == nullptr || dsc->data == nullptr || dsc->header.w != 56 || dsc->header.h != 56)
      return;
    const uint8_t *px = dsc->data + 28 * dsc->header.stride + 28 * 2;
    const uint16_t v = px[0] | px[1] << 8;
    out = (v >> 11) * 255 / 31 << 16 | (v >> 5 & 63) * 255 / 63 << 8 | (v & 31) * 255 / 31;
  });
  return out;
}

bool shows(const std::string &title, int rgb) {
  return t->until([&] { return color(title) == rgb; });
}

// Time for requests that must not come.
void wait_for_more() { std::this_thread::sleep_for(std::chrono::seconds(1)); }

// Waits until so many requests came and the UI knows how the last one ended:
// a failure counts from then, so the clock must not move before.
bool answered(size_t requests) {
  const bool ok = t->until([&] { return pictures().asked() == requests; });
  t->on_main([] {});
  return ok;
}

// The order of the user: at once on an open page, and each with its picture.
UI_TEST(favorites_order) {
  auto &p = pictures();
  p.set("/red", "image/png", RED);
  p.set("/blue", "image/png", BLUE);
  const auto one = favorite(1, "Fav one", p.url("/red")), two = favorite(2, "Fav two", ""),
             three = favorite(3, "Fav three", p.url("/blue"));
  t->net.set_favorites(HOUSE, {one, two, three});
  CHECK(home() && tap("Favorites") && in_order({"Fav one", "Fav two", "Fav three"}));
  CHECK(shows("Fav one", 0xFF0000) && shows("Fav three", 0x0000FF));
  change([&](auto &v) { v.favorite_order = {three.uri, one.uri, two.uri}; });
  CHECK(in_order({"Fav three", "Fav one", "Fav two"}));
  CHECK(shows("Fav one", 0xFF0000) && shows("Fav three", 0x0000FF) && color("Fav two") == -1);
  t->picture("favorites_order");
  // A new one goes to the end. A hidden one has its place again.
  t->net.set_favorites(HOUSE, {favorite(4, "Fav new", ""), one, two, three});
  CHECK(in_order({"Fav three", "Fav one", "Fav two", "Fav new"}));
  change([&](auto &v) { v.hidden_favorites = {one.uri}; });
  CHECK(in_order({"Fav three", "Fav two", "Fav new"}));
  change([&](auto &v) { v.hidden_favorites.clear(); });
  CHECK(in_order({"Fav three", "Fav one", "Fav two", "Fav new"}));
  CHECK(shows("Fav one", 0xFF0000) && shows("Fav three", 0x0000FF) && p.asked() == 2);
  // A tap plays the one that it hits.
  CHECK(tap("Fav three"));
  CHECK(t->until([&] { return t->net.get(K).uri == three.uri; }));
}

UI_TEST(favorites_order_of_seventy) {
  std::vector<fake::Favorite> list;
  std::vector<std::string> want;
  for (int i = 1; i <= 70; i++) {
    list.push_back(favorite(i, "Fav " + std::to_string(i), ""));
    want.insert(want.begin(), "Fav " + std::to_string(i));
  }
  t->net.set_favorites(HOUSE, list);
  CHECK(home() && tap("Favorites") && see("Fav 70"));
  change([&](auto &v) {
    for (const auto &f : list)
      v.favorite_order.insert(v.favorite_order.begin(), f.uri);
  });
  CHECK(in_order(want));
}

// Nothing answers at this address: the request fails at once.
UI_TEST(favorites_art_fails) {
  t->net.set_favorites(HOUSE, {favorite(1, "Bad art", "http://10.0.0.1/a")});
  CHECK(home() && tap("Favorites") && see("Bad art"));
  CHECK(tap("Home") && see("Groups"));
}

// Each kind of failure, and each picture is asked for only once.
UI_TEST(favorites_art_all_fail) {
  auto &p = pictures();
  p.set("/text", "text/html", "<html>");
  p.set("/empty", "image/png", "");
  p.set("/broken", "image/png", "not a picture");  // found out later, in the loop of the image
  t->net.set_favorites(HOUSE, {favorite(1, "None", p.url("/none")), favorite(2, "Text", p.url("/text")),
                               favorite(3, "Broken", p.url("/broken")), favorite(4, "Relative", "/getaa"),
                               favorite(5, "Empty", p.url("/empty")), favorite(6, "Last", p.url("/last"))});
  CHECK(home() && tap("Favorites") && see("Last"));
  CHECK(t->until([&] { return p.asked("/last") == 1; }));
  wait_for_more();
  CHECK(p.asked("/none") == 1 && p.asked("/text") == 1 && p.asked("/broken") == 1 && p.asked("/empty") == 1);
  CHECK(p.asked() == 5 && p.apart());
  CHECK(t->shown(NOTE) == 6);
  CHECK(tap("Broken"));
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s3" && t->net.get(K).state == "PLAYING"; }));
}

// A full page of pictures that fail: one after the other, not one inside the other.
UI_TEST(favorites_art_twenty_fail) {
  auto &p = pictures();
  std::vector<fake::Favorite> favs;
  for (int i = 1; i <= 20; i++)
    favs.push_back(favorite(i, "Fav " + std::to_string(i), p.url("/" + std::to_string(i))));
  t->net.set_favorites(HOUSE, favs);
  CHECK(home() && tap("Favorites") && see("Fav 20"));
  CHECK(t->until([&] { return p.asked("/10") == 1; }));
  CHECK(t->until([&] { return p.asked("/20") == 1; }));
  wait_for_more();
  CHECK(p.asked() == 20 && p.apart());
  CHECK(t->shown(NOTE) == 20);
  CHECK(tap("Home") && see("Groups"));
}

// Those after a bad picture get their turn, each in its own tile.
UI_TEST(favorites_art_after_bad) {
  auto &p = pictures();
  p.set("/broken", "image/png", "not a picture");
  p.set("/red", "image/png", RED);
  p.set("/blue", "image/png", BLUE);
  t->net.set_favorites(HOUSE, {favorite(1, "None", p.url("/none")), favorite(2, "Red", p.url("/red")),
                               favorite(3, "Broken", p.url("/broken")), favorite(4, "Blue", p.url("/blue")),
                               favorite(5, "No art", "")});
  CHECK(home() && tap("Favorites"));
  CHECK(shows("Red", 0xFF0000) && shows("Blue", 0x0000FF));
  CHECK(color("None") == -1 && color("Broken") == -1 && color("No art") == -1 && t->shown(NOTE) == 3);
  // The page is built again, with the pictures that it has.
  CHECK(tap("Home") && see("Groups") && tap("Favorites"));
  CHECK(shows("Red", 0xFF0000) && shows("Blue", 0x0000FF) && t->shown(NOTE) == 3);
  wait_for_more();
  CHECK(p.asked() == 4);
}

// There are 20 images: the favorites after them keep the note.
UI_TEST(favorites_art_more_than_images) {
  auto &p = pictures();
  std::vector<fake::Favorite> favs;
  for (int i = 1; i <= 22; i++) {
    p.set("/" + std::to_string(i), "image/png", i % 2 ? RED : BLUE);
    favs.push_back(favorite(i, "Fav " + std::to_string(i), p.url("/" + std::to_string(i))));
  }
  t->net.set_favorites(HOUSE, favs);
  CHECK(home() && tap("Favorites"));
  CHECK(shows("Fav 1", 0xFF0000) && shows("Fav 2", 0x0000FF) && shows("Fav 19", 0xFF0000) && shows("Fav 20", 0x0000FF));
  CHECK(t->until([] { return t->shown(NOTE) == 2; }));
  wait_for_more();
  CHECK(color("Fav 21") == -1 && color("Fav 22") == -1 && p.asked() == 20);
}

// A picture that failed is asked for again after an hour, once somebody opens
// the page.
UI_TEST(favorites_art_again_after_an_hour) {
  auto &p = pictures();
  t->net.set_favorites(HOUSE, {favorite(1, "Late", p.url("/late"))});
  CHECK(home() && tap("Favorites") && see("Late"));
  CHECK(answered(1));
  p.set("/late", "image/png", RED);
  t->advance(59 * 60 * 1000);
  // Nobody touched it, so it is home again.
  CHECK(see("Groups") && tap("Favorites") && see("Late"));
  wait_for_more();
  CHECK(p.asked() == 1 && color("Late") == -1);
  t->advance(2 * 60 * 1000);
  CHECK(see("Groups"));
  wait_for_more();
  CHECK(p.asked() == 1);
  CHECK(tap("Favorites"));
  CHECK(shows("Late", 0xFF0000) && p.asked() == 2 && t->shown(NOTE) == 0);
}

// The second try can fail too, and then waits for another hour.
UI_TEST(favorites_art_fails_again) {
  auto &p = pictures();
  t->net.set_favorites(HOUSE, {favorite(1, "Never", p.url("/never"))});
  CHECK(home() && tap("Favorites") && see("Never"));
  CHECK(answered(1));
  for (int tries = 2; tries <= 3; tries++) {
    t->advance(61 * 60 * 1000);
    CHECK(see("Groups") && tap("Favorites") && see("Never"));
    CHECK(answered(tries));
    wait_for_more();
    CHECK(p.asked() == size_t(tries) && t->shown(NOTE) == 1);
  }
}

// The picture of a favorite that is gone is not asked for again.
UI_TEST(favorites_art_of_a_gone_favorite) {
  auto &p = pictures();
  const auto stays = favorite(2, "Stays", p.url("/stays"));
  t->net.set_favorites(HOUSE, {favorite(1, "Leaves", p.url("/leaves")), stays});
  CHECK(home() && tap("Favorites") && see("Leaves"));
  CHECK(answered(2) && p.asked("/leaves") == 1 && p.asked("/stays") == 1);
  t->net.set_favorites(HOUSE, {stays});
  CHECK(gone("Leaves") && see("Stays"));
  t->advance(61 * 60 * 1000);
  CHECK(see("Groups") && tap("Favorites"));
  CHECK(t->until([&] { return p.asked("/stays") == 2; }));
  wait_for_more();
  CHECK(p.asked("/leaves") == 1 && p.asked() == 3);
}

// Favorites with six pictures that fail after a second each, and where its
// Home button is. The second request has just begun, so the main loop stands.
Point slow_page() {
  auto &p = pictures();
  p.delay(1000);
  std::vector<fake::Favorite> favs;
  for (int i = 1; i <= 6; i++)
    favs.push_back(favorite(i, "Slow " + std::to_string(i), p.url("/" + std::to_string(i))));
  t->net.set_favorites(HOUSE, favs);
  CHECK(home() && tap("Favorites") && see("Slow 6"));
  const auto at = t->find("Home");
  CHECK(at.size() == 1);
  CHECK(t->until([&] { return p.asked() >= 2; }));
  return at.empty() ? Point{0, 0} : at[0];
}

// A tap waits for the request that runs, not for the next ones too.
UI_TEST(favorites_art_slow_tap) {
  const Point at = slow_page();
  const size_t asked = pictures().asked();
  t->tap(at.x, at.y);
  CHECK(see("Groups") && pictures().asked() == asked);
  // The others still get their turn.
  CHECK(t->until([] { return pictures().asked("/6") == 1; }));
}

// No request starts under a finger, or before the screen shows what it did.
UI_TEST(favorites_art_slow_hold) {
  const Point at = slow_page();
  const size_t asked = pictures().asked();
  t->hold(at.x, at.y, 1500);
  CHECK(see("Groups") && pictures().asked() == asked);
  CHECK(t->until([] { return pictures().asked("/6") == 1; }));
  CHECK(pictures().least_idle() >= 200);
}

// A download that never ends holds up the others for 30 s, not longer.
UI_TEST(favorites_art_no_answer) {
  auto &p = pictures();
  p.set("/red", "image/png", RED);
  t->net.set_favorites(HOUSE, {favorite(1, "Stuck", p.url("/stuck")), favorite(2, "Red", p.url("/red"))});
  CHECK(home());
  // As in the middle of a download: update() does nothing, and no callback comes.
  t->on_main([] { CHECK(first_favorite_art->begin_decode(100, esphome::runtime_image::PNG)); });
  CHECK(tap("Favorites") && see("Red"));
  wait_for_more();
  CHECK(p.asked() == 0);
  t->advance(31 * 1000);
  CHECK(shows("Red", 0xFF0000));
  wait_for_more();
  CHECK(p.asked() == 1 && color("Stuck") == -1 && t->shown(NOTE) == 1);
}

}  // namespace
