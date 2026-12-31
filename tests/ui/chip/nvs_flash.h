#pragma once
#include "chip.h"
#include "esp_err.h"
inline esp_err_t nvs_flash_erase() {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  chip::nvs.blobs.clear();
  chip::nvs_erased++;
  return ESP_OK;
}
