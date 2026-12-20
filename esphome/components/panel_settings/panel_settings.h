#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

namespace esphome::sonos {
class SonosComponent;
}

namespace esphome::panel_settings {

// The panel's settings, kept in NVS: the password, the sign-in token, the
// default room, the return timeout, hidden rooms and favorites. A USB flash
// with "erase" clears them, and the panel starts as new.
class PanelSettings : public Component {
 public:
  void setup() override;
  void dump_config() override;
  // Before WiFi and the sonos component: they read the password and the
  // hidden rooms at their setup.
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }

  // A 12-character password made at first boot ("k7m2p9qx4rtv").
  const std::string &password() const { return this->password_; }
  // Written as on the back of the panel: "k7m2 p9qx 4rtv".
  std::string password_grouped() const;
  bool set_password(const std::string &current, const std::string &next, std::string &error);
  bool check_password(const std::string &p) const { return !p.empty() && p == this->password_; }
  // The sign-in token in the settings QR code. A new password makes a new one.
  const std::string &token() const { return this->token_; }

  const std::string &default_room() const { return this->default_room_; }
  void set_default_room(const std::string &uuid);
  uint32_t return_timeout_s() const { return this->return_timeout_s_; }
  void set_return_timeout_s(uint32_t s);
  uint32_t dim_after_s() const { return this->dim_after_s_; }
  void set_dim_after_s(uint32_t s);
  const std::string &time_zone() const { return this->time_zone_; }
  void set_time_zone(const std::string &tz);
  bool auto_update() const { return this->auto_update_; }
  uint8_t update_hour() const { return this->update_hour_; }
  void set_auto_update(bool on, uint8_t hour);

  bool room_hidden(const std::string &uuid) const { return this->hidden_rooms_.count(uuid) != 0; }
  void set_room_hidden(const std::string &uuid, bool hidden);
  // Favorites are hidden by their res URI: the FV:2 item id changes when
  // favorites are edited in the Sonos app.
  bool favorite_hidden(const std::string &uri) const;
  void set_favorite_hidden(const std::string &uri, bool hidden);

  // Called on the main loop after any change.
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

 protected:
  void save_();
  void push_to_sonos_();
  static uint32_t uri_hash_(const std::string &uri);

  sonos::SonosComponent *sonos_{nullptr};
  ESPPreferenceObject pref_;
  std::string password_;
  std::string token_;
  std::string default_room_;
  uint32_t return_timeout_s_{60};
  uint32_t dim_after_s_{0};
  std::string time_zone_;
  bool auto_update_{true};
  uint8_t update_hour_{3};
  std::set<std::string> hidden_rooms_;
  std::set<uint32_t> hidden_favorites_;
  std::vector<std::function<void()>> callbacks_;
};

std::string random_text(size_t n);

}  // namespace esphome::panel_settings
