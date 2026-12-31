#pragma once

#include <string>

#include "esphome/components/sonos/sonos_component.h"
#include "esphome/core/component.h"
#include "esphome/core/log.h"

#include "fake_network.h"

namespace esphome::sonos_fake {

// The thin ESPHome layer of fake_network.h.
class SonosFake : public Component {
 public:
  SonosFake(sonos::SonosComponent *sonos, const std::string &host) : sonos_(sonos), network_{host} {}

  // Before every other component: none may send a request to a real speaker.
  float get_setup_priority() const override { return setup_priority::BUS; }
  void setup() override {
    this->network_.install(this->sonos_->controller(), [](const std::string &error) {
      ESP_LOGW("sonos_fake", "No fake speakers: %s", error.c_str());
    });
  }
  void dump_config() override {
    ESP_LOGW("sonos_fake", "TEST BUILD: fake speakers only, on %s", this->network_.host.c_str());
  }

 protected:
  sonos::SonosComponent *sonos_;
  ::sonos_core::FakeNetwork network_;
};

}  // namespace esphome::sonos_fake
