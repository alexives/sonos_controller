#pragma once

#include <string>

#include "esphome/components/sonos/sonos_component.h"
#include "esphome/core/component.h"
#include "esphome/core/log.h"

#include "guard.h"

namespace esphome::speaker_guard {

// The thin ESPHome layer of guard.h.
class SpeakerGuardComponent : public Component {
 public:
  SpeakerGuardComponent(sonos::SonosComponent *sonos, const std::string &speakers, const std::string &keep_queue)
      : sonos_(sonos), guard_(speakers, keep_queue) {}

  // Before every other component: none may send a command first.
  float get_setup_priority() const override { return setup_priority::BUS; }
  void setup() override {
    this->guard_.install(this->sonos_->controller(),
                         [](const std::string &line) { ESP_LOGW("speaker_guard", "%s", line.c_str()); });
  }
  void dump_config() override {
    ESP_LOGW("speaker_guard", "TEST BUILD: speaker guard, commands go to %u speakers only",
             (unsigned) this->guard_.permitted());
    if (!this->guard_.error().empty())
      ESP_LOGE("speaker_guard", "No speaker is permitted: %s", this->guard_.error().c_str());
  }

 protected:
  sonos::SonosComponent *sonos_;
  ::sonos_core::SpeakerGuard guard_;
};

}  // namespace esphome::speaker_guard
