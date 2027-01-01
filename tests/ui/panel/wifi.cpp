// The Panel with no home WiFi.
#include <chrono>
#include <thread>

#include "speakers.h"

#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"

using namespace panel;
using namespace esphome;

namespace {

UI_TEST(wifi_setup_page) {
  CHECK(panel::home());
  t->on_main([] {
    chip::online = false;
    wifi::global_wifi_component->connected = false;
    wifi::global_wifi_component->ap_active = true;
  });
  CHECK(see("Sonos Setup"));
}

// The worker does nothing while there is no network. A command waits for it.
// real time: not looked at yet
UI_TEST(wifi_gone_and_back) {
  CHECK(panel::home() && t->quiet());
  t->on_main([] { chip::online = false; });
  // More than one step of the worker, so that it is in the wait.
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  t->sonos()->controller().pause(K);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  CHECK(t->net.get(K).count("Pause") == 0);
  t->on_main([] { chip::online = true; });
  CHECK(see("Paused") && t->net.get(K).count("Pause") == 1);
}

}  // namespace
