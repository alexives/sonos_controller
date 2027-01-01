#include "test_web.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include "chip.h"
#include "fake_sonos.h"

namespace chip {

static std::atomic<uint16_t> running_port{0};
uint16_t web_port() { return running_port; }

WebServer::WebServer() {
  this->listen_ = fake::listen_local(this->port_);
  running_port = this->port_;
  this->thread_ = std::thread([this] { this->accept_loop_(); });
}

WebServer::~WebServer() {
  running_port = 0;
  std::unique_lock<std::mutex> guard(this->lock_);
  this->stop_ = true;
  shutdown(this->listen_, SHUT_RDWR);
  for (int fd : this->open_)
    shutdown(fd, SHUT_RDWR);
  this->changed_.notify_all();
  this->changed_.wait(guard, [this] { return this->open_.empty(); });
  guard.unlock();
  this->thread_.join();
  close(this->listen_);
}

void WebServer::on(const std::string &part, std::function<WebReply(const WebRequest &)> fn) {
  std::lock_guard<std::mutex> guard(this->lock_);
  this->handlers_.emplace_back(part, std::move(fn));
}

void WebServer::on(const std::string &part, WebReply reply) {
  this->on(part, [reply = std::move(reply)](const WebRequest &) { return reply; });
}

std::vector<WebRequest> WebServer::requests() {
  std::lock_guard<std::mutex> guard(this->lock_);
  return this->requests_;
}

int WebServer::count(const std::string &part) {
  const auto all = this->requests();
  return std::count_if(all.begin(), all.end(),
                       [&](const WebRequest &r) { return r.url.find(part) != std::string::npos; });
}

bool WebServer::idle() {
  std::lock_guard<std::mutex> guard(this->lock_);
  return this->open_.empty();
}

void WebServer::accept_loop_() {
  while (true) {
    const int fd = accept(this->listen_, nullptr, nullptr);
    std::lock_guard<std::mutex> guard(this->lock_);
    if (fd < 0 || this->stop_) {
      if (fd >= 0)
        close(fd);
      return;
    }
    this->open_.insert(fd);
    std::thread([this, fd] {
      this->serve_(fd);
      std::lock_guard<std::mutex> guard(this->lock_);
      close(fd);
      this->open_.erase(fd);
      this->changed_.notify_all();
    }).detach();
  }
}

void WebServer::serve_(int fd) {
  std::string in;
  char buf[4096];
  size_t end;
  while ((end = in.find("\r\n\r\n")) == std::string::npos) {
    const ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      return;
    in.append(buf, n);
  }
  WebRequest rq;
  const std::string head = in.substr(0, end + 2);
  size_t at = head.find("\r\n") + 2;
  const size_t space = head.find(' ');
  rq.method = head.substr(0, space);
  const std::string path = head.substr(space + 1, head.find(' ', space + 1) - space - 1);
  while (at < head.size()) {
    const size_t eol = head.find("\r\n", at), colon = head.find(':', at);
    std::string name = head.substr(at, colon - at);
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    const size_t value = head.find_first_not_of(' ', colon + 1);
    rq.headers[name] = head.substr(value, eol - value);
    at = eol + 2;
  }
  // esp_http_client.cpp says it in a header: there is no TLS here.
  rq.url = (rq.headers.erase("x-test-https") ? "https://" : "http://") + rq.headers["host"] + path;
  rq.body = in.substr(end + 4);
  const size_t length = strtoul(rq.headers["content-length"].c_str(), nullptr, 10);
  while (rq.body.size() < length) {
    const ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      return;
    rq.body.append(buf, n);
  }

  std::function<WebReply(const WebRequest &)> fn = [](const WebRequest &) { return WebReply{.status = 404}; };
  {
    std::lock_guard<std::mutex> guard(this->lock_);
    this->requests_.push_back(rq);
    for (const auto &h : this->handlers_)
      if (rq.url.find(h.first) != std::string::npos)
        fn = h.second;
  }
  WebReply reply = fn(rq);
  if (!reply.raw.empty()) {
    reply.body = reply.raw;
    reply.framing = WebReply::UNTIL_CLOSE;
  }

  std::string out = "HTTP/1.1 " + std::to_string(reply.status) + " Test\r\nConnection: close\r\n";
  if (!reply.type.empty())
    out += "Content-Type: " + reply.type + "\r\n";
  for (const auto &h : reply.headers)
    out += h.first + ": " + h.second + "\r\n";
  if (reply.framing == WebReply::CHUNKED)
    out += "Transfer-Encoding: chunked\r\n";
  else if (reply.framing == WebReply::LENGTH)
    out += "Content-Length: " + std::to_string(reply.length == WebReply::ALL ? reply.body.size() : reply.length) + "\r\n";
  if (reply.raw.empty() && !fake::send_text(fd, out + "\r\n"))
    return;
  const size_t size = std::min(reply.stop_after, reply.body.size());
  for (size_t sent = 0; sent < size;) {
    if (sent != 0 && reply.part_delay_ms != 0)
      // real time: a slow server, on purpose
      std::this_thread::sleep_for(std::chrono::milliseconds(reply.part_delay_ms));
    std::string part = reply.body.substr(sent, std::min(reply.part, size - sent));
    sent += part.size();
    if (reply.framing == WebReply::CHUNKED) {
      char hex[20];
      snprintf(hex, sizeof hex, "%zx\r\n", part.size());
      part = hex + part + "\r\n";
    }
    if (!fake::send_text(fd, part))
      return;
  }
  if (reply.stop_after == WebReply::ALL && reply.framing == WebReply::CHUNKED)
    fake::send_text(fd, "0\r\n\r\n");
  if (reply.hang) {
    std::unique_lock<std::mutex> guard(this->lock_);
    this->changed_.wait(guard, [this] { return this->stop_; });
  }
}

}  // namespace chip

// ---------------------------------------------------------------- addresses

// dial_art finds its servers with this.
extern "C" int __real_getaddrinfo(const char *host, const char *port, const addrinfo *hints, addrinfo **out);
extern "C" int __wrap_getaddrinfo(const char *host, const char *port, const addrinfo *hints, addrinfo **out) {
  if (host == nullptr || strcmp(host, "127.0.0.1") == 0)
    return __real_getaddrinfo(host, port, hints, out);
  if (chip::on_lookup)
    chip::on_lookup();
  const uint16_t to = chip::web_port();
  if (to == 0)
    return EAI_FAIL;
  return __real_getaddrinfo("127.0.0.1", chip::refused ? "1" : std::to_string(to).c_str(), hints, out);
}
