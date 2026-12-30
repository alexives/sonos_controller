// Measures the real Controller against two large households of fake speakers.
// Every player is a room of its own, so each one has all its subscriptions.
//
//   test_scale [players in each household] [ms before each reply]
//              [ms that a speaker waits to deliver an event]
//
// Not part of `make check`: it takes a while, and its numbers matter more
// than a pass. A real speaker waits 15 s, then sends the event once more or
// more often after 4 s (tools/event_wait.py); these send it once more.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "check.h"
#include "clock.h"
#include "controller.h"
#include "fake_sonos.h"
#include "http.h"

using namespace sonos_core;

namespace {

// Real time, plus what the test skips.
std::atomic<int64_t> g_skip{0};
int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
int64_t test_clock() { return real_ms() + g_skip; }

struct Scale {
  fake::Network net;
  Controller ctl;
  std::vector<std::string> uuids;
  std::vector<std::string> warnings;
  int64_t longest_step = 0;

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    return c;
  }

  Scale(int players, int reply_ms, int event_ms) : ctl(config()) {
    this->net.options.full_topology = this->net.options.parallel_events = this->net.options.retry_reset = true;
    this->net.options.reply_delay_ms = reply_ms;
    this->net.options.event_timeout_ms = event_ms;
    this->net.options.resend_after_ms = 4000;
    for (int h = 1; h <= 2; h++) {
      const std::string house = "Sonos_S" + std::to_string(h);
      for (int i = 1; i <= players; i++) {
        char uuid[32], name[32];
        snprintf(uuid, sizeof(uuid), "RINCON_5CAAFD%02X%04X01400", h, i);
        snprintf(name, sizeof(name), "S%d Living Room %02d", h, i);
        auto &s = this->net.add(uuid, "10.0." + std::to_string(h) + "." + std::to_string(i), name, house);
        s.uri = std::string("x-rincon-queue:") + uuid + "#0";
        s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}, {"Second", "Bob", "LP", "x-sonos-http:2"}};
        this->uuids.push_back(uuid);
      }
      std::vector<fake::Favorite> favs;
      for (int f = 1; f <= 20; f++)
        favs.push_back({"FV:2/" + std::to_string(f), "Radio " + std::to_string(f), "x-sonosapi-stream:s" + std::to_string(f)});
      this->net.set_favorites(house, favs);
    }
    this->net.start();
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      port = this->net.port_of(host);
      host = "127.0.0.1";
      return port != 0;
    });
    clock_for_test = test_clock;
    this->ctl.set_callback_host("127.0.0.1");
    this->ctl.set_log([this](LogLevel l, const char *m) {
      if (l <= LogLevel::WARN || strstr(m, "Largest ZoneGroupTopology") != nullptr)
        this->warnings.push_back(m);
    });
    this->ctl.set_discover_for_test([this] {
      std::vector<DiscoveredPlayer> out;
      for (const auto &p : this->net.alive())
        out.push_back({p.second, p.first, ""});
      return out;
    });
  }
  ~Scale() {
    this->ctl.stop();
    clock_for_test = nullptr;
    set_http_route_for_test(nullptr);
  }

  void step() {
    const int64_t t0 = real_ms();
    this->ctl.step();
    this->longest_step = std::max(this->longest_step, real_ms() - t0);
  }
  // Steps until `ok`; the time that took, or -1 after a minute.
  template<typename F> int64_t until(F ok) {
    const int64_t t0 = real_ms();
    while (real_ms() - t0 < 60000) {
      if (ok(this->ctl.snapshot()))
        return real_ms() - t0;
      this->step();
    }
    return -1;
  }
  int64_t settle() {
    return this->until([this](const State &) { return this->net.idle(); });
  }
  // Prints what happened since the last report.
  fake::Stats report(const char *what, int64_t ms) {
    fake::Stats s = this->net.take_stats();
    printf("%-28s %6lld ms, longest step %6lld ms, %4zu requests, %4zu events, %3zu lost, %3zu retries, %zu resent, "
           "longest wait %lld ms, largest event %zu, largest reply %zu\n",
           what, static_cast<long long>(ms), static_cast<long long>(this->longest_step), s.requests, s.events, s.lost,
           s.retried, s.resent, static_cast<long long>(s.longest_event_ms), s.largest_event, s.largest_reply);
    for (const auto &w : this->warnings)
      printf("    log: %s\n", w.c_str());
    this->warnings.clear();
    this->longest_step = 0;
    return s;
  }
};

