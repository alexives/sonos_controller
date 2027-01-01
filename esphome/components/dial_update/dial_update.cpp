#include "dial_update.h"

#include <algorithm>
#include <cctype>

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/components/json/json_util.h"
#include "esphome/components/network/util.h"
#include "esphome/components/ota/ota_backend_factory.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::dial_update {

static const char *const TAG = "dial_update";

// The Dial's build in the manifest, which has one for each chip.
static const char *const CHIP = "ESP32-S3";

static const uint32_t MINUTE = 60 * 1000;
// After the start the speakers and the pictures come first: they need much RAM.
static const uint32_t FIRST_MS = 2 * MINUTE;
static const uint32_t CHECK_MS = 6 * 60 * MINUTE;
static const uint32_t FAILED_MS = 30 * MINUTE;
// After a failed install: a new release can have come in the meantime, and then
// the checksum of the old one is wrong.
static const uint32_t INSTALL_FAILED_MS = 10 * MINUTE;
static const uint32_t WAIT_MS = MINUTE;
static const uint32_t GIVE_UP_MS = 10 * MINUTE;
// The longest time for each, from the first connection on.
static const uint32_t MANIFEST_LIMIT_MS = MINUTE, INSTALL_LIMIT_MS = 5 * MINUTE;

// Measured on a Dial: a check or an install takes up to 47 KB of RAM, and the
// largest block that TLS asks for is a little over 16 KB. With one home of 32
// rooms 77 KB are free, and the largest block is 26 KB.
static const size_t MIN_FREE = 70 * 1024, MIN_BLOCK = 20 * 1024;
// The manifest of a release with two devices has 1 KB.
static const size_t MAX_MANIFEST = 4096;

static size_t free_heap() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static size_t largest_block() { return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
// millis() starts again at 0 after 49 days.
static bool reached(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }

void DialUpdate::set_sonos(sonos::SonosComponent *sonos) {
  this->hold_ = [sonos](bool on) { return sonos->controller().hold(on); };
  this->alarm_ = [sonos]() {
    bool rings = false;
    sonos->controller().read([&rings](const ::sonos_core::State &s) {
      for (const auto &g : s.groups)
        rings = rings || (g.alarm_running && !g.snooze_running);
    });
    return rings;
  };
}

void DialUpdate::setup() {
  this->look_again_ = millis();
  this->next_check_ = this->look_again_ + FIRST_MS;
}

void DialUpdate::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Dial update:\n"
                "  Manifest: %s\n"
                "  This version: %s",
                this->source_.c_str(), this->version_.c_str());
}

void DialUpdate::check() { this->next_check_ = this->look_again_ = millis(); }

void DialUpdate::perform(bool force) {
  if (this->install_wanted_ || this->restarting_ || this->update_info_.firmware_url.empty() ||
      (this->state_ != update::UPDATE_STATE_AVAILABLE && !force))
    return;
  this->install_wanted_ = true;
  this->look_again_ = millis();
  this->give_up_at_ = this->look_again_ + GIVE_UP_MS;
  this->state_ = update::UPDATE_STATE_INSTALLING;
  this->publish_state();
}

int DialUpdate::installing() const {
  return this->restarting_ ? 100 : this->running_ && this->install_ ? this->percent_.load() : -1;
}

void DialUpdate::loop() {
  if (this->restarting_)
    return;
  if (this->running_) {
    if (this->done_)
      this->finish_();
    else if (!this->install_ && this->art_->in_use())
      this->cancel_ = true;  // the Sonos task waits for it, and with it what the user asked for
    return;
  }
  const uint32_t now = millis();
  if (this->install_wanted_ && reached(now, this->give_up_at_)) {
    ESP_LOGW(TAG, "Version %s is not installed: the Dial was busy for 10 minutes",
             this->update_info_.latest_version.c_str());
    this->install_wanted_ = false;
    this->state_ = update::UPDATE_STATE_AVAILABLE;
    this->publish_state();
  }
  if ((!this->install_wanted_ && !reached(now, this->next_check_)) || !reached(now, this->look_again_))
    return;
  if (!network::is_connected() || this->art_->in_use() || this->art_->running())
    return;
  if (this->install_wanted_ && this->alarm_ != nullptr && this->alarm_()) {
    this->look_again_ = now + 1000;
    return;
  }
  if (free_heap() < MIN_FREE || largest_block() < MIN_BLOCK) {
    if (!this->low_heap_logged_)
      ESP_LOGW(TAG, "The update waits: %u KB of RAM free, largest block %u KB; it needs %u and %u KB",
               (unsigned) (free_heap() / 1024), (unsigned) (largest_block() / 1024), (unsigned) (MIN_FREE / 1024),
               (unsigned) (MIN_BLOCK / 1024));
    this->low_heap_logged_ = true;
    this->look_again_ = now + WAIT_MS;
    return;
  }
  this->low_heap_logged_ = false;
  this->start_(this->install_wanted_);
}

