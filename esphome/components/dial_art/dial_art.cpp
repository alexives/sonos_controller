#include "dial_art.h"

#include <algorithm>
#include <cstring>

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/components/network/util.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::dial_art {

static const char *const TAG = "dial_art";

// The partition (sizes also in __init__.py): a scratch area for one HTTPS
// download, then the picture slots. A slot is a header, then the pixels.
static const char *const PARTITION = "dial_art";
static const uint32_t SECTOR = 4096;
static const uint32_t SCRATCH_SIZE = 704 * 1024;
static const uint32_t SLOT_SIZE = 5 * SECTOR;
static const uint32_t SLOT_DATA = 256;
static const uint32_t SLOT_MAGIC = 0x44415232;  // "DAR2": change it when the format or the look changes
static const int RADIUS = 14;
static const size_t PIXEL_BYTES = DialArt::SIZE * DialArt::SIZE * sizeof(uint16_t);
static_assert(SLOT_DATA + PIXEL_BYTES <= SLOT_SIZE);

// A favorite waits for this much free RAM: a TLS connection, or the PNG
// decoder (38 KB) and the picture, with a margin for the rest.
static const size_t MIN_FREE = 75 * 1024;
static const uint32_t RETRY_MS = 60 * 60 * 1000;

struct SlotHeader {
  uint32_t magic;
  uint32_t hash;
};

static size_t free_heap() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static size_t largest_block() { return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }

uint32_t DialArt::hash_(const std::string &url) {
  const uint32_t h = fnv1a_hash(url.c_str());
  return h == 0 || h == UINT32_MAX ? 1 : h;
}

void DialArt::fill_dsc_(lv_image_dsc_t &dsc, const uint8_t *data) {
  dsc = {};
  dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  dsc.header.w = dsc.header.h = SIZE;
  dsc.header.stride = SIZE * sizeof(uint16_t);
  dsc.data_size = PIXEL_BYTES;
  dsc.data = data;
}

void DialArt::setup() {
  // Taken once at boot, so that it is never missing later.
  this->home_px_ = static_cast<uint16_t *>(heap_caps_malloc(PIXEL_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (this->home_px_ == nullptr)
    ESP_LOGE(TAG, "No memory for the home art");
  fill_dsc_(this->home_dsc_, reinterpret_cast<const uint8_t *>(this->home_px_));

  this->part_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PARTITION);
  if (this->part_ == nullptr || this->part_->size < SCRATCH_SIZE + SLOT_SIZE) {
    ESP_LOGE(TAG, "No %s partition: flash this build over USB once", PARTITION);
    this->part_ = nullptr;
    return;
  }
  const void *map = nullptr;
  esp_partition_mmap_handle_t handle;
  const esp_err_t err = esp_partition_mmap(this->part_, SCRATCH_SIZE, this->part_->size - SCRATCH_SIZE,
                                           ESP_PARTITION_MMAP_DATA, &map, &handle);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Could not map the %s partition: %s", PARTITION, esp_err_to_name(err));
    this->part_ = nullptr;
    return;
  }
  this->map_ = static_cast<const uint8_t *>(map);
  this->slots_.resize((this->part_->size - SCRATCH_SIZE) / SLOT_SIZE);
  for (size_t i = 0; i < this->slots_.size(); i++) {
    const uint8_t *at = this->map_ + i * SLOT_SIZE;
    const auto *head = reinterpret_cast<const SlotHeader *>(at);
    fill_dsc_(this->slots_[i].dsc, at + SLOT_DATA);
    if (head->magic == SLOT_MAGIC)
      this->slots_[i].hash = head->hash;
  }
  // Another start in the scratch area each time, so the same sectors do not
  // wear out first.
  this->scratch_at_ = random_uint32() % (SCRATCH_SIZE / SECTOR) * SECTOR;
}

void DialArt::dump_config() {
  int used = 0;
  for (const auto &s : this->slots_)
    used += s.hash != 0;
  ESP_LOGCONFIG(TAG,
                "Dial art:\n"
                "  Pictures in flash: %d of %u",
                used, (unsigned) this->slots_.size());
}

int DialArt::slot_of_(uint32_t hash) const {
  for (size_t i = 0; i < this->slots_.size(); i++)
    if (this->slots_[i].hash == hash)
      return i;
  return -1;
}

// An empty slot, or one whose picture no favorite uses.
int DialArt::free_slot_() const {
  int unused = -1;
  for (size_t i = 0; i < this->slots_.size(); i++) {
    const uint32_t h = this->slots_[i].hash;
    if (h == 0)
      return i;
    if (std::none_of(this->favorites_.begin(), this->favorites_.end(),
                     [h](const std::string &u) { return hash_(u) == h; }))
      unused = i;
  }
  return unused;
}

void DialArt::set_home(const std::string &url) {
  if (url == this->home_url_)
    return;
  this->home_url_ = url;
  this->home_ready_ = false;
  this->home_wanted_ = !url.empty() && this->home_px_ != nullptr;
  if (this->running_)
    this->cancel_ = true;  // an older home art, or a favorite: this one goes first
}

void DialArt::set_in_use(bool on) {
  this->in_use_ = on;
  if (on && this->running_ && this->job_.slot >= 0)
    this->cancel_ = true;
}

void DialArt::set_favorites(std::vector<std::string> urls) {
  this->favorites_ = std::move(urls);
  this->next_favorite_ = millis();
}

const lv_image_dsc_t *DialArt::favorite(const std::string &url) const {
  if (url.empty())
    return nullptr;
  const int slot = this->slot_of_(hash_(url));
  return slot < 0 ? nullptr : &this->slots_[slot].dsc;
}

void DialArt::loop() {
  if (this->running_) {
    if (this->done_)
      this->finish_();
    return;
  }
  if (!network::is_connected())
    return;
  if (this->home_wanted_) {
    this->home_wanted_ = false;
    this->start_({this->home_url_, 0, -1});
    return;
  }
  const uint32_t now = millis();
  if (this->in_use_ || this->part_ == nullptr || this->favorites_.empty() ||
      static_cast<int32_t>(now - this->next_favorite_) < 0)
    return;
  this->next_favorite_ = now + 1000;
  for (const auto &url : this->favorites_) {
    const uint32_t hash = hash_(url);
    if (url.empty() || this->slot_of_(hash) >= 0)
      continue;
    auto retry = this->retry_at_.find(hash);
    if (retry != this->retry_at_.end() && static_cast<int32_t>(now - retry->second) < 0)
      continue;
    if (free_heap() < MIN_FREE) {
      if (!this->low_heap_logged_)
        ESP_LOGW(TAG, "Favorites art waits: %u KB of RAM free, it needs %u KB", (unsigned) (free_heap() / 1024),
                 (unsigned) (MIN_FREE / 1024));
      this->low_heap_logged_ = true;
      this->next_favorite_ = now + 60000;
      return;
    }
    this->low_heap_logged_ = false;
    const int slot = this->free_slot_();
    if (slot >= 0)
      this->start_({url, hash, slot});
    return;
  }
  this->next_favorite_ = now + 60000;  // all done
}

void DialArt::start_(Job job) {
  if (job.slot >= 0)
    this->slots_[job.slot].hash = 0;  // not shown while it is written
  this->job_ = std::move(job);
  this->done_ = false;
  this->cancel_ = false;
  this->error_.clear();
  this->started_ = millis();
  // The task goes away after each download: its stack is RAM too.
  if (xTaskCreate(&DialArt::task_, "dial_art", 10240, this, 1, nullptr) != pdPASS) {
    ESP_LOGW(TAG, "No memory for the download task");
    if (this->job_.slot >= 0)
      this->next_favorite_ = millis() + 60000;
    else
      this->set_timeout("home", 5000, [this]() { this->home_wanted_ = !this->home_url_.empty() && !this->home_ready_; });
    return;
  }
  this->running_ = true;
}

void DialArt::finish_() {
  this->running_ = false;
  const uint32_t ms = millis() - this->started_;
  const bool home = this->job_.slot < 0;
  if (this->cancel_ && !this->ok_) {
    // Something newer was asked for; a favorite gets its turn again.
  } else if (this->ok_) {
    ESP_LOGI(TAG, "%s loaded in %u ms; RAM %u KB free, low point %u KB, largest block %u KB", home ? "Home art" : "Favorite art",
             (unsigned) ms, (unsigned) (free_heap() / 1024),
             (unsigned) (heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned) (largest_block() / 1024));
  } else {
    ESP_LOGW(TAG, "%s failed after %u ms: %s (%.80s)", home ? "Home art" : "Favorite art", (unsigned) ms,
             this->error_.c_str(), this->job_.url.c_str());
    if (!home)
      this->retry_at_[this->job_.hash] = millis() + RETRY_MS;
  }
  if (home) {
    this->home_ready_ = this->ok_ && this->job_.url == this->home_url_;
  } else if (this->ok_) {
    this->slots_[this->job_.slot].hash = this->job_.hash;
  }
  if (this->ok_)
    for (auto &cb : this->callbacks_)
      cb();
}

// ---------------------------------------------------------------- download task

void DialArt::task_(void *arg) {
  auto *self = static_cast<DialArt *>(arg);
  {
    std::string error;
    const bool hold = self->job_.slot >= 0 && self->hold_ != nullptr;
    bool ok = false;
    if (hold && !self->hold_(true)) {
      error = "the Sonos task is busy";
    } else {
      ok = self->run_(error);
      if (hold)
        self->hold_(false);
    }
    self->ok_ = ok;
    self->error_ = std::move(error);
  }
  self->done_ = true;
  vTaskDelete(nullptr);
}

bool DialArt::run_(std::string &error) {
  // The home art has its own buffer. A favorite gets one while it decodes.
  uint16_t *px = nullptr;
  const dial_art_core::OutFn out = [this, &px]() {
    if (this->job_.slot < 0)
      return this->home_px_;
    px = static_cast<uint16_t *>(heap_caps_malloc(PIXEL_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return px;
  };
  // Over HTTPS, TLS and a decoder do not fit in RAM together: those files go
  // to flash first. The speakers' own art is plain HTTP.
  const bool https = this->job_.url.rfind("https://", 0) == 0;
  bool ok = https ? this->decode_https_(out, error) : this->decode_stream_(out, error);
  if (ok && this->job_.slot >= 0)
    ok = this->store_(px, error);
  heap_caps_free(px);
  return ok;
}

// Sonos's image service gives a size: some favorites ask it for 1242 px,
// which comes as a progressive JPEG that does not fit in RAM. At this size
// the same picture is a small PNG.
static std::string request_url(std::string url) {
  if (url.rfind("https://sali.sonos.", 0) != 0)
    return url;
  size_t at = url.find("?w=");
  if (at == std::string::npos)
    at = url.find("&w=");
  if (at == std::string::npos)
    return url;
  const size_t end = url.find('&', at + 3);
  return url.replace(at + 3, end == std::string::npos ? end : end - at - 3, "192");
}

esp_http_client_handle_t DialArt::open_(std::string &error) {
  const std::string url = request_url(this->job_.url);
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.timeout_ms = 8000;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 1536;
  cfg.buffer_size_tx = 2048;  // the request line: art URLs reach 600 characters
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr) {
    error = "no HTTP client";
    return nullptr;
  }
  for (int hop = 0; hop < 5; hop++) {
    const esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
      error = std::string("connection: ") + esp_err_to_name(err);
      break;
    }
    if (esp_http_client_fetch_headers(client) < 0) {
      error = "no reply";
      break;
    }
    const int status = esp_http_client_get_status_code(client);
    if (status == 200)
      return client;
    if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
      error = "HTTP " + std::to_string(status);
      break;
    }
    error = "too many redirects";
    if (esp_http_client_set_redirection(client) != ESP_OK)
      break;
    esp_http_client_close(client);
  }
  esp_http_client_cleanup(client);
  return nullptr;
}

