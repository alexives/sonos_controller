// A web server on 127.0.0.1 with the replies that a test chooses.
//
//   chip::WebServer web;
//   web.on("/photo.jpg", {.type = "image/jpeg", .body = jpeg});
//   web.on("/list", [](const chip::WebRequest &r) { return chip::WebReply{.body = "..."}; });
//
// While one runs, every address except 127.0.0.1 leads to it: for
// esp_http_client (also https, without TLS) and for http_request, which loads
// the pictures of online_image (http only). With none, no connection works.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace chip {

struct WebRequest {
  std::string method, url, body;               // the url with scheme and host, as the client asked for it
  std::map<std::string, std::string> headers;  // names in lower case
};

struct WebReply {
  static constexpr size_t ALL = SIZE_MAX;
  enum Framing { LENGTH, CHUNKED, UNTIL_CLOSE };

  int status = 200;
  std::string type = "text/plain";
  std::vector<std::pair<std::string, std::string>> headers = {};
  std::string body = {};
  Framing framing = LENGTH;
  size_t length = ALL;     // a Content-Length that is not true
  size_t part = ALL;       // bytes of the body in one send
  int part_delay_ms = 0;   // before each part after the first
  size_t stop_after = ALL; // of the body: then the connection closes
  bool hang = false;       // it stays open after that instead
  std::string raw = {};    // if set, the whole reply with its headers; `part` counts from its start
};

class WebServer {
 public:
  WebServer();
  ~WebServer();
  WebServer(const WebServer &) = delete;

  // For each url with `part` in it. The newest one that fits answers; with
  // none it is a 404. The function runs on a thread of the server.
  void on(const std::string &part, std::function<WebReply(const WebRequest &)> fn);
  void on(const std::string &part, WebReply reply);
  // In the order they came.
  std::vector<WebRequest> requests();
  // How many had `part` in the url.
  int count(const std::string &part);
  // No connection is open: every reply is out.
  bool idle();

 private:
  void accept_loop_();
  void serve_(int fd);

  int listen_{-1};
  uint16_t port_{0};
  std::thread thread_;
  std::mutex lock_;
  std::condition_variable changed_;
  bool stop_{false};
  std::set<int> open_;
  std::vector<std::pair<std::string, std::function<WebReply(const WebRequest &)>>> handlers_;
  std::vector<WebRequest> requests_;
};

// The port of the server that runs now, or 0.
uint16_t web_port();

}  // namespace chip
