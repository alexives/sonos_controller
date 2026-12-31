// Households of fake speakers in the real network, for a device with a
// test build (esphome/dial-fake.yaml, panel-fake.yaml). No test runs it by itself.
//
//   fake_speakers <address of this computer> [players in each household] [ms before each reply]
//                [households]
//
// The player 10.0.<household>.<player> listens on port 20000 + 100 *
// (household - 1) + player. Port 20000 takes commands, for example with curl:
//   /players  one line for each player; the device reads it as its discovery
//   /stats    what happened since the last /stats, and the subscriptions now
//   /each     a new song on each player, one after the other (0.5 s apart)
//   /all      a new song on every player at the same time
//   /rename   a new name for the first room: a new room list
//
// This program forgets the subscriptions when it stops. A device that runs
// finds that out at its next full read (5 minutes), so restart it too.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>

#include "fake_sonos.h"

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: fake_speakers <address of this computer> [players] [ms before each reply] [households]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  const int players = argc > 2 ? atoi(argv[2]) : 32;
  const int households = argc > 4 ? atoi(argv[4]) : 2;
  fake::Network net;
  net.options.listen_host = argv[1];
  net.options.full_topology = net.options.parallel_events = true;
  net.options.art = false;
  net.options.event_timeout_ms = 15000;  // as a real speaker
  net.options.resend_after_ms = 4000;
  net.options.reply_delay_ms = argc > 3 ? atoi(argv[3]) : 0;
  const auto uuids = fake::add_large(net, players, households);
  std::string list;
  for (size_t i = 0; i < uuids.size(); i++) {
    const int house = static_cast<int>(i) / players, player = static_cast<int>(i) % players + 1;
    net.with(uuids[i], [&](fake::Speaker &s) {
      s.port = static_cast<uint16_t>(20000 + 100 * house + player);
      list += s.ip + " " + s.uuid + "\n";
      s.boot_seq = static_cast<int>(::time(nullptr));  // new in each run: the speakers restarted
    });
  }
  uint16_t port = 20000;
  const int control = fake::listen_on(argv[1], port);
  if (control < 0) {
    fprintf(stderr, "cannot listen on %s:20000\n", argv[1]);
    return 1;
  }
  net.start();
  printf("%d x %d players on %s, commands on port 20000\n", households, players, argv[1]);
  std::atomic<size_t> song{0};
  std::atomic<int> names{0};
  // One command. Each has its own thread: the device must get its players while /each runs.
  auto serve = [&](int fd) {
    timeval tv{};
    tv.tv_sec = 5;  // a device can lose its power before it sends anything
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char buf[2048];
    const ssize_t n = ::recv(fd, buf, sizeof(buf) - 1, 0);
    const std::string rq(buf, n > 0 ? static_cast<size_t>(n) : 0);
    const std::string path = rq.substr(0, rq.find(' ', 4));
    std::string body = "ok\n";
    if (path == "GET /players") {
      body = list;
      printf("the device asks for the players\n");
    } else if (path == "GET /stats") {
      const fake::Stats s = net.take_stats();
      char out[400];
      snprintf(out, sizeof(out),
               "%zu requests, %zu events, %zu lost, %zu resent, longest event %lld ms, largest event %zu, "
               "new subscriptions in %lld ms; now %zu of %d subscriptions, %s\n",
               s.requests, s.events, s.lost, s.resent, static_cast<long long>(s.longest_event_ms), s.largest_event,
               static_cast<long long>(s.last_subscribe_ms - s.first_subscribe_ms), net.subscriptions(),
               households * (3 * players + 3), net.idle() ? "idle" : "events wait");
      body = out;
    } else if (path == "GET /each" || path == "GET /all") {
      const size_t next = song ^= 1;
      for (const auto &u : uuids) {
        net.play_track(u, next);
        if (path == "GET /each")
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
      }
    } else if (path == "GET /rename") {
      net.rename(uuids[0], "New name " + std::to_string(++names));
    } else {
      body = "unknown command\n";
    }
    fake::send_text(fd, "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
                            "\r\nConnection: close\r\n\r\n" + body);
    ::close(fd);
  };
  while (true) {
    const int fd = ::accept(control, nullptr, nullptr);
    if (fd >= 0)
      std::thread(serve, fd).detach();
  }
}
