// The HTTP client and the event server with good, bad and broken messages.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <string>
#include <thread>

#include <cerrno>
#include <csignal>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "fake_sonos.h"
#include "http.h"
#include "memory.h"
#include "topology.h"
#include "xml.h"

using namespace sonos_core;

namespace {

struct Result {
  bool ok = false, threw = false;
  HttpResponse resp;
  std::string error, request;
};

// One request to a server that sends `parts`, with a short wait between
// them, then closes; with `hang` it stays open and silent for a while.
Result get(const std::vector<std::string> &parts, bool hang = false, const std::string &body = "",
           int timeout_ms = 250, BodyFilter filter = nullptr) {
  uint16_t port = 0;
  int lfd = fake::listen_local(port);
  Result r;
  std::thread server([&] {
    int fd = ::accept(lfd, nullptr, nullptr);
    char buf[4096];
    while (r.request.find("\r\n\r\n") == std::string::npos) {
      ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0)
        break;
      r.request.append(buf, static_cast<size_t>(n));
    }
    for (const auto &p : parts) {
      fake::send_text(fd, p);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (hang)
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    ::close(fd);
  });
  try {
    r.ok = http_request("127.0.0.1", port, body.empty() ? "GET" : "POST", "/x", {{"X-Test", "1"}}, body, r.resp,
                        timeout_ms, &r.error, std::move(filter));
  } catch (const std::exception &) {
    r.threw = true;
  }
  server.join();
  ::close(lfd);
  return r;
}

void test_replies() {
  Result r = get({"HTTP/1.1 200 OK\r\nContent-Le", "ngth: 5\r\nX-A:  b \r\n\r\nhe", "llo and more"});
  CHECK(r.ok && r.resp.status == 200 && r.resp.body == "hello" && r.resp.header("x-a") == "b");
  CHECK(r.request.find("GET /x HTTP/1.1\r\nHOST: 127.0.0.1:") == 0);
  CHECK(r.request.find("X-Test: 1\r\n") != std::string::npos);
  r = get({"HTTP/1.1 500 Internal Server Error\r\n\r\nto the ", "close"}, false, "abc");
  CHECK(r.ok && r.resp.status == 500 && r.resp.body == "to the close");
  CHECK(r.request.find("Content-Length: 3\r\n") != std::string::npos);
  r = get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n\r\n4;x=y\r\nWi", "ki\r\nA\r\n0123456789\r\n0\r\n\r\n"});
  CHECK(r.ok && r.resp.body == "Wiki0123456789");
  // The line end after a chunk comes by itself.
  r = get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nWiki", "\r\n0\r\n\r\n"});
  CHECK(r.ok && r.resp.body == "Wiki");
  r = get({"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"});
  CHECK(r.ok && r.resp.body.empty());
}

void test_broken_replies() {
  CHECK(get({}).error == "connection closed before headers");
  CHECK(get({"HTTP/1.1 200 OK\r\n"}, true).error == "recv failed or timed out");
  CHECK(get({"HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nshort"}).error == "body cut short");
  CHECK(get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n20\r\nshort"}).error == "chunked body cut short");
  CHECK(get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2"}).error == "chunked body cut short");
  CHECK(get({"HTTP/1.1 200 OK\r\nX: " + std::string(20000, 'a')}).error == "headers too large");
  CHECK(get({"nonsense\r\n\r\n"}).error == "bad status line: nonsense");
  Result r = get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nffffffffffffffff\r\nabc\r\n"});
  CHECK(!r.ok && !r.threw);
}

void test_no_connection() {
  HttpResponse resp;
  std::string error;
  CHECK(!http_request("kitchen.local", 1400, "GET", "/", {}, "", resp, 250, &error));
  CHECK(error == "not an IPv4 address: kitchen.local");
  uint16_t port = 0;
  ::close(fake::listen_local(port));
  CHECK(!http_request("127.0.0.1", port, "GET", "/", {}, "", resp, 250, &error));
  CHECK(error.find("connect to 127.0.0.1:") == 0);
  CHECK(!http_request("127.0.0.1", port, "GET", "/", {}, "", resp, 250));
  // No TCP to the broadcast address: the system refuses at once, and sends nothing.
  CHECK(!http_request("255.255.255.255", 1400, "GET", "/", {}, "", resp, 250, &error));
  CHECK(error == "connect to 255.255.255.255:1400 failed");
}

// An address on this computer where a connection gets no reply at all.
struct Silent {
#ifdef __APPLE__
  std::string host = "127.0.0.2";  // on the loopback interface, but nobody has it
  uint16_t port = 1400;
#else
  // Linux has that address, but ignores a connection when too many wait.
  std::string host = "127.0.0.1";
  uint16_t port = 0;
  std::vector<int> fds;
  Silent() {
    this->fds.push_back(fake::listen_local(this->port));
    ::listen(this->fds[0], 0);
    for (int i = 0; i < 3; i++)
      this->fds.push_back(fake::connect_to(this->host, this->port, 50));
  }
  ~Silent() {
    for (int fd : this->fds)
      if (fd >= 0)
        ::close(fd);
  }
#endif
};

void test_connect_timeout() {
  Silent silent;
  HttpResponse resp;
  std::string error;
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!http_request(silent.host, silent.port, "GET", "/", {}, "", resp, 150, &error));
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(error == "connect to " + silent.host + ":" + std::to_string(silent.port) + " failed");
  CHECK(resp.outcome == HttpOutcome::NO_ANSWER);
  CHECK(ms >= 140 && ms < 3000);
}

// The other side takes the connection and never reads: the request does not
// fit in the buffers of the system.
void test_send_timeout() {
  uint16_t port = 0;
  int lfd = fake::listen_local(port);
  HttpResponse resp;
  std::string error;
  CHECK(!http_request("127.0.0.1", port, "POST", "/", {}, std::string(32 << 20, 'x'), resp, 100, &error));
  CHECK(error == "send failed" && resp.outcome == HttpOutcome::NO_ANSWER);
  ::close(lfd);
}

void test_line_with_no_colon() {
  Result r = get({"HTTP/1.1 200 OK\r\nno colon here\r\nX-A: b\r\nContent-Length: 2\r\n\r\nhi"});
  CHECK(r.ok && r.resp.body == "hi" && r.resp.headers.size() == 2 && r.resp.header("x-a") == "b");
}

// What the controller learns about a speaker from each request.
void test_outcomes() {
  struct Last : HttpObserver {
    void on_http(const std::string &, HttpOutcome o) override {
      this->outcome = o;
      this->count++;
    }
    HttpOutcome outcome = HttpOutcome::NOT_SENT;
    int count = 0;
  } last;
  set_http_observer(&last);
  get({"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"});
  CHECK(last.outcome == HttpOutcome::ANSWER);
  get({}, true);  // connected, then silent
  CHECK(last.outcome == HttpOutcome::NO_ANSWER);
  get({"HTTP/1.1 500 Internal Server Error\r\n\r\n"});
  CHECK(last.outcome == HttpOutcome::ANSWER);
  HttpResponse resp;
  uint16_t port = 0;
  ::close(fake::listen_local(port));
  http_request("127.0.0.1", port, "GET", "/", {}, "", resp, 250);
  CHECK(last.outcome == HttpOutcome::NO_ANSWER);
  get({"HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nshort"});
  CHECK(last.outcome == HttpOutcome::ANSWER);
  http_request("kitchen.local", 1400, "GET", "/", {}, "", resp, 250);
  CHECK(last.outcome == HttpOutcome::NOT_SENT && last.count == 6);
  // A socket cannot run out of memory here, so only the list of codes is tested.
  CHECK(http_own_fault(ENOMEM) && http_own_fault(ENOBUFS) && http_own_fault(ECONNABORTED) && http_own_fault(ENETUNREACH));
  CHECK(!http_own_fault(0) && !http_own_fault(ECONNREFUSED) && !http_own_fault(ETIMEDOUT) && !http_own_fault(EAGAIN));
  set_http_observer(nullptr);
  get({});
  CHECK(last.count == 6);
}

void test_urls() {
  std::string host, path;
  uint16_t port = 0;
  CHECK(parse_url("http://10.0.0.1:1400/xml/x.xml", host, port, path));
  CHECK(host == "10.0.0.1" && port == 1400 && path == "/xml/x.xml");
  CHECK(parse_url("http://10.0.0.1", host, port, path) && port == 80 && path == "/");
  CHECK(!parse_url("https://10.0.0.1/", host, port, path) && !parse_url("http:///x", host, port, path));
  CHECK(local_ip_for("127.0.0.1") == "127.0.0.1" && local_ip_for("x").empty());
}

// ---- The event server ----

struct Sent {
  std::string reply;
  int handled = 0;
  bool threw = false;
  HttpRequest request;
};

Sent send_to(HttpServer &server, const std::string &data, int status = 200) {
  Sent s;
  int fd = fake::connect_local(server.port());
  fake::send_text(fd, data);
  ::shutdown(fd, SHUT_WR);
  try {
    s.handled = server.poll(1000, [&](const HttpRequest &r) {
      s.request = r;
      return status;
    });
  } catch (const std::exception &) {
    s.threw = true;
  }
  if (!s.threw)
    s.reply = fake::read_all(fd);
  ::close(fd);
  return s;
}

void test_server() {
  HttpServer server;
  CHECK(!server.running() && server.poll(0, nullptr) == 0);
  CHECK(server.start(0) && server.running() && server.port() != 0);
  CHECK(server.poll(1, nullptr) == 0);
  Sent s = send_to(server, "NOTIFY /notify/7 HTTP/1.1\r\nSID: uuid:1\r\nContent-Length: 4\r\n\r\nbody");
  CHECK(s.handled == 1 && s.request.method == "NOTIFY" && s.request.path == "/notify/7");
  CHECK(s.request.headers["sid"] == "uuid:1" && s.request.body == "body" && s.request.peer_ip == "127.0.0.1");
  CHECK(s.reply.find("HTTP/1.1 200 OK\r\n") == 0);
  s = send_to(server, "NOTIFY / HTTP/1.1\r\n\r\n", 412);  // no length: no body
  CHECK(s.handled == 1 && s.request.body.empty() && s.reply.find("HTTP/1.1 412 Error\r\n") == 0);
  CHECK(server.failed() == 0);
  s = send_to(server, "NOTIFY / HTTP/1.1\r\nContent-Length: 10\r\n\r\ncut");
  CHECK(s.handled == 0 && server.failed() == 1);
  s = send_to(server, "junk\r\n\r\n");
  CHECK(s.handled == 1 && s.request.method.empty());
  HttpServer other;
  CHECK(!other.start(server.port()));  // taken
  server.stop();
  CHECK(!server.running() && server.port() == 0);
}

// A length that no memory can hold: an error, not an exception (which
// restarts the chip).
void test_huge_length() {
  Result r = get({"HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999\r\n\r\nabc"});
  CHECK(!r.threw && !r.ok && !r.error.empty());
  HttpServer server;
  CHECK(server.start(0));
  Sent s = send_to(server, "NOTIFY / HTTP/1.1\r\nContent-Length: 99999999999999999999\r\n\r\nabc");
  CHECK(!s.threw && s.handled == 0 && server.failed() == 1);
}

std::string chunk_of(const std::string &data) {
  char size[20];
  snprintf(size, sizeof(size), "%zx\r\n", data.size());
  return size + data + "\r\n";
}

// A chunk with no line end after it is not complete, and one with a size that
// is no number is not the end of the body.
void test_bad_chunks() {
  const std::string chunked = "Transfer-Encoding: chunked\r\n\r\n";
  for (const char *end : {"", "\r"}) {
    Result r = get({"HTTP/1.1 200 OK\r\n" + chunked + "4\r\nWiki" + end});
    CHECK(!r.ok && r.error == "chunked body cut short");
  }
  HttpServer server;
  CHECK(server.start(0));
  uint32_t failed = 0;
  for (const char *size : {"zz", "", ";x=y"}) {
    const std::string body = "3\r\nabc\r\n" + std::string(size) + "\r\nabc\r\n0\r\n\r\n";
    CHECK(get({"HTTP/1.1 200 OK\r\n" + chunked + body}).error == "bad chunk size");
    CHECK(send_to(server, "NOTIFY / HTTP/1.1\r\n" + chunked + body).handled == 0 && server.failed() == ++failed);
  }
}

// This process may open no more files: no request goes out, and no event
// comes in, until it may again.
void test_no_socket() {
  HttpServer server, other;
  CHECK(server.start(0));
  int fd = fake::connect_local(server.port());
  fake::send_text(fd, "NOTIFY / HTTP/1.1\r\n\r\n");
  rlimit old{};
  CHECK(getrlimit(RLIMIT_NOFILE, &old) == 0);
  rlimit none = old;
  none.rlim_cur = 0;
  CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0);
  HttpResponse resp;
  std::string error;
  const bool sent = http_request("127.0.0.1", server.port(), "GET", "/", {}, "", resp, 250, &error);
  const std::string local = local_ip_for("127.0.0.1");
  const bool started = other.start(0);
  int calls = 0;
  const int handled = server.poll(1000, [&](HttpRequest &) { return calls++, 200; });
  CHECK(setrlimit(RLIMIT_NOFILE, &old) == 0);
  ::close(fd);
  CHECK(!sent && error == "socket failed" && resp.outcome == HttpOutcome::NOT_SENT);
  CHECK(local.empty() && !started && !other.running());
  CHECK(handled == 0 && calls == 0 && server.failed() == 0);
  // Linux kept that connection, and a Mac did not.
  server.poll(0, [](HttpRequest &) { return 200; });
  CHECK(send_to(server, "NOTIFY / HTTP/1.1\r\n\r\n").handled == 1);
}

// The three ways to send a body: up to the limit is read, one byte more is
// an error.
void test_size_limit() {
  const std::string ok = "HTTP/1.1 200 OK\r\n", chunked = ok + "Transfer-Encoding: chunked\r\n\r\n";
  std::string text;
  while (text.size() <= HTTP_MAX_BODY)
    text += std::to_string(text.size()) + ",";
  for (size_t size : {size_t(40000), HTTP_MAX_BODY, HTTP_MAX_BODY + 1}) {
    const std::string body = text.substr(0, size);
    std::string chunks;
    for (size_t p = 0; p < size; p += 3000)
      chunks += chunk_of(body.substr(p, 3000));
    for (const std::string &reply : {ok + "Content-Length: " + std::to_string(size) + "\r\n\r\n" + body,
                                     chunked + chunk_of(body) + "0\r\n\r\n", chunked + chunks + "0\r\n\r\n",
                                     ok + "\r\n" + body}) {
      Result r = get({reply}, false, "", 4000);
      CHECK(!r.threw);
      if (size <= HTTP_MAX_BODY)
        CHECK(r.ok && r.resp.body == body);
      else
        CHECK(!r.ok && r.error == "body too large");
    }
  }
}

void test_chunked_too_large() {
  const std::string head = "NOTIFY / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
  HttpServer server;
  CHECK(server.start(0));
  uint32_t failed = 0;
  // Too large at once, sums that overflow, and too large with the chunk before.
  for (const char *chunks : {"10001\r\nabc", "ffffffffffffffff\r\nabc", "fffffffffffffffd\r\nabc", "fffffffd\r\nabc",
                             "3\r\nabc\r\nfffe\r\nabc"}) {
    Sent s = send_to(server, head + chunks);
    CHECK(!s.threw && s.handled == 0 && server.failed() == ++failed);
  }
  Sent s = send_to(server, head + std::string(3000, '1'));  // a size line with no end
  CHECK(!s.threw && s.handled == 0 && server.failed() == ++failed);
  CHECK(get({"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + std::string(3000, '1')}).error ==
        "chunk size line too long");
  s = send_to(server, head + "3\r\nabc\r\n0\r\n\r\n");  // the server still works
  CHECK(s.handled == 1 && s.request.body == "abc" && server.failed() == failed);
}

// More bytes than the stated length: they are dropped, and the body does not
// grow past the memory that was asked for (a string doubles when it grows).
void test_extra_bytes() {
  const std::string text(31000, 'x');
  Result r = get({"HTTP/1.1 200 OK\r\nContent-Length: 30000\r\n\r\n" + text});
  CHECK(r.ok && r.resp.body == text.substr(0, 30000) && r.resp.body.capacity() < 31000);
  r = get({"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n" + text.substr(0, 800)});  // with the headers
  CHECK(r.ok && r.resp.body == text.substr(0, 100) && r.resp.body.capacity() < 200);
}

// Each header takes far more memory than its text.
void test_many_headers() {
  auto message = [](int count) {
    std::string s = "NOTIFY / HTTP/1.1\r\n";
    for (int i = 0; i < count; i++)
      s += "h" + std::to_string(i) + ":\r\n";
    return s + "\r\n";
  };
  HttpServer server;
  CHECK(server.start(0));
  Sent s = send_to(server, message(64));
  CHECK(s.handled == 1 && s.request.headers.size() == 64 && server.failed() == 0);
  s = send_to(server, message(65));
  CHECK(s.handled == 0 && server.failed() == 1);
  s = send_to(server, message(1500));
  CHECK(s.handled == 0 && server.failed() == 2);
}

// ---- Slow senders: never silent for long, but with no end ----

using Clock = std::chrono::steady_clock;

int ms_since(Clock::time_point t0) {
  return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
}

// Sends `head`, then `piece` every `gap_ms`. Stops when the other side closes,
// after `count` pieces, or after 3 s, so that a failure cannot hang the run.
void drip(int fd, const std::string &head, const std::string &piece, int gap_ms, int count = 1 << 30) {
  const auto t0 = Clock::now();
  bool open = fake::send_text(fd, head);
  for (int i = 0; open && i < count && ms_since(t0) < 3000; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms));
    open = fake::send_text(fd, piece);
  }
  ::shutdown(fd, SHUT_WR);
}

HttpServer::Limits short_limits() {
  HttpServer::Limits l;
  l.idle_ms = 300;
  l.event_ms = 600;
  l.poll_ms = 200;
  return l;
}

// The limits of the firmware: under the 10 s of Controller::hold().
void test_limits() {
  const HttpServer::Limits l;
  CHECK(l.idle_ms == 2000 && l.event_ms == 5000 && l.poll_ms == 1000 && l.other_ms == 500);
  CHECK(l.brief_ms == 20 && l.slow_ms == 60000);
  CHECK(l.event_ms < 10000);  // the whole call
}

void test_slow_event() {
  const std::string start = "NOTIFY / HTTP/1.1\r\n";
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(short_limits());
  uint32_t failed = 0;
  for (const std::string &head : {start + "X: ", start + "Content-Length: 50000\r\n\r\n",
                                  start + "Transfer-Encoding: chunked\r\n\r\n8000\r\n"}) {
    int fd = fake::connect_local(server.port());
    std::thread sender([&] { drip(fd, head, "x", 20); });
    const auto t0 = Clock::now();
    CHECK(server.poll(1000, [](const HttpRequest &) { return 200; }) == 0);
    const int took = ms_since(t0);
    CHECK(took >= 500 && took < 2000);
    CHECK(server.failed() == ++failed);
    sender.join();
    ::close(fd);
  }
  Sent s = send_to(server, start + "Content-Length: 2\r\n\r\nok");  // the server still works
  CHECK(s.handled == 1 && s.request.body == "ok" && server.failed() == failed);
}

// Several slow senders, then a good event: one call reads one slow sender
// only, and the good event is not lost.
void test_slow_events_in_a_row() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(short_limits());
  int fds[3];
  std::vector<std::thread> senders;
  for (int &fd : fds) {
    fd = fake::connect_local(server.port());
    senders.emplace_back([fd] { drip(fd, "NOTIFY / HTTP/1.1\r\nContent-Length: 50000\r\n\r\n", "x", 20); });
  }
  int good = fake::connect_local(server.port());
  fake::send_text(good, "NOTIFY /good HTTP/1.1\r\n\r\n");
  std::string path;
  auto handler = [&](const HttpRequest &r) {
    path = r.path;
    return 200;
  };
  for (uint32_t i = 1; i <= 3; i++) {
    const auto t0 = Clock::now();
    CHECK(server.poll(1000, handler) == 0);
    CHECK(server.failed() == i && ms_since(t0) < 1100);
  }
  CHECK(server.poll(1000, handler) == 1 && path == "/good" && server.failed() == 3);
  for (auto &t : senders)
    t.join();
  for (int fd : fds)
    ::close(fd);
  ::close(good);
}

