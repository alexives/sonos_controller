// Test version: a web request with no network. The calls for a handler are
// those of ESPHome's web_server_idf, with the same results for bad input, and
// a test makes the request from its own thread, as the web server's task does:
//
//   auto r = web_server_base::global_web_server_base->request({.url = "/ui?page=1"});
//   CHECK(r.status == 200 && r.body == "ok\n");
//   web.request({.method = "POST", .url = "/login", .body = "password=wrong"});
//   web.request({.method = "POST", .url = "/api/firmware", .headers = {{"Cookie", "..."}},
//                .type = "application/octet-stream", .body = file, .parts = {1, 100}});
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/string_ref.h"

#ifdef TEST_REAL_SETTINGS
// The real panel_settings, with all that a release build has. Defined here,
// and not for the whole build, because ESPHome's own files would then need the
// real parts too. panel_settings.h includes this file first.
#define USE_WIFI
#define USE_OTA
#define USE_OTA_PASSWORD
#define USE_UPDATE
#define USE_CRASH_REPORT
#endif

namespace esphome::web_server_base {

struct TestRequest {
  static constexpr size_t ALL = SIZE_MAX;

  std::string method = "GET", url = "/";
  std::map<std::string, std::string> headers = {};
  std::string type = "application/x-www-form-urlencoded";  // of the body
  std::string body = {};
  std::vector<size_t> parts = {};  // how many bytes come at a time; the rest as they fit
  size_t stop_after = ALL;         // of the body: then the browser goes away
};

struct TestReply {
  int status = 0;        // 0: no handler took the request
  std::string type, body;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string header(const std::string &name) const {
    for (const auto &h : this->headers)
      if (h.first == name)
        return h.second;
    return "";
  }
};

}  // namespace esphome::web_server_base

// ---------------------------------------------------------------- ESP-IDF

enum http_method { HTTP_DELETE = 0, HTTP_GET = 1, HTTP_HEAD = 2, HTTP_POST = 3, HTTP_PUT = 4, HTTP_OPTIONS = 6 };

struct httpd_req_t {
  int method;
  const char *uri;
  size_t content_len;
  // The rest is for the test version. The headers of a reply are pointers
  // until it goes out, as in the real one.
  const esphome::web_server_base::TestRequest *request;
  esphome::web_server_base::TestReply *reply;
  size_t received, part;
  std::vector<std::pair<const char *, const char *>> headers;
  const char *status, *type;
  bool sent;
};

constexpr int HTTPD_RESP_USE_STRLEN = -1;
int httpd_resp_set_status(httpd_req_t *req, const char *status);
int httpd_resp_set_type(httpd_req_t *req, const char *type);
int httpd_resp_set_hdr(httpd_req_t *req, const char *name, const char *value);
int httpd_resp_send(httpd_req_t *req, const char *data, ptrdiff_t size);

// ---------------------------------------------------------------- ESPHome

namespace esphome::web_server_base {

class AsyncWebServerRequest;

class AsyncWebServerResponse {
 public:
  AsyncWebServerResponse(httpd_req_t *req, std::string body) : req_(req), body_(std::move(body)) {}
  void addHeader(const char *name, const char *value) { httpd_resp_set_hdr(this->req_, name, value); }
  const std::string &body() const { return this->body_; }

 protected:
  httpd_req_t *req_;
  std::string body_;
};

class AsyncWebServerRequest {
 public:
  static constexpr size_t URL_BUF_SIZE = 513;  // CONFIG_HTTPD_MAX_URI_LEN + 1

  AsyncWebServerRequest(httpd_req_t *req, std::string form) : req_(req), form_(std::move(form)) {}

  http_method method() const { return static_cast<http_method>(this->req_->method); }
  StringRef url_to(std::span<char, URL_BUF_SIZE> buffer) const;
  size_t contentLength() const { return this->req_->content_len; }
  operator httpd_req_t *() const { return this->req_; }

  optional<std::string> get_header(const char *name) const;
  bool hasHeader(const char *name) const { return this->get_header(name).has_value(); }
  bool hasParam(const char *name) const { return this->find_(name).has_value(); }
  bool hasArg(const char *name) const { return this->hasParam(name); }
  std::string arg(const char *name) const { return this->find_(name).value_or(""); }

  void send(AsyncWebServerResponse *response);
  void send(int code, const char *type = nullptr, const char *content = nullptr);
  AsyncWebServerResponse *beginResponse(int code, const char *type, const std::string &content = "");
  AsyncWebServerResponse *beginResponse(int code, const char *type, const uint8_t *data, size_t size) {
    return this->beginResponse(code, type, std::string(reinterpret_cast<const char *>(data), size));
  }

 protected:
  optional<std::string> find_(const char *name) const;
  void start_(int code, const char *type);

  httpd_req_t *req_;
  std::string form_;
  std::unique_ptr<AsyncWebServerResponse> response_;
};

class AsyncWebHandler {
 public:
  virtual ~AsyncWebHandler() = default;
  virtual bool canHandle(AsyncWebServerRequest *request) const { return false; }
  virtual void handleRequest(AsyncWebServerRequest *request) {}
  virtual void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {}
  virtual bool isRequestHandlerTrivial() const { return true; }
};

class WebServerBase;
extern WebServerBase *global_web_server_base;

class WebServerBase {
 public:
  WebServerBase() {
    if (global_web_server_base == nullptr)
      global_web_server_base = this;
  }

  void init() { this->running_ = true; }
  // Refuses a request that a page of another site makes (Origin).
  void add_handler(AsyncWebHandler *handler) { this->add_(handler, true); }
  void add_handler_without_auth(AsyncWebHandler *handler) { this->add_(handler, false); }

  // ---- For a test ----
  TestReply request(const TestRequest &request);

 protected:
  struct Entry {
    AsyncWebHandler *handler;
    bool guarded;
  };
  void add_(AsyncWebHandler *handler, bool guarded);
  const Entry *find_(AsyncWebServerRequest &request);

  bool running_{false};
  Mutex lock_;  // a component adds its handler while a test already asks
  std::vector<Entry> handlers_;
};

}  // namespace esphome::web_server_base

using esphome::web_server_base::AsyncWebHandler;        // NOLINT
using esphome::web_server_base::AsyncWebServerRequest;  // NOLINT
