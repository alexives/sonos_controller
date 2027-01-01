#include "speakers.h"

#include <cstdlib>
#include <string>

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/sonos/memory.h"

#include "chip.h"

using namespace dial;

void esphome::ui_test::add_speakers(fake::Network &net) {
  const std::string house = "Sonos_H1";
  net.add(K, "10.0.0.1", "Kitchen", house).volume = 20;
  net.add(B, "10.0.0.2", "Bath", house).coordinator = K;
  net.with(B, [](fake::Speaker &s) { s.volume = 40; });
  net.with(K, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + K + "#0";
    s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}};
    s.state = "PLAYING";
  });
  esphome::panel_settings::global_panel_settings->follow = [](const std::string &room) { t->sonos()->controller().follow_room(room); };
  // Each test runs in its own process. Some need something else from the
  // start, before the controller reads the speakers.
  const char *env = getenv("UI_TEST");  // "src/dial/memory.cpp:large_home", or only the name
  std::string test = env != nullptr ? env : "";
  test.erase(0, test.rfind(':') + 1);
  if (test == "large_home") {
    net.with(K, [](fake::Speaker &s) { s.queue.push_back({"Second", "Bob", "LP", "x-sonos-http:2"}); });
    for (int i = 0; i < 32; i++)
      net.add("RINCON_X" + std::to_string(i), "10.0.1." + std::to_string(i + 1), "Room " + std::to_string(i), house);
  }
  if (test == "room_of_the_other_system") {
    net.add("RINCON_O", "10.0.2.1", "Office", "Sonos_H2").volume = 8;
    net.with("RINCON_O", [](fake::Speaker &s) {
      s.uri = "x-rincon-queue:RINCON_O#0";
      s.queue = {{"Far", "Cleo", "EP", "x-sonos-http:5"}};
      s.state = "PLAYING";
    });
  }
  // Those of inputs.cpp.
  if (test.rfind("inputs_", 0) == 0) {
    net.add("RINCON_D", "10.0.0.3", "Den", house).line_in = true;
    net.with("RINCON_D", [](fake::Speaker &s) { s.input_name = "Turntable"; });
    net.with(K, [](fake::Speaker &s) { s.tv = true; });
    net.add("RINCON_O", "10.0.2.1", "Office", "Sonos_H2").line_in = true;
  }
  if (test == "inputs_large_home")
    for (int i = 10; i < 39; i++) {
      const std::string n = std::to_string(i);
      net.add("RINCON_X" + n, "10.0.1." + n, "Room " + n, house).line_in = true;
    }
  if (test == "connecting")
    chip::online = false;
  if (test == "no_speakers") {
    net.with(K, [](fake::Speaker &s) { s.dead = true; });
    net.with(B, [](fake::Speaker &s) { s.dead = true; });
  }
  if (test == "short_of_ram_at_start")
    sonos_core::memory_for_test = [](size_t, size_t) { return false; };
}
