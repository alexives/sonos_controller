#include "sonos_component.h"

#include "esphome/components/network/util.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <cstring>
#ifdef USE_HOST
#include <thread>
#endif

namespace esphome::sonos {

static const char *const TAG = "sonos";

namespace core = ::sonos_core;

void SonosComponent::setup() {
  this->controller().set_log([](core::LogLevel level, const char *msg) {
    switch (level) {
      case core::LogLevel::ERROR:
        ESP_LOGE(TAG, "%s", msg);
        break;
      case core::LogLevel::WARN:
        ESP_LOGW(TAG, "%s", msg);
        break;
      case core::LogLevel::INFO:
        ESP_LOGI(TAG, "%s", msg);
        break;
      default:
        ESP_LOGD(TAG, "%s", msg);
        break;
    }
  });
#ifdef USE_ESP32
  if (xTaskCreate(&SonosComponent::task_trampoline, "sonos", this->task_stack_size_, this, 3, &this->task_) != pdPASS) {
    ESP_LOGE(TAG, "Could not start the worker task");
    this->mark_failed();
  }
#endif
#ifdef USE_HOST
  // The UI tests (tests/ui).
  std::thread(&SonosComponent::task_trampoline, this).detach();
#endif
}

void SonosComponent::loop() {
  if (this->controller_ == nullptr)
    return;
  for (const auto &c : this->controller_->take_changes()) {
    ESP_LOGV(TAG, "Change %s %s", core::change_name(c.kind), c.id.c_str());
    for (auto &e : this->callbacks_)
      if (e.kind == c.kind)
        e.cb(c.id, c.text);
  }
}

void SonosComponent::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Sonos:\n"
                "  Discovery interval: %" PRIu32 " s\n"
                "  Event port: %u\n"
                "  Poll interval: %" PRIu32 " s\n"
                "  Offline after: %" PRIu32 " s\n"
                "  Task stack: %" PRIu32 " bytes",
                this->config_.discovery_interval_ms / 1000, this->config_.event_port,
                this->config_.poll_interval_ms / 1000, this->config_.offline_after_ms / 1000, this->task_stack_size_);
}

void SonosComponent::task_trampoline(void *arg) {
  static_cast<SonosComponent *>(arg)->task_main_();
#ifdef USE_ESP32
  vTaskDelete(nullptr);
#endif
}

void SonosComponent::task_main_() {
  while (!network::is_connected())
    delay(500);
  // lwIP's getsockname() can give 0.0.0.0 for the per-speaker lookup, and
  // the speakers refuse that callback with HTTP 412; use ESPHome's address.
  for (const auto &addr : network::get_ip_addresses()) {
    char buf[network::IP_ADDRESS_BUFFER_SIZE];
    addr.str_to(buf);
    if (addr.is_ip4() && strcmp(buf, "0.0.0.0") != 0) {
      this->controller_->set_callback_host(buf);
      ESP_LOGI(TAG, "Event callback address %s", buf);
      break;
    }
  }
  this->controller_->start();
  while (true) {
    if (!network::is_connected()) {
      this->controller_->no_network();
      delay(1000);
      continue;
    }
    this->controller_->step();
  }
}

}  // namespace esphome::sonos
