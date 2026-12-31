// Test version: the part of panel_settings that sonos_dial_ui.cpp and
// sonos_ui.cpp use, with the same default values. A test changes them on the
// main loop, as a change on the settings page does:
//   t->on_main([] {
//     panel_settings::global_panel_settings->change([](auto &v) { v.album_link = "..."; });
//   });
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "esphome/components/sonos/favorite_order.h"
#include "esphome/components/sonos/model.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"

namespace esphome::panel_settings {

class PanelSettings;
inline PanelSettings *global_panel_settings = nullptr;

struct Values {
  std::string default_room;
  uint32_t dim_after_s{120}, return_timeout_s{60}, photos_after_s{120};  // 0: never
  bool upside_down{false};
  std::string album_link;  // never a real one
  bool ring_group{false};
  uint8_t max_volume{100};
  std::string token{"test"}, password{"test-password"};
  std::set<std::string> hidden_favorites;  // their uri
  // Those with a place, by their uri. The rest goes to the end.
  std::vector<std::string> favorite_order;
};

class PanelSettings : public Component {
 public:
  PanelSettings() { global_panel_settings = this; }

  // As the real one does on the Dial: the controller follows the default room.
  // It starts before the Sonos component, but after ui_test.
  std::function<void(const std::string &)> follow;
  void setup() override {
    if (this->follow)
      this->follow(this->values_.default_room);
  }
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void change(const std::function<void(Values &)> &fn) {
    fn(this->values_);
    if (this->follow)
      this->follow(this->values_.default_room);
    for (auto &cb : this->callbacks_)
      cb();
  }
  const Values &values() const { return this->values_; }

  const std::string &default_room() const { return this->values_.default_room; }
  void set_default_room(const std::string &uuid) {
    this->change([&](Values &v) { v.default_room = uuid; });
  }
  uint32_t dim_after_s() const { return this->values_.dim_after_s; }
  uint32_t return_timeout_s() const { return this->values_.return_timeout_s; }
  bool upside_down() const { return this->values_.upside_down; }
  std::string album_link() const { return this->values_.album_link; }
  uint32_t photos_after_s() const { return this->values_.photos_after_s; }
  bool ring_group() const { return this->values_.ring_group; }
  uint8_t max_volume() const { return this->values_.max_volume; }
  void set_max_volume(uint8_t volume) {
    if (volume >= 1 && volume <= 100)
      this->change([&](Values &v) { v.max_volume = volume; });
  }
  std::string token() const { return this->values_.token; }
  std::string password() const { return this->values_.password; }
  bool favorite_hidden(const std::string &uri) const { return this->values_.hidden_favorites.count(uri) != 0; }
  void order_favorites(std::vector<const ::sonos_core::Favorite *> &list) const {
    std::vector<uint32_t> keys;
    for (const auto &uri : this->values_.favorite_order)
      keys.push_back(fnv1_hash(uri));
    ::sonos_core::FavoriteOrder order;
    order.set(keys, keys);
    order.sort(list, [](const ::sonos_core::Favorite *f) { return fnv1_hash(f->uri); });
  }
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

 protected:
  Values values_;
  std::vector<std::function<void()>> callbacks_;
};

}  // namespace esphome::panel_settings
