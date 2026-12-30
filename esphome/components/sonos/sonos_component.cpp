#include "sonos_component.h"

#include "esphome/components/network/util.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <cstdio>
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

#ifdef SONOS_FAKE_NETWORK
// A setter, so it runs before anything makes the controller.
void SonosComponent::set_fake_network(const std::string &host) {
  static const uint16_t CONTROL_PORT = 20000;
  this->config_.listen_ssdp = false;
  // 10.0.<household>.<player> is port 20000 + 100 * (household - 1) + player.
  core::set_http_route_for_test([host](std::string &to, uint16_t &port) {
    // Only that port: the computer can have the address of a fake speaker.
    if (to == host && port == CONTROL_PORT)
      return true;
    unsigned house = 0, player = 0;
    if (sscanf(to.c_str(), "10.0.%u.%u", &house, &player) != 2 || house < 1 || house > 9 || player < 1 || player > 99)
      return false;
    to = host;
    port = static_cast<uint16_t>(CONTROL_PORT + 100 * (house - 1) + player);
    return true;
  });
  this->controller().set_discover_for_test([host] {
    std::vector<core::DiscoveredPlayer> out;
    core::HttpResponse resp;
    std::string error;
    if (!core::http_request(host, CONTROL_PORT, "GET", "/players", {}, "", resp, 4000, &error)) {
      ESP_LOGW(TAG, "No fake speakers: %s", error.c_str());
      return out;
    }
    // A line for each one: "<address> <uuid>".
    for (size_t pos = 0, end; (end = resp.body.find('\n', pos)) != std::string::npos; pos = end + 1) {
      const std::string line = resp.body.substr(pos, end - pos);
      const size_t space = line.find(' ');
      if (space != std::string::npos)
        out.push_back({line.substr(0, space), line.substr(space + 1), ""});
    }
    return out;
  });
}
#endif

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
#ifdef SONOS_FAKE_NETWORK
  ESP_LOGW(TAG, "  TEST BUILD: fake speakers only");
#endif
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
      delay(1000);
      continue;
    }
    this->controller_->step();
  }
}

}  // namespace esphome::sonos
