// Test versions of the ESP-IDF headers that album.cpp and sonos_ui.cpp
// include: only what they use.
#pragma once
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0, ESP_FAIL = -1;