// ---- Senders that are not known, and known ones that are slow ----

const std::string START = "NOTIFY / HTTP/1.1\r\n", KNOWN = START + "SID: known\r\n";

// Known by the SID only: every sender here has the same address.
bool has_sid(const std::string &, const std::map<std::string, std::string> &headers) {
  auto sid = headers.find("sid");
  return sid != headers.end() && sid->second == "known";
}

HttpServer::Limits turn_limits() {
  HttpServer::Limits l;
  l.idle_ms = 1000;
  l.event_ms = 2000;
  l.poll_ms = 1000;
  l.other_ms = 200;
  l.slow_ms = 700;
  return l;
}

// Counts what one call of poll() handles, and the time that it takes.
struct Pass {
  int handled = 0, took = 0;
  std::vector<std::string> paths;
  size_t body = 0;  // of the last one

  explicit Pass(HttpServer &server, const HttpServer::IsKnown &is_known = has_sid) {
    const auto t0 = Clock::now();
    this->handled = server.poll(
        1000,
        [this](const HttpRequest &r) {
          this->paths.push_back(r.path);
          this->body = r.body.size();
          return 200;
        },
        nullptr, is_known);
    this->took = ms_since(t0);
  }
};

// A connection with data in it that stays open: the sender never ends.
struct Open {
  int fd;
  Open(HttpServer &server, const std::string &data) : fd(fake::connect_local(server.port())) {
    fake::send_text(this->fd, data);
    // connect() can return a moment before the server sees the connection.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ~Open() { ::close(this->fd); }
};

// Silent senders in front of a known one: they share one short time, and the
// known one gets its turn in the same call.
void test_known_sender_behind_others() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(turn_limits());
  Open a(server, START + "Content-Length: 9\r\n\r\n"), b(server, "NOTI"), c(server, "");
  Open good(server, "NOTIFY /good HTTP/1.1\r\nSID: known\r\n\r\n");
  Pass p(server);
  CHECK(p.handled == 1 && p.paths == std::vector<std::string>{"/good"});
  CHECK(p.took >= 150 && p.took < 700);  // 200 ms for all three
  CHECK(server.failed() == 0);           // they say nothing about the state
  CHECK(fake::read_all(good.fd).find("HTTP/1.1 200 OK") == 0);
  CHECK(fake::read_all(a.fd).empty() && fake::read_all(b.fd).empty() && fake::read_all(c.fd).empty());
  // The next call has the full time again.
  Open other(server, "NOTIFY /other HTTP/1.1\r\n\r\n");
  CHECK(Pass(server).paths == std::vector<std::string>{"/other"});
}

