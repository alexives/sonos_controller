#include "pictures.h"

#include <algorithm>
#include <cstring>

#include <fcntl.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <http_parser.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::sonos_ui {

static const char *const TAG = "sonos_ui.pictures";

static const int WAIT_MS = 10000;  // for the connection, and for each piece of the reply
static const int MAX_REDIRECTS = 5;
static const size_t MAX_URL = 2048;
static const size_t MAX_FILE = 16 * 1024 * 1024;
static const size_t KEEP_FREE = 4 * 1024 * 1024;  // PSRAM for the rest of the Panel
static const size_t FIRST_BUFFER = 64 * 1024;     // when the server does not say the size
static const int READ_SIZE = 4096;

// ---------------------------------------------------------------- addresses

namespace {

struct Address {
  bool good = false;
  bool https = false;
  std::string origin;  // "https://user@host:port"
  std::string folder;  // the path up to its last "/"
  std::string host;
};

// With the parser of esp_http_client: that one writes an address that it does not understand to the log.
Address parse(const std::string &url) {
  Address a;
  http_parser_url u;
  http_parser_url_init(&u);
  if (url.empty() || url.size() > MAX_URL || http_parser_parse_url(url.c_str(), url.size(), 0, &u) != 0)
    return a;
  const auto part = [&](http_parser_url_fields field) {
    return (u.field_set & (1 << field)) != 0 ? url.substr(u.field_data[field].off, u.field_data[field].len) : "";
  };
  const std::string scheme = part(UF_SCHEMA);
  a.https = strcasecmp(scheme.c_str(), "https") == 0;
  a.host = part(UF_HOST);
  a.good = !a.host.empty() && (a.https || strcasecmp(scheme.c_str(), "http") == 0);
  a.origin = url.substr(0, url.find_first_of("/?#", scheme.size() + 3));
  const std::string path = part(UF_PATH);
  a.folder = path.substr(0, path.rfind('/') + 1);
  return a;
}

// Where a redirect leads to.
std::string follow(const Address &from, const std::string &location) {
  if (location.rfind("//", 0) == 0)
    return (from.https ? "https:" : "http:") + location;
  if (location.rfind("/", 0) == 0)
    return from.origin + location;
  if (location.find("://") < location.find_first_of("/?#"))
    return location;
  return from.origin + (from.folder.empty() ? "/" : from.folder) + location;
}

// The file in RAM, for the JPEG decoder.
class FileSource : public runtime_image::DecodeSource {
 public:
  FileSource(const uint8_t *data, size_t size) : data_(data), size_(size) {}
  int32_t read(uint8_t *buf, uint32_t len) override {
    const size_t n = std::min<size_t>(len, this->size_ - this->at_);
    memcpy(buf, this->data_ + this->at_, n);
    this->at_ += n;
    return n;
  }
  bool seek(uint32_t position) override {
    this->at_ = std::min<size_t>(position, this->size_);
    return position <= this->size_;
  }

 protected:
  const uint8_t *data_;
  size_t size_, at_{0};
};

}  // namespace

std::string picture_host(const std::string &url) {
  const Address a = parse(url);
  return a.good ? a.host : "bad address";
}

// ---------------------------------------------------------------- main loop

bool PictureLoader::start(runtime_image::RuntimeImage *image, const std::string &url, uint32_t limit_ms) {
  if (this->busy())
    return false;
  this->url_ = url;
  this->error_.clear();
  this->started_ = millis();
  this->limit_ms_ = limit_ms;
  this->late_ = this->png_ = this->png_open_ = false;
  this->done_ = this->stop_ = false;
  this->png_at_ = 0;
  this->image_ = image;
  this->in_task_ = true;
  // The TLS handshake needs a deep stack; keep it in internal RAM. On the other core than the main loop.
  if (xTaskCreatePinnedToCore(&PictureLoader::task_, "picture", 12288, this, 1, nullptr, 0) != pdPASS) {
    ESP_LOGW(TAG, "No memory for the picture task");
    this->in_task_ = false;
    this->image_ = nullptr;
    return false;
  }
  return true;
}

bool PictureLoader::loop(PictureResult &result) {
  if (!this->busy())
    return false;
  if (this->in_task_ && this->done_)
    this->in_task_ = false;
  // A JPEG that is complete is good, also when it is late.
  const bool complete = !this->in_task_ && !this->png_;
  if (!complete && !this->stop_ && millis() - this->started_ > this->limit_ms_)
    this->late_ = this->stop_ = true;
  if (this->in_task_) {
    if (this->stop_)
      this->cut_connection_();
    return false;
  }
  result = this->result_;
  if (this->png_ && !this->stop_) {
    bool more = false;
    result = this->decode_png_step_(more);
    if (more)
      return false;
  }
  if (this->late_)
    result = this->fail_("not complete after " + std::to_string(this->limit_ms_ / 1000) + " s");
  else if (this->stop_)
    result = PictureResult::STOPPED;
  if (result == PictureResult::LOADED)
    this->image_->end_decode();
  else
    this->image_->abort_decode();  // the picture that it had stays
  heap_caps_free(this->data_);
  this->data_ = nullptr;
  this->size_ = 0;
  this->image_ = nullptr;
  return true;
}

