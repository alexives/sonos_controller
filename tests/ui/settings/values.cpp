// Each setting: what the page can send, and what is there after a restart.
#include "device.h"

#include <cstring>

#include "esphome/components/esphome/ota/ota_esphome.h"
#include "esphome/core/time.h"

using namespace settings;

namespace {

const char *const ALBUM = "https://photos.example.com/album/#MadeUpAlbum123";

UI_TEST(settings_defaults) {
  Device d;
  d.start();
  auto &s = d.settings;
  CHECK(s.return_timeout_s() == 60 && s.dim_after_s() == 120 && s.photos_after_s() == 120);
  CHECK(s.default_room().empty() && s.time_zone().empty() && s.album_link().empty());
  CHECK(!s.upside_down() && !s.ring_group() && s.max_volume() == 100);
  CHECK(s.auto_update() && s.update_hour() == 3);
}

UI_TEST(settings_times) {
  Device d;
  d.start();
  auto &s = d.settings;
  // key, and how to read it
  const std::pair<const char *, std::function<uint32_t(Device &)>> keys[] = {
      {"return_timeout", [](Device &x) { return x.settings.return_timeout_s(); }},
      {"dim_after", [](Device &x) { return x.settings.dim_after_s(); }},
      {"photos_after", [](Device &x) { return x.settings.photos_after_s(); }},
  };
  const std::pair<const char *, uint32_t> values[] = {
      {"45", 45},     {"0", 0},          {"1", 10},   {"9", 10},       {"10", 10},
      {"3600", 3600}, {"3601", 3600},    {"abc", 0},  {"99999999999999999999", 3600}, {"300", 300},
  };
  for (const auto &k : keys)
    for (const auto &v : values) {
      CHECK(d.set(k.first, v.first) == 200);
      CHECK(k.second(d) == v.second);
    }
  d.set("return_timeout", "11");
  d.set("dim_after", "22");
  d.set("photos_after", "33");
  Device again(KEEP);
  again.start();
  CHECK(again.settings.return_timeout_s() == 11);
  CHECK(again.settings.dim_after_s() == 22);
  CHECK(again.settings.photos_after_s() == 33);
  CHECK(s.return_timeout_s() == 11);
}

UI_TEST(settings_switches_and_hours) {
  Device d;
  d.start();
  auto &s = d.settings;
  d.set("upside_down", "1");
  CHECK(s.upside_down());
  d.set("upside_down", "yes");
  CHECK(!s.upside_down());
  d.set("upside_down", "1");

  d.set("auto_update", "0");
  CHECK(!s.auto_update() && s.update_hour() == 3);
  d.set("update_hour", "23");
  CHECK(!s.auto_update() && s.update_hour() == 23);
  d.set("update_hour", "24");
  CHECK(s.update_hour() == 0);
  d.set("update_hour", "27");
  CHECK(s.update_hour() == 3);
  d.set("update_hour", "17");

  // The Panel has no ring.
  d.set("ring_group", "1");
  d.set("max_volume", "40");
  CHECK(!s.ring_group() && s.max_volume() == 100);
  d.set("no_such_key", "1");

  Device again(KEEP);
  again.start();
  CHECK(again.settings.upside_down());
  CHECK(!again.settings.auto_update() && again.settings.update_hour() == 17);
  again.set("auto_update", "1");
  CHECK(again.settings.auto_update() && again.settings.update_hour() == 17);
}

UI_TEST(settings_dial_values) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  auto &s = d.settings;
  d.set("ring_group", "1");
  CHECK(s.ring_group());
  d.set("max_volume", "1");
  CHECK(s.max_volume() == 1);
  d.set("max_volume", "100");
  CHECK(s.max_volume() == 100);
  d.set("max_volume", "40");
  for (const char *bad : {"0", "101", "255", "306", "-1", "abc"}) {
    d.set("max_volume", bad);
    CHECK(s.max_volume() == 40);
  }
  Device again(KEEP);
  again.settings.set_dial(true);
  again.start();
  CHECK(again.settings.ring_group() && again.settings.max_volume() == 40);
  again.set("ring_group", "0");
  Device third(KEEP);
  third.settings.set_dial(true);
  third.start();
  CHECK(!third.settings.ring_group() && third.settings.max_volume() == 40);
}

