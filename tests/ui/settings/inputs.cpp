// The line-in and TV inputs in the list of favorites.
#include "device.h"

#include <algorithm>

#include "esphome/components/sonos/memory.h"
#include "esphome/components/sonos/model.h"

using namespace settings;
using esphome::panel_settings::PanelSettings;

namespace {

const std::string K = "RINCON_K", B = "RINCON_B", O = "RINCON_O";
const std::string RADIO = "x-test:radio", MIX = "x-test:mix";
const std::string LINE_IN = "x-rincon-stream:", TV = "x-sonos-htastream:";

std::string key(const std::string &uri) {
  char buf[16];
  snprintf(buf, sizeof buf, "%08x", (unsigned) PanelSettings::uri_hash(uri));
  return buf;
}

// Two favorites, and inputs on these speakers, which restart for it.
void speakers(const std::vector<std::string> &with_line_in, const std::vector<std::string> &with_tv, size_t rows) {
  CHECK(t->quiet());
  t->net.set_favorites("Sonos_H1", {{"FV:2/1", "Radio", RADIO, "instantPlay", "", "Service", ""},
                                    {"FV:2/2", "Mix", MIX, "instantPlay", "", "Service", ""}});
  for (const auto &u : with_line_in)
    t->net.with(u, [](fake::Speaker &s) {
      s.line_in = true;
      s.boot_seq++;
    });
  for (const auto &u : with_tv)
    t->net.with(u, [](fake::Speaker &s) { s.tv = true; });
  for (const auto &u : {K, B})
    t->net.with(u, [](fake::Speaker &s) { s.boot_seq++; });
  t->net.send_topology("Sonos_H1");
  if (with_line_in.size() == 3)
    t->net.send_topology("Sonos_H2");
  CHECK(t->until([rows] {
    size_t n = 0;
    t->sonos()->controller().read([&n](const sonos_core::State &s) {
      n = s.all_inputs().size();
      for (const auto &f : s.favorites)
        n += f.uri == RADIO || f.uri == MIX;
    });
    return n == rows;
  }));
}

// "key title, subtitle, kind of input, switch" of each row.
std::vector<std::string> rows(const std::string &state) {
  std::vector<std::string> out;
  const size_t from = state.find("\"favs\":["), to = state.find("],\"fav_order\"");
  auto value = [](const std::string &row, const std::string &name) {
    const size_t at = row.find("\"" + name + "\":\"");
    if (at == std::string::npos)
      return std::string("-");
    const size_t start = at + name.size() + 4;
    return row.substr(start, row.find('"', start) - start);
  };
  for (size_t at = from; (at = state.find("{\"key\"", at)) < to; at++) {
    const std::string row = state.substr(at, state.find('}', at) - at);
    if (row.find("RINCON") != std::string::npos || row.find("Radio") != std::string::npos || row.find("Mix") != std::string::npos ||
        value(row, "input") != "-")
      out.push_back(value(row, "t") + ", " + value(row, "svc") + ", " + value(row, "input") +
                    (row.find("\"shown\":true") != std::string::npos ? "" : ", off"));
  }
  return out;
}

using Rows = std::vector<std::string>;

std::string body(const std::vector<std::string> &uris) {
  std::string out;
  for (const auto &uri : uris)
    out += key(uri);
  return out;
}

Device::Reply send(Device &d, const std::vector<std::string> &uris) {
  return d.request({.method = "POST",
                    .url = "/api/fav_order",
                    .headers = {{"Cookie", d.cookie()}},
                    .type = "text/plain",
                    .body = body(uris)});
}

// "two_systems" in the name of a test adds Office in a second system.
UI_TEST(inputs_of_two_systems) {
  Device d;
  d.start();
  t->net.with(B, [](fake::Speaker &s) { s.input_name = "Tape \"2\" <b>"; });
  speakers({K, B, O}, {B}, 6);
  const std::string s = d.state();
  // At the end, of both systems. Also the TV, which only the group of its speaker can play.
  const auto list = rows(s);
  CHECK(list.size() == 6 && list[0] == "Radio, Service, -" && list[1] == "Mix, Service, -");
  CHECK(has(s, "\"t\":\"Tape \\\"2\\\" <b>\",\"svc\":\"Line-in \xC2\xB7 "));
  CHECK(has(s, "\"key\":\"" + key(TV + B + ":spdif") + "\",\"t\":\"TV\",\"svc\":\""));
  CHECK(has(s, "\"key\":\"" + key(LINE_IN + O) + "\"") && has(s, "\"input\":\"line\"") && has(s, "\"input\":\"tv\""));
  // The switch: an input is hidden as a favorite is, also after a restart.
  CHECK(d.set("fav:" + key(LINE_IN + K), "1") == 200);
  CHECK(d.settings.favorite_hidden(LINE_IN + K) && !d.settings.favorite_hidden(LINE_IN + B));
  const auto off = rows(d.state());
  CHECK(std::count_if(off.begin(), off.end(), [](const std::string &r) { return has(r, ", off"); }) == 1);
  Device again(KEEP);
  again.start();
  CHECK(again.settings.favorite_hidden(LINE_IN + K));
  CHECK(again.set("fav:" + key(LINE_IN + K), "0") == 200 && !again.settings.favorite_hidden(LINE_IN + K));
}

UI_TEST(inputs_none) {
  Device d;
  d.start();
  speakers({}, {}, 2);
  CHECK(rows(d.state()) == (Rows{"Radio, Service, -", "Mix, Service, -"}) && !has(d.state(), "\"input\""));
}

UI_TEST(inputs_dragged) {
  Device d;
  d.start();
  speakers({K}, {B}, 4);
  const std::string line_in = LINE_IN + K, tv = TV + B + ":spdif";
  const auto before = rows(d.state());
  CHECK(before.size() == 4);
  CHECK(send(d, {line_in, RADIO, tv, MIX}).status == 200);
  CHECK(rows(d.get("/api/state").body) == (Rows{before[2].find("TV") == 0 ? before[3] : before[2], before[0],
                                               before[2].find("TV") == 0 ? before[2] : before[3], before[1]}));
  // The speaker does not answer, as in state.cpp: the row stays, and says so.
  t->net.with(B, [](fake::Speaker &s) { s.dead = true; });
  auto offline = [] { return !t->sonos()->controller().view(B).room.online; };
  for (int i = 0; i < 3 && !offline(); i++) {
    t->sonos()->controller().set_room_volume(B, 10 + i);
    t->until(offline);
  }
  CHECK(offline());
  const auto away = rows(d.state());
  CHECK(away.size() == 4 && away[2].rfind("TV, ", 0) == 0 && has(away[2], "Offline"));
}

// 256 places, and all but two of them for favorites that are away. An input
// that is known keeps its place, and one of those goes.
UI_TEST(inputs_keep_their_place) {
  Device d;
  d.start();
  speakers({K}, {B}, 4);
  const std::string line_in = LINE_IN + K, tv = TV + B + ":spdif";
  std::vector<std::string> full;
  for (int i = 0; i < 254; i++)
    full.push_back("x-test:away" + std::to_string(i));
  full.push_back(line_in);
  full.push_back(tv);
  CHECK(send(d, full).status == 200);
  // Three times: each one counts who is away.
  for (const auto &order : {std::vector<std::string>{MIX, RADIO}, {RADIO, MIX}, {MIX, RADIO}})
    CHECK(send(d, order).status == 200);
  const auto list = rows(d.get("/api/state").body);
  CHECK(list.size() == 4);
  // A new favorite is after all that have a place, and so after the inputs.
  t->net.set_favorites("Sonos_H1", {{"FV:2/9", "Radio new", "x-test:new", "instantPlay", "", "Service", ""},
                                    {"FV:2/1", "Radio", RADIO, "instantPlay", "", "Service", ""}});
  CHECK(t->until([&d] { return has(d.state(), "Radio new"); }));
  const auto now = rows(d.state());
  CHECK(now.size() == 4 && now[3] == "Radio new, Service, -");
}

// The limit of hidden ones counts both.
UI_TEST(inputs_hidden_limit) {
  Device d;
  d.start();
  for (int i = 0; i < 63; i++)
    d.set("fav:" + key("x-test:" + std::to_string(i)), "1");
  d.set("fav:" + key(LINE_IN + K), "1");
  d.set("fav:" + key(TV + B + ":spdif"), "1");
  CHECK(d.settings.favorite_hidden(LINE_IN + K) && !d.settings.favorite_hidden(TV + B + ":spdif"));
}

// The Dial says what did not fit.
UI_TEST(inputs_on_a_dial) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  t->on_main([&] { d.settings.set_default_room(K); });
  sonos_core::memory_for_test = [](size_t block, size_t) { return block != 512; };
  CHECK(t->quiet());
  t->net.with(B, [](fake::Speaker &s) { s.line_in = true; });
  t->net.with(B, [](fake::Speaker &s) { s.boot_seq++; });
  t->net.send_topology("Sonos_H1");
  auto state = [&] { return d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}}).body; };
  CHECK(t->until([&] { return has(state(), "\"favs_more\":1"); }));
  sonos_core::memory_for_test = nullptr;
  t->net.with(B, [](fake::Speaker &s) { s.boot_seq++; });
  t->net.send_topology("Sonos_H1");
  CHECK(t->until([&] { return has(state(), "\"input\":\"line\"") && has(state(), "\"favs_more\":0"); }));
}

}  // namespace
