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

using namespace sonos_core;

namespace {

struct Result {
  bool ok = false, threw = false;
  HttpResponse resp;
  std::string error, request;
};

// One request to a server that sends `parts`, with a short wait between
// them, then closes; with `hang` it stays open and silent for a while.
Result get(const std::vector<std::string> &parts, bool hang = false, const std::string &body = "") {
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
    r.ok = http_request("127.0.0.1", port, body.empty() ? "GET" : "POST", "/x", {{"X-Test", "1"}}, body, r.resp, 250,
                        &r.error);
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
  CHECK(http_own_fault(ENOMEM) && http_own_fault(ENOBUFS) && http_own_fault(ENETUNREACH));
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
      Result r = get({reply});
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
  for (const char *chunks : {"40001\r\nabc", "ffffffffffffffff\r\nabc", "fffffffffffffffd\r\nabc", "fffffffd\r\nabc",
                             "3\r\nabc\r\n3fffe\r\nabc"}) {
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

const Test TESTS[] = {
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
};

}  // namespace

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  return run_tests(TESTS, argc > 1 ? argv[1] : nullptr);
}
