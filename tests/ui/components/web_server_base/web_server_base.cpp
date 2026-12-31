#include "web_server_base.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <strings.h>

// ---------------------------------------------------------------- ESP-IDF

int httpd_resp_set_status(httpd_req_t *req, const char *status) {
  req->status = status;
  return 0;
}

int httpd_resp_set_type(httpd_req_t *req, const char *type) {
  req->type = type;
  return 0;
}

int httpd_resp_set_hdr(httpd_req_t *req, const char *name, const char *value) {
  req->headers.emplace_back(name, value);
  return 0;
}

int httpd_resp_send(httpd_req_t *req, const char *data, ptrdiff_t size) {
  if (req->sent)
    abort();  // two replies to one request: the browser would take the second one for the next reply
  req->sent = true;
  auto &reply = *req->reply;
  reply.status = atoi(req->status);
  reply.type = req->type;
  for (const auto &h : req->headers)
    reply.headers.emplace_back(h.first, h.second);
  if (data != nullptr)
    reply.body.assign(data, size == HTTPD_RESP_USE_STRLEN ? strlen(data) : size);
  return 0;
}

// The next bytes of the body, or -1 when the browser is gone.
static int receive(httpd_req_t *req, char *buf, size_t len) {
  const auto &rq = *req->request;
  const size_t end = std::min(rq.stop_after, rq.body.size());
  if (req->received >= end)
    return -1;
  if (req->part < rq.parts.size())
    len = std::min(len, std::max<size_t>(rq.parts[req->part], 1));
  req->part++;
  len = std::min(len, end - req->received);
  memcpy(buf, rq.body.data() + req->received, len);
  req->received += len;
  return len;
}

