// The order that the user gives the favorites.
#include "device.h"

#include <algorithm>

#include "esphome/components/sonos/memory.h"
#include "esphome/components/sonos/model.h"
#include "esphome/core/preferences.h"

using namespace settings;
using esphome::panel_settings::PanelSettings;

namespace {

const std::string RADIO = "x-test:radio", MIX = "x-test:mix", NEWS = "x-test:news", JAZZ = "x-test:jazz";
// Inputs of a speaker have an address too.
const std::string LINE_IN = "x-rincon-stream:RINCON_K", TV = "x-sonos-htastream:RINCON_B:spdif";

std::string key(const std::string &uri) {
  char buf[16];
  snprintf(buf, sizeof buf, "%08x", (unsigned) PanelSettings::uri_hash(uri));
  return buf;
}

std::string keys(const std::vector<std::string> &uris) {
  std::string out;
  for (const auto &uri : uris)
    out += key(uri);
  return out;
}

// The household gets favorites with these addresses.
void favorites(const std::vector<std::string> &uris) {
  CHECK(t->quiet());
  std::vector<fake::Favorite> list;
  for (size_t i = 0; i < uris.size(); i++) {
    // The ID goes by the place, as after a change in Sonos.
    fake::Favorite f{"FV:2/" + std::to_string(i), uris[i], uris[i]};
    f.type = "instantPlay";
    f.art = "";
    list.push_back(f);
  }
  t->net.set_favorites("Sonos_H1", list);
  CHECK(t->until([&uris] {
    bool same = false;
    t->sonos()->controller().read([&](const sonos_core::State &s) {
      same = s.favorites.size() == uris.size() &&
             std::equal(s.favorites.begin(), s.favorites.end(), uris.begin(),
                        [](const sonos_core::Favorite &f, const std::string &uri) { return f.uri == uri; });
    });
    return same;
  }));
}

// A request as the page sends it.
Device::Reply send(Device &d, const std::string &body, const std::string &type = "text/plain",
                   const std::vector<size_t> &parts = {}) {
  return d.request({.method = "POST",
                    .url = "/api/fav_order",
                    .headers = {{"Cookie", d.cookie()}},
                    .type = type,
                    .body = body,
                    .parts = parts});
}

// The addresses in the order of a screen.
std::vector<std::string> on_screen(const Device &d) {
  std::vector<std::string> out;
  t->on_main([&] {
    const auto s = t->sonos()->snapshot();
    std::vector<sonos_core::FavoriteRow> list;
    for (const auto &f : s.favorites)
      list.push_back({&f, nullptr, false});
    for (auto &input : s.all_inputs())
      list.push_back(std::move(input));
    d.settings.order_favorites(list);
    for (const auto &f : list)
      out.push_back(f.uri());
  });
  return out;
}

// The same on the page, by their titles.
std::vector<std::string> on_page(const std::string &state) {
  std::vector<std::string> out;
  const std::string mark = "\"t\":\"";
  for (size_t at = 0; (at = state.find(mark, at)) != std::string::npos;) {
    at += mark.size();
    out.push_back(state.substr(at, state.find('"', at) - at));
  }
  return out;
}

using Uris = std::vector<std::string>;

// The bytes that the flash holds.
std::vector<uint8_t> flash() {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  const auto it = chip::nvs.blobs.find(esphome::fnv1_hash("panel_settings_order"));
  return it == chip::nvs.blobs.end() ? std::vector<uint8_t>{} : it->second;
}

void to_flash(const std::vector<uint8_t> &bytes) {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  chip::nvs.blobs[esphome::fnv1_hash("panel_settings_order")] = bytes;
}

UI_TEST(order_saved_and_loaded) {
  Device d;
  d.start();
  int changes = 0;
  d.settings.add_on_change_callback([&changes] { changes++; });
  favorites({RADIO, MIX, NEWS, LINE_IN});
  // With none saved: as in Sonos.
  std::string s = d.state();
  CHECK(on_page(s) == Uris({RADIO, MIX, NEWS, LINE_IN}) && on_screen(d) == on_page(s));
  CHECK(has(s, "],\"fav_order\":false,") && flash().empty());

  auto r = send(d, keys({LINE_IN, NEWS, RADIO, MIX}));
  CHECK(r.status == 200 && r.body == "ok" && changes == 1);
  // The reply comes when the data for the page has it, with no wait.
  s = d.get("/api/state").body;
  CHECK(on_page(s) == Uris({LINE_IN, NEWS, RADIO, MIX}) && has(s, "],\"fav_order\":true,"));
  CHECK(on_screen(d) == Uris({LINE_IN, NEWS, RADIO, MIX}));

  Device again(KEEP);
  again.start();
  CHECK(on_screen(again) == Uris({LINE_IN, NEWS, RADIO, MIX}));
  CHECK(again.settings.password() == d.settings.password());

  // The order of Sonos again, also after a restart.
  CHECK(send(again, "sonos").status == 200);
  CHECK(on_screen(again) == Uris({RADIO, MIX, NEWS, LINE_IN}));
  CHECK(has(again.get("/api/state").body, "],\"fav_order\":false,"));
  Device third(KEEP);
  third.start();
  CHECK(on_screen(third) == Uris({RADIO, MIX, NEWS, LINE_IN}));
}

UI_TEST(order_on_a_dial) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  // It reads only the system of its room.
  t->on_main([&] { d.settings.set_default_room("RINCON_K"); });
  favorites({RADIO, MIX, NEWS});
  CHECK(send(d, keys({NEWS, RADIO, MIX})).status == 200);
  auto r = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(on_page(r.body) == Uris({NEWS, RADIO, MIX}));
  // While the page is open, the reply waits for the new data here too.
  CHECK(send(d, keys({MIX, NEWS, RADIO})).status == 200);
  CHECK(on_page(d.get("/api/state").body) == Uris({MIX, NEWS, RADIO}));
}

