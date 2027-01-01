// The Sonos systems on the page, and after a restart. With "two_systems" in the
// name of a test there is an S1 system with one room, Office.
#include <atomic>
#include <chrono>

#include "device.h"

#include "esphome/components/sonos/clock.h"

using namespace settings;

namespace {

sonos_core::Controller &controller() { return t->sonos()->controller(); }

bool rooms_are(size_t count) {
  return t->until([count] {
    size_t n = 0;
    controller().read([&n](const sonos_core::State &s) { n = s.rooms.size(); });
    return n == count;
  });
}

bool here(size_t systems) {
  return t->until([systems] {
    size_t n = 0;
    for (const auto &s : controller().systems())
      n += s.here && s.rooms > 0;
    return n == systems;
  });
}

// The controller as after a restart: it knows only what the settings give it.
void forget_all() {
  CHECK(t->quiet());  // the last change is saved
  std::map<uint32_t, std::vector<uint8_t>> saved;
  {
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    saved = chip::nvs.blobs;
  }
  controller().set_systems({});
  t->on_main([] {});
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  chip::nvs.blobs = saved;
}

// The data for the page of a Dial, once it has `part`.
std::string dial_state(Device &d, const std::string &part) {
  std::string body;
  t->until([&] {
    t->advance(3000);
    body = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}}).body;
    return has(body, part);
  });
  return body;
}

const std::string ONE = "{\"place\":0,\"name\":\"S2: Bath, Kitchen\",\"note\":\"\",\"used\":true,\"on\":true,\"can\":";
const std::string TWO = "{\"place\":1,\"name\":\"S1: Office\",\"note\":\"\",\"used\":true,\"on\":";

// One system on the Panel: nothing about it on the page. It is saved.
UI_TEST(settings_systems_one) {
  Device d;
  d.start();
  CHECK(rooms_are(2));
  CHECK(!has(d.state(), "system") && !has(d.state(), "rooms_known"));
  CHECK(here(1));
  d.loop();
  const sonos_core::SonosSystem was = controller().systems()[0];
  forget_all();
  Device again(KEEP);
  again.start();
  const sonos_core::SonosSystem now = controller().systems()[0];
  CHECK(now.household == "Sonos_H1" && now.type == 2 && now.on && !now.must_save(was) && now.rooms == 2);
  CHECK(now.names == was.names && now.speakers == (std::vector<std::string>{"RINCON_B", "RINCON_K"}));
}

UI_TEST(settings_two_systems) {
  Device d;
  d.start();
  CHECK(rooms_are(3) && here(2));
  std::string s = d.state();
  CHECK(has(s, "\"systems\":[" + ONE + "true}," + TWO + "true,\"can\":true}]"));
  CHECK(has(s, "\"name\":\"Bath\",\"note\":\"\",\"system\":\"S2\",\"shown\":true}"));
  CHECK(has(s, "\"name\":\"Office\",\"note\":\"\",\"system\":\"S1\",\"shown\":true}"));

  // Off: the rooms go away, and a default room in it too.
  d.set("default_room", "RINCON_K");
  d.set("system:1", "0");
  CHECK(d.settings.default_room() == "RINCON_K" && rooms_are(2));
  s = d.state();
  CHECK(has(s, ONE + "false}") && has(s, TWO + "false,\"can\":true}") && !has(s, "Office\",\"note\":\"\",\"system\""));
  d.set("system:0", "0");  // the last one that is on
  CHECK(has(d.state(), ONE + "false}"));
  d.set("system:1", "1");
  CHECK(rooms_are(3));
  d.set("default_room", "RINCON_O");
  d.set("system:1", "0");
  CHECK(d.settings.default_room().empty() && rooms_are(2));

  // After a restart it is still off.
  forget_all();
  Device again(KEEP);
  again.start();
  const auto now = controller().systems();
  CHECK(now[1].household == "Sonos_H2" && now[1].type == 1 && !now[1].on && now[0].on);
}