void PictureLoader::cut_connection_() {
  std::lock_guard<std::mutex> guard(this->socket_lock_);
  // It can fail while a write runs: then again in the next pass.
  if (this->socket_ >= 0 && ::shutdown(this->socket_, SHUT_RDWR) == 0)
    this->socket_ = -1;
}

// PNG is not for the task: ESPHome's decoder feeds the watchdog of the main loop, whatever task it runs in. Each call
// takes about 15 ms.
PictureResult PictureLoader::decode_png_step_(bool &more) {
  if (!this->png_open_) {
    this->png_open_ = true;
    if (!this->image_->begin_decode(this->size_, runtime_image::PNG))
      return PictureResult::NO_MEMORY;
  }
  const int used = this->image_->feed_data(this->data_ + this->png_at_, this->size_ - this->png_at_);
  if (used == runtime_image::DECODE_ERROR_OUT_OF_MEMORY)
    return PictureResult::NO_MEMORY;
  if (used <= 0)
    return this->fail_("bad PNG");
  this->png_at_ += used;
  more = this->png_at_ < this->size_;
  return PictureResult::LOADED;
}

PictureResult PictureLoader::fail_(const std::string &why) {
  this->error_ = why;
  return PictureResult::FAILED;
}

// ---------------------------------------------------------------- task

void PictureLoader::task_(void *arg) {
  auto *self = static_cast<PictureLoader *>(arg);
  self->result_ = self->load_();
  // The log never has the address.
  ESP_LOGD(TAG, "Picture task: %u KB in %u ms, %u bytes of its stack never used", (unsigned) (self->size_ / 1024),
           (unsigned) (millis() - self->started_), (unsigned) uxTaskGetStackHighWaterMark(nullptr));
  self->done_ = true;
  vTaskDelete(nullptr);
}

PictureResult PictureLoader::load_() {
  std::string url = this->url_;
  Address at = parse(url);
  for (int hop = 0;; hop++) {
    if (!at.good)
      return this->fail_(hop == 0 ? "bad address" : "redirect to a bad address");
    std::string location;
    const PictureResult result = this->request_(url, location);
    if (result != PictureResult::LOADED)
      return result;
    if (this->data_ != nullptr)
      break;
    if (hop == MAX_REDIRECTS)
      return this->fail_("too many redirects");
    url = follow(at, location);
    const Address next = parse(url);
    if (at.https && next.good && !next.https)
      return this->fail_("redirect from https to http");
    at = next;
  }
  // The first bytes say what it is: servers send wrong content types.
  if (this->size_ > 2 && this->data_[0] == 0xFF && this->data_[1] == 0xD8)
    return this->decode_jpeg_();
  // The size of the picture is always first in a PNG. The decoder takes 0 for "no memory".
  static const uint8_t ZERO[4]{};
  if (this->size_ > 33 && memcmp(this->data_, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(this->data_ + 12, "IHDR", 4) == 0 &&
      memcmp(this->data_ + 16, ZERO, 4) != 0 && memcmp(this->data_ + 20, ZERO, 4) != 0) {
    this->png_ = true;
    return PictureResult::LOADED;
  }
  return this->fail_("not a JPEG or PNG");
}

// One request. LOADED: the file is in data_, or `location` has the next address.
PictureResult PictureLoader::request_(const std::string &url, std::string &location) {
  const bool https = strncasecmp(url.c_str(), "https:", 6) == 0;
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.timeout_ms = WAIT_MS;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = READ_SIZE;
  cfg.buffer_size_tx = 2048;  // album photo addresses are about 560 characters
  cfg.disable_auto_redirect = true;
  cfg.event_handler = on_event_;
  cfg.user_data = &location;
  // Only https can connect without a wait: a TLS handshake that never ends then does not hold the task.
  cfg.is_async = https;
  // A new client for each address: nothing of the last reply stays.
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr)
    return PictureResult::NO_MEMORY;
  esp_http_client_set_header(client, "Accept", "image/jpeg,image/png,*/*;q=0.8");
  PictureResult result = this->open_(client, https);
  if (result == PictureResult::LOADED) {
    const int64_t length = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (length < 0)
      result = this->fail_("no reply");
    else if (status == 200)
      result = this->read_body_(client, length);
    else if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)
      result = this->fail_("HTTP " + std::to_string(status));
    else if (location.empty())
      result = this->fail_("redirect to nowhere");
  }
  this->forget_socket_();
  esp_http_client_cleanup(client);
  return this->stop_ ? PictureResult::STOPPED : result;
}

