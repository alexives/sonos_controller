#pragma once
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 0x101, ESP_ERR_INVALID_ARG = 0x102,
                    ESP_ERR_INVALID_SIZE = 0x104;
constexpr esp_err_t ESP_ERR_HTTP_CONNECT = 0x7002, ESP_ERR_HTTP_EAGAIN = 0x7007,
                    ESP_ERR_HTTP_REDIRECT_DOWNGRADE = 0x700D;
inline const char *esp_err_to_name(esp_err_t err) {
  switch (err) {
    case ESP_OK:
      return "ESP_OK";
    case ESP_FAIL:
      return "ESP_FAIL";
    case ESP_ERR_NO_MEM:
      return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:
      return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_SIZE:
      return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_HTTP_CONNECT:
      return "ESP_ERR_HTTP_CONNECT";
    case ESP_ERR_HTTP_EAGAIN:
      return "ESP_ERR_HTTP_EAGAIN";
    case ESP_ERR_HTTP_REDIRECT_DOWNGRADE:
      return "ESP_ERR_HTTP_REDIRECT_DOWNGRADE";
  }
  return "UNKNOWN ERROR";
}