UI_TEST(settings_rooms_and_favorites) {
  Device d;
  d.start();
  auto &s = d.settings;
  d.set("default_room", "RINCON_B");
  CHECK(s.default_room() == "RINCON_B");
  d.set("default_room", std::string(32, 'r'));  // no room has such a name
  CHECK(s.default_room() == "RINCON_B");
  d.set("default_room", std::string(31, 'r'));
  CHECK(s.default_room() == std::string(31, 'r'));
  d.set("default_room", "");
  CHECK(s.default_room().empty());
  d.set("default_room", "RINCON_B");

  d.set("room:RINCON_K", "1");
  CHECK(s.room_hidden("RINCON_K") && !s.room_hidden("RINCON_B"));
  d.set("room:" + std::string(32, 'r'), "1");
  CHECK(!s.room_hidden(std::string(32, 'r')));

  const std::string uri = "x-test:one", other = "x-test:two";
  char key[16];
  snprintf(key, sizeof key, "fav:%08x", (unsigned) esphome::panel_settings::PanelSettings::uri_hash(uri));
  d.set(key, "1");
  CHECK(s.favorite_hidden(uri) && !s.favorite_hidden(other));

  Device again(KEEP);
  again.start();
  CHECK(again.settings.default_room() == "RINCON_B");
  CHECK(again.settings.room_hidden("RINCON_K") && again.settings.favorite_hidden(uri));
  again.set("room:RINCON_K", "0");
  again.set(key, "0");
  CHECK(!again.settings.room_hidden("RINCON_K") && !again.settings.favorite_hidden(uri));
  Device third(KEEP);
  third.start();
  CHECK(!third.settings.room_hidden("RINCON_K") && !third.settings.favorite_hidden(uri));
}

// The saved settings have a fixed size: 24 hidden rooms and 64 favorites.
UI_TEST(settings_full_lists) {
  Device d;
  d.start();
  auto room = [](int i) { return "RINCON_" + std::to_string(100 + i); };
  auto uri = [](int i) { return "x-test:" + std::to_string(i); };
  auto hide = [&uri](Device &x, int i, bool hidden) {
    char key[16];
    snprintf(key, sizeof key, "fav:%08x", (unsigned) esphome::panel_settings::PanelSettings::uri_hash(uri(i)));
    x.set(key, hidden ? "1" : "0");
  };
  for (int i = 0; i < 25; i++)
    d.set("room:" + room(i), "1");
  for (int i = 0; i < 65; i++)
    hide(d, i, true);
  Device again(KEEP);
  again.start();
  for (int i = 0; i < 24; i++)
    CHECK(again.settings.room_hidden(room(i)));
  CHECK(!d.settings.room_hidden(room(24)) && !again.settings.room_hidden(room(24)));
  for (int i = 0; i < 64; i++)
    CHECK(d.settings.favorite_hidden(uri(i)) && again.settings.favorite_hidden(uri(i)));
  CHECK(!d.settings.favorite_hidden(uri(64)) && !again.settings.favorite_hidden(uri(64)));

  // One shown again makes room for another.
  hide(again, 0, false);
  hide(again, 64, true);
  Device third(KEEP);
  third.start();
  CHECK(!third.settings.favorite_hidden(uri(0)) && third.settings.favorite_hidden(uri(64)));

  chip::nvs.full = true;  // a full store does not lose the value on the device
  third.set("return_timeout", "77");
  CHECK(third.settings.return_timeout_s() == 77);
  chip::nvs.full = false;
  Device fourth(KEEP);
  fourth.start();
  CHECK(fourth.settings.return_timeout_s() == 60);
}

UI_TEST(settings_album_link) {
  Device d;
  d.start();
  auto &s = d.settings;
  d.set("album", std::string("  \t") + ALBUM + " \r\n");
  CHECK(s.album_link() == ALBUM);
  CHECK(d.set("album", std::string(200, 'a')) == 400);
  CHECK(s.album_link() == ALBUM);
  s.set_album_link(std::string(200, 'a'));
  CHECK(s.album_link() == ALBUM);
  Device again(KEEP);
  again.start();
  CHECK(again.settings.album_link() == ALBUM);
  again.set("album", std::string(199, 'a'));
  CHECK(again.settings.album_link() == std::string(199, 'a'));
  Device third(KEEP);
  third.start();
  CHECK(third.settings.album_link() == std::string(199, 'a'));
  third.set("album", "   ");
  CHECK(third.settings.album_link().empty());
  Device fourth(KEEP);
  fourth.start();
  CHECK(fourth.settings.album_link().empty());
}

