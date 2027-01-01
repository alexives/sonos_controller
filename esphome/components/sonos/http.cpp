#include "http.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "memory.h"

namespace sonos_core {

namespace {

constexpr size_t MAX_HEADERS = 64;
// Connections that wait for poll(). On the chip each one can hold 5.7 KB of
// data, and lwIP resets a connection when more than 6 wait
// (CONFIG_LWIP_TCP_ACCEPTMBOX_SIZE). It ignores one over this number, and the
// sender tries again.
constexpr int EVENT_QUEUE = 4;

std::string lower(std::string s) {
  for (auto &c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return s;
}

std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos)
    return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

void set_error(std::string *error, const std::string &msg) {
  if (error != nullptr)
    *error = msg;
}

void set_timeouts(int fd, int timeout_ms) {
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

bool send_all(int fd, const std::string &data) {
  size_t sent = 0;
  while (sent < data.size()) {
    ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
    if (n <= 0)
      return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

// Sets errno when it fails.
bool connect_timeout(int fd, const sockaddr_in &addr, int timeout_ms) {
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  int rc = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
  if (rc < 0 && errno != EINPROGRESS) {
    const int err = errno;
    fcntl(fd, F_SETFL, flags);
    errno = err;
    return false;
  }
  if (rc < 0) {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    rc = select(fd + 1, nullptr, &wfds, nullptr, &tv);
    if (rc <= 0) {
      const int err = rc == 0 ? ETIMEDOUT : errno;
      fcntl(fd, F_SETFL, flags);
      errno = err;
      return false;
    }
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err != 0) {
      fcntl(fd, F_SETFL, flags);
      errno = err;
      return false;
    }
  }
  fcntl(fd, F_SETFL, flags);
  return true;
}

#ifndef ESP_PLATFORM
HttpTime *g_time = nullptr;
#endif

// The real time: not now_ms(), which stands still in many tests while data
// arrives in real time. Tests of this file set an HttpTime.
int64_t steady_ms() {
#ifndef ESP_PLATFORM
  if (g_time != nullptr)
    return g_time->now_ms();
#endif
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// recv() that waits `wait_ms` at most. `set_ms`: the limit that the socket has.
ssize_t receive(int fd, char *buf, size_t size, int wait_ms, int &set_ms) {
#ifndef ESP_PLATFORM
  if (g_time != nullptr)
    return g_time->receive(fd, buf, size, wait_ms);
#endif
  if (wait_ms != set_ms) {
    timeval tv{};
    tv.tv_sec = wait_ms / 1000;
    tv.tv_usec = (wait_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    set_ms = wait_ms;
  }
  return ::recv(fd, buf, size, 0);
}

bool wait_readable(int fd, int wait_ms) {
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(fd, &rfds);
  timeval tv{wait_ms / 1000, (wait_ms % 1000) * 1000};
  return select(fd + 1, &rfds, nullptr, nullptr, &tv) > 0;
}

// Whether a connection to the listening socket `fd` comes within `wait_ms`.
bool wait_for_connection(int fd, int wait_ms) {
#ifndef ESP_PLATFORM
  if (g_time != nullptr)
    return g_time->connection(fd, wait_ms);
  // Looks each millisecond whether the wait still makes sense.
  if (auto can_come = event_can_come_for_test.load()) {
    for (; wait_ms > 1 && !wait_readable(fd, 1); wait_ms--)
      if (!can_come())
        return false;
  }
#endif
  return wait_readable(fd, wait_ms);
}

void sleep_ms(int ms) {
#ifndef ESP_PLATFORM
  if (g_time != nullptr)
    return g_time->sleep(ms);
#endif
  usleep(ms * 1000);
}

// Reads one message with two limits: the wait for the next bytes, and the
// time for the whole message. Without the second one, a sender of one byte
// each second holds the worker for days.
class Receiver {
 public:
  Receiver(int fd, int idle_ms, int total_ms) : fd_(fd), idle_ms_(idle_ms), end_(steady_ms() + total_ms) {}

  // As recv(). After -1, late() tells whether the time for the message is over.
  ssize_t read(char *buf, size_t size) {
    const int64_t left = this->end_ - steady_ms();
    if (left <= 0) {
      this->late_ = true;
      return -1;
    }
    const int wait_ms = static_cast<int>(std::min<int64_t>(left, this->idle_ms_));
    const int64_t begin = steady_ms();
    const ssize_t n = receive(this->fd_, buf, size, wait_ms, this->set_ms_);
    this->waited_ms_ += steady_ms() - begin;
    // The system can end the wait a moment early, so do not ask the clock.
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && wait_ms < this->idle_ms_)
      this->late_ = true;
    return n;
  }
  // A new limit for the whole message, from now on.
  void allow(int total_ms) { this->end_ = steady_ms() + total_ms; }
  // How long the sender let this side wait. Without the waits for memory.
  int64_t waited_ms() const { return this->waited_ms_; }
  bool late() const { return this->late_; }
  bool expired() const { return steady_ms() >= this->end_; }
  const char *why(const char *other) const { return this->late_ ? "message took too long" : other; }

 private:
  int fd_;
  int idle_ms_;
  int set_ms_ = -1;
  int64_t end_;
  bool late_ = false;
  int64_t waited_ms_ = 0;
};

// Whether a body of `size` fits in RAM with the decoded copies its parser
// makes. A chip with no PSRAM can be short for a moment (a picture decodes):
// waits while `tries` (50 ms each) and time for the message are left. A failed
// allocation restarts the chip, so ask first. `held`: what the body already
// uses of that. `size` is at most HTTP_MAX_BODY, so the sums cannot overflow.
bool wait_for_memory(size_t size, int &tries, const Receiver &in, size_t held = 0) {
  if (size < 4096)
    return true;
  while (true) {
    if (memory_free(size, 3 * size - std::min(held, size)))
      return true;
    if (tries <= 0 || in.expired())
      return false;
    tries--;
    sleep_ms(50);
  }
}

// Makes room in `body` for `more` bytes, or returns false: the body is over
// `max_body`, or the RAM is short. Grows in steps of 4 KB and not with
// reserve(), which can double the capacity.
bool make_room(std::string &body, size_t more, size_t max_body, int &tries, const Receiver &in, std::string *error) {
  if (more > max_body || body.size() > max_body - more) {
    set_error(error, "body too large");
    return false;
  }
  const size_t need = body.size() + more;
  if (need <= body.capacity())
    return true;
  const size_t size = (need + 4095) / 4096 * 4096;
  // A small body needs no check: `need`, because `size` is never under 4 KB.
  if (need >= 4096 && !wait_for_memory(size, tries, in, body.capacity())) {
    set_error(error, HTTP_NO_MEMORY + std::to_string(need) + " bytes");
    return false;
  }
  std::string bigger;
  bigger.reserve(size);
  bigger.append(body);
  body.swap(bigger);
  return true;
}

// Adds the pieces of one body to `body`, through the filter if there is one.
class BodyWriter {
 public:
  BodyWriter(std::string &body, size_t max_body, const Receiver &in, std::string *error, BodyFilter filter)
      : body_(body), max_body_(max_body), in_(in), error_(error), filter_(std::move(filter)) {}

  // Before `size` more bytes arrive: whether they are within the limit and
  // fit in RAM. A filter keeps an unknown part, so add() asks for that.
  bool expect(size_t size) {
    if (size > this->max_body_ || this->received_ > this->max_body_ - size) {
      set_error(this->error_, "body too large");
      return false;
    }
    return this->filter_ || make_room(this->body_, size, this->max_body_, this->tries_, this->in_, this->error_);
  }
  // The same for a length that is known: takes the exact size at once.
  bool expect_all(size_t size) {
    if (this->filter_ || size > this->max_body_)
      return this->expect(size);
    if (!wait_for_memory(size, this->tries_, this->in_)) {
      set_error(this->error_, HTTP_NO_MEMORY + std::to_string(size) + " bytes");
      return false;
    }
    // Growth by doubling needs up to three times the size.
    this->body_.reserve(size);
    return true;
  }
  // Adds bytes that expect() allowed.
  bool add(const char *data, size_t size) {
    this->received_ += size;
    if (!this->filter_) {
      this->body_.append(data, size);
      return true;
    }
    this->piece_.assign(data, size);
    this->filter_(this->piece_);
    if (!make_room(this->body_, this->piece_.size(), this->max_body_, this->tries_, this->in_, this->error_))
      return false;
    this->body_.append(this->piece_);
    return true;
  }
  size_t received() const { return this->received_; }

 private:
  std::string &body_;
  size_t max_body_;
  const Receiver &in_;
  std::string *error_;
  BodyFilter filter_;
  std::string piece_;
  size_t received_ = 0;
  int tries_ = 60;  // 3 s of waits for memory in all, however the body grows
};

// Reads a message head (start line + headers) and its body from `in`.
// `start_line` gets the first line, `headers` the lower-case header map.
// `read_to_close`: a reply with no length is read to close; a request with no
// length has no body. `max_body` is for a body with no filter: one with a
// filter has HTTP_MAX_BODY, because only a part takes memory. `choose` gives the filter for the body, `received` gets
// the size of the body before it.
bool read_message(Receiver &in, std::string &start_line, std::map<std::string, std::string> &headers, std::string &body,
                  size_t max_body, bool read_to_close, std::string *error,
                  const HttpServer::ChooseFilter &choose = nullptr, size_t *received = nullptr) {
  std::string buf;
  char chunk[1024];
  size_t head_end;
  while ((head_end = buf.find("\r\n\r\n")) == std::string::npos) {
    ssize_t n = in.read(chunk, sizeof(chunk));
    if (n <= 0) {
      set_error(error, n == 0 ? "connection closed before headers" : in.why("recv failed or timed out"));
      return false;
    }
    buf.append(chunk, static_cast<size_t>(n));
    if (buf.size() > 16384) {
      set_error(error, "headers too large");
      return false;
    }
  }
  std::string head = buf.substr(0, head_end);
  std::string rest = buf.substr(head_end + 4);

  size_t pos = 0;
  size_t eol = head.find("\r\n");
  start_line = head.substr(0, eol);
  pos = eol == std::string::npos ? head.size() : eol + 2;
  while (pos < head.size()) {
    eol = head.find("\r\n", pos);
    std::string line = head.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
    pos = eol == std::string::npos ? head.size() : eol + 2;
    size_t colon = line.find(':');
    if (colon == std::string::npos)
      continue;
    headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    // Each one takes far more memory than its text.
    if (headers.size() > MAX_HEADERS) {
      set_error(error, "too many headers");
      return false;
    }
  }

  BodyFilter filter = choose ? choose(headers) : nullptr;
  if (filter)
    max_body = HTTP_MAX_BODY;
  BodyWriter out(body, max_body, in, error, std::move(filter));
  auto te = headers.find("transfer-encoding");
  auto cl = headers.find("content-length");
  if (te != headers.end() && lower(te->second).find("chunked") != std::string::npos) {
    // Decode chunks as they arrive; `raw` holds only what is not decoded yet.
    std::string raw = std::move(rest);
    auto receive = [&]() {
      ssize_t n = in.read(chunk, sizeof(chunk));
      if (n <= 0) {
        set_error(error, in.why("chunked body cut short"));
        return false;
      }
      raw.append(chunk, static_cast<size_t>(n));
      return true;
    };
    while (true) {
      size_t line_end;
      while ((line_end = raw.find("\r\n")) == std::string::npos) {
        if (raw.size() > 1024) {
          set_error(error, "chunk size line too long");
          return false;
        }
        if (!receive())
          return false;
      }
      const std::string size = raw.substr(0, line_end);
      char *size_end = nullptr;
      size_t left = strtoul(size.c_str(), &size_end, 16);
      if (size_end == size.c_str()) {  // no number: not the end of the body
        set_error(error, "bad chunk size");
        return false;
      }
      raw.erase(0, line_end + 2);
      if (left == 0)
        break;
      if (!out.expect(left))
        return false;
      while (left > 0) {
        if (raw.empty() && !receive())
          return false;
        size_t n = std::min(left, raw.size());
        if (!out.add(raw.data(), n))
          return false;
        raw.erase(0, n);
        left -= n;
      }
      while (raw.size() < 2) {  // the line end after the data
        if (!receive())
          return false;
      }
      raw.erase(0, 2);
    }
  } else if (cl != headers.end()) {
    size_t want = strtoul(cl->second.c_str(), nullptr, 10);
    if (!out.expect_all(want))
      return false;
    // Bytes past the length are dropped: they would make the body grow.
    if (!out.add(rest.data(), std::min(rest.size(), want)))
      return false;
    while (out.received() < want) {
      ssize_t n = in.read(chunk, sizeof(chunk));
      if (n <= 0) {
        set_error(error, in.why("body cut short"));
        return false;
      }
      if (!out.add(chunk, std::min(static_cast<size_t>(n), want - out.received())))
        return false;
    }
  } else if (read_to_close) {
    if (!out.expect(rest.size()) || !out.add(rest.data(), rest.size()))
      return false;
    while (true) {
      ssize_t n = in.read(chunk, sizeof(chunk));
      if (in.late()) {  // the reply is not complete
        set_error(error, in.why(""));
        return false;
      }
      if (n <= 0)
        break;
      if (!out.expect(static_cast<size_t>(n)) || !out.add(chunk, static_cast<size_t>(n)))
        return false;
    }
  }
  if (received != nullptr)
    *received = out.received();
  return true;
}

thread_local HttpObserver *t_observer = nullptr;

#ifdef SONOS_TEST_HOOKS
HttpRoute &route_for_test() {
  static HttpRoute route;
  return route;
}
HttpGuard &guard_for_test() {
  static HttpGuard guard;
  return guard;
}
#endif

}  // namespace

#ifdef SONOS_TEST_HOOKS
void set_http_route_for_test(HttpRoute route) { route_for_test() = std::move(route); }
void set_http_guard_for_test(HttpGuard guard) { guard_for_test() = std::move(guard); }
#endif

#ifndef ESP_PLATFORM
void set_http_time_for_test(HttpTime *time) { g_time = time; }
#endif

void set_http_observer(HttpObserver *observer) { t_observer = observer; }

// No route: this device has no network. lwIP gives EHOSTUNREACH for that, and
// a timeout for a host that is gone. Other systems give EHOSTUNREACH for both.
// No memory: lwIP could not queue the packet. ECONNABORTED: the interface lost
// its address.
bool http_own_fault(int err) {
#ifdef ESP_PLATFORM
  if (err == EHOSTUNREACH)
    return true;
#endif
  return err == ENETUNREACH || err == ENETDOWN || err == ENOMEM || err == ENOBUFS ||
         err == ECONNABORTED;
}

namespace {

bool send_request(const std::string &host, uint16_t port, const std::string &method, const std::string &path,
                  const Headers &headers, const std::string &body, HttpResponse &out, int timeout_ms,
                  std::string *error, BodyFilter filter, HttpOutcome &outcome) {
  out = HttpResponse{};
  std::string to_host = host;
  uint16_t to_port = port;
#ifdef SONOS_TEST_HOOKS
  if (guard_for_test()) {
    const std::string why = guard_for_test()(host, port, method, path, headers, body);
    if (!why.empty()) {
      set_error(error, why);
      return false;  // NOT_SENT: the speaker is not offline
    }
  }
  if (route_for_test() && !route_for_test()(to_host, to_port)) {
    outcome = HttpOutcome::NO_ANSWER;
    set_error(error, "connect to " + host + ":" + std::to_string(port) + " failed");
    return false;
  }
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(to_port);
  if (inet_pton(AF_INET, to_host.c_str(), &addr.sin_addr) != 1) {
    set_error(error, "not an IPv4 address: " + host);
    return false;
  }
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    set_error(error, "socket failed");
    return false;
  }
  errno = 0;
  if (!connect_timeout(fd, addr, timeout_ms)) {
    if (!http_own_fault(errno))
      outcome = HttpOutcome::NO_ANSWER;
    ::close(fd);
    set_error(error, "connect to " + host + ":" + std::to_string(port) + " failed");
    return false;
  }
  outcome = HttpOutcome::NO_ANSWER;
  set_timeouts(fd, timeout_ms);

  std::string req = method + " " + path + " HTTP/1.1\r\n";
  req += "HOST: " + host + ":" + std::to_string(port) + "\r\n";
  req += "Connection: close\r\n";
  for (const auto &h : headers)
    req += h.first + ": " + h.second + "\r\n";
  if (!body.empty() || method == "POST")
    req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  req += "\r\n";
  req += body;
  errno = 0;
  if (!send_all(fd, req)) {
    if (http_own_fault(errno))
      outcome = HttpOutcome::NOT_SENT;
    ::close(fd);
    set_error(error, "send failed");
    return false;
  }

  Receiver in(fd, timeout_ms, 2 * timeout_ms);
  std::string status_line;
  errno = 0;
  bool ok = read_message(in, status_line, out.headers, out.body, HTTP_MAX_BODY, true, error,
                         [&](const std::map<std::string, std::string> &) { return std::move(filter); });
  if (ok || !status_line.empty())  // it is set when the whole head is there
    outcome = HttpOutcome::ANSWER;
  else if (http_own_fault(errno))
    outcome = HttpOutcome::NOT_SENT;
  ::close(fd);
  if (!ok)
    return false;
  // "HTTP/1.1 200 OK"
  size_t sp = status_line.find(' ');
  if (sp == std::string::npos) {
    set_error(error, "bad status line: " + status_line);
    return false;
  }
  out.status = atoi(status_line.c_str() + sp + 1);
  return true;
}

}  // namespace

bool http_request(const std::string &host, uint16_t port, const std::string &method, const std::string &path,
                  const Headers &headers, const std::string &body, HttpResponse &out, int timeout_ms,
                  std::string *error, BodyFilter filter) {
  HttpOutcome outcome = HttpOutcome::NOT_SENT;
  const bool ok = send_request(host, port, method, path, headers, body, out, timeout_ms, error, std::move(filter), outcome);
  out.outcome = outcome;
  if (t_observer != nullptr)
    t_observer->on_http(host, outcome);
  return ok;
}

bool parse_url(const std::string &url, std::string &host, uint16_t &port, std::string &path) {
  const std::string scheme = "http://";
  if (url.compare(0, scheme.size(), scheme) != 0)
    return false;
  size_t start = scheme.size();
  size_t slash = url.find('/', start);
  std::string hostport = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
  path = slash == std::string::npos ? "/" : url.substr(slash);
  size_t colon = hostport.find(':');
  if (colon == std::string::npos) {
    host = hostport;
    port = 80;
  } else {
    host = hostport.substr(0, colon);
    port = static_cast<uint16_t>(atoi(hostport.c_str() + colon + 1));
  }
  return !host.empty();
}

std::string local_ip_for(const std::string &remote_ip) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(1400);
  if (inet_pton(AF_INET, remote_ip.c_str(), &addr.sin_addr) != 1)
    return "";
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0)
    return "";
  std::string result;
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
    sockaddr_in local{};
    socklen_t len = sizeof(local);
    if (getsockname(fd, reinterpret_cast<sockaddr *>(&local), &len) == 0) {
      char buf[INET_ADDRSTRLEN];
      if (local.sin_addr.s_addr != htonl(INADDR_ANY) && inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf)) != nullptr)
        result = buf;
    }
  }
  ::close(fd);
  return result;
}