// One sender that connects again and again, slow or not complete, while a known
// one sends its event: the event arrives in the first two calls.
void test_sender_again_and_again() {
  const std::string large = std::to_string(HTTP_MAX_EVENT + 1);
  struct Broken {
    const char *name;
    std::string message;
    bool slow;
  };
  for (const Broken &bad : {Broken{"slow", START + "Content-Length: 50000\r\n\r\n", true},
                            Broken{"slow headers", START, true},
                            Broken{"cut off", START + "Content-Length: 500\r\n\r\ncut", false},
                            Broken{"too large", START + "Content-Length: " + large + "\r\n\r\nxxx", false},
                            Broken{"good but not known", START + "\r\n", false}}) {
    HttpServer server;
    CHECK(server.start(0));
    server.set_limits_for_test(turn_limits());
    const uint16_t port = server.port();
    std::atomic<bool> run{true};
    std::atomic<int> connected{0};
    std::thread sender([&] {
      while (run) {
        int fd = fake::connect_local(port);
        if (fd < 0)
          continue;
        connected++;
        bool open = fake::send_text(fd, bad.message);
        while (bad.slow && open && run) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          open = fake::send_text(fd, "x");
        }
        if (!bad.slow) {
          ::shutdown(fd, SHUT_WR);
          fake::read_all(fd, 1000);
        }
        ::close(fd);
      }
    });
    while (connected == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Open good(server, "NOTIFY /good HTTP/1.1\r\nSID: known\r\n\r\n");
    int passes = 0, longest = 0;
    bool arrived = false;
    while (!arrived && passes < 10) {
      Pass p(server);
      passes++;
      longest = std::max(longest, p.took);
      arrived = std::find(p.paths.begin(), p.paths.end(), "/good") != p.paths.end();
    }
    CHECK(arrived && passes <= 2);
    CHECK(longest < 700 && server.failed() == 0);
    if (!arrived || passes > 2 || longest >= 700)
      printf("%s: %d calls, the longest %d ms\n", bad.name, passes, longest);
    run = false;
    server.stop();  // resets what waits, so the sender comes to its end
    sender.join();
  }
}

