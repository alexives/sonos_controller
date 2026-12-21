#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <esp_http_client.h>
#include <esp_partition.h>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/core/component.h"

#include "art_decode.h"

namespace esphome::dial_art {

// Album art with no PSRAM (see __init__.py). All public calls are for the
// main loop; one download at a time runs on its own task.
class DialArt : public Component {
 public:
  static constexpr int SIZE = 96;

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void set_background(uint32_t color) { this->background_ = color; }

  // The art of what plays now, "" for none. home() is nullptr until it is
  // loaded, and at once after a new URL.
  void set_home(const std::string &url);
  const lv_image_dsc_t *home() const { return this->home_ready_ ? &this->home_dsc_ : nullptr; }

  // The art URLs of the favorites. What is not in flash downloads in the
  // background, in this order.
  void set_favorites(std::vector<std::string> urls);
  const lv_image_dsc_t *favorite(const std::string &url) const;

  // While somebody uses the Dial no favorite download starts: a flash write
  // stops the screen for a moment.
  // One that runs stops, and starts again later.
  void set_in_use(bool on);

  // Called with true before a favorite downloads and with false after, on the
  // download task: stops what else needs much RAM (the Sonos task). False =
  // not now.
  void set_hold(std::function<bool(bool)> hold) { this->hold_ = std::move(hold); }

  // Called after any picture changes.
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

 protected:
  struct Job {
    std::string url;
    uint32_t hash{0};
    int slot{-1};  // -1 = the home art
  };
  struct Slot {
    uint32_t hash{0};  // 0 = empty
    lv_image_dsc_t dsc{};
  };

  static uint32_t hash_(const std::string &url);
  static void fill_dsc_(lv_image_dsc_t &dsc, const uint8_t *data);
  int slot_of_(uint32_t hash) const;
  int free_slot_() const;
  void start_(Job job);
  void finish_();

  // On the download task.
  static void task_(void *arg);
  bool run_(std::string &error);
  esp_http_client_handle_t open_(std::string &error);
  int read_(esp_http_client_handle_t client, uint8_t *buf, int len);
  bool decode_stream_(const dial_art_core::OutFn &out, std::string &error);
  bool decode_https_(const dial_art_core::OutFn &out, std::string &error);
  bool store_(const uint16_t *px, std::string &error);

  uint32_t background_{0};
  const esp_partition_t *part_{nullptr};
  const uint8_t *map_{nullptr};
  std::vector<Slot> slots_;

  std::string home_url_;
  uint16_t *home_px_{nullptr};
  lv_image_dsc_t home_dsc_{};
  bool home_ready_{false}, home_wanted_{false};

  std::vector<std::string> favorites_;
  std::map<uint32_t, uint32_t> retry_at_;  // hash -> millis() of the next try
  uint32_t next_favorite_{0};
  bool in_use_{false};
  bool low_heap_logged_{false};

  bool running_{false};
  Job job_;                          // read by the task
  std::atomic<bool> done_{false}, cancel_{false};
  bool ok_{false};                   // written by the task before done_
  std::string error_;                // the same
  uint32_t started_{0};
  uint32_t scratch_at_{0};           // where the next download goes in the scratch area
  uint32_t since_yield_{0};

  std::vector<std::function<void()>> callbacks_;
  std::function<bool(bool)> hold_;
};

}  // namespace esphome::dial_art
