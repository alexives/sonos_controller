#include "chip.h"

#include <cstring>

#include "esphome/core/hal.h"
#include "esphome/core/preferences.h"

#include "esp_partition.h"

// ---------------------------------------------------------------- time

namespace {
std::atomic<uint64_t> passed_ms{0};
}

void chip::pass(uint32_t ms) { passed_ms += ms; }

extern "C" uint32_t __real__ZN7esphome6millisEv();
extern "C" uint32_t __wrap__ZN7esphome6millisEv() {
  return __real__ZN7esphome6millisEv() + static_cast<uint32_t>(passed_ms);
}
extern "C" uint64_t __real__ZN7esphome9millis_64Ev();
extern "C" uint64_t __wrap__ZN7esphome9millis_64Ev() { return __real__ZN7esphome9millis_64Ev() + passed_ms; }

// ---------------------------------------------------------------- restarts

extern "C" void __wrap__ZN7esphome11Application11safe_rebootEv(void *) { chip::restarts++; }

// Each variable with __NOINIT_ATTR (esp_attr.h): the linker knows where they are.
extern "C" char __start_keeps_data[] __attribute__((weak)), __stop_keeps_data[] __attribute__((weak));
void chip::lose_power() {
  for (char *at = __start_keeps_data; at != __stop_keeps_data; at++)
    *at = static_cast<char>(0xA5);
}

// ---------------------------------------------------------------- preferences

using esphome::host::HostPreferenceBackend;

// It holds nothing but its key.
static_assert(sizeof(HostPreferenceBackend) == sizeof(uint32_t));
static uint32_t key_of(const HostPreferenceBackend *backend) {
  uint32_t key;
  memcpy(&key, backend, sizeof key);
  return key;
}

extern "C" bool __wrap__ZNK7esphome4host21HostPreferenceBackend4saveEPKhm(const HostPreferenceBackend *self,
                                                                          const uint8_t *data, size_t len) {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  if (chip::nvs.full)
    return false;
  chip::nvs.blobs[key_of(self)].assign(data, data + len);
  return true;
}

extern "C" bool __wrap__ZNK7esphome4host21HostPreferenceBackend4loadEPhm(const HostPreferenceBackend *self,
                                                                         uint8_t *data, size_t len) {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  auto it = chip::nvs.blobs.find(key_of(self));
  if (it == chip::nvs.blobs.end() || it->second.size() != len)
    return false;
  memcpy(data, it->second.data(), len);
  return true;
}

extern "C" bool __real__ZN7esphome4host15HostPreferences4syncEv(void *);
extern "C" bool __wrap__ZN7esphome4host15HostPreferences4syncEv(void *self) {
  return !chip::nvs.fail_sync && __real__ZN7esphome4host15HostPreferences4syncEv(self);
}

// ---------------------------------------------------------------- flash

static bool in_range(size_t offset, size_t size) {
  return offset <= chip::flash.bytes.size() && size <= chip::flash.bytes.size() - offset;
}

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t,
                                                const char *label) {
  static esp_partition_t part{0, 0, 4096, "dial_art"};
  part.size = chip::flash.bytes.size();
  const bool found = !chip::flash.missing && type == ESP_PARTITION_TYPE_DATA && strcmp(label, part.label) == 0;
  return found ? &part : nullptr;
}

esp_err_t esp_partition_mmap(const esp_partition_t *, size_t offset, size_t size, esp_partition_mmap_memory_t,
                             const void **out, esp_partition_mmap_handle_t *handle) {
  if (chip::flash.fail_map)
    return ESP_ERR_NO_MEM;
  if (!in_range(offset, size))
    return ESP_ERR_INVALID_ARG;
  *out = chip::flash.bytes.data() + offset;
  *handle = 1;
  return ESP_OK;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *part, size_t offset, size_t size) {
  if (offset % part->erase_size != 0 || !in_range(offset, 0))
    return ESP_ERR_INVALID_ARG;
  if (size % part->erase_size != 0 || !in_range(offset, size))
    return ESP_ERR_INVALID_SIZE;
  if (chip::flash.on_erase)
    chip::flash.on_erase();
  if (chip::flash.fail_erase)
    return ESP_FAIL;
  chip::flash.erases++;
  memset(chip::flash.bytes.data() + offset, 0xFF, size);
  return ESP_OK;
}

esp_err_t esp_partition_write(const esp_partition_t *, size_t offset, const void *data, size_t size) {
  if (!in_range(offset, size))
    return ESP_ERR_INVALID_SIZE;
  if (chip::flash.fail_write || chip::flash.writes_left == 0)
    return ESP_FAIL;
  if (chip::flash.writes_left > 0)
    chip::flash.writes_left--;
  chip::flash.writes++;
  for (size_t i = 0; i < size; i++)
    chip::flash.bytes[offset + i] &= static_cast<const uint8_t *>(data)[i];
  return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t *, size_t offset, void *data, size_t size) {
  if (!in_range(offset, size))
    return ESP_ERR_INVALID_SIZE;
  if (chip::flash.on_read)
    chip::flash.on_read();
  if (chip::flash.fail_read)
    return ESP_FAIL;
  memcpy(data, chip::flash.bytes.data() + offset, size);
  return ESP_OK;
}
