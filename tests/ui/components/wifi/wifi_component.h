// Test version: the part of ESPHome's wifi that sonos_dial_ui.cpp and
// sonos_ui.cpp use.
// USE_WIFI stays undefined, so network::is_connected() is true on the host.
#pragma once

#include <cstddef>
#include <cstring>
#include <string>

namespace esphome::wifi {

constexpr size_t SSID_BUFFER_SIZE = 33;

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
  bool is_connected() const { return true; }
  const char *wifi_ssid_to(char *buf) const { return strcpy(buf, "Test WiFi"); }
  int wifi_rssi() const { return -50; }
  WiFiAP get_ap() const { return {}; }
};

inline WiFiComponent *global_wifi_component = nullptr;

}  // namespace esphome::wifi
