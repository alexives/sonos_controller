#include "dial_art.h"

#include <algorithm>
#include <cstring>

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
static const uint32_t SLOT_MAGIC = 0x44415233;  // "DAR3": change it when the format or the look changes
static const int RADIUS = 14;
static const size_t PIXEL_BYTES = DialArt::SIZE * DialArt::SIZE * sizeof(uint16_t);
static_assert(SLOT_DATA + PIXEL_BYTES <= SLOT_SIZE);

// A favorite waits for this much free RAM: a TLS connection, or the PNG
// decoder (38 KB) and the picture, with a margin for the rest.
static const size_t MIN_FREE = 75 * 1024;
static const uint32_t RETRY_MS = 60 * 60 * 1000;
// The Sonos task did not stop for a favorite: it has much to do.
static const uint32_t BUSY_MS = 60 * 1000;
// The home art again after a failure: some errors pass, others stay.
static const uint32_t HOME_RETRY_MS[] = {30 * 1000, 2 * 60 * 1000, 10 * 60 * 1000};
// The longest time for a picture, from the first connection on. Measured on a
// Dial: a PNG of 4096 x 4096 pixels takes 42 s to decode.
static const uint32_t LOAD_MS = 60 * 1000;
// The block for the home art was not there.
static const uint32_t BLOCK_RETRY_MS = 60 * 1000;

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
  // Taken at boot, so that it is there later. Only set_home_off() gives it back.
  this->home_px_at_ = millis();
  this->tend_home_px_();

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
  this->home_at_ = millis();
  this->home_failed_ = 0;
  if (this->running_)
    this->cancel_ = true;  // an older home art, or a favorite: this one goes first
}

void DialArt::set_home_off(bool off) {
  if (off == this->home_off_)
    return;
  this->home_off_ = off;
  this->home_px_at_ = millis();
  if (off) {
    this->home_ready_ = this->home_wanted_ = false;
    if (this->running_ && this->job_.slot < 0)
      this->cancel_ = true;
  } else {
    // The block is still there if a download kept it.
    this->home_wanted_ = !this->home_url_.empty() && this->home_px_ != nullptr;
    this->home_at_ = millis();
    this->home_failed_ = 0;
  }
  // In a pause it only gives the block back: loop() takes it after that.
  if (!this->running_ && (off || !this->paused_))
    this->tend_home_px_();
}

// Not while a download runs: its task writes to the block.
void DialArt::tend_home_px_() {
  if (this->home_off_) {
    heap_caps_free(this->home_px_);
    this->home_px_ = nullptr;
    return;
  }
  if (this->home_px_ != nullptr || static_cast<int32_t>(millis() - this->home_px_at_) < 0)
    return;
  this->home_px_ = static_cast<uint16_t *>(heap_caps_malloc(PIXEL_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (this->home_px_ == nullptr) {
    ESP_LOGW(TAG, "No memory for the home art");
    this->home_px_at_ = millis() + BLOCK_RETRY_MS;
    return;
  }
  fill_dsc_(this->home_dsc_, reinterpret_cast<const uint8_t *>(this->home_px_));
  this->home_wanted_ = !this->home_url_.empty();
  this->home_at_ = millis();
  this->home_failed_ = 0;
}

void DialArt::set_in_use(bool on) {
  this->in_use_ = on;
  if (on && this->running_ && this->job_.slot >= 0)
    this->cancel_ = true;
}

void DialArt::set_paused(bool on) { this->paused_ = on; }

bool DialArt::running() const { return this->running_; }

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
  if (this->paused_)
    return;
  this->tend_home_px_();
  if (!network::is_connected())
    return;
  const uint32_t now = millis();
  if (this->home_wanted_ && this->home_px_ != nullptr && static_cast<int32_t>(now - this->home_at_) >= 0) {
    this->home_wanted_ = false;
    this->start_({this->home_url_, 0, -1});
    return;
  }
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
    if (this->job_.slot >= 0) {
      this->next_favorite_ = millis() + 60000;
    } else {
      this->home_wanted_ = true;
      this->home_at_ = millis() + 5000;
    }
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
    // The server only: the rest of an address can have a password or a token.
    Address at;
    ESP_LOGW(TAG, "%s failed after %u ms: %s (%s)", home ? "Home art" : "Favorite art", (unsigned) ms,
             this->error_.c_str(), parse_address(this->job_.url, at) ? at.host.c_str() : "no server");
    if (!home) {
      if (this->busy_)
        this->next_favorite_ = millis() + BUSY_MS;
      else
        this->retry_at_[this->job_.hash] = millis() + RETRY_MS;
    } else if (this->home_failed_ < std::size(HOME_RETRY_MS)) {
      this->home_wanted_ = true;
      this->home_at_ = millis() + HOME_RETRY_MS[this->home_failed_++];
    }
  }
  if (home) {
    this->home_ready_ = this->ok_ && !this->home_off_ && this->job_.url == this->home_url_;
    this->home_wanted_ &= !this->home_ready_;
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
    self->busy_ = false;
    self->load_from_ = self->rested_at_ = millis();
    self->ok_ = self->run_(error);
    self->drop_hold_();
    self->error_ = std::move(error);
  }
  self->done_ = true;
  vTaskDelete(nullptr);
}