esp_err_t PictureLoader::on_event_(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "Location") == 0)
    *static_cast<std::string *>(event->user_data) = event->header_value;
  return ESP_OK;
}

PictureResult PictureLoader::open_(esp_http_client_handle_t client, bool https) {
  if (this->stop_)
    return PictureResult::STOPPED;
  // This waits for the name and the connection. Only then stop() has a socket to end.
  const uint32_t start = millis();
  esp_err_t err = esp_http_client_open(client, 0);
  uint32_t last_data = millis();
  // After a full wait esp-tls has lost track of the connection: it would never complete.
  if (err == ESP_ERR_HTTP_EAGAIN && last_data - start >= static_cast<uint32_t>(WAIT_MS))
    return this->fail_("no connection");
  while (err == ESP_ERR_HTTP_EAGAIN) {
    // The TLS handshake goes on. The time limit and stop() count here too.
    if (this->stop_)
      return PictureResult::STOPPED;
    const int fd = esp_http_client_get_socket(client);
    if (fd < 0)
      break;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(fd, &readable);
    timeval wait{0, 100 * 1000};
    if (::select(fd + 1, &readable, nullptr, nullptr, &wait) != 0)
      last_data = millis();
    else if (millis() - last_data > static_cast<uint32_t>(WAIT_MS))
      return this->fail_("no TLS connection");
    esp_http_client_set_timeout_ms(client, 1);
    err = esp_http_client_open(client, 0);
  }
  if (err != ESP_OK)
    return this->fail_(std::string("no connection: ") + esp_err_to_name(err));
  const int fd = esp_http_client_get_socket(client);
  if (https) {
    // From here on each read waits, as over http.
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0)
      return this->fail_("no socket");
    esp_http_client_set_timeout_ms(client, WAIT_MS);
  }
  return this->use_socket_(fd) ? PictureResult::LOADED : PictureResult::STOPPED;
}

PictureResult PictureLoader::read_body_(esp_http_client_handle_t client, int64_t length) {
  if (length > static_cast<int64_t>(MAX_FILE))
    return this->fail_("larger than 16 MB");
  size_t room = length > 0 ? length : FIRST_BUFFER;
  const auto fits = [](size_t more) { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= more + KEEP_FREE; };
  if (!fits(room))
    return PictureResult::NO_MEMORY;
  this->data_ = static_cast<uint8_t *>(heap_caps_malloc(room, MALLOC_CAP_SPIRAM));
  if (this->data_ == nullptr)
    return PictureResult::NO_MEMORY;
  while (!this->stop_) {
    if (this->size_ == room) {
      if (length > 0)
        break;
      if (room == MAX_FILE)
        return this->fail_("larger than 16 MB");
      room = std::min(room * 2, MAX_FILE);
      auto *larger = fits(room) ? heap_caps_realloc(this->data_, room, MALLOC_CAP_SPIRAM) : nullptr;
      if (larger == nullptr)
        return PictureResult::NO_MEMORY;
      this->data_ = static_cast<uint8_t *>(larger);
    }
    const int n = esp_http_client_read(client, reinterpret_cast<char *>(this->data_ + this->size_),
                                       std::min<size_t>(room - this->size_, READ_SIZE));
    if (n < 0)
      return this->fail_("the download stopped");
    if (n == 0)
      break;
    this->size_ += n;
  }
  if (!esp_http_client_is_complete_data_received(client))
    return this->fail_("the download stopped");
  return PictureResult::LOADED;
}

PictureResult PictureLoader::decode_jpeg_() {
  if (!this->image_->begin_decode(this->size_, runtime_image::JPEG))
    return PictureResult::NO_MEMORY;
  FileSource source(this->data_, this->size_);
  int step = this->image_->begin_source(&source);
  if (step == 0) {
    // A few rows at a time: the picture can be out of date before it is ready.
    int rows = 0;
    do {
      // Decoding is work without a wait: let the idle task run.
      if (++rows % 8 == 0)
        vTaskDelay(1);
      step = this->stop_ ? runtime_image::DECODE_ERROR_READ : this->image_->decode_step();
    } while (step == runtime_image::DECODE_STEP_MORE);
  }
  if (step == runtime_image::DECODE_STEP_DONE)
    return PictureResult::LOADED;
  // The decoder must not keep the source, which ends here.
  this->image_->abort_decode();
  if (step == runtime_image::DECODE_ERROR_OUT_OF_MEMORY)
    return PictureResult::NO_MEMORY;
  return this->fail_("bad JPEG");
}

bool PictureLoader::use_socket_(int fd) {
  std::lock_guard<std::mutex> guard(this->socket_lock_);
  if (this->stop_)
    return false;
  this->socket_ = fd;
  return true;
}

void PictureLoader::forget_socket_() {
  std::lock_guard<std::mutex> guard(this->socket_lock_);
  this->socket_ = -1;
}

}  // namespace esphome::sonos_ui
