// The data that the page shows.
#include "device.h"

#include "esphome/components/sonos/memory.h"
#include "esphome/core/hal.h"

using namespace settings;

namespace {

// Whether `text` is one JSON value: brackets that match, strings with no bare
// control character and only the escapes of JSON.
bool json_shape(const std::string &text) {
  std::string open;
  bool in_string = false;
  for (size_t i = 0; i < text.size(); i++) {
    const unsigned char c = text[i];
    if (in_string) {
      if (c < 0x20)
        return false;
      if (c == '\\') {
        if (++i >= text.size() || strchr("\"\\/bfnrtu", text[i]) == nullptr)
          return false;
      } else if (c == '"') {
        in_string = false;
      }
    } else if (c == '"') {
      in_string = true;
    } else if (c == '{' || c == '[') {
      open += c == '{' ? '}' : ']';
    } else if (c == '}' || c == ']') {
      if (open.empty() || open.back() != static_cast<char>(c))
        return false;
      open.pop_back();
      if (open.empty() && i + 1 != text.size())
        return false;
    }
  }
  return open.empty() && !in_string && !text.empty();
}

std::string hash_of(const std::string &uri) {
  char key[16];
  snprintf(key, sizeof key, "%08x", (unsigned) esphome::panel_settings::PanelSettings::uri_hash(uri));
  return key;
}

bool refuse(size_t, size_t) { return false; }

fake::Favorite favorite(const std::string &id, const std::string &title, const std::string &uri) {
  fake::Favorite f{id, title, uri};
  f.art = "";
  return f;
}

// Sets the favorites and waits until the device has them.
void favorites(const std::vector<fake::Favorite> &list) {
  // A change before the first event of the favorites would not be noticed: that
  // event only tells the device which list it starts from.
  CHECK(t->quiet());
  t->net.set_favorites("Sonos_H1", list);
  CHECK(t->until([&list] {
    size_t n = 0;
    bool first = false;
    t->sonos()->controller().read([&](const sonos_core::State &s) {
      n = s.favorites.size();
      for (const auto &f : s.favorites)
        first = first || (!list.empty() && f.title == list[0].title);
    });
    return n == list.size() && (n == 0 || first);
  }));
}

// Waits until the device knows the two rooms.
void rooms_known() {
  CHECK(t->until([] {
    size_t n = 0;
    t->sonos()->controller().read([&n](const sonos_core::State &s) { n = s.rooms.size(); });
    return n == 2;
  }));
}

UI_TEST(settings_state_all) {
  Device d;
  d.settings.set_version("1.2.3");
  d.start();
  rooms_known();
  favorites({});
  chip::ip = chip::EXAMPLE_IP;
  const std::string expected =
      "{\"ip\":\"192.0.2.10\",\"version\":\"1.2.3\",\"rooms\":["
      "{\"uuid\":\"RINCON_B\",\"name\":\"Bath\",\"note\":\"\",\"shown\":true},"
      "{\"uuid\":\"RINCON_K\",\"name\":\"Kitchen\",\"note\":\"\",\"shown\":true}],"
      "\"favs\":[],\"fav_order\":false,\"default_room\":\"\",\"return_timeout\":60,\"dim_after\":120,\"upside_down\":0,"
      "\"album_set\":false,\"photos_after\":120,\"tz\":\"America/Chicago\",\"zones\":["
      "\"America/New_York\",\"America/Chicago\",\"America/Denver\",\"America/Phoenix\",\"America/Los_Angeles\","
      "\"America/Anchorage\",\"Pacific/Honolulu\",\"Europe/London\",\"Europe/Berlin\",\"UTC\"],"
      "\"updates\":true,\"update\":null,\"auto_update\":true,\"update_hour\":3}";
  CHECK(d.state() == expected);

  d.set("default_room", "RINCON_K");
  d.set("return_timeout", "0");
  d.set("dim_after", "30");
  d.set("upside_down", "1");
  d.set("photos_after", "600");
  d.set("album", "https://photos.example.com/album/#MadeUpAlbum123");
  d.set("tz", "Europe/Berlin");
  d.set("auto_update", "0");
  d.set("update_hour", "22");
  d.set("room:RINCON_B", "1");
  // The change itself makes new data, with no wait.
  const std::string now = d.get("/api/state").body;
  CHECK(has(now, "\"name\":\"Bath\",\"note\":\"\",\"shown\":false}"));
  CHECK(has(now, "\"name\":\"Kitchen\",\"note\":\"\",\"shown\":true}"));
  CHECK(has(now, "\"default_room\":\"RINCON_K\",\"return_timeout\":0,\"dim_after\":30,\"upside_down\":1,"
                 "\"album_set\":true,\"photos_after\":600,\"tz\":\"Europe/Berlin\""));
  CHECK(has(now, "\"auto_update\":false,\"update_hour\":22}"));
  // The link itself never goes to the page.
  CHECK(!has(now, "MadeUpAlbum123") && !has(now, "photos.example.com"));
  CHECK(!has(now, d.settings.password()) && !has(now, d.settings.token()));
}

UI_TEST(settings_state_text) {
  Device d;
  d.settings.set_version("1\"2\\3\n4\x01");
  d.start();
  rooms_known();
  t->net.rename("RINCON_K", "Sam's \"Den\" \\ \xF0\x9F\x8E\xB8");
  t->net.send_topology("Sonos_H1");
  CHECK(t->until([] {
    bool found = false;
    t->sonos()->controller().read([&found](const sonos_core::State &s) {
      for (const auto &r : s.rooms)
        found = found || has(r.name, "Den");
    });
    return found;
  }));
  fake::Favorite one = favorite("FV:2/1", "\"Quotes\" \\ and\ttab \xF0\x9F\x8E\xB5", "x-test:one");
  one.description = "Line\nend";
  one.art = "https://example.com/a.png?x=1&y=\"2\"";
  // The same address again, as a second household has it: one line on the page.
  favorites({one, favorite("FV:2/2", "Again", "x-test:one"), favorite("FV:2/3", "Other", "x-test:two")});
  const std::string s = d.state();
  CHECK(json_shape(s));
  CHECK(has(s, "\"version\":\"1\\\"2\\\\3\\u000a4\\u0001\""));
  // The names on the page have no emoji, as on the screen.
  CHECK(has(s, "\"name\":\"Sam's \\\"Den\\\" \\\\\","));
  CHECK(has(s, "{\"key\":\"" + hash_of("x-test:one") +
                   "\",\"t\":\"\\\"Quotes\\\" \\\\ and\\u0009tab \xF0\x9F\x8E\xB5\",\"svc\":\"Line\\u000aend\","
                   "\"art\":\"https://example.com/a.png?x=1&y=\\\"2\\\"?f=FV:2/1\",\"shown\":true}"));
  CHECK(!has(s, "Again") && has(s, "\"t\":\"Other\""));

  d.set("fav:" + hash_of("x-test:two"), "1");
  CHECK(has(d.get("/api/state").body,
            "\"t\":\"Other\",\"svc\":\"Radio\",\"art\":\"\",\"shown\":false}"));
}

UI_TEST(settings_state_notes) {
  Device d;
  d.start();
  rooms_known();
  t->net.with("RINCON_B", [](fake::Speaker &s) { s.dead = true; });
  // Offline is the second command without an answer, 5 s or more after the first.
  auto offline = [] { return !t->sonos()->controller().view("RINCON_B").room.online; };
  for (int i = 0; i < 3 && !offline(); i++) {
    t->sonos()->controller().set_room_volume("RINCON_B", 10 + i);
    t->until(offline);
  }
  CHECK(offline());
  CHECK(has(d.state(), "\"name\":\"Bath\",\"note\":\"Offline\""));
}

UI_TEST(settings_state_fixed_volume) {
  t->net.with("RINCON_B", [](fake::Speaker &s) { s.fixed = true; });
  Device d;
  d.start();
  CHECK(t->until([] { return t->sonos()->controller().view("RINCON_B").room.fixed_volume; }));
  CHECK(has(d.state(), "\"name\":\"Bath\",\"note\":\"Fixed volume\""));
}

UI_TEST(settings_state_dial) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  d.set("ring_group", "1");
  d.set("max_volume", "70");
  auto ask = [&d] { return d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}}).body; };
  CHECK(has(ask(), "\"upside_down\":0,\"dial\":true,\"ring_group\":1,\"max_volume\":70,\"album_set\":false"));
  // It is made again while the page asks.
  d.set("max_volume", "60");
  CHECK(has(d.get("/api/state").body, "\"max_volume\":60"));
  // 20 s with no request: the RAM is free again, and the next one waits.
  t->advance(21000);
  d.loop();
  d.loop();
  CHECK(d.get("/api/state").body.empty());
  CHECK(has(ask(), "\"max_volume\":60"));
}