// Where new, hidden and absent favorites go.
UI_TEST(order_keeps_places) {
  Device d;
  d.start();
  favorites({RADIO, MIX, NEWS});
  CHECK(send(d, keys({NEWS, MIX, RADIO})).status == 200);
  // New ones: at the end, as Sonos has them. Sonos also changes its own order.
  favorites({TV, RADIO, JAZZ, MIX, NEWS});
  CHECK(on_screen(d) == Uris({NEWS, MIX, RADIO, TV, JAZZ}));

  // A hidden one stays in the list of the page, and has its place again.
  d.set("fav:" + key(MIX), "1");
  CHECK(on_page(d.state()) == Uris({NEWS, MIX, RADIO, TV, JAZZ}));
  CHECK(d.settings.favorite_hidden(MIX));
  d.set("fav:" + key(MIX), "0");
  CHECK(on_screen(d) == Uris({NEWS, MIX, RADIO, TV, JAZZ}) && !d.settings.favorite_hidden(MIX));

  // Away: another order in the meantime does not take its place.
  favorites({TV, RADIO, JAZZ, NEWS});
  CHECK(on_screen(d) == Uris({NEWS, RADIO, TV, JAZZ}));
  CHECK(send(d, keys({JAZZ, NEWS, RADIO, TV})).status == 200);
  favorites({});
  CHECK(on_screen(d).empty());
  favorites({TV, RADIO, JAZZ, MIX, NEWS});
  CHECK(on_screen(d) == Uris({JAZZ, NEWS, MIX, RADIO, TV}));
}

