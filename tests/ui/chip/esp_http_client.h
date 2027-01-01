// Talks to the server of the test (test_web.h), never to another computer.
// What it gives for a short, cut or late reply is what ESP-IDF 5.5 gives.
#pragma once
#include <cstdint>
#include "esp_err.h"
#include "esp_transport.h"
struct TestHttpClient;
using esp_http_client_handle_t = TestHttpClient *;
enum esp_http_client_event_id_t { HTTP_EVENT_ERROR, HTTP_EVENT_ON_HEADER };  // of the real ones, only the headers come
struct esp_http_client_event_t {
  esp_http_client_event_id_t event_id;
  esp_http_client_handle_t client;
  void *user_data;
  char *header_key, *header_value;
};
enum esp_http_client_method_t { HTTP_METHOD_GET, HTTP_METHOD_POST };
struct esp_http_client_config_t {
  const char *url;
  esp_http_client_method_t method;
  int timeout_ms;
  esp_err_t (*crt_bundle_attach)(void *);
  int buffer_size, buffer_size_tx;
  bool disable_auto_redirect;  // the calls here never follow one by themselves
  esp_err_t (*event_handler)(esp_http_client_event_t *event);
  void *user_data;
  esp_transport_handle_t transport;  // instead of its own connection
  bool is_async;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *name, const char *value);
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms);
int esp_http_client_get_socket(esp_http_client_handle_t client);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len);
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int len);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);
int64_t esp_http_client_get_content_length(esp_http_client_handle_t client);
int esp_http_client_get_status_code(esp_http_client_handle_t client);
int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client);
esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