int DialArt::read_(esp_http_client_handle_t client, uint8_t *buf, int len) {
  if (this->cancel_)
    return -1;
  const int n = esp_http_client_read(client, reinterpret_cast<char *>(buf), len);
  if (n == 0 && !esp_http_client_is_complete_data_received(client))
    return -1;
  // Decoding is work without a wait: let the idle task run.
  this->since_yield_ += std::max(n, 0);
  if (this->since_yield_ > 8192) {
    this->since_yield_ = 0;
    vTaskDelay(1);
  }
  return n;
}

bool DialArt::decode_stream_(const dial_art_core::OutFn &out, std::string &error) {
  esp_http_client_handle_t client = this->open_(error);
  if (client == nullptr)
    return false;
  const bool ok = dial_art_core::decode_art(
      [this, client](uint8_t *buf, int len) { return this->read_(client, buf, len); }, out, SIZE, RADIUS,
      this->background_, error);
  esp_http_client_cleanup(client);
  return ok;
}

bool DialArt::decode_https_(const dial_art_core::OutFn &out, std::string &error) {
  if (this->part_ == nullptr) {
    error = "no flash partition for the download";
    return false;
  }
  const uint32_t start = this->scratch_at_;
  uint32_t size = 0;
  {
    esp_http_client_handle_t client = this->open_(error);
    if (client == nullptr)
      return false;
    uint8_t buf[1024];
    uint32_t erased = 0;
    bool ok = true;
    while (true) {
      // Full pieces, so that no write crosses the end of the area.
      int have = 0, n = 0;
      while (have < static_cast<int>(sizeof buf) && (n = this->read_(client, buf + have, sizeof buf - have)) > 0)
        have += n;
      if (n < 0) {
        error = "the download stopped";
        ok = false;
        break;
      }
      if (have == 0)
        break;
      if (size + have > SCRATCH_SIZE) {
        error = "the file is larger than 704 KB";
        ok = false;
        break;
      }
      const uint32_t at = (start + size) % SCRATCH_SIZE;
      if (size >= erased) {
        ok = esp_partition_erase_range(this->part_, at, SECTOR) == ESP_OK;
        erased += SECTOR;
      }
      if (!ok || esp_partition_write(this->part_, at, buf, have) != ESP_OK) {
        error = "flash write failed";
        ok = false;
        break;
      }
      size += have;
      if (have < static_cast<int>(sizeof buf))
        break;
    }
    esp_http_client_cleanup(client);
    if (!ok)
      return false;
  }
  this->scratch_at_ = (start + (size + SECTOR - 1) / SECTOR * SECTOR) % SCRATCH_SIZE;

  uint32_t pos = 0;
  return dial_art_core::decode_art(
      [&](uint8_t *buf, int len) -> int {
        if (this->cancel_)
          return -1;
        const uint32_t at = (start + pos) % SCRATCH_SIZE;
        const uint32_t n = std::min({static_cast<uint32_t>(len), size - pos, SCRATCH_SIZE - at});
        if (n == 0)
          return 0;
        if (esp_partition_read(this->part_, at, buf, n) != ESP_OK)
          return -1;
        if ((pos / 8192) != ((pos + n) / 8192))
          vTaskDelay(1);
        pos += n;
        return n;
      },
      out, SIZE, RADIUS, this->background_, error);
}

bool DialArt::store_(const uint16_t *px, std::string &error) {
  const uint32_t at = SCRATCH_SIZE + this->job_.slot * SLOT_SIZE;
  const SlotHeader head{SLOT_MAGIC, this->job_.hash};
  // The header goes last: a restart in between leaves an empty slot.
  if (esp_partition_erase_range(this->part_, at, SLOT_SIZE) != ESP_OK ||
      esp_partition_write(this->part_, at + SLOT_DATA, px, PIXEL_BYTES) != ESP_OK ||
      esp_partition_write(this->part_, at, &head, sizeof head) != ESP_OK) {
    error = "flash write failed";
    return false;
  }
  return true;
}

}  // namespace esphome::dial_art
