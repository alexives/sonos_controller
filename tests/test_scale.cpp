// Measures the real Controller against two large households of fake speakers.
// Every player is a room of its own, so each one has all its subscriptions.
//
//   test_scale [players in each household] [ms before each reply]
//              [ms that a speaker waits to deliver an event] [1: only one room]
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
// real time: this program measures, and is no test
int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
// real time: this program measures, and is no test
int64_t test_clock() { return real_ms() + g_skip; }

struct Scale {
  fake::Network net;
  Controller ctl;
  std::vector<std::string> uuids;
  std::vector<std::string> warnings;
  int64_t longest_step = 0;
  size_t reads = 0;  // full reads that ended

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    c.renew_often_ms = 0;  // the clock jumps over minutes; the renewals have a part of their own
    return c;
  }

  Scale(int players, int reply_ms, int event_ms) : ctl(config()) {
    this->net.options.full_topology = this->net.options.parallel_events = this->net.options.retry_reset = true;
    this->net.options.reply_delay_ms = reply_ms;
    this->net.options.event_timeout_ms = event_ms;
    this->net.options.resend_after_ms = 4000;
    this->net.options.clock = test_clock;
    this->uuids = fake::add_large(this->net, players);
    this->net.start();
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      port = this->net.port_of(host);
      host = "127.0.0.1";
      return port != 0;
    });
    clock_for_test = test_clock;
    this->ctl.set_callback_host("127.0.0.1");
    this->ctl.set_log([this](LogLevel l, const char *m) {
      this->reads += strstr(m, " households, ") != nullptr;  // the last line of each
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

  // real time: this program measures, and is no test
  void step() {
    const int64_t t0 = real_ms();
    this->ctl.step();
    this->longest_step = std::max(this->longest_step, real_ms() - t0);
  }
  // Steps until `ok`; the time that took, or -1 after a minute.
  // real time: this program measures, and is no test
  template<typename F> int64_t until(F ok) {
    const int64_t t0 = real_ms();
    while (real_ms() - t0 < 60000) {
      if (ok(this->ctl.snapshot()))
        return real_ms() - t0;
      this->step();
    }
    return -1;
  }
  // Until every event is out; the time that took. Too long is a failure.
  int64_t settle() {
    const int64_t ms = this->until([this](const State &) { return this->net.idle(); });
    if (ms < 0)
      printf("events still wait after a minute: the times and counts here are wrong\n");
    CHECK(ms >= 0);
    return ms;
  }
  // Until one full read more than `before` is over.
  void read_all(size_t before) {
    CHECK(this->until([&](const State &) { return this->reads > before; }) >= 0);
    this->settle();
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

// real time: this program measures, and is no test
void run(int players, int reply_ms, int event_ms) {
  const size_t n = static_cast<size_t>(players), all = 2 * n;
  printf("2 x %d players, %d ms before each reply, a speaker waits %d ms\n", players, reply_ms, event_ms);
  Scale r(players, reply_ms, event_ms);

  // The first start reads everything, then subscribes to everything. Another
  // thread sees the rooms as a screen does.
  const int64_t t0 = real_ms();
  std::atomic<bool> reading{true};
  int64_t first_room = -1, last_room = -1, second_list = -1;
  std::thread screen([&] {
    while (reading && last_room < 0) {
      size_t complete = 0;
      const State x = r.ctl.snapshot();
      for (const auto &g : x.groups)
        complete += !g.title.empty() && x.room(g.coordinator)->volume_available;
      const int64_t ms = real_ms() - t0;
      if (second_list < 0 && x.rooms.size() == all)
        second_list = ms;
      if (first_room < 0 && complete > 0)
        first_room = ms;
      if (complete == all)
        last_room = ms;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });
  const int64_t first = r.until([&](const State &) { return r.ctl.subscription_count() == 2 * (3 * n + 3); });
  reading = false;
  screen.join();
  const int64_t subscribed = test_clock();
  const int64_t drained = r.settle();
  fake::Stats st = r.report("start", first + drained);
  printf("    full read %lld ms, subscriptions %lld ms, then events %lld ms\n",
         static_cast<long long>(st.first_subscribe_ms - t0),
         static_cast<long long>(st.last_subscribe_ms - st.first_subscribe_ms), static_cast<long long>(drained));
  printf("    all rooms in the list after %lld ms, the first one complete after %lld ms, the last one after %lld ms\n",
         static_cast<long long>(second_list), static_cast<long long>(first_room), static_cast<long long>(last_room));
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
  size_t before = r.reads;
  g_skip += 300000;
  t = real_ms();
  std::thread person([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r.ctl.pause(r.uuids[0]);
  });
  const int64_t paused =
      r.until([&](const State &x) { return x.group(r.uuids[0])->play_state == PlayState::PAUSED; });
  person.join();
  r.read_all(before);
  r.report("full read every 5 minutes", real_ms() - t);
  printf("    a pause at its start took %lld ms\n", static_cast<long long>(paused));
  CHECK(paused >= 0);

  // Every subscription is due at about the same time. The full read comes
  // before that, so that the steps with the renewals have no other work.
  g_skip += subscribed + 1141 * 1000 - 250 * 1000 - test_clock();
  t = real_ms();
  before = r.reads;
  r.step();
  r.read_all(before);
  r.report("full read", real_ms() - t);
  g_skip += subscribed + 1141 * 1000 - test_clock();
  r.net.take_calls();
  t = real_ms();
  size_t renewed = 0;
  const int64_t all_renewed = r.until([&](const State &) {
    for (const auto &c : r.net.take_calls())
      renewed += c == "RENEW";
    return renewed + 1 >= r.ctl.subscription_count();  // the pause above renewed one
  });
  r.report("renewal", all_renewed);
  CHECK(all_renewed >= 0);
  r.settle();
  CHECK(r.ctl.subscription_count() == 2 * (3 * n + 3) && r.net.subscriptions() == r.ctl.subscription_count());
}

// A device that follows one room of them.
// real time: this program measures, and is no test
void run_one(int players, int reply_ms, int event_ms) {
  printf("One room of 2 x %d players, %d ms before each reply\n", players, reply_ms);
  Scale r(players, reply_ms, event_ms);
  const std::string room = r.uuids[0];
  r.ctl.follow_room(room);
  const int64_t t0 = real_ms();
  int64_t t = r.until([&](const State &s) { return s.group(room) != nullptr && s.group(room)->title == "First"; });
  printf("    the room is complete after %lld ms\n", static_cast<long long>(t));
  CHECK(t >= 0);
  CHECK(r.until([&](const State &) { return r.ctl.subscription_count() == 6 && r.reads > 0; }) >= 0);
  r.settle();
  r.report("start", real_ms() - t0);
  State s = r.ctl.snapshot();
  CHECK(s.rooms.size() == 1 && s.groups.size() == 1 && s.favorites.size() == 20 && r.net.subscriptions() == 6);

  r.net.play_track(room, 1);
  CHECK(r.until([&](const State &x) { return x.group(room)->title == "Second"; }) >= 0);
  r.settle();
  r.report("a song starts", 0);

  // The full read, and a command that arrives just after it starts.
  const size_t before = r.reads;
  g_skip += 300000;
  t = real_ms();
  std::thread person([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r.ctl.pause(room);
  });
  const int64_t paused = r.until([&](const State &x) { return x.group(room)->play_state == PlayState::PAUSED; });
  person.join();
  r.read_all(before);
  r.report("full read every 5 minutes", real_ms() - t);
  printf("    a pause at its start took %lld ms\n", static_cast<long long>(paused));
  CHECK(paused >= 0);

  // Ten minutes at rest, 5 s at a time.
  t = real_ms();
  for (int i = 0; i < 120; i++) {
    g_skip += 5000;
    r.step();
  }
  r.settle();
  r.report("ten minutes", real_ms() - t);
  CHECK(r.net.subscriptions() == 6);
}

}  // namespace

int main(int argc, char **argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  auto arg = [&](int i, int fallback) { return argc > i ? atoi(argv[i]) : fallback; };
  (arg(4, 0) == 1 ? run_one : run)(arg(1, 32), arg(2, 20), arg(3, 5000));
  return test_result();
}
