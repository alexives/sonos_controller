#pragma once

#include <atomic>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"

namespace esphome::lvgl_screenshot {

// GET /screenshot[?page=N] returns the active LVGL screen (or page N, drawn
// off-screen) as a 24-bit BMP. The HTTP handler runs in the httpd task, so
// the snapshot itself is taken in loop() and handed over with a semaphore.
class LvglScreenshot final : public AsyncWebHandler, public Component {
 public:
  explicit LvglScreenshot(web_server_base::WebServerBase *base) : base_(base) {}

  void add_page(lvgl::LvPageType *page) { this->pages_.push_back(page); }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  // IDLE -> CLAIMED (httpd) -> REQUESTED (httpd) -> READY (loop) -> SENT (httpd) -> IDLE (loop).
  // A timed-out request goes REQUESTED -> ABANDONED (httpd) -> IDLE (loop).
  enum State : uint8_t { IDLE, CLAIMED, REQUESTED, READY, SENT, ABANDONED };

  web_server_base::WebServerBase *base_;
  std::vector<lvgl::LvPageType *> pages_{};
  std::atomic<State> state_{IDLE};
  int page_{0};  // 0 = active screen, -1 = top layer, else 1-based index into pages_
  lv_draw_buf_t *snapshot_{nullptr};
  SemaphoreHandle_t ready_{nullptr};
};

}  // namespace esphome::lvgl_screenshot