void DialUpdate::start_(bool install) {
  this->install_ = install;
  this->job_ = install ? this->update_info_ : update::UpdateInfo{};
  this->done_ = this->cancel_ = false;
  this->percent_ = 0;
  this->error_.clear();
  // The task goes away after each run: its stack is RAM too.
  if (xTaskCreate(&DialUpdate::task_, "dial_update", 10240, this, 1, nullptr) != pdPASS) {
    ESP_LOGW(TAG, "No memory for the update task");
    this->look_again_ = millis() + WAIT_MS;
    return;
  }
  this->running_ = true;
  this->art_->set_paused(true);
  if (install)
    ESP_LOGI(TAG, "Installing version %s", this->job_.latest_version.c_str());
}

void DialUpdate::finish_() {
  this->running_ = false;
  this->art_->set_paused(false);
  if (this->busy_) {
    ESP_LOGD(TAG, "The Sonos task is busy; trying again");
    this->look_again_ = millis() + WAIT_MS;
  } else if (this->install_) {
    this->end_install_();
  } else if (this->ok_ || !this->cancel_) {
    // A stopped check stays due: it starts again when nobody uses the Dial.
    this->end_check_();
  }
}

void DialUpdate::end_check_() {
  if (!this->ok_) {
    ESP_LOGW(TAG, "Update check failed: %s", this->error_.c_str());
    this->next_check_ = millis() + FAILED_MS;
    return;
  }
  this->next_check_ = millis() + CHECK_MS;
  this->update_info_ = std::move(this->job_);
  this->update_info_.current_version = this->version_;
  if (this->update_info_.latest_version == this->version_) {
    ESP_LOGI(TAG, "Version %s is the newest", this->version_.c_str());
    this->install_wanted_ = false;
    this->state_ = update::UPDATE_STATE_NO_UPDATE;
  } else {
    ESP_LOGI(TAG, "Version %s is available", this->update_info_.latest_version.c_str());
    this->state_ = this->install_wanted_ ? update::UPDATE_STATE_INSTALLING : update::UPDATE_STATE_AVAILABLE;
  }
  this->publish_state();
}

void DialUpdate::end_install_() {
  this->install_wanted_ = false;
  if (this->ok_) {
    ESP_LOGI(TAG, "Version %s is installed; restarting", this->job_.latest_version.c_str());
    this->restarting_ = true;
    App.safe_reboot();
    return;
  }
  ESP_LOGW(TAG, "Version %s is not installed: %s", this->job_.latest_version.c_str(), this->error_.c_str());
  this->next_check_ = millis() + INSTALL_FAILED_MS;
  this->state_ = update::UPDATE_STATE_AVAILABLE;
  this->publish_state();
}

// ---------------------------------------------------------------- the task

void DialUpdate::task_(void *arg) {
  auto *self = static_cast<DialUpdate *>(arg);
  {
    std::string error;
    self->busy_ = false;
    self->load_from_ = millis();
    self->ok_ = self->run_(error);
    self->drop_hold_();
    self->error_ = std::move(error);
  }
  self->done_ = true;
  vTaskDelete(nullptr);
}

bool DialUpdate::take_hold_() {
  this->held_ = this->hold_ == nullptr || this->hold_(true);
  return this->held_;
}

void DialUpdate::drop_hold_() {
  if (this->held_ && this->hold_ != nullptr)
    this->hold_(false);
  this->held_ = false;
}

bool DialUpdate::late_() const {
  return millis() - this->load_from_ >= (this->install_ ? INSTALL_LIMIT_MS : MANIFEST_LIMIT_MS);
}

bool DialUpdate::run_(std::string &error) {
  dial_art::Request request([this]() { return this->cancel_ || this->late_(); });
  const bool ok = this->open_(request, this->install_ ? this->job_.firmware_url : this->source_, error) &&
                  (this->install_ ? this->install_file_(request, error) : this->read_manifest_(request, error));
  if (!ok && !this->busy_ && this->late_())
    error = "it took too long";
  return ok;
}

