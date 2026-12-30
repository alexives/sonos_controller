// Test version: the part of panel_settings that sonos_dial_ui.cpp and
// sonos_ui.cpp use, with the same default values.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esphome/core/component.h"

namespace esphome::panel_settings {

class PanelSettings : public Component {
 public:
  const std::string &default_room() const { return this->default_room_; }
  void set_default_room(const std::string &uuid) {
    this->default_room_ = uuid;
    for (auto &cb : this->callbacks_)
      cb();
  }
  uint32_t dim_after_s() const { return 120; }
  uint32_t return_timeout_s() const { return 60; }
  bool upside_down() const { return false; }
  std::string album_link() const { return ""; }
  uint32_t photos_after_s() const { return 120; }
  bool ring_group() const { return false; }
  uint8_t max_volume() const { return 100; }
  void set_max_volume(uint8_t v) {}
  std::string token() const { return "test"; }
  bool favorite_hidden(const std::string &uri) const { return false; }
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

 protected:
  std::string default_room_;
  std::vector<std::function<void()>> callbacks_;
};

}  // namespace esphome::panel_settings