UI_TEST(settings_bad_set) {
  Device d;
  d.start();
  CHECK(d.set("", "1") == 400);
  CHECK(d.post("/api/set", "v=1").status == 400);
  CHECK(d.set(std::string(81, 'k'), "1") == 400);
  CHECK(d.set(std::string(80, 'k'), "1") == 200);
  CHECK(d.set("default_room", std::string(200, 'v')) == 400);
  CHECK(d.set("default_room", std::string(199, 'v')) == 200);
  CHECK(d.settings.default_room().empty());
}

// Each change calls the others that show settings, one time.
UI_TEST(settings_change_callbacks) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  int calls = 0;
  d.settings.add_on_change_callback([&calls] { calls++; });
  const std::pair<const char *, const char *> changes[] = {
      {"default_room", "RINCON_B"}, {"return_timeout", "20"}, {"dim_after", "20"},   {"photos_after", "20"},
      {"album", ALBUM},             {"upside_down", "1"},     {"ring_group", "1"},   {"max_volume", "50"},
      {"tz", "Europe/Berlin"},      {"update_hour", "5"},     {"room:RINCON_K", "1"}, {"fav:1", "1"},
  };
  int expected = 0;
  for (const auto &c : changes) {
    d.set(c.first, c.second);
    CHECK(calls == ++expected);
    d.set(c.first, c.second);  // the same again is no change
    CHECK(calls == expected);
  }
}

UI_TEST(settings_change_password) {
  Device d;
  esphome::ESPHomeOTAComponent ota;
  d.settings.set_ota(&ota);
  d.settings.set_wifi_ap(true);
  d.start();
  auto ap_password = [] {
    std::string out;
    t->on_main([&out] { out = esphome::wifi::global_wifi_component->get_ap().get_password().str(); });
    return out;
  };
  const std::string first = d.settings.password(), token = d.settings.token(), cookie = d.cookie();
  CHECK(ota.password == first && ap_password() == first);

  const std::pair<std::string, std::string> refused[] = {
      {"current=wrong-password&next=madeup-pass-1", "current password is wrong"},
      {"next=madeup-pass-1", "current password is wrong"},
      {"current=" + first + "&next=seven77", "8 to 15"},
      {"current=" + first + "&next=sixteen-sixteen1", "8 to 15"},
      {"current=" + first, "8 to 15"},
      {"current=" + first + "&next=with+a+space", "no spaces"},
      {"current=" + first + "&next=umlaut-%C3%A4-pass", "no spaces"},
      {"current=" + first + "&next=madeup%7Fpass", "no spaces"},
      {"current=" + first + "&next=madeup%09pass", "no spaces"},
  };
  for (const auto &r : refused) {
    auto reply = d.post("/api/password", r.first);
    d.loop();
    CHECK(reply.status == 400 && has(reply.body, r.second) && reply.header("Set-Cookie").empty());
    CHECK(d.settings.password() == first && d.settings.token() == token);
  }

  for (const std::string &next : {std::string("!8chars~"), std::string("fifteen-fifteen")}) {
    const std::string before = d.settings.password(), old_cookie = d.cookie();
    auto reply = d.post("/api/password", "current=" + before + "&next=" + Device::encode(next));
    CHECK(reply.status == 200 && reply.body == "ok" && d.settings.password() == next);
    // This browser stays signed in; the others do not.
    CHECK(d.cookie() != old_cookie && reply.header("Set-Cookie") ==
                                          d.cookie() + "; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict");
    CHECK(d.web.request({.url = "/api/log", .headers = {{"Cookie", old_cookie}}}).status == 401);
    CHECK(d.web.request({.method = "POST", .url = "/login", .body = "password=" + before}).status == 401);
    d.loop();
    CHECK(ota.password == next && ap_password() == next);
    Device again(KEEP);
    again.start();
    CHECK(again.settings.password() == next && again.settings.token() == d.settings.token());
  }
  CHECK(d.web.request({.url = "/?token=" + token}).status == 401);
}