UI_TEST(settings_two_systems_forget) {
  Device d;
  d.start();
  CHECK(rooms_are(3) && here(2));
  d.set("default_room", "RINCON_O");
  d.set("forget:1", "1");
  CHECK(d.settings.default_room().empty() && rooms_are(2));
  const std::string s = d.state();
  CHECK(has(s, "{\"place\":1,\"name\":\"Removed\",\"note\":\"You removed a Sonos system here. This device does not use it.\","
               "\"used\":false,\"on\":false,\"can\":false}"));
  Device again(KEEP);
  again.start();
  CHECK(controller().systems()[1].forgotten != 0 && rooms_are(2));
  again.set("use_again:1", "1");
  CHECK(rooms_are(3) && here(2));
  CHECK(has(again.state(), TWO + "true,\"can\":true}"));
}

// The flash takes nothing for a while: the change is saved later.
UI_TEST(settings_two_systems_save_fails) {
  Device d;
  d.start();
  CHECK(rooms_are(3) && here(2));
  CHECK(t->quiet());
  chip::nvs.full = true;
  d.set("system:1", "0");
  CHECK(rooms_are(2));
  CHECK(t->quiet());
  chip::nvs.full = false;
  for (int i = 0; i < 4; i++)
    t->advance(10000);
  CHECK(t->quiet());
  forget_all();
  Device again(KEEP);
  again.start();
  const auto now = controller().systems();
  CHECK(now[1].household == "Sonos_H2" && !now[1].on && now[0].on);
}

// The default room has no power and is in no list when its system goes off.
UI_TEST(settings_two_systems_room_without_power) {
  Device d;
  d.start();
  CHECK(rooms_are(3) && here(2));
  d.set("default_room", "RINCON_K");
  t->net.with("RINCON_K", [](fake::Speaker &x) {
    x.household = "Sonos_GONE";
    x.dead = true;
  });
  t->net.leave("RINCON_B");  // the others say so in a new list
  CHECK(rooms_are(2));
  // The other system: the room can come back.
  d.set("system:1", "0");
  CHECK(d.settings.default_room() == "RINCON_K");
  d.set("system:1", "1");
  CHECK(rooms_are(2));
  d.set("system:0", "0");
  CHECK(d.settings.default_room().empty());
}

// Keys that name no place change nothing.
UI_TEST(settings_two_systems_wrong_keys) {
  Device d;
  d.start();
  CHECK(rooms_are(3) && here(2));
  const std::string before = d.state();
  for (const char *key : {"system:2", "system:", "system:01", "system", "forget:9", "forget:-1", "use_again:x", "system:/"})
    CHECK(d.set(key, "0") == 200);
  CHECK(d.state() == before);
}

// 33 rooms in one system: 32 of them show, and the other system is off.
UI_TEST(settings_two_systems_too_many) {
  Device d;
  d.start();
  CHECK(rooms_are(32) && here(2));
  const std::string note = "Together they have 33 rooms. This panel can show 32.";
  const auto now = controller().systems();
  const int off = now[0].on ? 1 : 0;
  CHECK(now[1 - off].on && !now[off].on && now[off].too_many);
  std::string s = d.state();
  CHECK(has(s, "\"note\":\"" + note + "\",\"used\":true,\"on\":false,\"can\":false}"));
  CHECK(has(s, "S2: Bath, Kitchen and 30 more"));
  d.set("system:" + std::to_string(off), "1");
  CHECK(d.state() == s);
}

// Moves the clock of the controller to its next search.
std::atomic<int64_t> skipped{0};
int64_t moved_clock() {
  using namespace std::chrono;
  // real time: the clock of the controller runs, and the test can move it forward
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + skipped;
}