// Only a favorite needs it. False: not now.
bool DialArt::take_hold_() {
  if (this->job_.slot < 0 || this->hold_ == nullptr)
    return true;
  this->held_ = this->hold_(true);
  return this->held_;
}

void DialArt::drop_hold_() {
  if (this->held_)
    this->hold_(false);
  this->held_ = false;
}

bool DialArt::late_() const { return millis() - this->load_from_ >= LOAD_MS; }

// Decoding is work without a wait: let the idle task run.
void DialArt::rest_() {
  if (millis() - this->rested_at_ < 50)
    return;
  vTaskDelay(1);
  this->rested_at_ = millis();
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
  bool ok = this->load_(out, error);
  if (!ok && this->late_() && !this->busy_)
    error = "it took longer than 60 s";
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

bool DialArt::load_(const dial_art_core::OutFn &out, std::string &error) {
  Address at;
  if (!parse_address(request_url(this->job_.url), at)) {
    error = "no HTTP address";
    return false;
  }
  for (int hop = 0; hop < 5; hop++) {
    if (at.https && this->part_ == nullptr) {
      error = "no flash partition for the download";
      return false;
    }
    Request request([this]() { return this->stop_(); });
    // The Sonos task goes on while the name is looked up: that wait cannot be
    // stopped, and it needs little RAM.
    this->drop_hold_();
    if (!request.find(at, error) || this->cancel_)
      return false;
    if (!this->take_hold_()) {
      error = "the Sonos task is busy";
      this->busy_ = true;
      return false;
    }
    if (hop == 0)
      this->load_from_ = millis();
    const int status = request.get(at, error);
    // Over HTTPS, TLS and a decoder do not fit in RAM together: those files go
    // to flash first. The speakers' own art is plain HTTP.
    if (status == 200)
      return at.https ? this->decode_https_(request, out, error) : this->decode_stream_(request, out, error);
    if (status == 0)
      return false;
    if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
      error = "HTTP " + std::to_string(status);
      return false;
    }
    Address next;
    if (!redirect_address(at, request.location(), next)) {
      error = "a redirect that it does not follow";
      return false;
    }
    at = std::move(next);
  }
  error = "too many redirects";
  return false;
}

int DialArt::read_(Request &request, uint8_t *buf, int len) {
  if (this->stop_())
    return -1;
  this->rest_();
  return request.read(buf, len);
}

bool DialArt::decode_stream_(Request &request, const dial_art_core::OutFn &out, std::string &error) {
  return dial_art_core::decode_art([&](uint8_t *buf, int len) { return this->read_(request, buf, len); }, out, SIZE,
                                   RADIUS, this->background_, error);
}

bool DialArt::decode_https_(Request &request, const dial_art_core::OutFn &out, std::string &error) {
  const uint32_t start = this->scratch_at_;
  uint32_t size = 0;
  {
    uint8_t buf[1024];
    uint32_t erased = 0;
    bool ok = true;
    while (true) {
      // Full pieces, so that no write crosses the end of the area.
      int have = 0, n = 0;
      while (have < static_cast<int>(sizeof buf) && (n = this->read_(request, buf + have, sizeof buf - have)) > 0)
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
    request.close();
    if (!ok)
      return false;
  }
  this->scratch_at_ = (start + (size + SECTOR - 1) / SECTOR * SECTOR) % SCRATCH_SIZE;

  uint32_t pos = 0;
  return dial_art_core::decode_art(
      [&](uint8_t *buf, int len) -> int {
        if (this->stop_())
          return -1;
        this->rest_();
        const uint32_t at = (start + pos) % SCRATCH_SIZE;
        const uint32_t n = std::min({static_cast<uint32_t>(len), size - pos, SCRATCH_SIZE - at});
        if (n == 0)
          return 0;
        if (esp_partition_read(this->part_, at, buf, n) != ESP_OK)
          return -1;
        pos += n;
        return n;
      },
      out, SIZE, RADIUS, this->background_, error);
}

bool DialArt::store_(const uint16_t *px, std::string &error) {
  const uint32_t at = SCRATCH_SIZE + this->job_.slot * SLOT_SIZE;
  const SlotHeader head{SLOT_MAGIC, this->job_.hash};
  // One by one: each erase can take 50 ms and more.
  bool ok = true;
  for (uint32_t pos = 0; ok && pos < SLOT_SIZE; pos += SECTOR) {
    if (this->cancel_)
      return false;
    ok = esp_partition_erase_range(this->part_, at + pos, SECTOR) == ESP_OK;
  }
  // The header goes last: a restart in between leaves an empty slot.
  if (!ok || esp_partition_write(this->part_, at + SLOT_DATA, px, PIXEL_BYTES) != ESP_OK ||
      esp_partition_write(this->part_, at, &head, sizeof head) != ESP_OK) {
    error = "flash write failed";
    return false;
  }
  return true;
}

}  // namespace esphome::dial_art
