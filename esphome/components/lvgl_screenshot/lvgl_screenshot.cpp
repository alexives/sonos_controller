#include "lvgl_screenshot.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "esp_heap_caps.h"
#include "esphome/core/log.h"

namespace esphome::lvgl_screenshot {

static const char *const TAG = "lvgl_screenshot";
static const uint32_t TIMEOUT_MS = 5000;
static const uint32_t ROWS_PER_CHUNK = 16;

void LvglScreenshot::setup() {
  this->ready_ = xSemaphoreCreateBinary();
  this->base_->init();
  this->base_->add_handler_without_auth(this);
}

void LvglScreenshot::dump_config() {
  ESP_LOGCONFIG(TAG, "LVGL screenshot: GET /screenshot[?page=1..%u]", (unsigned) this->pages_.size());
}

bool LvglScreenshot::canHandle(AsyncWebServerRequest *request) const {
  if (request->method() != HTTP_GET)
    return false;
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return request->url_to(buf) == "/screenshot";
}

// Main loop: LVGL is not thread safe, so all LVGL calls happen here.
void LvglScreenshot::loop() {
  State state = this->state_.load();
  if (state == REQUESTED) {
    lv_obj_t *obj = this->page_ > 0    ? this->pages_[this->page_ - 1]->obj
                    : this->page_ < 0 ? lv_layer_top()
                                      : lv_screen_active();
    lv_obj_update_layout(obj);
    uint32_t t0 = millis();
    this->snapshot_ = lv_snapshot_take(obj, LV_COLOR_FORMAT_RGB565);
    if (this->snapshot_ == nullptr) {
      ESP_LOGW(TAG, "Snapshot failed (out of memory?)");
    } else {
      ESP_LOGD(TAG, "Snapshot %ux%u in %u ms", this->snapshot_->header.w, this->snapshot_->header.h,
               (unsigned) (millis() - t0));
    }
    State expected = REQUESTED;
    if (this->state_.compare_exchange_strong(expected, READY)) {
      xSemaphoreGive(this->ready_);
      return;
    }
    // The request timed out while the snapshot was taken.
    state = SENT;
  }
  if (state == SENT || state == ABANDONED) {
    if (this->snapshot_ != nullptr)
      lv_draw_buf_destroy(this->snapshot_);
    this->snapshot_ = nullptr;
    this->state_ = IDLE;
  }
}

static void put_le(uint8_t *p, uint32_t v, int n) {
  for (int i = 0; i < n; i++)
    p[i] = (v >> (8 * i)) & 0xFF;
}

// httpd task.
void LvglScreenshot::handleRequest(AsyncWebServerRequest *request) {
  int page = 0;
  if (request->hasParam("top")) {
    page = -1;  // the top layer: overlays and toasts
  } else if (request->hasParam("page")) {
    page = atoi(request->arg("page").c_str());
    if (page < 1 || page > (int) this->pages_.size()) {
      request->send(400, "text/plain", "page out of range");
      return;
    }
  }
  State expected = IDLE;
  if (!this->state_.compare_exchange_strong(expected, CLAIMED)) {
    request->send(503, "text/plain", "busy");
    return;
  }
  this->page_ = page;
  xSemaphoreTake(this->ready_, 0);
  this->state_ = REQUESTED;
  if (xSemaphoreTake(this->ready_, pdMS_TO_TICKS(TIMEOUT_MS)) != pdTRUE) {
    expected = REQUESTED;
    if (this->state_.compare_exchange_strong(expected, ABANDONED)) {
      // loop() frees the snapshot once it gets there.
      request->send(504, "text/plain", "timeout");
      return;
    }
    // loop() finished between the timeout and the check.
    xSemaphoreTake(this->ready_, portMAX_DELAY);
  }
  lv_draw_buf_t *snap = this->snapshot_;
  if (snap == nullptr) {
    this->state_ = SENT;
    request->send(500, "text/plain", "snapshot failed");
    return;
  }

  const uint32_t w = snap->header.w, h = snap->header.h, stride = snap->header.stride;
  const uint32_t row_bytes = (w * 3 + 3) & ~3u;
  const uint32_t image_bytes = row_bytes * h;
  uint8_t hdr[54] = {'B', 'M'};
  put_le(hdr + 2, 54 + image_bytes, 4);
  put_le(hdr + 10, 54, 4);
  put_le(hdr + 14, 40, 4);
  put_le(hdr + 18, w, 4);
  put_le(hdr + 22, h, 4);  // positive height: rows bottom-up
  put_le(hdr + 26, 1, 2);
  put_le(hdr + 28, 24, 2);
  put_le(hdr + 34, image_bytes, 4);

  httpd_req_t *req = *request;
  httpd_resp_set_type(req, "image/bmp");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  // PSRAM: plain malloc uses internal RAM only (CONFIG_SPIRAM_USE_CAPS_ALLOC), and
  // the panel's internal RAM can have no 23 KB block left (2026-11-17: ESP_ERR_NO_MEM).
  std::unique_ptr<uint8_t, decltype(&heap_caps_free)> chunk(
      (uint8_t *) heap_caps_malloc(row_bytes * ROWS_PER_CHUNK, MALLOC_CAP_SPIRAM), &heap_caps_free);
  esp_err_t err = chunk ? httpd_resp_send_chunk(req, (const char *) hdr, sizeof hdr) : ESP_ERR_NO_MEM;
  for (uint32_t y0 = 0; err == ESP_OK && y0 < h; y0 += ROWS_PER_CHUNK) {
    uint32_t n = std::min(ROWS_PER_CHUNK, h - y0);
    for (uint32_t i = 0; i < n; i++) {
      const uint16_t *src = (const uint16_t *) (snap->data + (h - 1 - y0 - i) * stride);
      uint8_t *dst = chunk.get() + i * row_bytes;
      memset(dst + w * 3, 0, row_bytes - w * 3);
      for (uint32_t x = 0; x < w; x++) {
        uint16_t c = src[x];
        uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
        *dst++ = (b << 3) | (b >> 2);
        *dst++ = (g << 2) | (g >> 4);
        *dst++ = (r << 3) | (r >> 2);
      }
    }
    err = httpd_resp_send_chunk(req, (const char *) chunk.get(), n * row_bytes);
  }
  if (err == ESP_OK)
    httpd_resp_send_chunk(req, nullptr, 0);
  else
    ESP_LOGW(TAG, "Send failed: %s", esp_err_to_name(err));
  this->state_ = SENT;
}

}  // namespace esphome::lvgl_screenshot
