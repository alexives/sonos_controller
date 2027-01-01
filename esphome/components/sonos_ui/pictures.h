#pragma once

#include <atomic>
#include <mutex>
#include <string>

#include <esp_http_client.h>

#include "esphome/components/runtime_image/runtime_image.h"

namespace esphome::sonos_ui {

enum class PictureResult : uint8_t {
  LOADED,     // the image shows the new picture
  FAILED,     // error() says why
  NO_MEMORY,  // the picture may be good: try again later
  STOPPED,    // by stop()
};

/// An image that keeps its picture until the next one is complete. Its size is the most that a picture takes: it fits
/// into it.
struct Picture : runtime_image::RuntimeImage {
  Picture(int width, int height)
      : RuntimeImage(runtime_image::AUTO, image::IMAGE_TYPE_RGB565, image::TRANSPARENCY_OPAQUE, nullptr, false, width,
                     height),
        width(width),
        height(height) {
    this->set_double_buffer(true);
  }
  const int width, height;
};

/// The host of an address, for the log: the rest can open a private photo.
std::string picture_host(const std::string &url);

/// Loads one picture (JPEG or PNG) at a time into a Picture. The download and the decoding of a JPEG run in a
/// task of their own, so the main loop never waits for a server.
///
/// Every call here is for the main loop. While busy(), only the loader uses the image.
class PictureLoader {
 public:
  bool busy() const { return this->image_ != nullptr; }
  /// False when there is no memory for the task.
  bool start(Picture *image, const std::string &url, uint32_t limit_ms);
  /// The picture is not wanted any more. It ends soon after, with STOPPED.
  void stop() {
    this->late_ = false;
    this->stop_ = true;
  }
  /// Call it in each pass of the main loop. True once at the end of each picture; the loader is free again then.
  bool loop(PictureResult &result);
  /// Why the last picture failed.
  const std::string &error() const { return this->error_; }

 protected:
  void cut_connection_();
  PictureResult decode_png_step_(bool &more);

  // In the task.
  static void task_(void *arg);
  PictureResult load_();
  PictureResult request_(const std::string &url, std::string &location);
  PictureResult open_(esp_http_client_handle_t client, bool https);
  PictureResult read_body_(esp_http_client_handle_t client, int64_t length);
  PictureResult decode_jpeg_();
  bool size_fits_(uint32_t width, uint32_t height) const;
  PictureResult fail_(const std::string &why);
  bool use_socket_(int fd);
  void forget_socket_();
  static esp_err_t on_event_(esp_http_client_event_t *event);

  Picture *image_{nullptr};
  std::string url_, error_;
  uint32_t started_{0}, limit_ms_{0};
  bool late_{false};          // it reached its time limit
  bool in_task_{false};       // the task has the fields below, until done_
  std::atomic<bool> done_{false}, stop_{false};
  PictureResult result_{PictureResult::FAILED};
  bool png_{false}, png_open_{false};

  uint8_t *data_{nullptr};    // the file, in PSRAM
  size_t size_{0}, png_at_{0};

  // The connection that stop() ends. The task takes its number out before it closes it: lwIP gives the same number to
  // the next connection.
  std::mutex socket_lock_;
  int socket_{-1};
};

}  // namespace esphome::sonos_ui