// A new connection waits each time that the server looks: the call ends all
// the same, after the time for others and a brief look at as many as can wait in the queue.
void test_others_without_end() {
  for (const std::string &message : {START + "\r\n", std::string("NOTI")}) {
    HttpServer server;
    CHECK(server.start(0));
    HttpServer::Limits l = turn_limits();
    l.poll_ms = 5000;
    l.event_ms = 6000;
    l.other_ms = 20;
    server.set_limits_for_test(l);
    int most = 0;
    // Again when the server looked a moment before the next one was there.
    for (int i = 0; i < 20 && most < 5; i++) {
      std::vector<int> fds;
      auto connect = [&] {
        // Not for long: on Linux a full queue lets the next one wait for minutes.
        int fd = fake::connect_to("127.0.0.1", server.port(), 5);
        if (fd >= 0) {
          fake::send_text(fd, message);
          fds.push_back(fd);
        }
      };
      connect();
      int asked = 0;
      Pass p(server, [&](const std::string &, const std::map<std::string, std::string> &headers) {
        if (headers.empty() && fds.size() < 500) {
          asked++;
          connect();
        }
        return false;
      });
      CHECK(asked <= 60 && p.took < 1000);  // at least 1 ms each, then 4 brief ones
      most = std::max(most, asked);
      for (int fd : fds)
        ::close(fd);
    }
    CHECK(most >= 5);
  }
}

