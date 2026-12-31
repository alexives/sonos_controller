#include "esp_tls.h"

#include <cerrno>
#include <cstring>

#include <sys/socket.h>
#include <unistd.h>

#include "chip.h"
#include "esp_crt_bundle.h"
#include "esp_transport.h"

// ---------------------------------------------------------------- transport

static bool none_left() {
  if (chip::connections_left == 0)
    return true;
  if (chip::connections_left > 0)
    chip::connections_left--;
  chip::connections++;
  return false;
}

esp_transport_handle_t esp_transport_init() {
  if (none_left())
    return nullptr;
  return new esp_transport_item_t{};
}

esp_err_t esp_transport_destroy(esp_transport_handle_t t) {
  chip::connections--;
  delete t;
  return ESP_OK;
}

void *esp_transport_get_context_data(esp_transport_handle_t t) { return t->data; }

esp_err_t esp_transport_set_context_data(esp_transport_handle_t t, void *data) {
  t->data = data;
  return ESP_OK;
}

esp_err_t esp_transport_set_func(esp_transport_handle_t t, connect_func connect, io_read_func read, io_func write,
                                 trans_func close, poll_func, poll_func, trans_func) {
  *t = {t->data, connect, read, write, close};
  return ESP_OK;
}

// ---------------------------------------------------------------- TLS

struct esp_tls_t {
  int fd;
  esp_tls_conn_state_t state;
};

esp_tls_t *esp_tls_init() {
  if (none_left())
    return nullptr;
  return new esp_tls_t{-1, ESP_TLS_INIT};
}

esp_err_t esp_tls_set_conn_sockfd(esp_tls_t *tls, int fd) {
  tls->fd = fd;
  return ESP_OK;
}

esp_err_t esp_tls_set_conn_state(esp_tls_t *tls, esp_tls_conn_state_t state) {
  tls->state = state;
  return ESP_OK;
}

// Without the certificates, or without a socket, the real one connects to
// nobody or to anybody.
int esp_tls_conn_new_async(const char *host, int host_len, int, const esp_tls_cfg_t *cfg, esp_tls_t *tls) {
  if (tls->fd < 0 || tls->state != ESP_TLS_CONNECTING || cfg->crt_bundle_attach != esp_crt_bundle_attach ||
      host_len == 0 || strlen(host) != static_cast<size_t>(host_len) || chip::tls_fault == chip::TLS_HANDSHAKE)
    return -1;
  if (chip::tls_waits)
    return 0;
  tls->state = ESP_TLS_DONE;
  return 1;
}

static ssize_t result(ssize_t n) {
  return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? ESP_TLS_ERR_SSL_WANT_READ : n;
}

ssize_t esp_tls_conn_read(esp_tls_t *tls, void *data, size_t len) {
  return tls->state != ESP_TLS_DONE || chip::tls_fault == chip::TLS_READ ? -1 : result(recv(tls->fd, data, len, 0));
}

ssize_t esp_tls_conn_write(esp_tls_t *tls, const void *data, size_t len) {
  return tls->state != ESP_TLS_DONE || chip::tls_fault == chip::TLS_WRITE ? -1 : result(send(tls->fd, data, len, MSG_NOSIGNAL));
}

int esp_tls_conn_destroy(esp_tls_t *tls) {
  chip::connections--;
  close(tls->fd);
  delete tls;
  return 0;
}
