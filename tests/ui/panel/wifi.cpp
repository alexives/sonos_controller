// The Panel with no home WiFi.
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

}  // namespace