// Known by its address: a wait before the headers does not end its turn.
void test_known_by_address() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(turn_limits());
  for (bool known : {true, false}) {
    int fd = fake::connect_local(server.port());
    std::thread sender([&] {
      fake::send_text(fd, START);
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      fake::send_text(fd, "\r\n");
    });
    std::string asked;
    Pass p(server, [&](const std::string &ip, const std::map<std::string, std::string> &) {
      asked = ip;
      return known;
    });
    sender.join();
    ::close(fd);
    CHECK(asked == "127.0.0.1");
    CHECK(p.handled == (known ? 1 : 0) && server.failed() == 0);
  }
}

// Known by the SID: the event has the full time when the headers are there.
void test_known_by_headers() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(turn_limits());
  for (bool known : {true, false}) {
    int fd = fake::connect_local(server.port());
    // 500 ms, longer than the time for others.
    std::thread sender([&] { drip(fd, (known ? KNOWN : START) + "Content-Length: 25\r\n\r\n", "x", 20, 25); });
    Pass p(server);
    sender.join();
    ::close(fd);
    CHECK(p.handled == (known ? 1 : 0) && p.body == (known ? 25u : 0u) && server.failed() == 0);
  }
}

// All events of one call share one time, also those of known senders.
void test_time_of_one_call() {
  HttpServer server;
  CHECK(server.start(0));
  HttpServer::Limits l = turn_limits();
  l.event_ms = 1200;
  server.set_limits_for_test(l);
  int first = fake::connect_local(server.port()), second = fake::connect_local(server.port());
  std::thread a([&] { drip(first, KNOWN + "Content-Length: 30\r\n\r\n", "x", 20, 30); });  // good, 600 ms
  std::thread b([&] { drip(second, KNOWN + "Content-Length: 50000\r\n\r\n", "x", 20); });
  Pass p(server);
  CHECK(p.handled == 1 && server.failed() == 1);
  CHECK(p.took >= 1100 && p.took < 1600);
  a.join();
  b.join();
  ::close(first);
  ::close(second);
}

// Known by the address: the normal case.
bool any_address(const std::string &ip, const std::map<std::string, std::string> &) { return ip == "127.0.0.1"; }