void run(int players, int reply_ms, int event_ms) {
  const size_t n = static_cast<size_t>(players), all = 2 * n;
  printf("2 x %d players, %d ms before each reply, a speaker waits %d ms\n", players, reply_ms, event_ms);
  Scale r(players, reply_ms, event_ms);

  // The first step reads everything, then subscribes to everything.
  const int64_t t0 = real_ms();
  r.step();
  const int64_t first = real_ms() - t0;
  const int64_t drained = r.settle();
  fake::Stats st = r.report("start", first + drained);
  printf("    full read %lld ms, subscriptions %lld ms, then events %lld ms\n",
         static_cast<long long>(st.first_subscribe_ms - t0),
         static_cast<long long>(st.last_subscribe_ms - st.first_subscribe_ms), static_cast<long long>(drained));
  State s = r.ctl.snapshot();
  CHECK(s.rooms.size() == all && s.groups.size() == all && s.favorites.size() == 40);
  CHECK(r.ctl.subscription_count() == 2 * (3 * n + 3) && r.net.subscriptions() == r.ctl.subscription_count());
  CHECK(std::all_of(s.groups.begin(), s.groups.end(),
                    [](const GroupState &g) { return g.subscribed && g.title == "First"; }));
  CHECK(std::all_of(s.rooms.begin(), s.rooms.end(), [](const RoomState &x) { return x.online && x.volume == 20; }));
  // The recorded list of 11 players has 1.09 to 1.16 KB for a room.
  printf("    %zu bytes for each room in the room list\n", st.largest_reply / n);
  CHECK(st.largest_reply / n > 1050 && st.largest_reply / n < 1250);

  // One change on each player, one after the other.
  int64_t slowest = 0, t = real_ms();
  int missed = 0;
  for (const auto &u : r.uuids) {
    r.net.play_track(u, 1);
    const int64_t ms = r.until([&](const State &x) { return x.group(u)->title == "Second"; });
    missed += ms < 0;
    slowest = std::max(slowest, ms);
  }
  r.settle();
  r.report("a change on each player", real_ms() - t);
  printf("    slowest change %lld ms, %d never arrived\n", static_cast<long long>(slowest), missed);
  CHECK(missed == 0);

  // A change on every player at the same time.
  t = real_ms();
  for (const auto &u : r.uuids)
    r.net.play_track(u, 0);
  r.settle();
  r.report("changes at the same time", real_ms() - t);
  s = r.ctl.snapshot();
  CHECK(std::all_of(s.groups.begin(), s.groups.end(), [](const GroupState &g) { return g.title == "First"; }));

  // A new room list.
  t = real_ms();
  r.net.rename(r.uuids[0], "New name");
  const int64_t renamed = r.until([&](const State &x) { return x.room(r.uuids[0])->label == "New name"; });
  r.settle();
  r.report("a room gets a new name", real_ms() - t);
  CHECK(renamed >= 0);

  // The full read every 5 minutes, and a command that arrives just after it starts.
  g_skip += 300000;
  t = real_ms();
  std::thread person([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r.ctl.pause(r.uuids[0]);
  });
  const int64_t paused =
      r.until([&](const State &x) { return x.group(r.uuids[0])->play_state == PlayState::PAUSED; });
  person.join();
  r.settle();
  r.report("full read every 5 minutes", real_ms() - t);
  printf("    a pause at its start took %lld ms\n", static_cast<long long>(paused));
  CHECK(paused >= 0);

  // Every subscription is due at about the same time.
  g_skip += 1141 * 1000 - 300000;
  t = real_ms();
  r.step();
  r.settle();
  r.report("renewal (and a full read)", real_ms() - t);
  CHECK(r.ctl.subscription_count() == 2 * (3 * n + 3) && r.net.subscriptions() == r.ctl.subscription_count());
}

}  // namespace

int main(int argc, char **argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  auto arg = [&](int i, int fallback) { return argc > i ? atoi(argv[i]) : fallback; };
  run(arg(1, 32), arg(2, 20), arg(3, 5000));
  return test_result();
}
