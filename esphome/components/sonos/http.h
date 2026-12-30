// Minimal HTTP/1.1 client and server over BSD sockets (macOS and ESP-IDF lwIP).
// IPv4 literal addresses only: Sonos speakers are always addressed by IP.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sonos_core {

// The largest body that is read, of a reply or an event. The largest known
// reply (a service description) is 53 KB. A larger body is an error.
constexpr size_t HTTP_MAX_BODY = 256 * 1024;

using Headers = std::vector<std::pair<std::string, std::string>>;

struct HttpResponse {
  int status = 0;
  std::map<std::string, std::string> headers;  // keys in lower case
  std::string body;

  std::string header(const std::string &lower_name) const {
    auto it = headers.find(lower_name);
    return it == headers.end() ? std::string() : it->second;
  }
};

// Sends one request with "Connection: close" and reads the whole reply
// (Content-Length, chunked, or read to close). Returns false on a socket
// error or timeout; `error` then says why.
bool http_request(const std::string &host, uint16_t port, const std::string &method, const std::string &path,
                  const Headers &headers, const std::string &body, HttpResponse &out, int timeout_ms = 4000,
                  std::string *error = nullptr);

enum class HttpOutcome : uint8_t {
  ANSWER,     // a reply, also an HTTP error or a body that is cut short
  NO_ANSWER,  // no connection, or no reply in time
  NOT_SENT,   // a fault on this side, such as no network or no RAM: says nothing about the host
};
// Gets the outcome of every http_request() that its thread makes. nullptr:
// none. The call comes before http_request() returns.
class HttpObserver {
 public:
  virtual void on_http(const std::string &host, HttpOutcome outcome) = 0;

 protected:
  ~HttpObserver() = default;
};
void set_http_observer(HttpObserver *observer);
// Whether a socket error means NOT_SENT. Public for the tests.
bool http_own_fault(int err);

#ifndef ESP_PLATFORM
// Tests send requests for a speaker's address to a local port. The function
// changes host and port, or returns false: the speaker cannot be reached. Set
// it before any thread makes a request; an empty function takes it away.
using HttpRoute = std::function<bool(std::string &host, uint16_t &port)>;
void set_http_route_for_test(HttpRoute route);
#endif

// Splits "http://192.168.1.10:1400/xml/x.xml" into host, port and path.
bool parse_url(const std::string &url, std::string &host, uint16_t &port, std::string &path);

// The local IPv4 address that the system uses to reach `remote_ip` (no
// packet is sent). Empty on failure.
std::string local_ip_for(const std::string &remote_ip);

struct HttpRequest {
  std::string method;
  std::string path;
  std::map<std::string, std::string> headers;  // keys in lower case
  std::string body;
  std::string peer_ip;
};

// A small blocking HTTP server for GENA NOTIFY messages. One request per
// connection; the handler returns the status code to send.
class HttpServer {
 public:
  using Handler = std::function<int(const HttpRequest &)>;

  ~HttpServer();
  // Port 0 picks a free port. Returns false if the socket cannot be opened.
  bool start(uint16_t port = 0);
  void stop();
  uint16_t port() const { return this->port_; }
  bool running() const { return this->fd_ >= 0; }
  // Waits up to `timeout_ms` for connections and handles each one.
  // Returns the number of requests handled.
  int poll(int timeout_ms, const Handler &handler);
  // Requests that could not be read (cut short, over a limit, or too large for the RAM).
  uint32_t failed() const { return this->failed_; }

 private:
  int fd_ = -1;
  uint16_t port_ = 0;
  uint32_t failed_ = 0;
};

}  // namespace sonos_core