// A known sender that is too slow has the time of the others for a while.
// Its good events are still read.
void test_known_sender_too_slow() {
  const std::string silent = KNOWN + "Content-Length: 9\r\n\r\n";
  for (const HttpServer::IsKnown &is_known : {HttpServer::IsKnown(has_sid), HttpServer::IsKnown(any_address)}) {
    HttpServer server;
    CHECK(server.start(0));
    server.set_limits_for_test(turn_limits());
    {
      Open a(server, silent);
      Pass p(server, is_known);
      CHECK(p.handled == 0 && p.took >= 900 && server.failed() == 1);
    }
    {
      Open good(server, KNOWN + "\r\n"), a(server, silent), b(server, silent);
      Pass p(server, is_known);
      CHECK(p.handled == 1 && p.took < 600);
      CHECK(server.failed() == 3);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    Open a(server, silent);
    CHECK(Pass(server, is_known).took >= 900 && server.failed() == 4);
  }
}

// Never silent for long: bytes up to the limit for all events, or a close
// before it. Both count as slow.
void test_known_sender_drips() {
  for (int count : {1 << 30, 25}) {  // 25: closes after 500 ms or a little more
    HttpServer server;
    CHECK(server.start(0));
    server.set_limits_for_test(turn_limits());
    for (int call = 1; call <= 2; call++) {
      int fd = fake::connect_local(server.port());
      std::thread sender([&] { drip(fd, KNOWN + "Content-Length: 50000\r\n\r\n", "x", 20, count); });
      Pass p(server, any_address);
      sender.join();
      ::close(fd);
      CHECK(p.handled == 0 && server.failed() == static_cast<uint32_t>(call));
      if (call == 1)
        CHECK(p.took >= 450);
      else
        CHECK(p.took < 450);  // 200 ms
    }
  }
}

// Behind a router all have one address: one slow sender does not slow the others.
void test_slow_sender_by_sid() {
  HttpServer server;
  CHECK(server.start(0));
  HttpServer::Limits l = turn_limits();
  l.slow_ms = 10000;  // longer than the test
  server.set_limits_for_test(l);
  auto two = [](const std::string &, const std::map<std::string, std::string> &headers) {
    auto sid = headers.find("sid");
    return sid != headers.end() && (sid->second == "a" || sid->second == "b");
  };
  {
    Open a(server, START + "SID: a\r\nContent-Length: 9\r\n\r\n");
    CHECK(Pass(server, two).took >= 900 && server.failed() == 1);
  }
  for (const char *sid : {"b", "a"}) {
    int fd = fake::connect_local(server.port());
    std::thread sender([&] { drip(fd, START + "SID: " + sid + "\r\nContent-Length: 25\r\n\r\n", "x", 20, 25); });
    Pass p(server, two);
    sender.join();
    ::close(fd);
    CHECK(p.handled == (sid[0] == 'b' ? 1 : 0));
  }
}

// The time of the device itself does not count against the sender: not the
// handler, and not the work while a message arrives.
void test_own_time_is_not_slow() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(turn_limits());
  auto poll = [&](int handler_ms, int choose_ms) {
    return server.poll(
        1000,
        [&](const HttpRequest &) {
          std::this_thread::sleep_for(std::chrono::milliseconds(handler_ms));
          return 200;
        },
        [&](const std::map<std::string, std::string> &) {
          std::this_thread::sleep_for(std::chrono::milliseconds(choose_ms));
          return BodyFilter();
        },
        any_address);
  };
  {
    Open cut(server, KNOWN + "Content-Length: 9\r\n\r\ncut");
    ::shutdown(cut.fd, SHUT_WR);
    CHECK(poll(0, 400) == 0 && server.failed() == 1);
  }
  int fd = fake::connect_local(server.port());
  std::thread sender([&] { drip(fd, KNOWN + "Content-Length: 25\r\n\r\n", "x", 20, 25); });
  CHECK(poll(0, 0) == 1);  // 500 ms: it is not slow
  sender.join();
  ::close(fd);
  {
    Open silent(server, KNOWN + "Content-Length: 9\r\n\r\n");
    CHECK(poll(0, 0) == 0 && server.failed() == 2);  // now it is
  }
  Open first(server, KNOWN + "\r\n"), second(server, KNOWN + "Content-Length: 2\r\n\r\n");
  std::thread late([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(400));  // 100 ms after the first handler
    fake::send_text(second.fd, "ok");
  });
  CHECK(poll(300, 0) == 2 && server.failed() == 2);
  late.join();
}

// A wait for RAM is not the time of the sender: the event fails, but the next
// one has the full time.
void test_wait_for_ram_is_not_slow() {
  for (const HttpServer::IsKnown &is_known : {HttpServer::IsKnown(has_sid), HttpServer::IsKnown(any_address)}) {
    HttpServer server;
    CHECK(server.start(0));
    HttpServer::Limits l = turn_limits();
    l.event_ms = 1000;  // the wait ends with it
    l.slow_ms = 10000;  // longer than the test
    server.set_limits_for_test(l);
    memory_for_test = [](size_t, size_t) { return false; };
    {
      Open large(server, KNOWN + "Content-Length: 40000\r\n\r\n");
      Pass p(server, is_known);
      CHECK(p.handled == 0 && p.took >= 900 && server.failed() == 1);
    }
    memory_for_test = nullptr;
    int fd = fake::connect_local(server.port());
    std::thread sender([&] { drip(fd, KNOWN + "Content-Length: 25\r\n\r\n", "x", 20, 25); });  // 500 ms
    Pass p(server, is_known);
    sender.join();
    ::close(fd);
    CHECK(p.handled == 1 && p.body == 25 && server.failed() == 1);
  }
}

// A message that is cut off or too large took no time: the sender is not slow.
void test_known_sender_cut_off() {
  HttpServer server;
  CHECK(server.start(0));
  server.set_limits_for_test(turn_limits());
  for (const std::string &bad : {KNOWN + "Content-Length: 9\r\n\r\ncut", KNOWN + "Content-Length: 99999999\r\n\r\n"}) {
    const uint32_t failed = server.failed();
    {
      Open a(server, bad);
      ::shutdown(a.fd, SHUT_WR);
      CHECK(Pass(server).handled == 0 && server.failed() == failed + 1);
    }
    int fd = fake::connect_local(server.port());
    std::thread sender([&] { drip(fd, KNOWN + "Content-Length: 25\r\n\r\n", "x", 20, 25); });
    CHECK(Pass(server).handled == 1);
    sender.join();
    ::close(fd);
  }
}

