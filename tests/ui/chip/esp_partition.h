// chip::flash (chip.h) as a data partition.
#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"
enum esp_partition_type_t { ESP_PARTITION_TYPE_APP = 0, ESP_PARTITION_TYPE_DATA = 1 };
enum esp_partition_subtype_t { ESP_PARTITION_SUBTYPE_ANY = 0xFF };
enum esp_partition_mmap_memory_t { ESP_PARTITION_MMAP_DATA, ESP_PARTITION_MMAP_INST };
using esp_partition_mmap_handle_t = uint32_t;
struct esp_partition_t {
  uint32_t address, size, erase_size;
  char label[17];
};
const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                const char *label);
esp_err_t esp_partition_mmap(const esp_partition_t *part, size_t offset, size_t size,
                             esp_partition_mmap_memory_t memory, const void **out, esp_partition_mmap_handle_t *handle);
esp_err_t esp_partition_erase_range(const esp_partition_t *part, size_t offset, size_t size);
esp_err_t esp_partition_write(const esp_partition_t *part, size_t offset, const void *data, size_t size);
esp_err_t esp_partition_read(const esp_partition_t *part, size_t offset, void *data, size_t size);