// The reply of the server with the file, after its redirects.
bool DialUpdate::open_(dial_art::Request &request, const std::string &url, std::string &error) {
  dial_art::Address at;
  if (!dial_art::parse_address(url, at)) {
    error = "no HTTP address";
    return false;
  }
  for (int hop = 0; hop < 5; hop++) {
    // As in dial_art: nothing can stop the lookup of the name, so the Sonos
    // task goes on in that time.
    this->drop_hold_();
    if (!request.find(at, error) || this->cancel_)
      return false;
    if (!this->take_hold_()) {
      this->busy_ = true;
      return false;
    }
    if (hop == 0)
      this->load_from_ = millis();
    const int status = request.get(at, error);
    if (status == 200)
      return true;
    if (status == 0)
      return false;
    if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
      error = "HTTP " + std::to_string(status);
      return false;
    }
    dial_art::Address next;
    if (!dial_art::redirect_address(at, request.location(), next)) {
      error = "a redirect that it does not follow";
      return false;
    }
    request.close();
    at = std::move(next);
  }
  error = "too many redirects";
  return false;
}

bool DialUpdate::read_manifest_(dial_art::Request &request, std::string &error) {
  std::string text(MAX_MANIFEST + 1, '\0');
  size_t have = 0;
  int n = 0;
  while (have < text.size() &&
         (n = request.read(reinterpret_cast<uint8_t *>(&text[have]), text.size() - have)) > 0)
    have += n;
  request.close();
  if (n < 0) {
    error = "the download stopped";
    return false;
  }
  if (have > MAX_MANIFEST) {
    error = "the manifest is too large";
    return false;
  }
  text.resize(have);
  return this->parse_manifest_(text, error);
}

// The same fields as ESPHome's http_request update.
bool DialUpdate::parse_manifest_(const std::string &text, std::string &error) {
  update::UpdateInfo &info = this->job_;
  std::string path;
  error = "the manifest is not valid";
  const bool ok = json::parse_json(text, [&](JsonObject root) -> bool {
    info.latest_version = root["version"] | "";
    if (info.latest_version.empty())
      return false;
    for (JsonVariant build : root["builds"].as<JsonArray>()) {
      if (build["chipFamily"] != CHIP)
        continue;
      path = build["ota"]["path"] | "";
      info.md5 = build["ota"]["md5"] | "";
      info.release_url = build["ota"]["release_url"] | "";
      return true;
    }
    error = "the manifest has no firmware for the Dial";
    return false;
  });
  if (!ok)
    return false;
  if (path.empty() || info.md5.size() != 32 ||
      !std::all_of(info.md5.begin(), info.md5.end(), [](unsigned char c) { return isxdigit(c); }))
    return false;
  // A path alone is next to the manifest. From HTTPS only to HTTPS.
  dial_art::Address source, file;
  dial_art::parse_address(this->source_, source);
  if (path.find("://") == std::string::npos && path[0] != '/') {
    const size_t query = source.path.find('?');
    path = source.path.substr(0, source.path.rfind('/', query) + 1) + path;
  }
  if (!dial_art::redirect_address(source, path, file))
    return false;
  info.firmware_url = file.url();
  error.clear();
  return true;
}

// Into the other app partition. The Dial starts from it only after end(),
// which checks the MD5 and that the image is complete and for this chip.
bool DialUpdate::install_file_(dial_art::Request &request, std::string &error) {
  const int64_t size = request.length();
  auto backend = ota::make_ota_backend();
  auto result = backend->begin(size);
  if (result != ota::OTA_RESPONSE_OK) {
    error = "no place for it (" + std::to_string(result) + ")";
    return false;
  }
  uint8_t buf[1024];
  int64_t have = 0;
  int n;
  while ((n = request.read(buf, sizeof buf)) > 0) {
    result = backend->write(buf, n);
    if (result != ota::OTA_RESPONSE_OK) {
      error = "the flash did not take it (" + std::to_string(result) + ")";
      backend->abort();
      return false;
    }
    have += n;
    if (size > 0)
      this->percent_ = have * 100 / size;
    vTaskDelay(1);  // lower tasks, and the watchdog of the idle task
  }
  request.close();
  if (n < 0) {
    error = "the download stopped";
    backend->abort();
    return false;
  }
  backend->set_update_md5(this->job_.md5.c_str());
  result = backend->end();
  if (result != ota::OTA_RESPONSE_OK) {
    error = "the file is wrong (" + std::to_string(result) + ")";
    backend->abort();
    return false;
  }
  return true;
}

}  // namespace esphome::dial_update
