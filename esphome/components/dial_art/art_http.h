#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include <sys/socket.h>

#include <esp_http_client.h>
#include <esp_tls.h>
#include <esp_transport.h>

namespace esphome::dial_art {

// The address of a picture, in the parts that a request needs.
struct Address {
  bool https{false};
  std::string host;
  uint16_t port{0};
  std::string path;  // with the query
  std::string url() const;
};

// False for what is no HTTP address. It is checked here because ESP-IDF
// writes the whole address to the log when it cannot read it, and an address
// can have a password or a token in it.
bool parse_address(const std::string &url, Address &out);

// Where a redirect from `from` leads. False: `to` is no address, or it leads
// from HTTPS to HTTP.
bool redirect_address(const Address &from, const std::string &to, Address &out);

// One GET request with esp_http_client, on a connection of our own: it asks
// `stop` at least every 50 ms while it waits, and gives nothing more after a
// true. esp_http_client itself only has a limit for each wait.
class Request {
 public:
  explicit Request(std::function<bool()> stop) : stop_(std::move(stop)) {}
  Request(const Request &) = delete;
  ~Request() { this->close(); }

  // The IP address of the server. This wait cannot be stopped: some seconds,
  // and with no answer from the DNS server about 20.
  bool find(const Address &to, std::string &error);
  // After find(). The HTTP status, or 0 with an error.
  int get(const Address &to, std::string &error);
  // Where a redirect leads, as the server wrote it.
  const std::string &location() const { return this->location_; }
  // The size of the body, or 0 when the server does not tell it.
  int64_t length() const;
  // The body: 0 at its end, < 0 when it stopped before.
  int read(uint8_t *buf, int len);
  // Gives the connection and its RAM back.
  void close();

 protected:
  bool wait_(bool write, int timeout_ms);
  int connect_(const char *host, int timeout_ms);
  int receive_(char *buf, int len, int timeout_ms);
  int send_(const char *buf, int len, int timeout_ms);
  void disconnect_();
  static Request *of_(esp_transport_handle_t transport);
  static esp_err_t on_event_(esp_http_client_event_t *event);

  std::function<bool()> stop_;
  sockaddr_storage server_{};
  socklen_t server_len_{0};
  bool https_{false};
  esp_transport_handle_t transport_{nullptr};
  esp_http_client_handle_t client_{nullptr};
  int fd_{-1};
  esp_tls_t *tls_{nullptr};
  std::string location_;
};

}  // namespace esphome::dial_art