// One request to a server that answers with drip().
Result get_slow(const std::string &head, const std::string &piece, int gap_ms, int timeout_ms, int &took,
                int count = 1 << 30) {
  uint16_t port = 0;
  int lfd = fake::listen_local(port);
  std::thread server([&] {
    int fd = ::accept(lfd, nullptr, nullptr);
    char buf[1024];
    ::recv(fd, buf, sizeof(buf), 0);
    drip(fd, head, piece, gap_ms, count);
    ::close(fd);
  });
  Result r;
  const auto t0 = Clock::now();
  r.ok = http_request("127.0.0.1", port, "GET", "/x", {}, "", r.resp, timeout_ms, &r.error);
  took = ms_since(t0);
  server.join();
  ::close(lfd);
  return r;
}

void test_slow_reply() {
  const std::string ok = "HTTP/1.1 200 OK\r\n";
  int took = 0;
  for (const std::string &head : {ok + "X: ", ok + "Content-Length: 50000\r\n\r\n",
                                  ok + "Transfer-Encoding: chunked\r\n\r\n8000\r\n", ok + "\r\n"}) {
    Result r = get_slow(head, "x", 20, 300, took);
    CHECK(!r.ok && r.error == "message took too long");
    CHECK(took >= 500 && took < 2000);
  }
}

// 40 KB on a weak network: longer than the timeout for one wait, and good.
void test_slow_good_reply() {
  int took = 0;
  Result r = get_slow("HTTP/1.1 200 OK\r\nContent-Length: 40000\r\n\r\n", std::string(2000, 'x'), 65, 1000, took, 20);
  CHECK(r.ok && r.resp.body == std::string(40000, 'x'));
  CHECK(took > 1000);
}

// An event has a smaller limit than a reply.
void test_event_size_limit() {
  const std::string start = "NOTIFY / HTTP/1.1\r\n";
  HttpServer server;
  CHECK(server.start(0));
  for (size_t size : {HTTP_MAX_EVENT, HTTP_MAX_EVENT + 1}) {
    const std::string body(size, 'x');
    for (const std::string &message : {start + "Content-Length: " + std::to_string(size) + "\r\n\r\n" + body,
                                       start + "Transfer-Encoding: chunked\r\n\r\n" + chunk_of(body) + "0\r\n\r\n"}) {
      const uint32_t failed = server.failed();
      int fd = fake::connect_local(server.port());
      std::thread sender([&] { fake::send_text(fd, message); });  // more than a socket holds
      size_t got = 0;
      const int handled = server.poll(1000, [&](const HttpRequest &r) {
        got = r.body.size();
        return 200;
      });
      sender.join();
      ::close(fd);
      if (size <= HTTP_MAX_EVENT)
        CHECK(handled == 1 && got == size && server.failed() == failed);
      else
        CHECK(handled == 0 && server.failed() == failed + 1);
    }
  }
}

// ---- The room list of 32 players ----

// As large for each player as an event of a real system: 1650 bytes.
std::string room_list(int players) {
  std::string s = "<ZoneGroupState><ZoneGroups>";
  for (int i = 0; i < players; i++) {
    const std::string id = "RINCON_" + std::to_string(100000000000 + i) + "01400";
    s += "<ZoneGroup Coordinator=\"" + id + "\" ID=\"" + id + ":1234567890\"><ZoneGroupMember UUID=\"" + id +
         "\" Location=\"http://10.0.0." + std::to_string(i + 1) +
         ":1400/xml/device_description.xml\" ZoneName=\"Room &amp; " + std::to_string(i) + "\" BootSeq=\"77\"";
    for (int k = 0; k < 45; k++)
      s += " Attribute" + std::to_string(k) + "=\"12345\"";
    s += "/></ZoneGroup>";
  }
  return "<e:propertyset><e:property><ZoneGroupState>" + xml_escape(s + "</ZoneGroups></ZoneGroupState>") +
         "</ZoneGroupState></e:property></e:propertyset>";
}

// On each path, the Dial keeps a small part, and it has every room.
void test_filter() {
  const std::string body = room_list(32);
  CHECK(body.size() > 50000 && body.size() <= HTTP_MAX_EVENT);
  auto good = [](const std::string &kept) {
    Topology t;
    CHECK(kept.capacity() <= 16384);
    CHECK(parse_zone_group_state(xml_text(kept, "ZoneGroupState"), t) && t.rooms.size() == 32);
    CHECK(t.rooms.size() == 32 && t.rooms[31].name == "Room & 31" && t.rooms[31].ip == "10.0.0.32");
  };
  std::string chunks;
  for (size_t p = 0; p < body.size(); p += 3000)
    chunks += chunk_of(body.substr(p, 3000));
  const std::string length = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body,
                    chunked = "Transfer-Encoding: chunked\r\n\r\n" + chunks + "0\r\n\r\n";
  for (const std::string &rest : {length, chunked, "\r\n" + body}) {
    Result r = get({"HTTP/1.1 200 OK\r\n" + rest}, false, "", 4000, zone_group_filter());
    CHECK(r.ok);
    good(r.resp.body);
  }
  HttpServer server;
  CHECK(server.start(0));
  auto send = [&](const std::string &message, bool filter, HttpRequest &out) {
    int fd = fake::connect_local(server.port());
    std::thread sender([&] { fake::send_text(fd, message); });
    const int handled = server.poll(
        1000,
        [&](const HttpRequest &r) {
          out = r;
          return 200;
        },
        [&](const std::map<std::string, std::string> &) { return filter ? zone_group_filter() : nullptr; });
    sender.join();
    ::close(fd);
    return handled;
  };
  for (const std::string &rest : {length, chunked}) {
    HttpRequest with, without;
    CHECK(send("NOTIFY / HTTP/1.1\r\n" + rest, true, with) == 1 && with.received == body.size());
    good(with.body);
    CHECK(send("NOTIFY / HTTP/1.1\r\n" + rest, false, without) == 1 && without.received == body.size());
    CHECK(without.body == body);
  }
  // An event over the limit for events is good with a filter, up to the limit
  // for replies. Both limits are for the bytes on the network.
  auto both = [](const std::string &b) {
    return std::vector<std::string>{"Content-Length: " + std::to_string(b.size()) + "\r\n\r\n" + b,
                                    "Transfer-Encoding: chunked\r\n\r\n" + chunk_of(b) + "0\r\n\r\n"};
  };
  const std::string large = room_list(48);
  CHECK(large.size() > HTTP_MAX_EVENT);
  for (const std::string &rest : both(large)) {
    HttpRequest with, without;
    CHECK(send("NOTIFY / HTTP/1.1\r\n" + rest, true, with) == 1 && with.received == large.size());
    Topology t;
    CHECK(parse_zone_group_state(xml_text(with.body, "ZoneGroupState"), t) && t.rooms.size() == 48);
    CHECK(send("NOTIFY / HTTP/1.1\r\n" + rest, false, without) == 0);
  }
  CHECK(server.failed() == 2);
  for (size_t size : {HTTP_MAX_BODY, HTTP_MAX_BODY + 1})
    for (const std::string &rest : both(large + std::string(size - large.size(), ' '))) {
      HttpRequest r;
      CHECK(send("NOTIFY / HTTP/1.1\r\n" + rest, true, r) == (size == HTTP_MAX_BODY ? 1 : 0));
    }
  CHECK(server.failed() == 4);
  CHECK(!get({"HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\ncut"}, false, "", 250, zone_group_filter()).ok);
}

