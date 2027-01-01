#include "esp_http_client.h"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "chip.h"
#include "fake_sonos.h"
#include "test_web.h"

struct TestHttpClient {
  std::string url, scheme, host, path, method, location;
  std::map<std::string, std::string> headers;
  int timeout_ms, buffer_size_tx;
  bool is_async;
  esp_err_t (*event_handler)(esp_http_client_event_t *event){nullptr};
  void *user_data{nullptr};

  int fd{-1};
  esp_transport_handle_t transport{nullptr};  // of the user, in place of fd
  bool connected{false};
  std::string in;  // read from the socket, not used yet
  int status{0};
  int64_t length{0}, done{0};  // of the body
  // No length: it ends with the last chunk, or with the connection.
  bool open_end{false}, chunked{false}, complete{false};
  size_t chunk{0};         // bytes left of this one
  bool in_chunk{false};

  bool set_url(const std::string &to) {
    const size_t at = to.find("://");
    if (at == std::string::npos)
      return false;
    const size_t slash = to.find_first_of("/?", at + 3);
    this->url = to;
    this->scheme = to.substr(0, at);
    this->host = to.substr(at + 3, slash == std::string::npos ? slash : slash - at - 3);
    this->path = slash == std::string::npos ? "/" : to.substr(slash);
    return !this->host.empty();
  }

  int limit() const { return chip::http_timeout_ms != 0 ? chip::http_timeout_ms.load() : this->timeout_ms; }
  bool open() const { return this->transport != nullptr ? this->connected : this->fd >= 0; }
  bool send(const std::string &data) {
    if (this->transport == nullptr)
      return fake::send_text(this->fd, data);
    for (size_t at = 0; at < data.size();) {
      const int n = this->transport->write(this->transport, data.data() + at, data.size() - at, this->limit());
      if (n <= 0)
        return false;
      at += n;
    }
    return true;
  }

  // As esp_transport_read(): 0 = no data in time, -1 = closed.
  int fill() {
    const int limit = this->limit();
    if (this->transport != nullptr) {
      char buf[1536];
      const int n = this->transport->read(this->transport, buf, sizeof buf, limit);
      if (n > 0)
        this->in.append(buf, n);
      return n;
    }
    // With TLS, a read from such a socket fails when only a part of a record is there.
    if ((fcntl(this->fd, F_GETFL) & O_NONBLOCK) != 0)
      return -1;
    pollfd p{this->fd, POLLIN, 0};
    if (poll(&p, 1, limit) == 0)
      return 0;
    char buf[2048];
    const ssize_t n = recv(this->fd, buf, sizeof buf, 0);
    if (n <= 0)
      return -1;
    this->in.append(buf, n);
    return n;
  }

  // Up to `len` bytes of the body from what is in RAM.
  int take(char *out, size_t len) {
    if (!this->chunked) {
      if (!this->open_end)
        len = std::min<size_t>(len, this->length - this->done);
    } else if (this->chunk == 0) {
      // The line with the size; from the second chunk on, a line end first.
      const size_t from = this->in_chunk ? 2 : 0, eol = this->in.find("\r\n", from);
      if (this->in.size() < from || eol == std::string::npos)
        return 0;
      this->chunk = strtoul(this->in.c_str() + from, nullptr, 16);
      this->in.erase(0, eol + 2);
      this->in_chunk = true;
      this->complete = this->chunk == 0;
    }
    if (this->chunked)
      len = std::min(len, this->chunk);
    const size_t n = std::min(len, this->in.size());
    memcpy(out, this->in.data(), n);
    this->in.erase(0, n);
    this->done += n;
    if (this->chunked)
      this->chunk -= n;
    return n;
  }

  void close() {
    if (this->connected)
      this->transport->close(this->transport);
    this->connected = false;
    if (this->fd >= 0)
      ::close(this->fd);
    this->fd = -1;
  }
};

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config) {
  if (chip::no_http_client)
    return nullptr;
  auto *c = new TestHttpClient;
  c->method = config->method == HTTP_METHOD_POST ? "POST" : "GET";
  c->timeout_ms = config->timeout_ms != 0 ? config->timeout_ms : 5000;
  c->is_async = config->is_async;
  c->buffer_size_tx = config->buffer_size_tx != 0 ? config->buffer_size_tx : 512;
  c->event_handler = config->event_handler;
  c->user_data = config->user_data;
  c->transport = config->transport;
  if (c->set_url(config->url)) {
    chip::http_clients++;
    return c;
  }
  delete c;
  return nullptr;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *name, const char *value) {
  c->headers[name] = value;
  return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout_ms) {
  c->timeout_ms = timeout_ms;
  return ESP_OK;
}

int esp_http_client_get_socket(esp_http_client_handle_t c) { return c->fd; }

