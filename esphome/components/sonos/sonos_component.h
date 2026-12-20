#pragma once

#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "esphome/core/component.h"

#include "gena.h"
#include "services.h"
#include "topology.h"

#ifdef USE_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace esphome::sonos {

// Now-playing and settings of one group, keyed by its coordinator.
struct GroupState {
  std::string coordinator;
  std::string transport_state;  // PLAYING, PAUSED_PLAYBACK, STOPPED, TRANSITIONING
  std::string title;
  std::string artist;
  std::string album;
  std::string station;     // radio station or source name
  std::string album_art;   // absolute URL, or a /getaa path on port 1400
  int group_volume = -1;
  bool group_mute = false;
  std::string play_mode;  // NORMAL, SHUFFLE, REPEAT_ALL, ...
  bool crossfade = false;
  bool subscribed = false;  // false: polled every poll_interval
};

struct RoomInfo {
  ::sonos_core::Room room;
  std::string household;
  int volume = -1;
  bool mute = false;
};

// A copy of the state for the UI. Taken under the lock, so it is consistent.
struct Snapshot {
  std::vector<RoomInfo> rooms;
  std::vector<::sonos_core::Group> groups;
  std::map<std::string, GroupState> group_state;  // by coordinator uuid
  std::map<std::string, ::sonos_core::Favorites> favorites;  // by household
  std::map<std::string, ::sonos_core::Alarms> alarms;        // by household
  uint32_t version = 0;  // goes up on every change
};

class SonosComponent : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_discovery_interval(uint32_t ms) { this->discovery_interval_ms_ = ms; }
  void set_event_port(uint16_t port) { this->event_port_ = port; }
  void set_poll_interval(uint32_t ms) { this->poll_interval_ms_ = ms; }
  void set_task_stack_size(uint32_t size) { this->task_stack_size_ = size; }

  // Runs `fn` on the worker task (all speaker calls block). Safe from any task.
  void enqueue(std::function<void()> fn);

  Snapshot snapshot();
  uint32_t version();

  // Called on the main loop after the state changed.
  void add_on_update_callback(std::function<void()> cb) { this->update_callbacks_.push_back(std::move(cb)); }

 protected:
  static void task_trampoline(void *arg);
  void task_main_();

  // Worker task only.
  void discover_();
  void read_household_(const std::string &household, const std::string &ip);
  void refresh_topology_(const std::string &household, const std::string &ip);
  void read_group_(const std::string &coordinator_uuid, const std::string &ip);
  void read_favorites_(const std::string &household, const std::string &ip);
  void read_alarms_(const std::string &household, const std::string &ip);
  void sync_subscriptions_();
  void handle_event_(const ::sonos_core::GenaEvent &ev);
  void poll_unsubscribed_();
  void log_state_();
  void changed_();

  std::string household_of_ip_(const std::string &ip);
  std::string coordinator_of_ip_(const std::string &ip);

  uint32_t discovery_interval_ms_ = 300000;
  uint16_t event_port_ = 1401;
  uint32_t poll_interval_ms_ = 10000;
  uint32_t task_stack_size_ = 16384;

  std::mutex lock_;  // guards state_, queue_
  Snapshot state_;
  std::deque<std::function<void()>> queue_;

  // Worker task only.
  ::sonos_core::GenaClient gena_;
  std::map<std::string, std::string> household_ip_;   // household -> a speaker IP in it
  std::map<std::string, std::string> household_of_uuid_;
  std::map<std::string, ::sonos_core::Topology> topology_;  // by household

  uint32_t notified_version_ = 0;
  std::vector<std::function<void()>> update_callbacks_;
#ifdef USE_ESP32
  TaskHandle_t task_ = nullptr;
#endif
};

}  // namespace esphome::sonos
