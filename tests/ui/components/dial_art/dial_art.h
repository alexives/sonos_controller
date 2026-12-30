// Test version: the public calls of dial_art that sonos_dial_ui.cpp uses.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/core/component.h"

namespace esphome::dial_art {

class DialArt : public Component {
 public:
  static constexpr int SIZE = 96;

  void set_home(const std::string &url) {}
  const lv_image_dsc_t *home() const { return nullptr; }
  void set_favorites(std::vector<std::string> urls) {}
  const lv_image_dsc_t *favorite(const std::string &url) const { return nullptr; }
  void set_in_use(bool on) {}
  void set_hold(std::function<bool(bool)> hold) {}
  void add_on_change_callback(std::function<void()> cb) {}
};

}  // namespace esphome::dial_art
