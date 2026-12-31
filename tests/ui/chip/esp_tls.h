// No TLS: what goes in comes out. The handshake never ends while
// chip::tls_waits is set.
#pragma once
#include <cstddef>
#include <sys/types.h>
#include "esp_err.h"
constexpr int ESP_TLS_ERR_SSL_WANT_READ = -0x6900, ESP_TLS_ERR_SSL_WANT_WRITE = -0x6880;
enum esp_tls_conn_state_t { ESP_TLS_INIT, ESP_TLS_CONNECTING, ESP_TLS_HANDSHAKE, ESP_TLS_FAIL, ESP_TLS_DONE };
struct esp_tls_cfg_t {
  int timeout_ms;
  esp_err_t (*crt_bundle_attach)(void *);
};
struct esp_tls_t;
esp_tls_t *esp_tls_init();
esp_err_t esp_tls_set_conn_sockfd(esp_tls_t *tls, int fd);
esp_err_t esp_tls_set_conn_state(esp_tls_t *tls, esp_tls_conn_state_t state);
int esp_tls_conn_new_async(const char *host, int host_len, int port, const esp_tls_cfg_t *cfg, esp_tls_t *tls);
ssize_t esp_tls_conn_read(esp_tls_t *tls, void *data, size_t len);
ssize_t esp_tls_conn_write(esp_tls_t *tls, const void *data, size_t len);
int esp_tls_conn_destroy(esp_tls_t *tls);