// The web task can note a request just after the main loop read the clock, so
// that its time is ahead. That is not an old request.
UI_TEST(settings_dial_request_ahead_of_the_loop) {
  struct Peek : esphome::panel_settings::PanelSettings {
    static auto asked() { return &Peek::state_asked_; }
  };
  Device d;
  d.settings.set_dial(true);
  d.start();
  const Device::Reply first = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(json_shape(first.body));
  auto &asked = d.settings.*Peek::asked();
  t->on_main([&] {
    asked = esphome::millis() + 1000;  // far enough ahead for any computer
    d.settings.loop();
  });
  CHECK(asked != 0);
  CHECK(json_shape(d.get("/api/state").body));
}

// With the RAM short the page keeps the last data, and changes still apply.
UI_TEST(settings_state_short_of_ram) {
  Device d;
  d.start();
  rooms_known();
  const std::string before = d.state();
  CHECK(has(before, "\"return_timeout\":60"));
  sonos_core::memory_for_test = refuse;
  CHECK(d.set("return_timeout", "90") == 200);
  CHECK(d.set("default_room", "RINCON_B") == 200);
  CHECK(d.settings.return_timeout_s() == 90 && d.settings.default_room() == "RINCON_B");
  CHECK(d.state() == before);
  sonos_core::memory_for_test = nullptr;
  const std::string after = d.state();
  CHECK(has(after, "\"return_timeout\":90") && has(after, "\"default_room\":\"RINCON_B\""));
}

