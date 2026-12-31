// The HTTP client and the event server with good, bad and broken messages.
#include <chrono>
#include <cstdio>
#include <exception>
#include <string>
#include <thread>

#include <cerrno>
#include <csignal>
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

// The limits of the firmware: together under the 10 s of Controller::hold().
void test_limits() {
  const HttpServer::Limits l;
  CHECK(l.idle_ms == 2000 && l.event_ms == 5000 && l.poll_ms == 2000);
  CHECK(l.event_ms + l.poll_ms < 10000);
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
    {"outcomes", test_outcomes},
    {"urls", test_urls},
    {"server", test_server},
    {"huge_length", test_huge_length},
    {"size_limit", test_size_limit},
    {"chunked_too_large", test_chunked_too_large},
    {"extra_bytes", test_extra_bytes},
    {"many_headers", test_many_headers},
    {"limits", test_limits},
    {"slow_event", test_slow_event},
    {"slow_events_in_a_row", test_slow_events_in_a_row},
    {"slow_reply", test_slow_reply},
    {"slow_good_reply", test_slow_good_reply},
    {"event_size_limit", test_event_size_limit},
    {"filter", test_filter},
};

}  // namespace

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  return run_tests(TESTS, argc > 1 ? argv[1] : nullptr);
}
