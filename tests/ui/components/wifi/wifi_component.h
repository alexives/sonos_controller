// Test version: the part of ESPHome's wifi that our components use. A test
// changes it on the main loop:
//   t->on_main([] { wifi::global_wifi_component->ap_active = true; });
// The UI asks network::is_connected() too: see chip::online in chip.h.
// USE_WIFI stays undefined for ESPHome's own files, which need the real one.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace esphome::wifi {

constexpr size_t SSID_BUFFER_SIZE = 33;

struct Text {
  std::string s;
  std::string str() const { return this->s; }
};

class WiFiAP {
 public:
  void set_ssid(const std::string &ssid) { this->ssid_.s = ssid; }
  void set_password(const std::string &password) { this->password_.s = password; }
  Text get_ssid() const { return this->ssid_; }
  Text get_password() const { return this->password_; }

 protected:
  Text ssid_, password_;
};

class WiFiComponent {
 public:
  WiFiComponent() { this->ap_.set_ssid("Sonos Setup"); }

  // What a test sets.
  bool connected{true};
  bool ap_active{false};  // the setup WiFi
  std::string ssid{"Test WiFi"};
  int rssi{-50};

  bool is_ap_active() const { return this->ap_active; }
  bool is_connected() const { return this->connected; }
  const char *wifi_ssid_to(char *buf) const {
    snprintf(buf, SSID_BUFFER_SIZE, "%s", this->ssid.c_str());
    return buf;
  }
  int wifi_rssi() const { return this->rssi; }
  WiFiAP get_ap() const { return this->ap_; }
  void set_ap(const WiFiAP &ap) { this->ap_ = ap; }

 protected:
  WiFiAP ap_;
};

inline WiFiComponent test_wifi;
inline WiFiComponent *global_wifi_component = &test_wifi;

}  // namespace esphome::wifi
