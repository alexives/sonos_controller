// Test version: the part of ESPHome's wifi that sonos_dial_ui.cpp uses.
// USE_WIFI stays undefined, so network::is_connected() is true on the host.
#pragma once

#include <string>

namespace esphome::wifi {

struct Text {
  std::string s;
  std::string str() const { return this->s; }
};

struct WiFiAP {
  Text get_ssid() const { return {"Sonos Dial Setup"}; }
  Text get_password() const { return {}; }
};

class WiFiComponent {
 public:
  bool is_ap_active() const { return false; }
  WiFiAP get_ap() const { return {}; }
};

inline WiFiComponent *global_wifi_component = nullptr;

}  // namespace esphome::wifi