namespace esphome::web_server_base {

static constexpr size_t MAX_URI = 512, MAX_HEADERS = 1024;  // of the ESP-IDF build
static constexpr size_t RECV_CHUNK_SIZE = 1460;

WebServerBase *global_web_server_base = nullptr;

// ---------------------------------------------------------------- request

static std::string url_decode(const std::string &in) {
  std::string out;
  for (size_t i = 0; i < in.size(); i++) {
    if (in[i] == '%' && i + 2 < in.size() && isxdigit(in[i + 1]) && isxdigit(in[i + 2])) {
      out += static_cast<char>(strtol(in.substr(i + 1, 2).c_str(), nullptr, 16));
      i += 2;
    } else {
      out += in[i] == '+' ? ' ' : in[i];
    }
  }
  // The real one is a C string: %00 ends it.
  return out.c_str();
}

StringRef AsyncWebServerRequest::url_to(std::span<char, URL_BUF_SIZE> buffer) const {
  const std::string uri = this->req_->uri;
  const std::string path = url_decode(uri.substr(0, uri.find('?')));
  const size_t n = std::min(path.size(), URL_BUF_SIZE - 1);
  memcpy(buffer.data(), path.data(), n);
  buffer[n] = '\0';
  return StringRef(buffer.data(), n);
}

optional<std::string> AsyncWebServerRequest::get_header(const char *name) const {
  for (const auto &h : this->req_->request->headers)
    if (strcasecmp(h.first.c_str(), name) == 0 && !h.second.empty())
      return h.second;
  return {};
}

// As httpd_query_key_value(): a name with no "=" ends the search.
static optional<std::string> find_in(const std::string &query, const char *name) {
  for (size_t at = 0; at < query.size();) {
    const size_t eq = query.find('=', at);
    if (eq == std::string::npos)
      break;
    const size_t end = std::min(query.find('&', eq), query.size());
    if (eq - at == strlen(name) && strncasecmp(query.c_str() + at, name, eq - at) == 0)
      return url_decode(query.substr(eq + 1, end - eq - 1));
    at = end + 1;
  }
  return {};
}

optional<std::string> AsyncWebServerRequest::find_(const char *name) const {
  auto value = find_in(this->form_, name);
  const char *query = strchr(this->req_->uri, '?');
  if (!value.has_value() && query != nullptr)
    value = find_in(query + 1, name);
  return value;
}

void AsyncWebServerRequest::start_(int code, const char *type) {
  // The codes that the real one knows; the others go out as 500.
  static const char *const STATUS[] = {"200 OK",        "204 No Content", "400 Bad Request",         "401 Unauthorized",
                                       "403 Forbidden", "404 Not Found",  "409 Conflict",
                                       "422 Unprocessable Entity",        "503 Service Unavailable"};
  const char *status = "500 Internal Server Error";
  for (const char *s : STATUS)
    if (atoi(s) == code)
      status = s;
  httpd_resp_set_status(this->req_, status);
  if (type != nullptr && *type != 0)
    httpd_resp_set_type(this->req_, type);
}

void AsyncWebServerRequest::send(int code, const char *type, const char *content) {
  this->start_(code, type);
  httpd_resp_send(this->req_, content, content == nullptr ? 0 : HTTPD_RESP_USE_STRLEN);
}

AsyncWebServerResponse *AsyncWebServerRequest::beginResponse(int code, const char *type, const std::string &content) {
  this->start_(code, type);
  this->response_ = std::make_unique<AsyncWebServerResponse>(this->req_, content);
  return this->response_.get();
}

void AsyncWebServerRequest::send(AsyncWebServerResponse *response) {
  httpd_resp_send(this->req_, response->body().data(), response->body().size());
}

// ---------------------------------------------------------------- server

void WebServerBase::add_(AsyncWebHandler *handler, bool guarded) {
  LockGuard guard(this->lock_);
  // A handler from before the server runs gets no requests.
  if (this->running_)
    this->handlers_.push_back({handler, guarded});
}

const WebServerBase::Entry *WebServerBase::find_(AsyncWebServerRequest &request) {
  LockGuard guard(this->lock_);
  for (const auto &e : this->handlers_)
    if (e.handler->canHandle(&request))
      return &e;
  return nullptr;
}

// Same site: the Origin is "<scheme>://" and then the Host.
static bool origin_ok(const AsyncWebServerRequest &request) {
  const auto origin = request.get_header("Origin"), host = request.get_header("Host");
  if (!origin.has_value())
    return true;
  const size_t at = origin->find("://");
  return host.has_value() && at != std::string::npos && origin->substr(at + 3) == *host;
}

TestReply WebServerBase::request(const TestRequest &rq) {
  TestReply reply;
  size_t headers = 0;
  for (const auto &h : rq.headers)
    headers += h.first.size() + h.second.size() + 4;
  if (rq.url.size() > MAX_URI || headers > MAX_HEADERS) {
    reply.status = rq.url.size() > MAX_URI ? 414 : 431;
    return reply;
  }
  const bool post = rq.method == "POST";
  const int method = post ? HTTP_POST : rq.method == "GET" ? HTTP_GET : rq.method == "OPTIONS" ? HTTP_OPTIONS : -1;
  if (method < 0) {
    reply.status = 405;
    return reply;
  }
  httpd_req_t req{};
  req.method = method;
  req.uri = rq.url.c_str();
  req.content_len = rq.body.size();
  req.request = &rq;
  req.reply = &reply;
  req.status = "200 OK";
  req.type = "text/html";

  const bool form = !post || rq.type.empty() || rq.type.find("application/x-www-form-urlencoded") == 0;
  std::string fields;
  if (post && form) {
    if (rq.body.size() > MAX_HEADERS) {
      reply.status = 400;
      return reply;
    }
    while (fields.size() < rq.body.size()) {
      char buf[MAX_HEADERS];
      const int n = receive(&req, buf, rq.body.size() - fields.size());
      if (n < 0) {
        reply.status = 400;
        return reply;
      }
      fields.append(buf, n);
    }
  }
  AsyncWebServerRequest request(&req, fields);
  const Entry *entry = this->find_(request);
  if (entry == nullptr)
    return reply;
  const Entry e = *entry;
  const bool allowed = !e.guarded || origin_ok(request);
  if (!form) {
    // In a buffer of the exact size, so that a read past the end shows.
    for (size_t index = 0; index < rq.body.size();) {
      char buf[RECV_CHUNK_SIZE];
      const int n = receive(&req, buf, std::min(rq.body.size() - index, RECV_CHUNK_SIZE));
      if (n < 0) {
        reply.status = 400;  // handleRequest() does not run
        return reply;
      }
      std::vector<uint8_t> data(buf, buf + n);
      if (allowed)
        e.handler->handleBody(&request, data.data(), data.size(), index, rq.body.size());
      index += n;
    }
  }
  if (allowed)
    e.handler->handleRequest(&request);
  else
    request.send(403);
  return reply;
}

}  // namespace esphome::web_server_base