// Two open pages: the last one wins, and what it does not know stays.
UI_TEST(order_from_two_pages) {
  Device d;
  d.start();
  favorites({RADIO, MIX, NEWS});
  CHECK(send(d, keys({MIX, RADIO, NEWS})).status == 200);
  CHECK(send(d, keys({NEWS, RADIO, MIX})).status == 200);
  CHECK(on_screen(d) == Uris({NEWS, RADIO, MIX}));
  favorites({JAZZ, RADIO, MIX, NEWS});
  // The first page knows the new one and gives it a place, the old one not.
  CHECK(send(d, keys({RADIO, JAZZ, NEWS, MIX})).status == 200);
  CHECK(send(d, keys({MIX, NEWS, RADIO})).status == 200);
  CHECK(on_screen(d) == Uris({MIX, NEWS, RADIO, JAZZ}));
  // A page from before a favorite went away.
  favorites({MIX, NEWS});
  CHECK(send(d, keys({RADIO, NEWS, MIX, JAZZ})).status == 200);
  CHECK(on_screen(d) == Uris({NEWS, MIX}));
}

// One address in two households is one key, on the page and in the order.
UI_TEST(order_same_address_twice) {
  Device d;
  d.start();
  favorites({RADIO, MIX, RADIO, NEWS});
  CHECK(on_page(d.state()) == Uris({RADIO, MIX, NEWS}));
  CHECK(send(d, keys({NEWS, RADIO, MIX})).status == 200);
  CHECK(on_screen(d) == Uris({NEWS, RADIO, RADIO, MIX}));
  CHECK(on_page(d.get("/api/state").body) == Uris({NEWS, RADIO, MIX}));
}

UI_TEST(order_bad_requests) {
  Device d;
  d.start();
  favorites({RADIO, MIX, NEWS});
  const Uris before = {NEWS, MIX, RADIO};
  CHECK(send(d, keys(before)).status == 200);
  const auto saved = flash();
  const std::string one = key(RADIO), two = key(MIX);
  std::string too_many;
  for (int i = 0; i <= 256; i++)
    too_many += key("x-test:" + std::to_string(i));
  for (const std::string &body :
       {std::string(), std::string("0"), one.substr(1), one + two.substr(1), one + two + "0", one + two + one,
        one + "0x12abcd", one + "+1234567", one + " 1234567", one + "-1234567", one + "g1234567",
        one + std::string(8, '\0'), one + "," + two, std::string("sonos "), std::string("SONOS"), std::string("son"),
        too_many, std::string(100000, 'a')}) {
    auto r = send(d, body);
    CHECK(r.status == 400 && r.body == "Bad request.");
  }
  // As a form it has no body for us, and the other address does not know it.
  CHECK(send(d, one + two, "application/x-www-form-urlencoded").status == 400);
  CHECK(send(d, "k=" + one, "application/x-www-form-urlencoded").status == 400);
  d.set("fav_order", one + two);
  CHECK(d.web.request({.url = "/api/fav_order", .headers = {{"Cookie", d.cookie()}}}).status == 0);
  CHECK(on_screen(d) == before && flash() == saved);
}

// A request that ended in the middle leaves nothing for the next one.
UI_TEST(order_cut_request) {
  Device d;
  d.start();
  favorites({RADIO, MIX});
  const std::string body = keys({MIX, RADIO});
  auto cut = d.request({.method = "POST",
                        .url = "/api/fav_order",
                        .headers = {{"Cookie", d.cookie()}},
                        .type = "text/plain",
                        .body = body,
                        .parts = {8},
                        .stop_after = 8});
  CHECK(cut.status == 400);
  CHECK(send(d, body).status == 200);
  CHECK(on_screen(d) == Uris({MIX, RADIO}));
  CHECK(send(d, "sonos").status == 200);
  cut = d.request({.method = "POST",
                   .url = "/api/fav_order",
                   .headers = {{"Cookie", d.cookie()}},
                   .type = "text/plain",
                   .body = body,
                   .parts = {8},
                   .stop_after = 8});
  CHECK(send(d, "").status == 400);
  CHECK(on_screen(d) == Uris({RADIO, MIX}));
  CHECK(send(d, body, "text/plain", {1, 6, 3}).status == 200);
  CHECK(on_screen(d) == Uris({MIX, RADIO}));
}

