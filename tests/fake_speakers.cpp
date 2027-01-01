// Households of fake speakers in the real network, for a device with a
// test build (esphome/dial-fake.yaml, panel-fake.yaml). No test runs it by itself.
//
//   fake_speakers <address of this computer> [players in each household] [ms before each reply]
//                [households] [1: each player has a line-in and a TV]
//
// The player 10.0.<household>.<player> listens on port 20000 + 100 *
// (household - 1) + player. Port 20000 takes commands, for example with curl:
//   /players  one line for each player; the device reads it as its discovery
//   /stats    what happened since the last /stats, and the subscriptions now
//   /each     a new song on each player, one after the other (0.5 s apart)
//   /all      a new song on every player at the same time
//   /rename   a new name for the first room: a new room list
//   /state    one line for each player: what it plays, its volume, its group, the
//             commands since the last /state
//   /gone?3   player 3 takes connections but never answers, and sends no events:
//             as after a power cut, with no byebye
//   /back?3   it answers again, after a restart: it has no subscriptions
//   /song?3   the next song on player 3
//   /volume?3,25   as the buttons on player 3
//   /alarm?3  an alarm starts on player 3, until Snooze or Stop on the device
//   /alarm_end?3   it ends on the speaker
//   /favorites?<url>   20 favorites with the pictures <url>/1 to <url>/20
//   /favorites?70,<url>   the same with 70 favorites
//   /pictures?<url>   the songs get the pictures <url>/1 and <url>/2, from the next song on
// Players count through all households: with 16 in each, 17 is the first of
// the second one.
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
#include <string>
#include <thread>
#include <vector>

#include "fake_sonos.h"

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: fake_speakers <address of this computer> [players] [ms before each reply] [households] [inputs]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  const int players = argc > 2 ? atoi(argv[2]) : 32;
  const int households = argc > 4 ? atoi(argv[4]) : 2;
  const bool inputs = argc > 5 && atoi(argv[5]) != 0;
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
      s.line_in = s.tv = inputs;
      if (inputs)
        s.input_name = "Turntable " + std::to_string(i + 1);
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
  // The commands of a speaker since the last /state, without the reads.
  auto commands = [&](const std::string &uuid) {
    std::string out;
    net.with(uuid, [&](fake::Speaker &s) {
      for (const auto &c : s.calls) {
        bool read = false;
        for (const char *start : {"Get", "Browse", "List", "SUBSCRIBE", "UNSUBSCRIBE", "description"})
          read = read || c.rfind(start, 0) == 0;
        if (!read)
          out += " " + c;
      }
      s.calls.clear();
    });
    return out.empty() ? " none" : out;
  };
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
    const std::string line = rq.substr(0, rq.find(' ', 4));
    const std::string path = line.substr(0, line.find('?'));
    const std::string arg = path.size() < line.size() ? line.substr(path.size() + 1) : "";
    const size_t number = static_cast<size_t>(atoi(arg.c_str()));
    const std::string one = number >= 1 && number <= uuids.size() ? uuids[number - 1] : "";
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
               households * ((inputs ? 4 : 3) * players + 3), net.idle() ? "idle" : "events wait");
      body = out;
    } else if (path == "GET /each" || path == "GET /all") {
      const size_t next = song ^= 1;
      for (const auto &u : uuids) {
        net.play_track(u, next);
        if (path == "GET /each")
          // real time: a program for a person, and no test
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
      }
    } else if (path == "GET /rename") {
      net.rename(uuids[0], "New name " + std::to_string(++names));
    } else if (path == "GET /state") {
      body.clear();
      for (const auto &u : uuids) {
        const fake::Speaker s = net.get(u);
        body += s.name + ": " + s.state + " song " + std::to_string(s.track + 1) + ", " + s.uri + ", volume " +
                std::to_string(s.volume) + ", in the group of " + net.get(s.coordinator).name + ", commands:" +
                commands(u) + "\n";
      }
    } else if (path == "GET /favorites") {
      const size_t comma = arg.find(',');
      const bool counted = number > 0 && comma != std::string::npos;
      const int count = counted ? static_cast<int>(number) : 20;
      const std::string url = counted ? arg.substr(comma + 1) : arg;
      std::vector<fake::Favorite> favs;
      for (int f = 1; f <= count; f++) {
        const std::string n = std::to_string(f);
        favs.push_back({"FV:2/" + n, "Radio " + n, "x-sonosapi-stream:s" + n});
        favs.back().art = url + "/" + n;
      }
      for (int h = 0; h < households; h++)
        net.set_favorites(net.get(uuids[static_cast<size_t>(h * players)]).household, favs);
    } else if (path == "GET /pictures") {
      for (const auto &u : uuids)
        net.with(u, [&](fake::Speaker &s) {
          for (size_t t = 0; t < s.queue.size(); t++)
            s.queue[t].art = arg + "/" + std::to_string(t + 1);
        });
    } else if (one.empty()) {
      body = "unknown command or player\n";
    } else if (path == "GET /gone") {
      net.with(one, [](fake::Speaker &s) {
        s.dead = true;
        s.mute_events = true;
      });
    } else if (path == "GET /back") {
      net.reboot(one);
      net.with(one, [](fake::Speaker &s) {
        s.dead = false;
        s.mute_events = false;
      });
    } else if (path == "GET /song") {
      net.play_track(one, net.get(one).track ^ 1);
    } else if (path == "GET /volume" && arg.find(',') != std::string::npos) {
      net.set_volume(one, atoi(arg.c_str() + arg.find(',') + 1));
    } else if (path == "GET /alarm") {
      net.set_alarms(net.get(one).household, {{"1", "07:00:00", one}});
      net.start_alarm(net.get(one).coordinator, "1");
    } else if (path == "GET /alarm_end") {
      net.end_alarm(net.get(one).coordinator);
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
