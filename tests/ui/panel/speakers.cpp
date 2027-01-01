#include "speakers.h"

#include <chrono>
#include <cstdlib>
#include <thread>

using namespace panel;

void esphome::ui_test::add_speakers(fake::Network &net) {
  net.add(K, "10.0.0.1", "Kitchen", HOUSE).volume = 20;
  net.add(B, "10.0.0.2", "Bath", HOUSE).coordinator = K;
  net.add(D, "10.0.0.3", "Den", HOUSE).volume = 15;
  net.add(O, "10.0.0.4", "Office", HOUSE).volume = 10;
  net.add(S, "10.0.1.1", "Shop", "Sonos_H2");
  net.with(B, [](fake::Speaker &s) { s.volume = 40; });
  net.with(K, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + K + "#0";
    s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"},
               {"Second", "Ben", "LP", "x-sonos-http:2"},
               {"Third", "Cat", "LP", "x-sonos-http:3"}};
    s.track = 1;
    s.state = "PLAYING";
  });
  net.with(D, [](fake::Speaker &s) {
    s.uri = "x-sonosapi-stream:s1";
    s.state = "PLAYING";
  });
  // No pictures: the tests that need them add their own.
  net.set_favorites(HOUSE, {{"FV:2/1", "Jazz radio", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", ""},
                            {"FV:2/2", "Morning mix", "x-rincon-cpcontainer:mix", "instantPlay", "", "Playlist", ""},
                            {"FV:2/3", "News radio", "x-sonosapi-stream:s3", "instantPlay", "", "Radio", ""}});
  // Each test runs in its own process. Those of inputs.cpp have speakers with
  // a line-in or a TV, before the controller asks for them.
  const char *env = getenv("UI_TEST");  // "src/panel/inputs.cpp:inputs_list", or only the name
  std::string test = env != nullptr ? env : "";
  test.erase(0, test.rfind(':') + 1);
  if (test.rfind("inputs_", 0) != 0)
    return;
  net.with(K, [](fake::Speaker &s) { s.tv = true; });
  net.with(D, [](fake::Speaker &s) {
    s.line_in = true;
    s.input_name = "Turntable";
  });
  for (const auto &uuid : {O, S})
    net.with(uuid, [](fake::Speaker &s) { s.line_in = true; });
  if (test != "inputs_large_home")
    return;
  for (int i = 10; i < 38; i++) {
    const std::string n = std::to_string(i);
    net.add("RINCON_X" + n, "10.0.2." + n, "Room " + n, HOUSE).line_in = true;
  }
}

namespace panel {

void settle() {
  // real time: not looked at yet
  std::this_thread::sleep_for(std::chrono::milliseconds(350));
  t->on_main([] {});
}

bool see(const std::string &text) {
  return t->until([&] { return t->shown(text) >= 1; });
}

bool gone(const std::string &text) {
  return t->until([&] { return t->shown(text) == 0; });
}

bool tap(const std::string &text) {
  return t->until([&] { return !t->find(text).empty(); }) && t->tap(text);
}

bool home() {
  // The art cannot load: the container has no network.
  return see("Kitchen + Bath") && see("Second") && see("Ben") && see("30") && see(NO_ART) && t->quiet();
}

bool rows() {
  // Groups opens with the row of the selected group open.
  return home() && tap("Groups") && see("Group all") && tap("Kitchen + Bath") && gone("Group all");
}

bool select(const std::string &row) {
  return rows() && tap(row) && see("Group all") && tap("Home") && see("Groups") && see(row);
}

}  // namespace panel
