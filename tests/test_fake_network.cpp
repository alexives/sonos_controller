// The way of a test build to the fake speakers (esphome/components/sonos_fake).
#include <chrono>
#include <string>
#include <thread>

#include <csignal>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "fake_network.h"
#include "fake_sonos.h"
#include "http.h"

namespace sonos_core {
struct ControllerTest {
  static bool listens_ssdp(const Controller &c) { return c.cfg_.listen_ssdp; }
};
}  // namespace sonos_core

using namespace sonos_core;

namespace {

// "<address>:<port>" after the route, or "refused".
std::string route(const FakeNetwork &n, std::string to, uint16_t port) {
  return n.route(to, port) ? to + ":" + std::to_string(port) : "refused";
}

// Answers one request on 127.0.0.1 with `body`.
struct OneReply {
  uint16_t port = 0;
  std::string request;
  int lfd = fake::listen_local(port);
  std::thread server;
  explicit OneReply(const std::string &body) {
    this->server = std::thread([this, body] {
      const int fd = ::accept(this->lfd, nullptr, nullptr);
      if (fd < 0)
        return;
      char buf[2048];
      const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      this->request.assign(buf, n > 0 ? static_cast<size_t>(n) : 0);
      fake::send_text(fd, "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
                              "\r\nConnection: close\r\n\r\n" + body);
      ::close(fd);
    });
  }
  // The request that came.
  std::string wait() {
    this->server.join();
    ::close(this->lfd);
    return this->request;
  }
};

void test_route() {
  const FakeNetwork n{"192.168.1.9"};
  CHECK(route(n, "10.0.1.1", 1400) == "192.168.1.9:20001");
  CHECK(route(n, "10.0.1.99", 1400) == "192.168.1.9:20099");
  CHECK(route(n, "10.0.2.32", 1400) == "192.168.1.9:20132");
  CHECK(route(n, "10.0.9.99", 1400) == "192.168.1.9:20899");
  CHECK(route(n, "192.168.1.9", 20000) == "192.168.1.9:20000");
}

void test_nothing_else() {
  const FakeNetwork n{"192.168.1.9"};
  for (const char *to : {"192.168.1.10", "10.1.1.1", "10.0.0.1", "10.0.10.1", "10.0.1.0", "10.0.1.100", "8.8.8.8", ""})
    CHECK(route(n, to, 1400) == "refused");
  // The computer can run a real player, or be one's address later.
  CHECK(route(n, "192.168.1.9", 1400) == "refused");
}

void test_computer_has_a_fake_address() {
  const FakeNetwork n{"10.0.1.5"};
  CHECK(route(n, "10.0.1.5", 1400) == "10.0.1.5:20005");
  CHECK(route(n, "10.0.1.5", 20000) == "10.0.1.5:20000");
}

void test_players() {
  OneReply computer("10.0.1.1 RINCON_A\nno-space\n10.0.2.1 RINCON_B\n10.0.2.2 cut off");
  std::string error;
  const auto found = FakeNetwork{"127.0.0.1", computer.port}.players(&error);
  CHECK(computer.wait().rfind("GET /players ", 0) == 0);
  CHECK(error.empty());
  CHECK(found.size() == 2);
  if (found.size() == 2) {
    CHECK(found[0].ip == "10.0.1.1" && found[0].uuid == "RINCON_A" && found[0].household.empty());
    CHECK(found[1].ip == "10.0.2.1" && found[1].uuid == "RINCON_B");
  }
}

// A port that nothing listens on.
uint16_t closed_port() {
  uint16_t port = 0;
  ::close(fake::listen_local(port));
  return port;
}

void test_no_computer() {
  std::string error;
  CHECK((FakeNetwork{"127.0.0.1", closed_port()}.players(&error).empty()));
  CHECK(!error.empty());
}

void test_install() {
  // A speaker: 10.0.1.5 is five ports after the commands.
  OneReply speaker("hello");
  {
    Controller c;
    FakeNetwork{"127.0.0.1", static_cast<uint16_t>(speaker.port - 5)}.install(c, [](const std::string &) {});
    CHECK(!ControllerTest::listens_ssdp(c));
    HttpResponse resp;
    CHECK(http_request("10.0.1.5", 1400, "GET", "/x", {}, "", resp, 2000) && resp.body == "hello");
    CHECK(speaker.wait().rfind("GET /x ", 0) == 0);
    std::string error;
    CHECK(!http_request("127.0.0.1", 1400, "GET", "/x", {}, "", resp, 2000, &error));
    CHECK(error == "connect to 127.0.0.1:1400 failed");
  }
  set_http_route_for_test(nullptr);
}

// The controller asks the computer for its speakers, and reports a failure.
void test_discovery() {
  ControllerConfig config;
  config.event_port = 0;
  Controller c(config);
  std::string failed;
  FakeNetwork{"127.0.0.1", closed_port()}.install(c, [&](const std::string &error) { failed = error; });
  c.start();
  for (int i = 0; i < 20 && failed.empty(); i++)
    c.step();
  CHECK(!failed.empty());
  c.stop();
  set_http_route_for_test(nullptr);
}

}  // namespace

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  const Test tests[] = {
      {"route", test_route},
      {"nothing_else", test_nothing_else},
      {"computer_has_a_fake_address", test_computer_has_a_fake_address},
      {"players", test_players},
      {"no_computer", test_no_computer},
      {"install", test_install},
      {"discovery", test_discovery},
  };
  return run_tests(tests, argc > 1 ? argv[1] : nullptr);
}
