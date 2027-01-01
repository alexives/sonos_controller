#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "esphome/components/dial_art/art_http.h"
#include "esphome/components/dial_art/dial_art.h"
#include "esphome/components/sonos/sonos_component.h"
#include "esphome/components/update/update_entity.h"
#include "esphome/core/component.h"

namespace esphome::dial_update {

// New firmware from the manifest of a release (see __init__.py). All public
// calls are for the main loop. A check or an install runs on its own task, one
// at a time, and never together with a download of dial_art.
class DialUpdate : public update::UpdateEntity, public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_art(dial_art::DialArt *art) { this->art_ = art; }
  void set_sonos(sonos::SonosComponent *sonos);
  // The address of the manifest.
  void set_source(const std::string &url) { this->source_ = url; }
  // Of the firmware that runs now.
  void set_version(const std::string &version) { this->version_ = version; }
  // As in dial_art: stops the Sonos task, on the task of the update.
  void set_hold(std::function<bool(bool)> hold) { this->hold_ = std::move(hold); }
  // True while an alarm plays: an install would take Snooze and Stop away.
  void set_alarm(std::function<bool()> alarm) { this->alarm_ = std::move(alarm); }

  // Looks for a new version as soon as nobody uses the Dial.
  void check() override;
  // Installs the version that a check found, as soon as nobody uses the Dial,
  // and restarts. Without a chance in 10 minutes it is given up.
  void perform(bool force) override;

  // How much of the new firmware is here, in percent, or -1 with no install.
  int installing() const;

 protected:
  void start_(bool install);
  void finish_();
  void end_check_();
  void end_install_();

  // On the task.
  static void task_(void *arg);
  bool run_(std::string &error);
  bool take_hold_();
  void drop_hold_();
  bool late_() const;
  bool open_(dial_art::Request &request, const std::string &url, std::string &error);
  bool read_manifest_(dial_art::Request &request, std::string &error);
  bool parse_manifest_(const std::string &text, std::string &error);
  bool install_file_(dial_art::Request &request, std::string &error);

  dial_art::DialArt *art_{nullptr};
  std::function<bool(bool)> hold_;
  std::function<bool()> alarm_;
  std::string source_, version_;

  // millis_64(): a Dial can stay on for months, and millis() starts again
  // after 49 days.
  uint64_t next_check_{0};
  uint64_t look_again_{0};     // not before this, for a check and an install
  bool install_wanted_{false};
  uint64_t give_up_at_{0};     // the wanted install
  bool low_heap_logged_{false};
  bool restarting_{false};

  bool running_{false};
  bool install_{false};        // what runs; read by the task, as job_
  update::UpdateInfo job_;     // the version to install, or what the check found
  std::atomic<bool> done_{false}, cancel_{false};
  std::atomic<int> percent_{0};
  bool ok_{false}, busy_{false};  // written by the task before done_
  std::string error_;             // the same
  bool held_{false};              // the two are for the task alone
  uint32_t load_from_{0};
};

}  // namespace esphome::dial_update
