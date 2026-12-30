#pragma once

#include <functional>
#include <string>
#include <vector>

#include "esphome/core/automation.h"
#include "esphome/core/component.h"

#include "controller.h"

#ifdef USE_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace esphome::sonos {

// The thin ESPHome layer: runs the plain C++ controller on its own FreeRTOS
// task and hands its changes to the main loop (callbacks and triggers run
// there, so LVGL calls are safe in them).
//
// The UI API is the controller: read with snapshot(), send commands with
// controller().play(...) etc.
class SonosComponent : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_discovery_interval(uint32_t ms) { this->config_.discovery_interval_ms = ms; }
  void set_event_port(uint16_t port) { this->config_.event_port = port; }
  void set_poll_interval(uint32_t ms) { this->config_.poll_interval_ms = ms; }
  void set_offline_after(uint32_t ms) { this->config_.offline_after_ms = ms; }
  void set_task_stack_size(uint32_t size) { this->task_stack_size_ = size; }

#ifdef SONOS_FAKE_NETWORK
  // A test build: every speaker is a fake one on this computer
  // (tests/fake_speakers.cpp), and no request can reach a real one.
  void set_fake_network(const std::string &host);
#endif

  // Made on first use; ESPHome runs every setter before any setup(), so
  // other components may call this from their setup().
  ::sonos_core::Controller &controller() {
    if (this->controller_ == nullptr)
      this->controller_ = new ::sonos_core::Controller(this->config_);
    return *this->controller_;
  }
  ::sonos_core::State snapshot() { return this->controller().snapshot(); }

  // Called on the main loop, once per change. `id` is the coordinator,
  // room uuid or household (see Change); `text` is set for COMMAND_FAILED.
  using ChangeCallback = std::function<void(const std::string &id, const std::string &text)>;
  void add_on_change_callback(::sonos_core::Change kind, ChangeCallback cb) {
    this->callbacks_.push_back({kind, std::move(cb)});
  }

 protected:
  static void task_trampoline(void *arg);
  void task_main_();

  ::sonos_core::ControllerConfig config_;
  ::sonos_core::Controller *controller_ = nullptr;
  uint32_t task_stack_size_ = 16384;
  struct Entry {
    ::sonos_core::Change kind;
    ChangeCallback cb;
  };
  std::vector<Entry> callbacks_;
#ifdef USE_ESP32
  TaskHandle_t task_ = nullptr;
#endif
};

// on_topology_change, on_group_change, ... in YAML. Arguments: id, text.
class ChangeTrigger : public Trigger<std::string, std::string> {
 public:
  ChangeTrigger(SonosComponent *parent, ::sonos_core::Change kind) {
    parent->add_on_change_callback(kind,
                                   [this](const std::string &id, const std::string &text) { this->trigger(id, text); });
  }
};

}  // namespace esphome::sonos