UI_TEST(order_needs_the_sign_in) {
  struct Peek : PanelSettings {
    static auto body() { return &Peek::order_body_; }
  };
  Device d;
  d.start();
  favorites({RADIO, MIX});
  for (const std::string &cookie : {std::string(), "sonos_panel=" + d.settings.token() + "a"})
    for (const std::string &body : {keys({MIX, RADIO}), std::string("sonos")})
      for (const std::vector<size_t> &parts : {std::vector<size_t>{}, std::vector<size_t>{8}}) {
        auto r = d.request({.method = "POST",
                            .url = "/api/fav_order",
                            .headers = {{"Cookie", cookie}},
                            .type = "text/plain",
                            .body = body,
                            .parts = parts});
        CHECK(r.status == 401 && r.body == "Sign in first.");
        // It takes no RAM, and leaves nothing for a request with a sign-in.
        CHECK((d.settings.*Peek::body()).empty());
        CHECK(send(d, "").status == 400);
      }
  CHECK(on_screen(d) == Uris({RADIO, MIX}) && flash().empty());
  // Nor can a page of another site do it.
  auto r = d.request({.method = "POST",
                      .url = "/api/fav_order",
                      .headers = {{"Cookie", d.cookie()}, {"Host", "192.0.2.10"}, {"Origin", "http://example.com"}},
                      .type = "text/plain",
                      .body = keys({MIX, RADIO})});
  CHECK(r.status == 403 && on_screen(d) == Uris({RADIO, MIX}));
}

// Nothing goes to the flash when nothing changed.
UI_TEST(order_writes_only_changes) {
  Device d;
  d.start();
  int changes = 0;
  d.settings.add_on_change_callback([&changes] { changes++; });
  favorites({RADIO, MIX});
  CHECK(send(d, "sonos").status == 200);  // it has none
  CHECK(flash().empty() && changes == 0);
  CHECK(send(d, keys({MIX, RADIO})).status == 200);
  CHECK(!flash().empty() && changes == 1);
  to_flash({1});  // a write would replace this
  CHECK(send(d, keys({MIX, RADIO})).status == 200);
  CHECK(flash() == std::vector<uint8_t>{1} && changes == 1);
}

UI_TEST(order_not_saved) {
  Device d;
  d.start();
  favorites({RADIO, MIX, NEWS});
  CHECK(send(d, keys({MIX, RADIO, NEWS})).status == 200);
  chip::nvs.full = true;
  for (const std::string &body : {keys({NEWS, RADIO, MIX}), std::string("sonos")}) {
    auto r = send(d, body);
    CHECK(r.status == 500 && r.body == "Not saved.");
    // The page and the screens keep what a restart gives.
    CHECK(on_screen(d) == Uris({MIX, RADIO, NEWS}));
    CHECK(on_page(d.get("/api/state").body) == Uris({MIX, RADIO, NEWS}));
  }
  chip::nvs.full = false;
  CHECK(send(d, keys({NEWS, RADIO, MIX})).status == 200);
}

// Another component's setting is not written, but the order is: a restart
// gives the new one, so the page and the screens have it too.
UI_TEST(order_saved_but_not_another_setting) {
  Device d;
  d.start();
  favorites({RADIO, MIX, NEWS});
  chip::nvs.fail_sync = true;
  CHECK(!esphome::global_preferences->sync());
  CHECK(send(d, keys({NEWS, RADIO, MIX})).status == 200);
  CHECK(on_screen(d) == Uris({NEWS, RADIO, MIX}));
  Device again(KEEP);
  again.start();
  CHECK(on_screen(again) == Uris({NEWS, RADIO, MIX}));
  // Not written at all: the old one stays.
  chip::nvs.full = true;
  CHECK(send(d, "sonos").status == 500);
  CHECK(on_screen(d) == Uris({NEWS, RADIO, MIX}));
}