// Both are S2: the second one is not used, and the page says how to use it.
UI_TEST(settings_two_systems_same_type) {
  sonos_core::clock_for_test = moved_clock;
  Device d;
  d.start();
  CHECK(rooms_are(2));
  CHECK(t->until([] { return controller().systems()[0].other_seen; }));
  const std::string note = "Another S2 system is on this network. To use that one, forget this one.";
  std::string s = d.state();
  CHECK(has(s, "\"name\":\"S2: Bath, Kitchen\",\"note\":\"" + note + "\",\"used\":true,\"on\":true,\"can\":false}]"));
  CHECK(!has(s, "Sonos_") && !has(s, "\"system\":"));
  for (const char *u : {"RINCON_K", "RINCON_B"})
    t->net.with(u, [](fake::Speaker &x) { x.dead = true; });
  CHECK(t->until([] {
    skipped += 60000;
    return !controller().systems()[0].here;
  }));
  CHECK(has(d.state(), "\"note\":\"It does not answer. " + note + "\""));
  d.set("forget:0", "1");
  CHECK(rooms_are(1) && here(1));
  CHECK(controller().view("RINCON_O").found);
  s = d.state();
  // The one that was removed can still come back.
  CHECK(has(s, "\"name\":\"Removed\"") && has(s, "\"name\":\"S2: Office\",\"note\":\"\""));
}

// The Dial: the choice has all rooms of the system that is on, and the
// controller only the one that is chosen.
UI_TEST(settings_dial_two_systems) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  std::string s = dial_state(d, "\"rooms_known\":true");
  CHECK(has(s, "\"rooms\":[{\"uuid\":\"RINCON_B\",\"name\":\"Bath\",\"note\":\"\",\"shown\":true},"
               "{\"uuid\":\"RINCON_K\",\"name\":\"Kitchen\",\"note\":\"\",\"shown\":true}],\"favs\":[]"));
  CHECK(has(s, "\"rooms_known\":true,\"rooms_more\":0,\"favs_more\":0"));
  CHECK(here(2));
  s = dial_state(d, TWO);
  CHECK(has(s, ONE + "true}," + TWO + "false,\"can\":true}]"));
  d.set("default_room", "RINCON_K");
  CHECK(rooms_are(1));
  CHECK(controller().view("RINCON_K").found);
  // The other system: no room is chosen any more, and the list is new.
  d.set("system:1", "1");
  CHECK(d.settings.default_room().empty() && !controller().room_choices().known);
  s = dial_state(d, "Office\",\"note\":\"\",\"shown\"");
  CHECK(has(s, "\"rooms\":[{\"uuid\":\"RINCON_O\"") && !has(s, "RINCON_K") && has(s, "\"default_room\":\"\""));
  CHECK(has(s, TWO + "true,\"can\":true}"));
  d.set("default_room", "RINCON_O");
  CHECK(t->until([] { return controller().view("RINCON_O").found; }));
  CHECK(rooms_are(1));
}

// The Dial can forget the only system too: it can be the wrong one.
UI_TEST(settings_dial_one_system) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  std::string s = dial_state(d, "\"systems\"");
  s = dial_state(d, "S2: Bath, Kitchen");
  CHECK(has(s, "\"systems\":[" + ONE + "false}]"));
  d.set("default_room", "RINCON_K");
  CHECK(rooms_are(1));
  d.set("forget:0", "1");
  CHECK(d.settings.default_room().empty());
  s = dial_state(d, "\"name\":\"Removed\"");
  CHECK(has(s, "\"rooms\":[]") && rooms_are(0));
}

// A version without the systems saved only the room: it stays, and its system
// takes a place.
UI_TEST(settings_two_systems_after_update) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  d.set("default_room", "RINCON_O");
  {
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    CHECK(chip::nvs.blobs.erase(esphome::fnv1_hash("panel_settings_systems")) <= 1);
  }
  Device again(KEEP);
  again.settings.set_dial(true);
  again.start();
  CHECK(again.settings.default_room() == "RINCON_O");
  CHECK(t->until([] { return controller().view("RINCON_O").found; }));
  const auto now = controller().systems();
  CHECK((now[0].household == "Sonos_H2" && now[0].on) || (now[1].household == "Sonos_H2" && now[1].on));
}

}  // namespace