HttpServer::~HttpServer() { this->stop(); }

bool HttpServer::start(uint16_t port) {
  this->stop();
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return false;
  int yes = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || ::listen(fd, EVENT_QUEUE) != 0) {
    ::close(fd);
    return false;
  }
  socklen_t len = sizeof(addr);
  getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len);
  this->port_ = ntohs(addr.sin_port);
  this->fd_ = fd;
  return true;
}

void HttpServer::stop() {
  if (this->fd_ >= 0)
    ::close(this->fd_);
  this->fd_ = -1;
  this->port_ = 0;
}

bool HttpServer::is_slow_(const std::string &sender) {
  const int64_t now = steady_ms();
  this->slow_.erase(std::remove_if(this->slow_.begin(), this->slow_.end(),
                                   [now](const std::pair<std::string, int64_t> &s) { return now >= s.second; }),
                    this->slow_.end());
  return std::any_of(this->slow_.begin(), this->slow_.end(),
                     [&sender](const std::pair<std::string, int64_t> &s) { return s.first == sender; });
}

int HttpServer::poll(int timeout_ms, const Handler &handler, const ChooseFilter &choose, const IsKnown &is_known) {
  if (this->fd_ < 0) {  // the caller has no other wait
#ifndef ESP_PLATFORM
    if (event_can_come_for_test != nullptr)  // a test does not wait for what cannot come
      timeout_ms = std::min(timeout_ms, 1);
#endif
    sleep_ms(timeout_ms);
    return 0;
  }
  int handled = 0;
  int briefs = 0;
  int wait_ms = timeout_ms;
  int64_t other_ms = this->limits_.other_ms;  // what is left of it
  int64_t last_accept = 0, end = 0;           // set with the first connection
  while (last_accept == 0 || steady_ms() < last_accept) {
    if (!wait_for_connection(this->fd_, wait_ms))
      return handled;
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    int cfd = ::accept(this->fd_, reinterpret_cast<sockaddr *>(&peer), &len);
    if (cfd < 0)
      return handled;
    const int64_t begin = steady_ms();
    if (last_accept == 0) {
      last_accept = begin + this->limits_.poll_ms;
      end = begin + this->limits_.event_ms;
    }
    wait_ms = 0;  // drain other waiting connections, then return
    HttpRequest req;
    char ip[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip)) != nullptr)
      req.peer_ip = ip;
    bool known = !is_known || is_known(req.peer_ip, req.headers);
    std::string sender = req.peer_ip;  // or the SID, when only that is known: a router gives all the same address
    bool full_time = known && !(is_known && this->is_slow_(sender));
    const bool brief = !full_time && other_ms <= 0;
    set_timeouts(cfd, this->limits_.idle_ms);
    std::string start_line;
    const int64_t others = brief ? this->limits_.brief_ms : other_ms;
    Receiver in(cfd, this->limits_.idle_ms, static_cast<int>(full_time ? end - begin : std::min(others, end - begin)));
    auto with_headers = [&](const std::map<std::string, std::string> &headers) -> BodyFilter {
      if (!known && is_known(req.peer_ip, headers)) {
        known = true;
        auto sid = headers.find("sid");
        if (sid != headers.end())
          sender = sid->second;
        full_time = !this->is_slow_(sender);
        if (full_time)
          in.allow(static_cast<int>(end - steady_ms()));
      }
      return choose ? choose(headers) : nullptr;
    };
    const bool ok = read_message(in, start_line, req.headers, req.body, HTTP_MAX_EVENT, false, nullptr, with_headers,
                                 &req.received);
    const int64_t took = steady_ms() - begin;  // without the handler: it can wait for a speaker
    if (ok) {
      size_t a = start_line.find(' ');
      size_t b = start_line.find(' ', a + 1);
      if (a != std::string::npos) {
        req.method = start_line.substr(0, a);
        req.path = start_line.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
      }
      int status = handler(req);
      std::string reply = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Error") +
                          "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      send_all(cfd, reply);
      handled++;
    } else if (known) {
      this->failed_++;
      // Also when it closed in the end: the next one would take as long.
      if (is_known && full_time && in.waited_ms() > this->limits_.other_ms)
        this->slow_.emplace_back(sender, steady_ms() + this->limits_.slow_ms);
    }
    ::close(cfd);
    if (!full_time)
      other_ms -= std::max<int64_t>(1, took);  // many short ones count too
    if (brief && !full_time && ++briefs >= EVENT_QUEUE)
      break;  // no known sender waited behind them
  }
  return handled;  // the rest waits for the next call
}

}  // namespace sonos_core
