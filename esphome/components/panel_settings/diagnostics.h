// The "Diagnostics" part of the settings page: why the device restarted, and
// how it is now. This file and diagnostics.cpp ask the chip; restart_log.h has
// the rest.
#pragma once

#include <string>

#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

#include "restart_log.h"

namespace esphome::sonos {
class SonosComponent;
}

namespace esphome::panel_settings {

class Diagnostics {
 public:
  // ---- Main loop ----
  void setup(const std::string &version);
  void loop();
  // The next restart is for new firmware.
  void update_done() { this->next_ = RestartReason::UPDATE; }
  // The firmware restarts itself now.
  void on_shutdown();

  // ---- Any thread ----
  // The text for the page. Empty when the RAM is short.
  std::string text(const char *device, bool has_psram, sonos::SonosComponent *sonos);

 protected:
  bool save_();
  uint32_t up_s_() const;

  Mutex lock_;  // the log
  RestartLog log_;
  std::string version_;
  ESPPreferenceObject pref_;
  RestartReason next_{RestartReason::SOFTWARE};
  uint64_t started_{0};  // millis_64()
  uint32_t last_run_{0};
};

}  // namespace esphome::panel_settings