UI_TEST(settings_first_boot) {
  Device d;
  d.start();
  const std::string password = d.settings.password(), token = d.settings.token();
  CHECK(password.size() == 12 && token.size() == 20);
  for (char c : password + token)
    CHECK(strchr("abcdefghjkmnpqrstuvwxyz23456789", c) != nullptr);
  CHECK(d.settings.password_grouped() ==
        password.substr(0, 4) + " " + password.substr(4, 4) + " " + password.substr(8));
  CHECK(!d.settings.check_password("") && !d.settings.check_token(""));
  CHECK(d.settings.ap_name().find("Sonos Panel ") == 0 && d.settings.ap_name().size() == 16);
  Device other;
  other.start();
  CHECK(other.settings.password() != password && other.settings.token() != token);
  Device dial;
  dial.settings.set_dial(true);
  dial.start();
  CHECK(dial.settings.ap_name().find("Sonos Dial ") == 0);
}

// The saved block that holds `text`.
std::vector<uint8_t> *blob_with(const std::string &text) {
  for (auto &b : chip::nvs.blobs)
    if (std::search(b.second.begin(), b.second.end(), text.begin(), text.end()) != b.second.end())
      return &b.second;
  return nullptr;
}

UI_TEST(settings_damaged_store) {
  Device d;
  d.start();
  d.set("return_timeout", "25");
  const std::string password = d.settings.password(), token = d.settings.token();
  std::vector<uint8_t> *blob = blob_with(password);
  CHECK(blob != nullptr);
  if (blob == nullptr)
    return;
  const std::vector<uint8_t> good = *blob;

  // No token: a new one, and the password stays.
  auto at = std::search(blob->begin(), blob->end(), token.begin(), token.end());
  std::fill(at, at + token.size(), 0);
  Device no_token(KEEP);
  no_token.start();
  CHECK(no_token.settings.password() == password && no_token.settings.token().size() == 20);
  CHECK(no_token.settings.token() != token && no_token.settings.return_timeout_s() == 25);

  // Not our data: as a first boot.
  *blob = good;
  (*blob)[0] ^= 0xFF;
  Device unknown(KEEP);
  unknown.start();
  CHECK(unknown.settings.password().size() == 12 && unknown.settings.password() != password);
  CHECK(unknown.settings.return_timeout_s() == 60);
}

// What a release before the volume limit saved: "SPO1", and a byte of no use.
UI_TEST(settings_old_dial_store) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  d.set("ring_group", "1");
  d.set("max_volume", "40");
  std::vector<uint8_t> *blob = blob_with("2OPS");
  CHECK(blob != nullptr);
  if (blob == nullptr)
    return;
  (*blob)[0] = '1';
  Device old(KEEP);
  old.settings.set_dial(true);
  old.start();
  CHECK(old.settings.ring_group() && old.settings.max_volume() == 100);
  // A limit of 0 or over 100 in the store is not taken.
  for (uint8_t bad : {0, 101}) {
    (*blob)[0] = '2';
    (*blob)[5] = bad;
    Device again(KEEP);
    again.settings.set_dial(true);
    again.start();
    CHECK(again.settings.ring_group() && again.settings.max_volume() == 100);
  }
}

// A zone that a later release does not know any more: the name stays, and the
// clock is left as it is.
UI_TEST(settings_unknown_saved_zone) {
  Device d;
  d.start();
  d.set("tz", "Europe/Berlin");
  std::vector<uint8_t> *blob = blob_with("Europe/Berlin");
  CHECK(blob != nullptr);
  if (blob == nullptr)
    return;
  const std::string known = "Europe/Berlin", unknown = "Europe/Atlant";
  std::copy(unknown.begin(), unknown.end(), std::search(blob->begin(), blob->end(), known.begin(), known.end()));
  CHECK(esphome::panel_settings::apply_zone("Pacific/Honolulu"));
  Device again(KEEP);
  again.start();
  CHECK(again.settings.time_zone() == unknown);
  CHECK(esphome::ESPTime::from_epoch_local(1768478400).hour == 2);  // 12:00 UTC
}

}  // namespace