// Saved, but no RAM for the new data: the page gets none, not the old order.
UI_TEST(order_saved_short_of_ram) {
  Device d;
  d.start();
  favorites({RADIO, MIX});
  CHECK(on_page(d.state()) == Uris({RADIO, MIX}));
  sonos_core::memory_for_test = [](size_t, size_t) { return false; };
  CHECK(send(d, keys({MIX, RADIO})).status == 200);
  CHECK(d.get("/api/state").body.empty());
  sonos_core::memory_for_test = nullptr;
  CHECK(on_page(d.state()) == Uris({MIX, RADIO}));
}

// The main loop does not run: the reply says so, and the order does not come later.
UI_TEST(order_device_busy) {
  Device d;
  d.start();
  favorites({RADIO, MIX});
  CHECK(send(d, keys({MIX, RADIO})).status == 200);
  const auto saved = flash();
  auto r = d.web.request({.method = "POST",
                          .url = "/api/fav_order",
                          .headers = {{"Cookie", d.cookie()}},
                          .type = "text/plain",
                          .body = keys({RADIO, MIX})});
  CHECK(r.status == 503);
  d.loop();
  CHECK(on_screen(d) == Uris({MIX, RADIO}) && flash() == saved);
  CHECK(send(d, keys({RADIO, MIX})).status == 200);
  CHECK(on_screen(d) == Uris({RADIO, MIX}));
}

// A long list, and the longest where each one has a place.
UI_TEST(order_long_lists) {
  Device d;
  d.start();
  for (const size_t n : {70, 256}) {
    Uris uris;
    for (size_t i = 0; i < n; i++)
      uris.push_back("x-test:" + std::to_string(i));
    favorites(uris);
    std::reverse(uris.begin(), uris.end());
    CHECK(send(d, keys(uris)).status == 200);
    CHECK(on_screen(d) == uris);
    CHECK(on_page(d.get("/api/state").body) == uris);
    Device again(KEEP);
    again.start();
    CHECK(on_screen(again) == uris);
  }
}

// With no room for a new one, the one that the speakers do not have goes.
UI_TEST(order_full) {
  Device d;
  d.start();
  Uris uris;
  for (int i = 0; i < 256; i++)
    uris.push_back("x-test:" + std::to_string(i));
  favorites(uris);
  std::reverse(uris.begin(), uris.end());
  CHECK(send(d, keys(uris)).status == 200);
  const Uris all = uris;
  uris.erase(uris.begin() + 9);
  uris.insert(uris.begin(), JAZZ);
  favorites(uris);
  CHECK(send(d, keys(uris)).status == 200);
  // It is back, at the end; all others have their places.
  Uris now = all;
  now.push_back(JAZZ);
  favorites(now);
  uris.push_back(all[9]);
  CHECK(on_screen(d) == uris);
}

// Bytes that are no order of ours, or a broken one.
UI_TEST(order_bad_flash) {
  Uris uris;
  std::vector<uint8_t> good;
  {
    Device d;
    d.start();
    favorites({RADIO, MIX, NEWS});
    CHECK(send(d, keys({NEWS, MIX, RADIO})).status == 200);
    good = flash();
    CHECK(good.size() == 8 + 256 * 5);
  }
  auto loaded = [](const std::vector<uint8_t> &bytes) {
    to_flash(bytes);
    Device d(KEEP);
    d.start();
    return on_screen(d);
  };
  CHECK(loaded(good) == Uris({NEWS, MIX, RADIO}));
  auto bad = good;
  bad[0] ^= 1;  // the magic
  CHECK(loaded(bad) == Uris({RADIO, MIX, NEWS}));
  CHECK(loaded(std::vector<uint8_t>(good.begin(), good.end() - 4)) == Uris({RADIO, MIX, NEWS}));
  bad = good;
  std::fill(bad.begin() + 4, bad.begin() + 8, 0xFF);  // the count
  CHECK(loaded(bad) == Uris({NEWS, MIX, RADIO}));
}

}  // namespace