// 127.0.0.1 with a port is a server of the test itself. All others are the one of test_web.h.
static uint16_t port_of(const std::string &host) {
  return host.rfind("127.0.0.1:", 0) == 0 ? atoi(host.c_str() + 10) : chip::web_port();
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len) {
  if (c->is_async && c->scheme == "https") {
    if (c->fd < 0) {
      // real time: a slow connection, on purpose
      std::this_thread::sleep_for(std::chrono::milliseconds(chip::http_connect_ms));
      if (port_of(c->host) == 0 || (c->fd = fake::connect_local(port_of(c->host))) < 0)
        return ESP_ERR_HTTP_CONNECT;
    }
    if (chip::tls_steps > 0) {
      if (chip::tls_steps != INT_MAX)
        chip::tls_steps--;
      return ESP_ERR_HTTP_EAGAIN;
    }
  }
  const bool async = c->is_async && c->scheme == "https";
  if (!async)
    // real time: a slow connection, on purpose
    std::this_thread::sleep_for(std::chrono::milliseconds(chip::http_connect_ms));
  c->close();
  c->in.clear();
  c->location.clear();
  c->status = 0;
  c->length = c->done = 0;
  c->open_end = c->chunked = c->complete = c->in_chunk = false;
  c->chunk = 0;
  if (c->transport != nullptr) {
    c->connected = c->transport->connect(c->transport, c->host.c_str(), 0, c->limit()) == 0;
  } else if (const uint16_t port = port_of(c->host); port != 0) {
    c->fd = fake::connect_local(port);
  }
  if (!c->open())
    return ESP_ERR_HTTP_CONNECT;
  std::string out = c->method + " " + c->path + " HTTP/1.1\r\n";
  if (out.size() > static_cast<size_t>(c->buffer_size_tx))
    return ESP_FAIL;  // "Out of buffer"
  out += "Host: " + c->host + "\r\n";
  if (c->scheme == "https")
    out += "X-Test-Https: 1\r\n";
  for (const auto &h : c->headers)
    out += h.first + ": " + h.second + "\r\n";
  if (write_len > 0)
    out += "Content-Length: " + std::to_string(write_len) + "\r\n";
  if (!c->send(out + "\r\n"))
    return ESP_FAIL;
  // esp-tls leaves it so after is_async.
  if (async)
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) | O_NONBLOCK);
  return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int len) {
  return !chip::http_no_write && c->send(std::string(data, len)) ? len : -1;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c) {
  c->status = -1;
  if (!c->open())
    return ESP_FAIL;
  size_t end;
  while ((end = c->in.find("\r\n\r\n")) == std::string::npos) {
    const int n = c->fill();
    if (n <= 0)
      return n == 0 ? -ESP_ERR_HTTP_EAGAIN : ESP_FAIL;
  }
  const std::string head = c->in.substr(0, end + 2);
  c->in.erase(0, end + 4);
  c->status = atoi(head.c_str() + head.find(' '));
  c->length = -1;
  for (size_t at = head.find("\r\n") + 2; at < head.size(); at = head.find("\r\n", at) + 2) {
    const std::string line = head.substr(at, head.find("\r\n", at) - at);
    std::string name = line.substr(0, line.find(':')), value = line.substr(std::min(line.size(), line.find(':') + 2));
    if (c->event_handler != nullptr) {
      esp_http_client_event_t event{HTTP_EVENT_ON_HEADER, c, c->user_data, name.data(), value.data()};
      c->event_handler(&event);
    }
    if (strncasecmp(line.c_str(), "Content-Length:", 15) == 0)
      c->length = strtoll(value.c_str(), nullptr, 10);
    else if (strncasecmp(line.c_str(), "Location:", 9) == 0)
      c->location = value;
    else if (strncasecmp(line.c_str(), "Transfer-Encoding: chunked", 26) == 0)
      c->chunked = true;
  }
  c->complete = c->length == 0;
  c->open_end = c->length <= 0;
  return std::max<int64_t>(c->length, 0);
}

int64_t esp_http_client_get_content_length(esp_http_client_handle_t c) { return c->length; }

int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->status; }

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) {
  return c->open_end ? c->complete : c->done == c->length;
}

int esp_http_client_read(esp_http_client_handle_t c, char *buffer, int len) {
  if (!c->open())
    return ESP_FAIL;
  int got = 0;
  while (got < len && !esp_http_client_is_complete_data_received(c)) {
    const int n = c->take(buffer + got, len - got);
    got += n;
    if (n > 0 || c->complete)
      continue;
    const int more = c->fill();
    if (more > 0)
      continue;
    if (more == 0)
      return got != 0 ? got : -ESP_ERR_HTTP_EAGAIN;
    // Closed: the right end only for a body with no length and no chunks.
    if (c->open_end && !c->chunked)
      c->complete = true;
    return got == 0 && !esp_http_client_is_complete_data_received(c) ? ESP_FAIL : got;
  }
  return got;
}

esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c) {
  if (c->location.empty())
    return ESP_ERR_INVALID_ARG;
  if (c->scheme == "https" && strncasecmp(c->location.c_str(), "https://", 8) != 0)
    return ESP_ERR_HTTP_REDIRECT_DOWNGRADE;
  if (c->location[0] == '/') {
    c->path = c->location;
    return ESP_OK;
  }
  return c->set_url(c->location) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c) {
  c->close();
  return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) {
  c->close();
  delete c;
  chip::http_clients--;
  return ESP_OK;
}