// The limit also holds for what a filter makes of a body.
void test_filter_makes_more() {
  const std::string ok = "HTTP/1.1 200 OK\r\n";
  const std::vector<std::vector<std::string>> replies = {
      {ok + "Transfer-Encoding: chunked\r\n\r\n4\r\nWiki\r\n0\r\n\r\n"},
      {ok + "Content-Length: 4\r\n\r\nWiki"},
      {ok + "Content-Length: 4\r\n\r\n", "Wiki"},
      {ok + "\r\nWiki"},
      {ok + "\r\n", "Wiki"},
  };
  for (const auto &reply : replies)
    for (size_t size : {HTTP_MAX_BODY, HTTP_MAX_BODY + 1}) {
      Result r = get(reply, false, "", 1000, [size, done = false](std::string &piece) mutable {
        if (!piece.empty() && !done)
          piece.assign(size, 'x');
        else
          piece.clear();
        done |= !piece.empty();
      });
      if (size == HTTP_MAX_BODY)
        CHECK(r.ok && r.resp.body.size() == size);
      else
        CHECK(!r.ok && r.error == "body too large");
    }
}

// A body that does not fit in the RAM is an error, and one that fits after a
// short wait is not. Small ones do not ask.
std::atomic<int> g_no_memory{0};  // how many times the answer is no
std::atomic<size_t> g_block{0}, g_total{0};
bool some_memory(size_t block, size_t total) {
  g_block = block;
  g_total = total;
  return g_no_memory == 0 || g_no_memory-- == 0;
}

void test_no_memory() {
  HttpServer server;
  CHECK(server.start(0));
  auto message = [](size_t size) {
    return "NOTIFY / HTTP/1.1\r\nContent-Length: " + std::to_string(size) + "\r\n\r\n" + std::string(size, 'x');
  };
  memory_for_test = some_memory;
  g_no_memory = 1000;
  Sent s = send_to(server, message(4000));
  CHECK(s.handled == 1 && s.request.body.size() == 4000 && g_no_memory == 1000);
  s = send_to(server, message(6000));
  CHECK(s.handled == 0 && server.failed() == 1);
  // Three times the size in all, for the parser.
  CHECK(g_block == 6000 && g_total == 18000);
  CHECK(1000 - g_no_memory == 61);  // 3 s, then no more
  g_no_memory = 3;
  s = send_to(server, message(6000));
  CHECK(s.handled == 1 && s.request.body.size() == 6000 && g_no_memory == 0 && server.failed() == 1);
  memory_for_test = nullptr;
}

const Test TESTS[] = {
    {"no_memory", test_no_memory},
    {"replies", test_replies},
    {"broken_replies", test_broken_replies},
    {"no_connection", test_no_connection},
    {"connect_timeout", test_connect_timeout},
    {"send_timeout", test_send_timeout},
    {"line_with_no_colon", test_line_with_no_colon},
    {"outcomes", test_outcomes},
    {"urls", test_urls},
    {"server", test_server},
    {"huge_length", test_huge_length},
    {"bad_chunks", test_bad_chunks},
    {"no_socket", test_no_socket},
    {"size_limit", test_size_limit},
    {"chunked_too_large", test_chunked_too_large},
    {"extra_bytes", test_extra_bytes},
    {"many_headers", test_many_headers},
    {"limits", test_limits},
    {"slow_event", test_slow_event},
    {"slow_events_in_a_row", test_slow_events_in_a_row},
    {"known_sender_behind_others", test_known_sender_behind_others},
    {"sender_again_and_again", test_sender_again_and_again},
    {"others_without_end", test_others_without_end},
    {"known_by_address", test_known_by_address},
    {"known_by_headers", test_known_by_headers},
    {"time_of_one_call", test_time_of_one_call},
    {"known_sender_too_slow", test_known_sender_too_slow},
    {"known_sender_drips", test_known_sender_drips},
    {"slow_sender_by_sid", test_slow_sender_by_sid},
    {"own_time_is_not_slow", test_own_time_is_not_slow},
    {"wait_for_ram_is_not_slow", test_wait_for_ram_is_not_slow},
    {"known_sender_cut_off", test_known_sender_cut_off},
    {"slow_reply", test_slow_reply},
    {"slow_good_reply", test_slow_good_reply},
    {"event_size_limit", test_event_size_limit},
    {"filter", test_filter},
    {"filter_makes_more", test_filter_makes_more},
};

}  // namespace

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  return run_tests(TESTS, argc > 1 ? argv[1] : nullptr);
}
