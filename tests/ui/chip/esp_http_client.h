// The album download never connects: a test must not reach the internet.
#pragma once
#include <cstdint>
#include "esp_err.h"
enum esp_http_client_method_t { HTTP_METHOD_GET, HTTP_METHOD_POST };
struct esp_http_client_config_t {
  const char *url;
  esp_http_client_method_t method;
  int timeout_ms;
  esp_err_t (*crt_bundle_attach)(void *);
  int buffer_size, buffer_size_tx;
};
using esp_http_client_handle_t = void *;
inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *) {
  static int client;
  return &client;
}
inline esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char *, const char *) { return ESP_OK; }
inline esp_err_t esp_http_client_open(esp_http_client_handle_t, int) { return ESP_FAIL; }
inline int esp_http_client_write(esp_http_client_handle_t, const char *, int) { return -1; }
inline int64_t esp_http_client_fetch_headers(esp_http_client_handle_t) { return -1; }
inline int esp_http_client_get_status_code(esp_http_client_handle_t) { return 0; }
inline int esp_http_client_read(esp_http_client_handle_t, char *, int) { return -1; }
inline esp_err_t esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
inline esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { return ESP_OK; }