// How much it asks for: more for each room and favorite.
std::atomic<size_t> asked_block{0}, asked_total{0};

UI_TEST(settings_state_ram_asked) {
  Device d;
  d.start();
  rooms_known();
  auto measure = [&d] {
    sonos_core::memory_for_test = [](size_t block, size_t total) {
      if (total == 2 * block && block >= 2048) {
        asked_block = block;
        asked_total = total;
      }
      return true;
    };
    const std::string s = d.state();
    sonos_core::memory_for_test = nullptr;
    CHECK(asked_block >= s.size() && asked_total == 2 * asked_block);
    return asked_block.load();
  };
  favorites({});
  const size_t none = measure();
  fake::Favorite long_one = favorite("FV:2/1", std::string(400, 't'), "x-test:one");
  long_one.description = std::string(300, 'd');
  favorites({long_one});
  CHECK(measure() >= none + 700);
}

UI_TEST(settings_first_state_short_of_ram) {
  sonos_core::memory_for_test = refuse;
  Device d;
  d.start();
  auto r = d.get("/api/state");
  CHECK(r.status == 200 && r.body.empty());
  sonos_core::memory_for_test = nullptr;
  CHECK(json_shape(d.state()));
}

UI_TEST(settings_dial_first_state_short_of_ram) {
  sonos_core::memory_for_test = refuse;
  Device d;
  d.settings.set_dial(true);
  d.start();
  auto r = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(r.status == 200 && r.body.empty());
  sonos_core::memory_for_test = nullptr;
  r = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(json_shape(r.body));
}

// The speakers part gets the hidden rooms as a whole: a room comes back.
UI_TEST(settings_room_shown_again) {
  Device d;
  d.start();
  rooms_known();
  // Whether the room is in the lists of the screen.
  auto found = [](const char *uuid) {
    bool shown = false;
    t->sonos()->controller().read([&](const sonos_core::State &s) {
      const auto *room = s.room(uuid);
      shown = room != nullptr && !room->hidden;
    });
    return shown;
  };
  d.set("room:RINCON_K", "1");
  CHECK(!found("RINCON_K") && found("RINCON_B"));
  d.set("room:RINCON_B", "1");
  CHECK(!found("RINCON_B"));
  d.set("room:RINCON_K", "0");
  CHECK(found("RINCON_K") && !found("RINCON_B"));

  // And at the start.
  Device again(KEEP);
  t->sonos()->controller().set_hidden_rooms({});
  CHECK(found("RINCON_B"));
  again.start();
  CHECK(found("RINCON_K") && !found("RINCON_B"));
}

}  // namespace
