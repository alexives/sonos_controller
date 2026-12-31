// Scenarios: the real Controller against fake speakers (fake_sonos.h).
//
// The test calls step() itself and moves the clock by hand, so nothing here
// waits for a poll or a timeout. No request leaves this computer: the route
// refuses every address that is not a fake speaker.
//
//   test_controller [part of a test name]
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "clock.h"
#include "controller.h"
#include "fake_sonos.h"
#include "http.h"
#include "memory.h"

// tsan has an operator new of its own, and on Linux there can be only one. So a
// build with tsan does not measure the RAM, and the others do.
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define NO_MEASURED_RAM
#endif
#endif
#ifdef NO_MEASURED_RAM
constexpr bool MEASURED = false;
#else
constexpr bool MEASURED = true;
#endif
// A check of what measure() gives.
#define CHECK_RAM(cond) \
  do {                  \
    if (MEASURED)       \
      CHECK(cond);      \
  } while (0)

namespace {

// What the code on this thread takes from the RAM, for measure().
struct Heap {
  bool on = false;
  long now = 0, peak = 0;
  size_t largest = 0;
};
thread_local Heap t_heap;
}  // namespace

#ifndef NO_MEASURED_RAM
static constexpr size_t HEAD = 16;  // before each block: its size

void *operator new(size_t size) {
  auto *p = static_cast<char *>(malloc(size + HEAD));
  if (p == nullptr)
    abort();
  memcpy(p, &size, sizeof(size));
  if (t_heap.on) {
    t_heap.now += static_cast<long>(size);
    t_heap.peak = std::max(t_heap.peak, t_heap.now);
    t_heap.largest = std::max(t_heap.largest, size);
  }
  return p + HEAD;
}
void operator delete(void *at) noexcept {
  if (at == nullptr)
    return;
  char *p = static_cast<char *>(at) - HEAD;
  size_t size;
  memcpy(&size, p, sizeof(size));
  if (t_heap.on)
    t_heap.now -= static_cast<long>(size);
  free(p);
}
void operator delete(void *at, size_t) noexcept { operator delete(at); }
#endif

namespace {

// The largest block and the peak of what `fn` takes from the RAM, in bytes.
struct Used {
  size_t largest;
  long peak;
};
template<typename F> Used measure(F fn) {
  t_heap = Heap{};
  t_heap.on = true;
  fn();
  t_heap.on = false;
  return {t_heap.largest, t_heap.peak};
}

}  // namespace

namespace sonos_core {
struct ControllerTest {
  static void ssdp(Controller &c, const SsdpNotify &n) { c.handle_ssdp_(n); }
  static void http(Controller &c, const std::string &ip, HttpOutcome o) { c.on_http(ip, o); }
  static ControllerConfig &config(Controller &c) { return c.cfg_; }
  static void discover(Controller &c) { c.discover_(); }
  static size_t last_seen(Controller &c) { return c.last_seen_.size(); }
  static int64_t last_seen(Controller &c, const std::string &uuid) { return c.last_seen_.at(uuid); }
  static std::string household_of(Controller &c, const std::string &uuid) { return c.household_of_(uuid); }
  static size_t kept(Controller &c) {
    return c.last_probe_.size() + c.confirm_at_.size() + c.fixed_open_.size() + c.silent_ips_.size();
  }
  static void ask_fixed_again(Controller &c, const std::string &uuid) { c.fixed_open_.insert(uuid); }
  static State &state(Controller &c) { return c.state_; }
  static size_t queued(Controller &c) { return c.queue_.size(); }
  // A new room list for a household, and what the new layout takes from the RAM.
  static Used layout(Controller &c, const std::string &household, const Topology &t) {
    c.topology_[household] = t;
    std::lock_guard<std::mutex> g(c.lock_);
    return measure([&] { c.rebuild_layout_(); });
  }
  static bool fits(Controller &c, const std::string &household, const Topology &t) { return c.layout_fits_(household, t); }
  static size_t known_players(Controller &c) { return c.household_of_uuid_.size(); }
};
}  // namespace sonos_core

using namespace sonos_core;

namespace {

std::atomic<int64_t> g_now{1000000};
int64_t test_clock() { return g_now; }
int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
// The same clock, but it runs: for hold(). Set g_started first.
std::atomic<int64_t> g_started{0};
int64_t running_clock() { return g_now + real_ms() - g_started; }

const std::string H1 = "Sonos_H1", H2 = "Sonos_H2";
// Rooms of the first household: Kitchen and Bath are one group, Den is a
// stereo pair, Living has a sub. Office is in another household.
const std::string K = "RINCON_K", B = "RINCON_B", D = "RINCON_D", L = "RINCON_L", O = "RINCON_O";
const std::string RADIO = "x-sonosapi-stream:s1?sid=303", ALBUM = "x-rincon-cpcontainer:1006206calbum%3a1";

std::vector<fake::Favorite> favorites() {
  return {{"FV:2/1", "Radio One", RADIO},
          {"FV:2/2", "An Album", ALBUM},
          {"FV:2/3", "Artist page", "", "shortcut"},
          {"FV:2/4", "Four", "x-sonosapi-stream:s4"},
          {"FV:2/5", "Five", "x-sonosapi-stream:s5"},
          {"FV:2/6", "Six & more", "x-sonosapi-stream:s6"},
          {"FV:2/7", "Seven", "x-sonosapi-stream:s7"}};
}

struct TwoHouseholds {
  int players;  // in each
};

struct Rig {
  fake::Network net;
  Controller ctl;
  std::vector<ChangeEvent> changes;
  std::vector<std::string> log;
  std::map<std::string, int> asked;  // address -> requests, also to a dead speaker
  std::string not_sent;              // requests to this address fail on this side
  std::vector<std::string> uuids;    // of a large home
  // How far a request moves the clock: with an answer, and without one.
  int64_t answer_ms = 0, silence_ms = 0;
  std::function<void()> on_request;  // before each one

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    return c;
  }

  // One household of `players` rooms, with room lists as large as real ones.
  explicit Rig(int players) : ctl(config()) {
    net.options.full_topology = true;
    fake::add_large(net, players, 1);
    begin();
  }
  // Two households, each with that many rooms. Their subscriptions end when
  // nobody renews them.
  explicit Rig(TwoHouseholds size) : ctl(config()) {
    uuids = fake::add_large(net, size.players, 2);
    net.options.clock = test_clock;
    begin();
  }
  Rig() : ctl(config()) {
    net.add(K, "10.0.0.1", "\xF0\x9F\x8D\xB3 Kitchen", H1).volume = 20;
    net.add(B, "10.0.0.2", "Bath", H1).coordinator = K;
    net.add(D, "10.0.0.3", "Den", H1);
    net.add("RINCON_D2", "10.0.0.4", "Den", H1).pair_of = D;
    net.add(L, "10.0.0.5", "Living & Dining", H1).fixed = true;
    net.add("RINCON_L2", "10.0.0.6", "Living & Dining", H1).satellite_of = L;
    net.add(O, "10.0.0.7", "Office", H2);
    net.with(B, [](fake::Speaker &s) { s.volume = 40; });
    net.with(K, [](fake::Speaker &s) {
      s.uri = "x-rincon-queue:" + K + "#0";
      s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}, {"Second & last", "Bob", "LP", "x-sonos-http:2"}};
      s.state = "PLAYING";
    });
    net.set_favorites(H1, favorites());
    net.set_favorites(H2, {{"FV:2/1", "Office radio", "x-sonosapi-stream:o1"}});
    net.set_alarms(H1, {{"11", "07:00:00", B}});
    begin();
  }
  void begin() {
    net.start();
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      this->asked[host]++;
      if (this->on_request)
        this->on_request();
      if (host == this->not_sent) {
        host = "none";
        return true;
      }
      port = this->net.port_of(host);
      host = "127.0.0.1";
      g_now += port != 0 ? this->answer_ms : this->silence_ms;
      return port != 0;
    });
    clock_for_test = test_clock;
    ctl.set_callback_host("127.0.0.1");
    ctl.set_log([this](LogLevel, const char *m) { this->log.push_back(m); });
    ctl.set_discover_for_test([this] {
      std::vector<DiscoveredPlayer> out;
      for (const auto &p : this->net.alive())
        out.push_back({p.second, p.first, ""});
      return out;
    });
  }
  ~Rig() {
    ctl.stop();
    clock_for_test = nullptr;
    set_http_route_for_test(nullptr);
  }

  void step() {
    ctl.step();
    for (auto &c : ctl.take_changes())
      changes.push_back(c);
  }
  // Steps until `ok` is true; false after 10 s of real time.
  template<typename F> bool until(F ok) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end) {
      if (ok(ctl.snapshot()))
        return true;
      step();
    }
    return false;
  }
  // Steps until every event is out and read, then once more.
  void settle() {
    until([this](const State &) { return net.idle(); });
    step();
  }
  void boot() {
    step();
    settle();
    changes.clear();
  }
  void advance(int64_t ms) { g_now += ms; }
  // Every subscription is due, and the next steps have no other work: the full
  // read was a moment ago. Only if the clock stood still in boot().
  void to_renewals() {
    advance(1139 * 1000);
    step();
    settle();
    net.take_calls();
    advance(2000);
  }
  // Steps until this many renewals arrived, or 200 times. Returns the steps.
  int renew(int renewals) {
    int steps = 0;
    for (; renewals > 0 && steps < 200; steps++) {
      step();
      for (const auto &c : net.take_calls())
        renewals -= c == "RENEW";
    }
    return steps;
  }
  // Moves the clock in small steps until `ok` is true. Returns the seconds, or
  // -1 after `max_s`.
  template<typename F> int wait(int max_s, F ok, int step_s = 2) {
    for (int t = step_s; t <= max_s; t += step_s) {
      advance(step_s * 1000);
      step();
      if (ok(ctl.snapshot()))
        return t;
    }
    return -1;
  }
  // A byebye, then an alive.
  void leave_and_return(const std::string &uuid, const std::string &ip) {
    SsdpNotify n;
    n.uuid = uuid;
    n.ip = ip;
    n.alive = false;
    ControllerTest::ssdp(ctl, n);
    n.alive = true;
    ControllerTest::ssdp(ctl, n);
  }

  bool changed(Change kind, const std::string &id) const {
    return std::any_of(changes.begin(), changes.end(),
                       [&](const ChangeEvent &c) { return c.kind == kind && c.id == id; });
  }
  std::string failure(const std::string &id) const {
    for (const auto &c : changes)
      if (c.kind == Change::COMMAND_FAILED && c.id == id)
        return c.text;
    return "";
  }
  bool logged(const char *part) const {
    return std::any_of(log.begin(), log.end(), [&](const std::string &l) { return l.find(part) != std::string::npos; });
  }
  GroupState group(const std::string &c) {
    State s = ctl.snapshot();
    return s.group(c) ? *s.group(c) : GroupState{};
  }
  RoomState room(const std::string &u) {
    State s = ctl.snapshot();
    return s.room(u) ? *s.room(u) : RoomState{};
  }
  int count(const std::string &uuid, const std::string &action) { return net.get(uuid).count(action); }
};

// ---- Start ----

void test_start() {
  Rig r;
  r.boot();
  State s = r.ctl.snapshot();
  CHECK(s.rooms.size() == 5 && s.groups.size() == 4);
  CHECK(s.room("RINCON_D2") == nullptr && s.room("RINCON_L2") == nullptr);
  CHECK(s.rooms.size() == 5 && s.rooms[0].uuid == B && s.rooms[4].uuid == O);  // by label
  CHECK(r.room(K).label == "Kitchen" && r.room(L).label == "Living & Dining");
  CHECK(r.room(K).household_id == H1 && r.room(O).household_id == H2);
  CHECK(r.room(B).volume == 40 && !r.room(B).fixed_volume && r.room(L).fixed_volume);
  GroupState g = r.group(K);
  CHECK(g.members == (std::vector<std::string>{K, B}) && g.display_name == "Kitchen + 1");
  CHECK(g.play_state == PlayState::PLAYING && g.source == Source::QUEUE);
  CHECK(g.title == "First" && g.artist == "Ann" && g.album == "LP" && g.group_volume == 30);
  CHECK(g.art_url == "http://10.0.0.1:1400/getaa?s=1&u=x-sonos-http:1");
  CHECK(g.actions.next && !g.actions.previous && g.play_modes.shuffle && g.subscribed);
  CHECK(r.group(D).play_state == PlayState::STOPPED && r.group(O).household_id == H2);
  // Playable ones only, more than one page, each household its own.
  CHECK(s.favorites_for(K).size() == 6 && s.favorites_for(O).size() == 1);
  CHECK(s.favorites_for(O).size() == 1 && s.favorites_for(O)[0]->title == "Office radio");
  // 2 for each group, 1 for each room, 3 for each household.
  CHECK(r.ctl.subscription_count() == 4 * 2 + 5 + 2 * 3 && r.net.subscriptions() == r.ctl.subscription_count());
  r.ctl.stop();
  CHECK(r.net.subscriptions() == 0);
}

void test_no_speakers_then_one() {
  Rig r;
  for (const auto &p : r.net.alive())
    r.net.with(p.first, [](fake::Speaker &s) { s.dead = true; });
  r.step();
  CHECK(r.ctl.snapshot().rooms.empty());
  r.net.with(O, [](fake::Speaker &s) { s.dead = false; });
  r.step();
  // It looks again on the next step, because no household is known.
  CHECK(r.until([](const State &s) { return s.room(O) != nullptr; }));
}

void test_first_speaker_broken() {
  Rig r;
  r.net.with(B, [](fake::Speaker &s) { s.fault = fake::Fault::UPNP; });  // first in the player list
  r.boot();
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.group(K).title == "First");
  CHECK(r.room(B).volume == 40 && r.room(B).volume_available);  // from its first event
}

void test_hidden_and_default_room() {
  Rig r;
  r.ctl.set_room_hidden(D, true);
  r.ctl.set_default_room(K);
  r.boot();
  CHECK(r.room(D).hidden && r.group(D).hidden && !r.group(K).hidden);
  CHECK(r.ctl.snapshot().default_room == K);
  r.ctl.set_room_hidden(D, false);
  CHECK(!r.room(D).hidden && !r.group(D).hidden);
  // A group is hidden when all its rooms are, at once: no step here.
  r.ctl.set_room_hidden(K, true);
  CHECK(r.room(K).hidden && !r.group(K).hidden);
  r.ctl.set_room_hidden(B, true);
  CHECK(r.room(B).hidden && r.group(K).hidden);
}

// ---- Commands ----

void test_transport() {
  Rig r;
  r.boot();
  r.ctl.pause(K);
  CHECK(r.until([](const State &s) { return s.group(K)->play_state == PlayState::PAUSED; }));
  CHECK(r.net.get(K).state == "PAUSED_PLAYBACK" && r.changed(Change::GROUP, K));
  r.ctl.play(K);
  CHECK(r.until([](const State &s) { return s.group(K)->play_state == PlayState::PLAYING; }));
  r.ctl.next(K);
  CHECK(r.until([](const State &s) { return s.group(K)->title == "Second & last"; }));
  CHECK(!r.group(K).actions.next && r.group(K).actions.previous);
  r.ctl.previous(K);
  CHECK(r.until([](const State &s) { return s.group(K)->title == "First"; }));
  r.ctl.set_play_mode(K, true, Repeat::ALL);
  CHECK(r.until([](const State &s) { return s.group(K)->shuffle && s.group(K)->repeat == Repeat::ALL; }));
  CHECK(r.net.get(K).play_mode == "SHUFFLE");
  r.ctl.set_crossfade(K, true);
  CHECK(r.until([](const State &s) { return s.group(K)->crossfade; }));
  r.ctl.stop_playback(K);
  CHECK(r.until([](const State &s) { return s.group(K)->play_state == PlayState::STOPPED; }));
  CHECK(r.failure(K).empty());
}

void test_volume() {
  Rig r;
  r.boot();
  // Only the newest value goes out.
  for (int v = 21; v <= 35; v++)
    r.ctl.set_room_volume(K, v);
  CHECK(r.until([](const State &s) { return s.room(K)->volume == 35; }));
  CHECK(r.count(K, "SetVolume") == 1 && r.changed(Change::ROOM_VOLUME, K));
  r.ctl.set_room_volume(K, 20);
  CHECK(r.until([](const State &s) { return s.room(K)->volume == 20 && s.group(K)->group_volume == 30; }));
  // The group keeps the ratio of its rooms (20 and 40).
  r.ctl.begin_group_volume(K);
  for (int v = 31; v <= 60; v++)
    r.ctl.set_group_volume(K, v);
  CHECK(r.until([](const State &s) {
    return s.room(K)->volume == 40 && s.room(B)->volume == 80 && s.group(K)->group_volume == 60;
  }));
  CHECK(r.count(K, "SnapshotGroupVolume") == 1 && r.count(K, "SetGroupVolume") == 1);
  // Out of range.
  r.ctl.set_room_volume(D, 140);
  CHECK(r.until([](const State &s) { return s.room(D)->volume == 100; }));
  // A fixed output: no call.
  r.ctl.set_room_volume(L, 10);
  r.step();
  CHECK(r.failure(L).find("fixed volume") != std::string::npos && r.count(L, "SetVolume") == 0);
}

void test_favorites_play() {
  Rig r;
  r.boot();
  r.ctl.play_favorite(D, "FV:2/1");
  CHECK(r.until([](const State &s) {
    auto *g = s.group(D);
    return g->play_state == PlayState::PLAYING && g->source == Source::STREAM && g->playing_favorite == "FV:2/1";
  }));
  CHECK(r.net.get(D).uri == RADIO && r.count(D, "AddURIToQueue") == 0);
  CHECK(!r.group(D).actions.next && !r.group(D).play_modes.shuffle);
  r.ctl.play_favorite(D, "FV:2/2");
  CHECK(r.until([](const State &s) {
    auto *g = s.group(D);
    return g->play_state == PlayState::PLAYING && g->source == Source::QUEUE && g->title == "Song One";
  }));
  CHECK(r.group(D).playing_favorite == "FV:2/2" && r.net.get(D).queue.size() == 3);
  // The same id in the other household is another favorite.
  r.ctl.play_favorite(O, "FV:2/1");
  CHECK(r.until([](const State &s) { return s.group(O)->play_state == PlayState::PLAYING; }));
  CHECK(r.net.get(O).uri == "x-sonosapi-stream:o1");
  r.ctl.play_favorite(O, "FV:2/6");
  r.step();
  CHECK(r.failure(O).find("no favorite FV:2/6") != std::string::npos);
}

// ---- Groups ----

void test_groups() {
  Rig r;
  r.boot();
  r.ctl.join(D, K);
  CHECK(r.until([](const State &s) { return s.group(D) == nullptr && s.group(K)->members.size() == 3; }));
  CHECK(r.group(K).display_name == "Kitchen + 2" && r.changed(Change::TOPOLOGY, ""));
  CHECK(r.room(D).coordinator == K && !r.room(D).is_coordinator);
  r.settle();
  CHECK(r.ctl.subscription_count() == 3 * 2 + 5 + 2 * 3);  // Den has no group now
  r.ctl.leave(D);
  CHECK(r.until([](const State &s) { return s.group(D) != nullptr && s.group(K)->members.size() == 2; }));
  r.settle();
  CHECK(r.group(D).subscribed && r.ctl.subscription_count() == 4 * 2 + 5 + 2 * 3);
  // A coordinator with members stays; no call goes out.
  r.ctl.leave(K);
  r.step();
  CHECK(!r.failure(K).empty() && r.count(K, "BecomeCoordinatorOfStandaloneGroup") == 0);
}

void test_group_all() {
  Rig r;
  r.boot();
  r.net.with(L, [](fake::Speaker &s) { s.dead = true; });
  SsdpNotify bye;
  bye.uuid = L;
  bye.alive = false;
  ControllerTest::ssdp(r.ctl, bye);
  r.ctl.group_all(K);
  CHECK(r.until([](const State &s) { return s.group(K)->members.size() == 3; }));
  r.settle();
  CHECK(r.net.get(D).coordinator == K);
  CHECK(r.net.get(O).coordinator == O && r.net.get(L).coordinator == L);  // other household; offline
  CHECK(r.failure(O).empty() && r.failure(L).empty());
}

void test_coordinator_leaves() {
  Rig r;
  r.boot();
  r.net.leave(K);  // from the Sonos app: Bath takes the music over
  CHECK(r.until([](const State &s) { return s.group(B) != nullptr && s.group(B)->title == "First"; }));
  r.settle();
  CHECK(r.group(B).play_state == PlayState::PLAYING && r.group(B).subscribed);
  CHECK(r.group(K).play_state == PlayState::STOPPED && r.group(K).members.size() == 1);
  r.net.play_track(B, 1);
  CHECK(r.until([](const State &s) { return s.group(B)->title == "Second & last"; }));
}

void test_rename() {
  Rig r;
  r.boot();
  r.net.rename(D, "Study");
  CHECK(r.until([](const State &s) { return s.room(D)->label == "Study"; }));
  CHECK(r.group(D).display_name == "Study");
}

void test_new_address() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.ip = "10.0.0.33"; });
  r.net.send_topology(H1);
  CHECK(r.until([](const State &s) { return s.room(D)->ip == "10.0.0.33"; }));
  r.settle();
  r.ctl.set_room_volume(D, 44);
  CHECK(r.until([](const State &s) { return s.room(D)->volume == 44; }));
}

// ---- Events ----

void test_track_event() {
  Rig r;
  r.boot();
  int polls = r.count(K, "GetPositionInfo");
  r.net.play_track(K, 1);
  CHECK(r.until([](const State &s) { return s.group(K)->title == "Second & last"; }));
  CHECK(r.group(K).artist == "Bob" && r.changed(Change::GROUP, K));
  CHECK(r.count(K, "GetPositionInfo") == polls);  // from the event, no read
}

void test_favorites_event() {
  Rig r;
  r.boot();
  r.net.set_favorites(H1, {{"FV:2/9", "New", "x-sonosapi-stream:n"}});
  CHECK(r.until([](const State &s) { return s.favorites_for(K).size() == 1; }));
  CHECK(r.changed(Change::FAVORITES, H1) && r.ctl.snapshot().favorites_for(O).size() == 1);
}

void test_favorites_change_in_read() {
  Rig r;
  auto favs = favorites();
  favs.insert(favs.begin(), {"FV:2/8", "Eight", "x-sonosapi-stream:s8"});
  r.net.change_favorites_in_read(H1, favs);
  r.boot();
  State s = r.ctl.snapshot();
  auto f = s.favorites_for(K);
  // Each one once: the read started over.
  CHECK(f.size() == 7 && f[0]->id == "FV:2/8");
}

void test_alarm() {
  Rig r;
  r.boot();
  r.net.set_alarms(H1, {{"11", "07:00:00", B}, {"12", "08:30:00", D}});
  r.settle();
  r.net.start_alarm(D, "12");
  CHECK(r.until([](const State &s) { return s.group(D)->alarm_running; }));
  GroupState g = r.group(D);
  CHECK(g.alarm.id == "12" && g.alarm.start_time == "08:30:00" && g.alarm.room_label == "Den");
  CHECK(r.changed(Change::ALARM_STARTED, D));
  r.ctl.snooze_alarm(D, 9);
  CHECK(r.until([](const State &s) { return s.group(D)->snooze_running; }));
  CHECK(r.group(D).alarm_running && r.net.get(D).snooze_duration == "00:09:00");
  r.ctl.stop_alarm(D);
  CHECK(r.until([](const State &s) { return !s.group(D)->alarm_running && !s.group(D)->snooze_running; }));
  CHECK(r.changed(Change::ALARM_ENDED, D) && r.group(D).alarm.id.empty());
  // One that ends by itself.
  r.changes.clear();
  r.net.start_alarm(K, "11");
  CHECK(r.until([](const State &s) { return s.group(K)->alarm_running; }));
  CHECK(r.group(K).alarm.room_label == "Bath");
  r.net.end_alarm(K);
  CHECK(r.until([](const State &s) { return !s.group(K)->alarm_running; }));
}

// ---- Lost events ----

void test_renewal() {
  Rig r;
  r.boot();
  size_t n = r.ctl.subscription_count();
  r.to_renewals();  // a minute before the 20 minutes end
  r.renew(static_cast<int>(n));
  r.settle();
  CHECK(r.ctl.subscription_count() == n && r.net.subscriptions() == n && !r.logged("Lost the"));
}

const int LARGE = 32, LARGE_SUBS = 2 * (3 * LARGE + 3);

// A command that arrives in the middle of the renewals runs after a few of them.
void test_renewal_command() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  int requests = 0;
  std::vector<std::string> before;
  r.on_request = [&] {
    if (++requests == 10) {
      before = r.net.take_calls();
      r.ctl.pause(r.uuids[0]);
    }
  };
  for (int i = 0; i < 20 && r.count(r.uuids[0], "Pause") == 0; i++)
    r.step();
  CHECK(before == std::vector<std::string>(9, "RENEW"));
  const auto calls = r.net.take_calls();
  const auto waited = std::find(calls.begin(), calls.end(), "Pause") - calls.begin();
  printf("  %d renewals between the command and its request\n", static_cast<int>(waited));
  CHECK(waited >= 1 && waited <= 4 && calls.size() < 20);
  r.on_request = nullptr;
  r.renew(LARGE_SUBS - 9 - static_cast<int>(std::count(calls.begin(), calls.end(), "RENEW")));
  CHECK(r.net.subscriptions() == LARGE_SUBS && !r.logged("Lost the"));
}

// An event too, and no step waits for one while renewals are left.
void test_renewal_event() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  r.step();
  int fd = fake::connect_local(r.ctl.event_port());
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: uuid:other\r\nContent-Length: 0\r\n\r\n");
  // The system can need a moment to hand the connection over.
  std::string reply;
  for (int i = 0; i < 20 && reply.empty(); i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    r.step();
    reply = fake::read_all(fd, 10);
  }
  ::close(fd);
  CHECK(reply.find(" 412 ") != std::string::npos);
  const int done = static_cast<int>(r.net.take_calls().size());
  CHECK(done < LARGE_SUBS / 2);
  const int64_t t0 = real_ms();
  const int steps = r.renew(LARGE_SUBS - done);
  const int64_t ms = real_ms() - t0;
  printf("  %d steps in %lld ms\n", steps, static_cast<long long>(ms));
  CHECK(steps == (LARGE_SUBS - done + 3) / 4 && ms < steps * 200);
}

// Each reply takes 50 ms, and a full read starts a second before the first
// renewal is due: all are still in time, again and again.
void test_renewal_in_time() {
  Rig r(TwoHouseholds{LARGE});
  r.answer_ms = 50;
  r.boot();
  CHECK(r.net.subscriptions() == LARGE_SUBS);
  const int64_t pause = 1139 * 1000 - LARGE_SUBS * 50;  // the first one is that much older than the last one
  int64_t due = g_now + pause;
  for (int round = 1; round <= 4; round++) {
    r.net.take_calls();
    g_now = due;
    const int reads = r.count(r.uuids[0], "GetTransportInfo");
    const int steps = r.renew(LARGE_SUBS);
    CHECK(r.count(r.uuids[0], "GetTransportInfo") == reads + 1);
    printf("  round %d: %d steps, %lld ms\n", round, steps, static_cast<long long>(g_now - due));
    CHECK(steps < 200);
    CHECK(r.ctl.subscription_count() == LARGE_SUBS && r.net.subscriptions() == LARGE_SUBS);
    due = g_now + pause;
  }
  CHECK(!r.logged("Lost the") && r.count(r.uuids[0], "SUBSCRIBE") + r.count(r.uuids[1], "SUBSCRIBE") <= 9);
}

// A slow speaker: a step does not wait for four of its replies.
void test_renewal_slow() {
  Rig r;
  r.boot();
  r.to_renewals();
  r.answer_ms = 150;
  r.step();
  CHECK(r.net.take_calls() == std::vector<std::string>(2, "RENEW"));
  r.answer_ms = 3000;
  r.step();
  CHECK(r.net.take_calls() == std::vector<std::string>(1, "RENEW"));
}

// Speakers that do not answer: 4 s each, and the others stay in time.
void test_renewal_silent() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  r.answer_ms = 50;
  r.silence_ms = 4000;
  std::set<std::string> gone;
  for (size_t i = 5; i < 2 * LARGE; i += 6) {
    gone.insert(r.net.get(r.uuids[i]).ip);
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
  }
  CHECK(gone.size() == 10);
  r.asked.clear();
  const size_t left = LARGE_SUBS - 3 * gone.size();
  const int64_t t0 = g_now;
  int64_t longest = 0;
  size_t renewed = 0;
  std::map<std::string, int> asked;
  bool check_due = false;
  for (int i = 0; i < 200 && renewed < left; i++) {
    if (!check_due && r.asked.count(r.net.get(r.uuids[59]).ip)) {  // the last silent one
      check_due = true;
      r.advance(6000);  // the check that subscribes again is due 5 s after a silence
    }
    const int64_t t = g_now;
    r.step();
    for (const auto &c : r.net.take_calls())
      renewed += c == "RENEW";
    if (renewed < left) {  // the poll of the lost ones comes after the last renewal
      longest = std::max<int64_t>(longest, g_now - t);
      asked = r.asked;
    }
  }
  printf("  %lld ms, the longest step %lld ms\n", static_cast<long long>(g_now - t0), static_cast<long long>(longest));
  CHECK(renewed == left && r.ctl.subscription_count() == left);
  CHECK(check_due && longest < 4200);  // one of them in a step
  for (const auto &ip : gone)
    CHECK(asked[ip] == 1);
  size_t lost = 0;
  for (const auto &l : r.log)
    lost += l.find("Lost the") != std::string::npos;
  CHECK(lost == 3 * gone.size());
}

// The full read is due in the middle of the renewals, and three speakers do
// not answer: it waits, so that the others stay in time.
void test_renewal_before_read() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  r.answer_ms = 50;
  r.silence_ms = 4000;
  for (int i : {5, 25, 45})
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
  ControllerTest::config(r.ctl).discovery_interval_ms = 5000;
  const int reads = r.count(r.uuids[0], "GetTransportInfo");
  const int64_t t0 = g_now;
  CHECK(r.renew(LARGE_SUBS - 9) < 200);
  CHECK(g_now - t0 > 5000 && r.count(r.uuids[0], "GetTransportInfo") == reads);
  CHECK(r.ctl.subscription_count() == LARGE_SUBS - 9);
  CHECK(std::count_if(r.log.begin(), r.log.end(),
                      [](const std::string &l) { return l.find("Lost the") != std::string::npos; }) == 9);
  r.step();
  CHECK(r.count(r.uuids[0], "GetTransportInfo") == reads + 1);
}

// An offline room gets no renewal, and its subscriptions are gone here.
void test_renewal_offline() {
  Rig r;
  r.boot();
  const size_t before = r.ctl.subscription_count();
  r.to_renewals();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.asked.clear();
  r.renew(static_cast<int>(before) - 3);
  CHECK(r.asked["10.0.0.3"] == 0 && r.ctl.subscription_count() == before - 3 && !r.group(D).subscribed);
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.step();
  CHECK(r.ctl.subscription_count() == before && r.group(D).subscribed);
}

// One speaker refuses its renewals: only its own subscriptions are lost.
void test_renewal_refused() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  const std::string gone = r.uuids[40];
  r.net.with(gone, [](fake::Speaker &s) { s.refuse_renew = true; });
  r.renew(LARGE_SUBS);
  CHECK(r.ctl.subscription_count() == LARGE_SUBS - 3 && r.net.subscriptions() == LARGE_SUBS - 3);
  for (const auto &g : r.ctl.snapshot().groups)
    CHECK(g.subscribed == (g.coordinator != gone));
  r.advance(60000);
  r.step();
  CHECK(r.net.subscriptions() == LARGE_SUBS && r.group(gone).subscribed);
}

// Nothing goes out while the controller holds, and the rest is renewed after it.
void test_renewal_hold() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  g_started = real_ms();
  clock_for_test = running_clock;
  std::atomic<bool> run{true};
  std::atomic<int> requests{0};
  r.on_request = [&] { requests++; };
  std::thread worker([&] {
    while (run)
      r.ctl.step();
  });
  const int64_t end = real_ms() + 20000;
  while (requests < 10 && real_ms() < end)
    std::this_thread::yield();
  CHECK(r.ctl.hold(true));
  const int held = requests;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(requests == held && held < LARGE_SUBS);
  r.ctl.hold(false);
  while (requests < LARGE_SUBS && real_ms() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  run = false;
  worker.join();
  r.on_request = nullptr;
  CHECK(requests == LARGE_SUBS);
  CHECK(r.ctl.subscription_count() == LARGE_SUBS && !r.logged("Lost the"));
}

// Some are renewed and some are not: stop() ends them all.
void test_renewal_stop() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.to_renewals();
  r.step();
  r.step();
  CHECK(r.net.take_calls().size() == 8);
  r.ctl.stop();
  CHECK(r.ctl.subscription_count() == 0 && r.net.subscriptions() == 0);
  CHECK(r.net.take_calls() == std::vector<std::string>(LARGE_SUBS, "UNSUBSCRIBE"));
}

// The speaker decides how long a subscription lasts, again at each renewal. An answer that is no
// number means the time that was asked for.
void test_renewal_granted_time() {
  Rig r;
  r.net.options.clock = test_clock;
  r.net.with(D, [](fake::Speaker &s) { s.grant = "Second-100"; });
  r.net.with(L, [](fake::Speaker &s) { s.grant = "infinite"; });
  r.boot();
  const auto renewals = [&](const std::string &uuid) { return r.count(uuid, "RENEW"); };
  r.advance(79000);
  r.step();
  CHECK(renewals(D) == 0);
  r.net.with(D, [](fake::Speaker &s) { s.grant = "Second-50"; });
  r.advance(1000);  // 80 % of 100 s
  r.step();
  CHECK(renewals(D) == 3 && renewals(L) == 0);
  r.advance(39000);
  r.step();
  CHECK(renewals(D) == 3);
  r.advance(1000);
  r.step();
  CHECK(renewals(D) == 6);
  // 120 s are over. Den is renewed on the way to the 1140 s of the others.
  for (int t = 160; t < 1140; t += 40) {
    r.advance(40000);
    r.step();
  }
  CHECK(renewals(L) == 0);
  r.advance(20000);  // 1140 s
  for (int i = 0; i < 8; i++)
    r.step();
  CHECK(renewals(L) == 3 && r.net.subscriptions() == r.ctl.subscription_count() && !r.logged("Lost the"));
}

// Den grants one second, and each reply takes 600 ms. The other work still
// gets its turn: the full read, and the 60 s check that brings Office back.
void test_renewal_short_time() {
  for (bool ends : {false, true}) {  // whether Den ends its subscriptions after that second
    Rig r;
    if (ends)
      r.net.options.clock = test_clock;
    r.net.with(D, [](fake::Speaker &s) { s.grant = "Second-1"; });
    for (const auto &u : {K, B, L})
      r.net.with(u, [](fake::Speaker &s) { s.grant = "Second-300"; });  // due once in this test
    r.net.with(O, [](fake::Speaker &s) { s.refuse_subscribe = true; });
    r.boot();
    CHECK(!r.group(O).subscribed);
    r.net.with(O, [](fake::Speaker &s) { s.refuse_subscribe = false; });
    r.answer_ms = 600;
    const int reads = r.count(K, "GetTransportInfo"), renewals = r.count(D, "RENEW");
    r.net.take_calls();
    for (const int64_t end = g_now + 360000; g_now < end;) {
      r.step();
      const auto calls = r.net.take_calls();
      if (std::find(calls.begin(), calls.end(), "RENEW") == calls.end())
        r.advance(10000);  // not while renewals are left: each of them has moved the clock
    }
    printf("  %d full reads, %d renewals\n", r.count(K, "GetTransportInfo") - reads, r.count(D, "RENEW") - renewals);
    CHECK(r.count(K, "GetTransportInfo") == reads + 1);
    CHECK(r.count(D, "RENEW") > renewals && r.count(K, "RENEW") >= 3 && r.count(L, "RENEW") >= 3);
    CHECK(r.group(K).subscribed && r.group(L).subscribed && r.group(O).subscribed);
    CHECK(!r.logged("on 10.0.0.1;") && !r.logged("on 10.0.0.2;") && !r.logged("on 10.0.0.5;"));
    CHECK(ends || (!r.logged("on 10.0.0.3;") && r.group(D).subscribed));
  }
}

void test_lost_subscription() {
  Rig r;
  r.boot();
  const size_t all = r.ctl.subscription_count();
  r.to_renewals();
  r.net.with(K, [](fake::Speaker &s) { s.refuse_renew = s.refuse_subscribe = true; });
  r.renew(static_cast<int>(all));
  CHECK(r.logged("Lost the AVTransport subscription on 10.0.0.1") && !r.group(K).subscribed);
  CHECK(r.group(D).subscribed);
  r.settle();
  r.net.with(K, [](fake::Speaker &s) { s.track = 1; });
  r.advance(7000);  // the last poll was 2 s before the renewals
  r.step();
  CHECK(r.group(K).title == "First");
  r.advance(1000);
  r.step();
  CHECK(r.group(K).title == "Second & last");  // the 10 s poll
  r.net.with(K, [](fake::Speaker &s) { s.refuse_renew = s.refuse_subscribe = false; });
  r.advance(60000);
  r.step();
  CHECK(r.group(K).subscribed);
  r.net.play_track(K, 0);
  CHECK(r.until([](const State &s) { return s.group(K)->title == "First"; }));
}

void test_unreadable_event() {
  Rig r;
  r.boot();
  int fd = fake::connect_local(r.ctl.event_port());
  CHECK(fd >= 0);
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: " + r.net.sid_of(K) + "\r\nContent-Length: 500\r\n\r\ncut");
  ::close(fd);
  CHECK(r.until([&](const State &) { return r.logged("Could not read an event"); }));
  r.net.with(D, [](fake::Speaker &s) { s.uri = RADIO; });
  r.advance(4000);
  r.step();
  CHECK(r.group(D).source != Source::STREAM);
  r.advance(1000);
  r.step();
  CHECK(r.group(D).source == Source::STREAM);
}

void test_unknown_event() {
  Rig r;
  r.boot();
  for (const char *method : {"NOTIFY", "GET"}) {
    int fd = fake::connect_local(r.ctl.event_port());
    fake::send_text(fd, std::string(method) + " /notify/1 HTTP/1.1\r\nSID: uuid:other\r\nContent-Length: 0\r\n\r\n");
    std::string reply;
    std::thread reader([&] { reply = fake::read_all(fd); });
    r.step();
    reader.join();
    ::close(fd);
    CHECK(reply.find(method[0] == 'N' ? " 412 " : " 405 ") != std::string::npos);
  }
}

// The same from a sender with no subscription: no new read of the state.
void test_unreadable_unknown_event() {
  Rig r;
  r.boot();
  int fd = fake::connect_local(r.ctl.event_port());
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: uuid:other\r\nContent-Length: 500\r\n\r\ncut");
  ::shutdown(fd, SHUT_WR);
  r.step();
  CHECK(fake::read_all(fd).empty());  // the step read it
  ::close(fd);
  const int reads = r.count(D, "GetPositionInfo");
  r.advance(6000);
  r.step();
  CHECK(!r.logged("Could not read an event") && r.count(D, "GetPositionInfo") == reads);
}

// A speaker is known by its address, with no SID: only while it has a subscription.
void test_event_from_address() {
  Rig r;
  r.net.with(K, [](fake::Speaker &s) { s.mute_events = true; });  // only the events from here
  set_http_route_for_test([&](std::string &host, uint16_t &port) {
    host = "127.0.0.1";
    port = r.net.port_of("10.0.0.1");
    return true;
  });
  GenaClient gena;
  CHECK(gena.start(0));
  gena.set_callback_host("127.0.0.1");
  auto cut = [&] {
    int fd = fake::connect_local(gena.port());
    fake::send_text(fd, "NOTIFY / HT");
    ::shutdown(fd, SHUT_WR);
    gena.poll(1000, nullptr);
    ::close(fd);
    return gena.failed_events();
  };
  CHECK(gena.subscribe("10.0.0.1", Service::RENDERING_CONTROL) && cut() == 0);
  CHECK(gena.subscribe("127.0.0.1", Service::AV_TRANSPORT) && cut() == 1);
  CHECK(gena.unsubscribe("127.0.0.1", Service::AV_TRANSPORT) && cut() == 1);
}

// A sender that connects again and again with messages that are slow or not
// complete. A command and the event of a speaker wait for no more than a few
// short steps.
void test_command_beside_broken_sender() {
  const std::string start = "NOTIFY /notify/1 HTTP/1.1\r\nSID: uuid:other\r\n";
  for (const std::string &message : {start + "Content-Length: 50000\r\n\r\n", start,
                                     start + "Content-Length: 500\r\n\r\ncut",
                                     start + "Content-Length: 70000\r\n\r\nxxx"}) {
    const bool slow = message == start || message.find("50000") != std::string::npos;
    Rig r;
    r.boot();
    const uint16_t port = r.ctl.event_port();
    std::atomic<bool> run{true};
    std::atomic<int> connected{0};
    std::thread sender([&] {
      while (run) {
        int fd = fake::connect_local(port);
        if (fd < 0)
          continue;
        connected++;
        bool open = fake::send_text(fd, message);
        while (slow && open && run) {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
          open = fake::send_text(fd, "x");
        }
        if (!slow) {
          ::shutdown(fd, SHUT_WR);
          fake::read_all(fd, 1000);
        }
        ::close(fd);
      }
    });
    while (connected == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    // The command comes when the step has begun: it waits for the next one.
    std::thread person([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      r.ctl.pause(K);
    });
    r.net.play_track(K, 1);
    int steps = 0;
    int64_t longest = 0;
    auto done = [&] { return r.net.get(K).count("Pause") == 1 && r.group(K).title == "Second & last"; };
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end && !done()) {
      const auto t0 = std::chrono::steady_clock::now();
      r.step();
      steps++;
      longest = std::max<int64_t>(longest, std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now() - t0).count());
    }
    CHECK(done() && longest < 1500);
    if (slow)  // the others take no time, so many steps can end before the command comes
      CHECK(steps <= 3);
    CHECK(!r.logged("Could not read an event"));
    run = false;
    person.join();
    r.ctl.stop();
    sender.join();
  }
}

// ---- Offline ----

// No byebye: the room does not answer, and does not answer again.
void test_offline_by_silence() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  // All rooms are due at the same moment, one for each step, so the steps are
  // short here. A real step is 200 ms or less when nothing blocks.
  r.advance(28000);
  int ms = 28000;
  for (; r.room(D).online && ms < 60000; ms += 500) {
    r.advance(500);
    r.step();
  }
  printf("  offline after %.1f s\n", ms / 1000.0);
  CHECK(!r.room(D).online && ms <= 40000);
  CHECK(!r.room(D).volume_available && r.changed(Change::TOPOLOGY, "") && r.logged("Den does not answer; offline"));
  CHECK(r.room(K).online && r.room(B).online && r.room(L).online && r.room(O).online);
  State s = r.ctl.snapshot();
  CHECK(s.eligibility(D, K).listed && s.eligibility(D, K).reason == JoinReason::OFFLINE);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  int t = r.wait(90, [](const State &s) { return s.room(D)->online; }, 5);
  printf("  online after %d s\n", t);
  CHECK(t > 0 && t <= 65);
}

// With no request that could fail, 270 s with no activity is the limit.
void test_offline_last_limit() {
  Rig r;
  ControllerTest::config(r.ctl).probe_after_ms = 100000000;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  for (int t = 30; t <= 240; t += 30) {
    r.advance(30000);
    r.step();
  }
  CHECK(r.room(D).online);
  for (const char *ip : {"10.0.0.1", "10.0.0.2", "10.0.0.5", "10.0.0.7"}) {
    SsdpNotify n;
    n.ip = ip;
    n.alive = true;
    ControllerTest::ssdp(r.ctl, n);
  }
  r.changes.clear();
  r.advance(30000);
  r.step();
  CHECK(!r.room(D).online && r.changed(Change::TOPOLOGY, "") && r.logged("no activity for 270 s"));
  CHECK(r.room(K).online && r.room(B).online && r.room(L).online && r.room(O).online);
}

void test_one_failure() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  auto one = [&](const State &) { return r.asked["10.0.0.3"] == 1; };
  r.asked.clear();
  CHECK(r.wait(40, one) > 0);
  // The screen shows no change.
  CHECK(r.room(D).online && r.room(D).volume_available && r.room(D).volume == 20);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  r.asked.clear();
  int t = r.wait(10, [&](const State &) { return r.asked["10.0.0.3"] > 0; });
  CHECK(t > 0 && t <= 6);
  // The count starts again: one more failure, much later, is the first one.
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  CHECK(r.wait(40, one) > 0);
  CHECK(r.room(D).online && !r.logged("offline"));
}

// Failures of one moment are one silence: a retry of the same command, or a
// short gap in the WiFi. No network on this side says nothing about a room.
void test_failures_together() {
  Rig r;
  r.boot();
  for (int i = 0; i < 5; i++)
    ControllerTest::http(r.ctl, "10.0.0.3", HttpOutcome::NO_ANSWER);
  r.advance(4900);
  ControllerTest::http(r.ctl, "10.0.0.3", HttpOutcome::NO_ANSWER);
  CHECK(r.room(D).online);
  r.advance(100);
  ControllerTest::http(r.ctl, "10.0.0.3", HttpOutcome::NOT_SENT);
  CHECK(r.room(D).online);
  ControllerTest::http(r.ctl, "10.0.0.3", HttpOutcome::NO_ANSWER);
  CHECK(!r.room(D).online && r.room(K).online);
}

// A failed command counts too, so the room is offline sooner.
void test_offline_after_command() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.ctl.play(D);
  r.step();
  CHECK(!r.failure(D).empty() && r.room(D).online);
  int t = r.wait(20, [](const State &s) { return !s.room(D)->online; }, 1);
  CHECK(t > 0 && t <= 6);
}

// A UPnP error is an answer.
void test_errors_stay_online() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::UPNP; });
  int asked = r.count(D, "GetVolume");
  CHECK(r.wait(290, [](const State &s) { return !s.room(D)->online; }, 10) == -1);
  CHECK(r.count(D, "GetVolume") > asked + 1);
}

// The full read asks a speaker that hangs once, not 9 times (36 s).
void test_full_read_hanging() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::HANG; });
  size_t calls = r.net.get(D).calls.size();
  int reads = r.count(D, "GetTransportInfo");
  r.advance(300000);
  r.ctl.pause(K);
  int64_t t0 = real_ms();
  r.step();
  int64_t ms = real_ms() - t0;
  printf("  the step took %lld ms\n", static_cast<long long>(ms));
  CHECK(ms < 10000);  // the read, and at most one probe
  CHECK(r.count(D, "GetTransportInfo") == reads + 1 && r.count(D, "GetPositionInfo") == reads);
  CHECK(r.net.get(D).calls.size() <= calls + 2);
  CHECK(r.count(K, "Pause") == 1);
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// Two rooms hang: no step waits for both.
void test_two_dead_rooms() {
  Rig r;
  r.boot();
  for (const auto &u : {D, L})
    r.net.with(u, [](fake::Speaker &s) { s.fault = fake::Fault::HANG; });
  r.asked.clear();
  r.advance(120000);
  int64_t longest = 0;
  for (int i = 1; i <= 6; i++) {
    r.ctl.set_room_volume(K, i);
    int64_t t0 = real_ms();
    r.step();
    longest = std::max(longest, real_ms() - t0);
    CHECK(r.count(K, "SetVolume") == i);
  }
  printf("  the longest step took %lld ms\n", static_cast<long long>(longest));
  CHECK(r.asked["10.0.0.3"] > 0 && r.asked["10.0.0.5"] > 0);
  CHECK(longest < 6000);
  for (const auto &u : {D, L})
    r.net.with(u, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// The renewals, the 60 s check and the 10 s poll call a dead speaker once
// each, and not at all when its room is offline.
void test_dead_subscriptions() {
  Rig r;
  r.boot();
  const int others = static_cast<int>(r.ctl.subscription_count()) - 3;
  r.to_renewals();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  r.renew(others);
  CHECK(r.asked["10.0.0.3"] == 1);
  CHECK(!r.group(D).subscribed && r.group(K).subscribed);
  CHECK(r.wait(20, [](const State &s) { return !s.room(D)->online; }) > 0);
  printf("  %d requests until it was offline\n", r.asked["10.0.0.3"]);
  CHECK(r.asked["10.0.0.3"] <= 5);
  r.asked.clear();
  r.wait(120, [](const State &) { return false; }, 10);
  printf("  %d requests in 2 minutes offline\n", r.asked["10.0.0.3"]);
  CHECK(r.asked["10.0.0.3"] >= 1 && r.asked["10.0.0.3"] <= 2);  // only the probes
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  CHECK(r.wait(90, [](const State &s) { return s.room(D)->online && s.group(D)->subscribed; }, 5) > 0);
}

// Den joins another group and dies: it gets one UNSUBSCRIBE, not two.
void test_dead_leaves_group() {
  Rig r;
  r.boot();
  size_t subs = r.ctl.subscription_count();
  r.net.with(D, [](fake::Speaker &s) {
    s.coordinator = K;
    s.dead = true;
  });
  r.asked.clear();
  r.net.send_topology(H1);
  CHECK(r.until([](const State &s) { return s.group(D) == nullptr; }));
  r.settle();
  CHECK(r.asked["10.0.0.3"] == 1 && r.ctl.subscription_count() == subs - 2);
}

// This device had no network for a while, and the worker did not run: the
// rooms are asked before one of them can be offline.
void test_gap_in_steps() {
  Rig r;
  r.boot();
  r.advance(275000);
  r.ctl.no_network();
  for (int i = 0; i < 8; i++)
    r.step();
  for (const auto &room : r.ctl.snapshot().rooms)
    CHECK(room.online);
  CHECK(!r.logged("offline"));
  // One that is gone is still found.
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(60, [](const State &s) { return !s.room(D)->online; }) > 0);
}

// A failure from before the gap and one after it are not two in a row.
void test_gap_forgets_failure() {
  Rig r;
  r.boot();
  ControllerTest::http(r.ctl, "10.0.0.3", HttpOutcome::NO_ANSWER);
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });  // the network is not ready yet
  r.advance(31000);
  r.ctl.no_network();
  r.asked.clear();
  for (int i = 0; i < 6; i++)
    r.step();
  CHECK(r.asked["10.0.0.3"] == 1 && r.room(D).online);
}

// Four rooms are gone: each one gets its turn.
void test_offline_turns() {
  Rig r;
  r.boot();
  const std::vector<std::string> gone = {B, D, L, O};
  for (const auto &u : gone)
    r.net.with(u, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(80, [&](const State &s) {
    return std::none_of(gone.begin(), gone.end(), [&](const std::string &u) { return s.room(u)->online; });
  }) > 0);
  r.asked.clear();
  r.wait(150, [](const State &) { return false; }, 5);
  for (const char *ip : {"10.0.0.2", "10.0.0.3", "10.0.0.5", "10.0.0.7"})
    CHECK(r.asked[ip] >= 1 && r.asked[ip] <= 3);
}

// It says alive 14 s before it answers: the recovery goes on until then.
void test_slow_start() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.net.reboot(D);
  r.leave_and_return(D, "10.0.0.3");
  CHECK(r.wait(14, [](const State &s) { return !s.room(D)->online; }, 1) == -1);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  CHECK(r.wait(20, [](const State &s) { return s.group(D)->subscribed; }, 1) > 0);
  CHECK(r.logged("Den: subscribed and read again") && !r.logged("does not answer"));
}

// Its alive is lost, but the room list shows the restart: no wait of 60 s.
void test_offline_restart_in_list() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(60, [](const State &s) { return !s.room(D)->online; }) > 0);
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  r.net.send_topology(H1);
  CHECK(r.wait(5, [](const State &s) { return s.room(D)->online; }, 1) > 0);
}

// One renewal gets no answer, and the speaker is well again: the events of
// the household come back in seconds.
void test_renewal_lost_once() {
  Rig r;
  r.boot();
  const size_t before = r.ctl.subscription_count();
  r.advance(1139 * 1000);
  r.step();
  r.settle();
  r.net.with(B, [](fake::Speaker &s) { s.dead = true; });  // the household is read from it
  r.advance(2000);
  r.renew(static_cast<int>(before) - 4);
  CHECK(r.ctl.subscription_count() == before - 4 && r.room(B).online);
  r.net.with(B, [](fake::Speaker &s) { s.dead = false; });
  CHECK(r.wait(8, [&](const State &) { return r.ctl.subscription_count() == before; }, 1) > 0);
}

// It says alive and never answers.
void test_false_alive() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.leave_and_return(D, "10.0.0.3");
  CHECK(r.room(D).online);
  int t = r.wait(120, [](const State &s) { return !s.room(D)->online; });
  printf("  offline after %d s\n", t);
  CHECK(t > 0 && !r.room(D).volume_available);
}

// No RAM for one renewal: the other subscriptions on that speaker stay.
void test_renewal_not_sent() {
  Rig r;
  r.boot();
  r.settle();
  size_t before = r.ctl.subscription_count();
  r.to_renewals();
  CHECK(r.ctl.subscription_count() == before);
  r.not_sent = "10.0.0.3";
  r.asked.clear();
  r.renew(static_cast<int>(before) - 3);
  CHECK(r.asked["10.0.0.3"] >= 3);  // each one is tried
  CHECK(r.room(D).online && !r.logged("does not answer"));
}

// GetTransportSettings times out: the source and the title are still shown.
void test_group_read_in_part() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.uri = RADIO;
    s.state = "PLAYING";
    s.fault = fake::Fault::HANG;
    s.fault_action = "GetTransportSettings";
  });
  r.advance(300000);
  r.step();
  CHECK(r.group(D).source == Source::STREAM && r.group(D).play_state == PlayState::PLAYING);
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// GetOutputFixed is asked again after a lost request, and gets lost again:
// what is known about the room does not change.
void test_fixed_volume_stays() {
  Rig r;
  r.boot();
  CHECK(r.room(L).fixed_volume);
  ControllerTest::ask_fixed_again(r.ctl, L);
  r.net.with(L, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "GetOutputFixed";
  });
  const int asked = r.count(L, "GetOutputFixed");
  CHECK(r.wait(40, [&](const State &) { return r.count(L, "GetOutputFixed") > asked; }) > 0);
  CHECK(r.room(L).fixed_volume);
  r.net.with(L, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// The first read of a room with fixed volume gets no answer, and no event says it.
void test_fixed_volume_later() {
  Rig r;
  r.net.with(L, [](fake::Speaker &s) {
    s.refuse_subscribe = true;
    s.fault = fake::Fault::HANG;
    s.fault_action = "GetVolume";
  });
  r.step();
  CHECK(!r.room(L).fixed_volume);
  r.net.with(L, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  CHECK(r.wait(20, [](const State &s) { return s.room(L)->fixed_volume && s.room(L)->volume_available; }) > 0);
}

// An access point starts again: the rooms on it return together, without the
// wait that is for rooms that are still gone.
void test_many_return() {
  Rig r;
  r.boot();
  const std::vector<std::string> gone = {B, D, L, O};
  for (const auto &u : gone)
    r.net.with(u, [](fake::Speaker &s) { s.dead = true; });
  auto count = [&](const State &s) {
    return std::count_if(gone.begin(), gone.end(), [&](const std::string &u) { return s.room(u)->online; });
  };
  CHECK(r.wait(80, [&](const State &s) { return count(s) == 0; }) > 0);
  for (const auto &u : gone)
    r.net.with(u, [](fake::Speaker &s) { s.dead = false; });
  int t = r.wait(150, [&](const State &s) { return count(s) == 4; });
  printf("  all online after %d s\n", t);
  CHECK(t > 0 && t <= 80);
}

// Back with other state, and with no byebye, alive or topology event.
void test_return_after_silence() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(60, [](const State &s) { return !s.room(D)->online; }) > 0);
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) {
    s.dead = false;
    s.volume = 33;
    s.queue = {{"New", "Ann", "LP", "x-sonos-http:9"}, {"Newer", "Ann", "LP", "x-sonos-http:8"}};
    s.uri = "x-rincon-queue:" + D + "#0";
    s.state = "PLAYING";
  });
  CHECK(r.wait(90, [](const State &s) { return s.room(D)->online; }, 5) > 0);
  CHECK(r.until([&](const State &) { return r.logged("Den: subscribed and read again"); }));
  CHECK(r.room(D).volume_available && r.room(D).volume == 33);
  CHECK(r.group(D).play_state == PlayState::PLAYING && r.group(D).title == "New" && r.group(D).subscribed);
  r.settle();
  r.net.play_track(D, 1);
  r.settle();
  CHECK(r.group(D).title == "Newer");
}

// What the checks cost when all is well: 2 calls for each room in 30 s.
void test_quiet_requests() {
  Rig r;
  r.boot();
  const std::vector<std::string> rooms = {K, B, D, L, O};
  size_t before = 0, after = 0;
  for (const auto &u : rooms)
    before += r.net.get(u).calls.size();
  r.wait(120, [](const State &) { return false; }, 5);
  for (const auto &u : rooms) {
    after += r.net.get(u).calls.size();
    CHECK(r.room(u).online);
  }
  printf("  %u requests in 2 minutes\n", (unsigned) (after - before));
  CHECK(after - before >= rooms.size() * 2 && after - before <= rooms.size() * 2 * 4);
}

// A room that returns shows its volume at once.
void test_volume_after_return() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  for (int t = 30; t <= 270; t += 30) {
    r.advance(30000);
    r.step();
  }
  CHECK(!r.room(D).online && !r.room(D).volume_available);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  r.advance(30000);
  r.step();
  CHECK(r.room(D).online && r.room(D).volume_available);
}

void test_byebye() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  CHECK(!r.room(D).online && r.room(K).online);
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  CHECK(r.room(D).online);
}

// Messages from devices that are not a room leave nothing behind.
void test_unknown_players() {
  Rig r;
  r.boot();
  const size_t seen = ControllerTest::last_seen(r.ctl), known = ControllerTest::known_players(r.ctl);
  SsdpNotify n;
  n.alive = false;
  for (int i = 0; i < 50; i++) {
    n.uuid = "RINCON_X" + std::to_string(i);
    ControllerTest::ssdp(r.ctl, n);
  }
  CHECK(ControllerTest::last_seen(r.ctl) == seen);
  n.uuid = D;  // a room
  ControllerTest::ssdp(r.ctl, n);
  CHECK(ControllerTest::last_seen(r.ctl, D) == 0 && !r.room(D).online);

  // New fake players in each discovery: only those of the last one stay.
  int run = 0;
  r.ctl.set_discover_for_test([&] {
    std::vector<DiscoveredPlayer> out{{"10.0.0.1", K, ""}};
    for (int i = 0; i < 10; i++)
      out.push_back({"10.9.9.9", "RINCON_X" + std::to_string(run) + "_" + std::to_string(i), H1});
    run++;
    return out;
  });
  for (int i = 0; i < 5; i++)
    ControllerTest::discover(r.ctl);
  CHECK(run == 5 && ControllerTest::known_players(r.ctl) <= known + 10);
  // The Office did not answer these, but it is still a room.
  CHECK(r.ctl.snapshot().rooms.size() == 5 && ControllerTest::household_of(r.ctl, O) == H2);
}

// The same for players that are found and do not answer.
void test_unknown_silent_players() {
  Rig r;
  r.boot();
  const size_t kept = ControllerTest::kept(r.ctl);
  SsdpNotify n;
  n.alive = false;
  for (int i = 0; i < 50; i++) {
    n.uuid = "RINCON_X" + std::to_string(i);
    ControllerTest::ssdp(r.ctl, n);
  }
  CHECK(ControllerTest::kept(r.ctl) == kept);
  int next = 0;
  r.ctl.set_discover_for_test([&] {
    std::vector<DiscoveredPlayer> out{{"10.0.0.1", K, ""}};
    for (int i = 0; i < 10; i++, next++)
      out.push_back({"10.9.9." + std::to_string(next), "RINCON_X" + std::to_string(next), ""});
    return out;
  });
  r.advance(300000);
  r.step();
  CHECK(r.asked["10.9.9.0"] == 1);
  for (int i = 0; i < 4; i++) {
    r.advance(300000);
    CHECK(r.until([&](const State &) { return next == 10 * (i + 2); }));  // the renewals come first
  }
  CHECK(next == 50 && ControllerTest::kept(r.ctl) <= kept + 10);
}

// A speaker that restarts says byebye and alive, and forgets who subscribed.
void test_events_after_restart() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.net.reboot(D);
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.net.with(D, [](fake::Speaker &s) {
    s.uri = RADIO;
    s.state = "PLAYING";
  });
  int waited = 0;
  for (; r.group(D).play_state != PlayState::PLAYING && waited < 1500; waited += 10) {
    r.advance(10000);
    r.step();
  }
  if (waited > 60)
    printf("  seen after %d s\n", waited);
  CHECK(waited <= 60);  // without waiting for the full read every 5 minutes
}

// The restart shows only as a new BootSeq in the topology.
void test_restart_without_byebye() {
  Rig r;
  r.boot();
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) {
    s.uri = RADIO;
    s.state = "PLAYING";
  });
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.room(D).online && r.group(D).play_state == PlayState::PLAYING);
  CHECK(r.count(D, "SUBSCRIBE") == 6);  // 3 at the start, 3 after the restart
  // Its events arrive again.
  r.net.with(D, [](fake::Speaker &s) {
    s.queue = {{"New", "Ann", "LP", "x-sonos-http:9"}};
    s.uri = "x-rincon-queue:" + D + "#0";
  });
  r.net.play_track(D, 0);
  r.settle();
  CHECK(r.group(D).title == "New");
  // The same BootSeq again: nothing to do.
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.count(D, "SUBSCRIBE") == 6);
}

// A speaker can say alive before it takes subscriptions.
void test_restart_retries() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = true; });
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") == 4);  // stops at the first failure
  r.advance(1900);
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") == 4);
  r.advance(100);
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") == 5);
  CHECK(!r.group(D).subscribed);  // polled until then
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = false; });
  r.advance(4000);
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") == 8 && r.group(D).subscribed);
}

// After the last try the 60 s check goes on.
void test_restart_gives_up() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = true; });
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.step();
  for (int ms : {2000, 4000, 8000, 16000, 30000}) {
    CHECK(!r.logged("does not answer after its return"));
    r.advance(ms);
    r.step();
  }
  CHECK(r.logged("does not answer after its return"));
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = false; });
  r.advance(60000);
  r.step();
  CHECK(r.group(D).subscribed);
}

// A speaker that left and came back without a restart still knows the old
// subscriptions: they must not stay, or each event comes twice.
void test_return_without_restart() {
  Rig r;
  r.boot();
  size_t before = r.net.subscriptions();
  r.leave_and_return(D, "10.0.0.3");
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") == 6 && r.count(D, "UNSUBSCRIBE") == 3);
  CHECK(r.net.subscriptions() == before && r.ctl.subscription_count() == before);
}

// Only one UNSUBSCRIBE waits for a speaker that does not answer.
void test_return_hanging() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "UNSUBSCRIBE";
  });
  r.leave_and_return(D, "10.0.0.3");
  r.step();
  CHECK(r.count(D, "UNSUBSCRIBE") == 1 && !r.group(D).subscribed);
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.advance(2000);
  r.step();
  CHECK(r.group(D).subscribed);
}

// Bath takes subscriptions but gives no volume yet, and is no coordinator.
void test_return_volume_retry() {
  Rig r;
  r.boot();
  r.net.with(B, [](fake::Speaker &s) {
    s.mute_events = true;  // the first event would bring the volume
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetVolume";
  });
  r.leave_and_return(B, "10.0.0.2");
  r.step();
  CHECK(!r.room(B).volume_available);
  r.net.with(B, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.advance(2000);
  r.step();
  CHECK(r.room(B).volume_available && r.room(B).volume == 40);
}

// GetVolume keeps failing, but the first event brings the volume: a retry
// must not take it away, and goes on to the group.
void test_return_volume_by_event() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.volume = 40;
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetVolume";
  });
  int reads = r.count(D, "GetTransportInfo");
  r.leave_and_return(D, "10.0.0.3");
  r.step();
  CHECK(r.count(D, "GetTransportInfo") == reads);
  r.settle();
  CHECK(r.room(D).volume_available && r.room(D).volume == 40);
  r.advance(2000);
  r.step();
  CHECK(r.room(D).volume_available && r.room(D).volume == 40);
  CHECK(r.count(D, "GetTransportInfo") == reads + 1);
}

// Commands run between the rooms that return together.
void test_return_one_per_step() {
  Rig r;
  r.boot();
  r.leave_and_return(D, "10.0.0.3");
  r.leave_and_return(L, "10.0.0.5");
  r.step();
  CHECK(r.count(D, "SUBSCRIBE") + r.count(L, "SUBSCRIBE") == 9);  // 6 at the start
  r.ctl.pause(K);
  r.step();
  CHECK(r.count(K, "Pause") == 1);
  CHECK(r.count(D, "SUBSCRIBE") == 6 && r.count(L, "SUBSCRIBE") == 6);
}

void test_repeated_alive() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  size_t before = r.net.get(D).calls.size();
  for (int i = 0; i < 20; i++) {
    ControllerTest::ssdp(r.ctl, n);
    r.step();
  }
  CHECK(r.net.get(D).calls.size() == before);
}

// ---- Failures ----

void test_command_failures() {
  Rig r;
  r.boot();
  r.net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "Pause";
  });
  r.ctl.pause(K);
  r.ctl.play_favorite(D, "FV:2/1");
  CHECK(r.until([](const State &s) { return s.group(D)->play_state == PlayState::PLAYING; }));
  CHECK(r.failure(K).find("UPnP error 501") != std::string::npos);
  CHECK(r.group(K).play_state == PlayState::PLAYING);

  r.changes.clear();
  r.net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::CUT;
    s.fault_action = "Pause";
  });
  r.ctl.pause(K);
  r.step();
  CHECK(r.failure(K).find("cut short") != std::string::npos);

  r.changes.clear();
  r.net.with(K, [](fake::Speaker &s) { s.dead = true; });
  r.ctl.next(K);
  r.ctl.stop_playback(D);
  CHECK(r.until([](const State &s) { return s.group(D)->play_state == PlayState::STOPPED; }));
  CHECK(r.failure(K).find("connect to 10.0.0.1:1400 failed") != std::string::npos);

  r.changes.clear();
  r.ctl.play("RINCON_NONE");
  r.step();
  CHECK(r.failure("RINCON_NONE") == "Play: unknown speaker");
}

void test_hanging_speaker() {
  Rig r;
  r.boot();
  r.net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "Next";
  });
  r.ctl.next(K);
  r.step();  // 4 s
  CHECK(r.failure(K).find("timed out") != std::string::npos);
  r.net.with(K, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.ctl.next(K);
  CHECK(r.until([](const State &s) { return s.group(K)->title == "Second & last"; }));
}

// ---- The calls that the controller does not use ----

void test_typed_calls() {
  Rig r;
  std::string ip = "10.0.0.1", err, text;
  CHECK(set_sleep_timer(ip, "00:30:00") && get_sleep_timer(ip, text) && text == "00:30:00");
  int v = 0;
  CHECK(set_eq(ip, "NightMode", 1) && get_eq(ip, "NightMode", v) && v == 1);
  bool on = false;
  CHECK(set_mute(ip, true) && get_mute(ip, on) && on);
  CHECK(set_group_mute(ip, true) && get_group_mute(ip, on) && on);
  CHECK(seek(ip, "0:01:00") && !next_track("10.0.0.2", &err) && err.find("701") != std::string::npos);
  std::vector<std::string> actions;
  CHECK(get_actions(ip, Service::AV_TRANSPORT, actions) && actions.size() == 2 && actions[0] == "Play");
  CHECK(!get_actions(ip, Service::ALARM_CLOCK, actions, &err) && err == "HTTP 404");
  Alarms alarms;
  CHECK(list_alarms(ip, alarms) && alarms.items.size() == 1 && alarms.items[0].room_uuid == B);
  if (!alarms.items.empty()) {
    alarms.items[0].start_time = "06:15:00";
    CHECK(update_alarm(ip, alarms.items[0]) && list_alarms(ip, alarms) && alarms.items[0].start_time == "06:15:00");
  }
  Favorites favs;
  CHECK(browse_favorites(ip, favs) && favs.items.size() == 7 && favs.total == 7);
  DeviceInfo info;
  CHECK(read_device_info(ip, info) && info.uuid == K && info.sw_gen == 2 && info.model == "Sonos Beam");
  CHECK(!read_device_info("10.0.0.99", info, &err));
}

// ---- Threads ----

void test_threads() {
  Rig r;
  r.boot();
  clock_for_test = nullptr;  // hold() needs a clock that runs
  std::atomic<bool> run{true};
  std::thread worker([&] {
    while (run)
      r.ctl.step();
  });
  std::thread reader([&] {
    while (run) {
      State s = r.ctl.snapshot();
      if (s.rooms.size() != 5)
        CHECK(s.rooms.size() == 5);
      r.ctl.take_changes();
      r.ctl.version();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  for (int i = 0; i < 20; i++) {
    r.ctl.set_room_volume(D, i);
    r.ctl.set_group_volume(K, 20 + i);
    r.net.play_track(K, static_cast<size_t>(i % 2));
    if (i % 5 == 0) {
      CHECK(r.ctl.hold(true));
      int calls = r.count(D, "SetVolume");
      r.ctl.set_room_volume(D, 50 + i);
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      CHECK(r.count(D, "SetVolume") == calls);  // nothing runs while it holds
      r.ctl.hold(false);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (r.room(D).volume != 19 && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(r.room(D).volume == 19);
  run = false;
  worker.join();
  reader.join();
  CHECK(!r.ctl.hold(true, 50));  // no worker: it gives up
}

// set_room_hidden() runs on the UI thread, so it must not read the topology,
// which the worker writes with no lock. Only the race checker sees it:
// make tsan TEST=hide_race.
void test_hide_race() {
  Rig r;
  r.boot();
  std::atomic<bool> run{true};
  std::thread worker([&] {
    while (run)
      r.ctl.step();
  });
  // The two must meet between two locks of the worker, so there are many
  // new layouts, and a hide every few microseconds.
  for (int i = 0; i < 600; i++) {
    r.net.rename(D, i % 2 ? "Den" : "Study");
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
    for (bool hide = true; std::chrono::steady_clock::now() < end; hide = !hide) {
      r.ctl.set_room_hidden(O, hide);
      std::this_thread::sleep_for(std::chrono::microseconds(5));
    }
  }
  run = false;
  worker.join();
}

// ---- RAM ----

// `count` rooms, each one alone or all in one group, as the list of a household.
Topology room_list(int count, bool together, const std::string &prefix = "RINCON_5CAAFD0000") {
  Topology t;
  for (int i = 0; i < count; i++) {
    char end[24];
    snprintf(end, sizeof(end), "%02d01400", i);
    Room r;
    r.uuid = prefix + end;
    r.name = std::string("Room number ") + end;
    r.ip = "10.0.1." + std::to_string(i + 1);
    r.coordinator = together && i > 0 ? t.rooms[0].uuid : r.uuid;
    r.group_id = r.coordinator + ":1234567890";
    if (r.is_coordinator())
      t.groups.push_back({r.group_id, r.uuid, {}});
    t.groups.back().members.push_back(r.uuid);
    t.rooms.push_back(r);
  }
  return t;
}

// A regroup changes the lists that are there; only new rooms take memory, and
// then the exact size and not a multiple of it.
void test_ram_layout() {
  for (int n : {8, 32, 33}) {
    Controller ctl(Rig::config());
    const size_t one = n * sizeof(GroupState), both = one + n * sizeof(RoomState);
    const Used first = ControllerTest::layout(ctl, H1, room_list(n, false));
    CHECK(ctl.snapshot().rooms.size() == static_cast<size_t>(n) && ctl.snapshot().groups.size() == static_cast<size_t>(n));
    CHECK_RAM(first.largest == one);
    CHECK_RAM(first.peak < static_cast<long>(both + n * 512));
    CHECK(ControllerTest::state(ctl).rooms.capacity() == static_cast<size_t>(n));
    // One group, and back.
    const Used together = ControllerTest::layout(ctl, H1, room_list(n, true));
    CHECK(ctl.snapshot().groups.size() == 1 && ctl.snapshot().groups[0].members.size() == static_cast<size_t>(n));
    CHECK_RAM(together.largest < one / 2 && together.peak < static_cast<long>(n) * 200);
    const Used apart = ControllerTest::layout(ctl, H1, room_list(n, false));
    CHECK(ctl.snapshot().groups.size() == static_cast<size_t>(n));
    CHECK_RAM(apart.largest < 256 && apart.peak < static_cast<long>(n) * 512);
    printf("    %2d rooms: new %zu/%ld, together %zu/%ld, apart %zu/%ld bytes (largest block/peak)\n", n, first.largest,
           first.peak, together.largest, together.peak, apart.largest, apart.peak);
  }
}

// What is known about a room and a group stays with it, whatever moves.
void test_layout_keeps_values() {
  Controller ctl(Rig::config());
  ControllerTest::layout(ctl, H1, room_list(6, false));
  State &s = ControllerTest::state(ctl);
  std::map<std::string, int> volume;
  for (auto &r : s.rooms) {
    r.volume = volume[r.uuid] = static_cast<int>(volume.size()) + 10;
    r.fixed_volume = r.volume == 12;
  }
  for (auto &g : s.groups) {
    g.title = "Song of " + g.coordinator;
    g.group_volume = volume[g.coordinator];
  }
  auto kept = [&](size_t rooms, size_t groups) {
    const State now = ctl.snapshot();
    CHECK(now.rooms.size() == rooms && now.groups.size() == groups);
    for (const auto &r : now.rooms)
      if (volume.count(r.uuid))
        CHECK(r.volume == volume[r.uuid] && r.fixed_volume == (r.volume == 12));
      else
        CHECK(r.volume == -1 && !r.fixed_volume);
    for (const auto &g : now.groups)
      if (volume.count(g.coordinator))
        CHECK(g.title == "Song of " + g.coordinator && g.group_volume == volume[g.coordinator]);
      else
        CHECK(g.title.empty() && g.group_volume == -1);
  };
  kept(6, 6);
  // The second room goes, two others get names that turn the order around, and
  // a new one comes.
  Topology t = room_list(7, false);
  const std::string gone = t.rooms[1].uuid, renamed = t.rooms[5].uuid;
  t.rooms.erase(t.rooms.begin() + 1);
  t.groups.erase(t.groups.begin() + 1);
  t.rooms[4].name = "A first";
  t.rooms[0].name = "Z last";
  ControllerTest::layout(ctl, H1, t);
  kept(6, 6);
  const State now = ctl.snapshot();
  CHECK(now.room(gone) == nullptr && now.group(gone) == nullptr);
  CHECK(now.rooms.front().uuid == renamed && now.rooms.front().label == "A first" && now.rooms.back().label == "Z last");
  CHECK(now.groups.front().display_name == "A first" && now.groups.back().display_name == "Z last");
  // Another household changes nothing here.
  ControllerTest::layout(ctl, H2, room_list(3, true, "RINCON_OTHER"));
  kept(9, 7);
}

// A speaker that moves to another household is in both lists for a while.
void test_layout_in_two_households() {
  Controller ctl(Rig::config());
  ControllerTest::layout(ctl, H1, room_list(3, false));
  State &s = ControllerTest::state(ctl);
  const std::string moved = room_list(1, false).rooms[0].uuid;
  for (auto &r : s.rooms)
    r.volume = 33;
  for (auto &g : s.groups)
    g.title = "Song";
  auto check = [&](size_t copies) {
    size_t rooms = 0, groups = 0;
    for (const auto &r : ctl.snapshot().rooms)
      if (r.uuid == moved) {
        rooms++;
        CHECK(r.volume == 33);
      }
    for (const auto &g : ctl.snapshot().groups)
      if (g.coordinator == moved) {
        groups++;
        CHECK(g.title == "Song" && g.members == std::vector<std::string>{moved});
      }
    CHECK(rooms == copies && groups == copies);
  };
  ControllerTest::layout(ctl, H2, room_list(1, false));
  check(2);
  ControllerTest::layout(ctl, H2, room_list(1, false));
  check(2);
  Topology rest = room_list(3, false);
  rest.rooms.erase(rest.rooms.begin());
  rest.groups.erase(rest.groups.begin());
  ControllerTest::layout(ctl, H1, rest);
  check(1);
  CHECK(ctl.snapshot().rooms.size() == 3 && ctl.snapshot().room(moved)->household_id == H2);
}

// The view of one room has the same size in a small and in a large home, with
// the room alone or in a group with all the others.
void test_ram_view() {
  std::vector<Used> used;
  for (int n : {8, 32, 64})
    for (bool together : {false, true}) {
      Controller ctl(Rig::config());
      const Topology t = room_list(n, together);
      ControllerTest::layout(ctl, H1, t);
      RoomView v;
      used.push_back(measure([&] { v = ctl.view(t.rooms[0].uuid); }));
      CHECK(v.found && v.members == (together ? n : 1));
      const Used all = measure([&] { State s = ctl.snapshot(); });
      printf("    %2d rooms%s: view %zu/%ld, snapshot %zu/%ld bytes (largest block/peak)\n", n,
             together ? " in one group" : "", used.back().largest, used.back().peak, all.largest, all.peak);
    }
  // Each one like the small home; "+ 7" or "+ 63" in the name is one letter more.
  for (size_t i = 0; i < used.size(); i++)
    CHECK_RAM(used[i].largest < 100 && used[i].peak < 1000 && used[i].peak <= used[i % 2].peak + 16);
}

void test_view() {
  Rig r;
  r.boot();
  auto same = [&](const std::string &uuid) {
    const RoomView v = r.ctl.view(uuid);
    const State s = r.ctl.snapshot();
    const GroupState *g = s.group_of_room(uuid);
    return v.found && v.room.uuid == uuid && v.room.volume == s.room(uuid)->volume && v.group.coordinator == g->coordinator &&
           v.group.title == g->title && v.group.display_name == g->display_name && v.favorites.size() == s.favorites.size();
  };
  CHECK(same(K) && same(B) && same(O));
  RoomView v = r.ctl.view(B);
  CHECK(v.group.coordinator == K && v.group.title == "First" && v.members == 2 && v.coordinator_online);
  CHECK(v.favorites.begin() == r.ctl.snapshot().favorites.begin());  // the same list, no copy
  r.ctl.set_room_hidden(K, true);
  CHECK(r.ctl.view(B).members == 1);
  SsdpNotify bye;
  bye.uuid = K;
  bye.alive = false;
  ControllerTest::ssdp(r.ctl, bye);
  v = r.ctl.view(B);
  CHECK(!v.coordinator_online && v.room.online);
  // The settings can name a room that is not here (yet).
  v = r.ctl.view("RINCON_NONE");
  CHECK(!v.found && v.room.uuid.empty() && v.group.coordinator.empty() && v.members == 0 && v.favorites.size() == 7);
}

void test_hidden_rooms_at_once() {
  Rig r;
  r.ctl.set_room_hidden(D, true);
  r.boot();
  const uint32_t before = r.ctl.version();
  r.ctl.set_hidden_rooms({K, B});
  CHECK(r.room(K).hidden && r.room(B).hidden && r.group(K).hidden && !r.room(D).hidden && !r.group(D).hidden);
  CHECK(r.ctl.version() == before + 1);
  r.ctl.set_hidden_rooms({K, B});
  CHECK(r.ctl.version() == before + 1);  // nothing new: no change for the UI
  r.ctl.set_hidden_rooms({});
  CHECK(!r.room(K).hidden && !r.group(K).hidden);
}

// All that an event with a new room list takes: the message, its text, the
// parsed list and the new layout. One group of all rooms is the worst case.
void test_ram_regroup() {
  Rig r(32);
  const std::string lead = r.net.alive()[0].first, last = r.net.alive()[31].first;
  for (const auto &p : r.net.alive())
    r.net.with(p.first, [&](fake::Speaker &s) { s.coordinator = lead; });
  r.boot();
  CHECK(r.group(lead).members.size() == 32);
  r.net.leave(last);
  Used u{};
  CHECK(r.until([&](const State &s) {
    if (s.group(last) != nullptr)
      return true;
    const Used step = measure([&] { r.step(); });
    u.largest = std::max(u.largest, step.largest);
    u.peak = std::max(u.peak, step.peak);
    return false;
  }));
  CHECK(r.group(lead).members.size() == 31);
  printf("    32 rooms: %zu/%ld bytes (largest block/peak)\n", u.largest, u.peak);
  // The message is 16 KB after the filter, and is read in steps of 4 KB.
  CHECK_RAM(u.largest < 20000 && u.peak < 38000);
}

// While one of these exists, the RAM is short for every step that needs
// `from` bytes or more in one block.
std::atomic<bool> g_short{false};
std::atomic<size_t> g_short_from{0}, g_block{0}, g_total{0};
struct ShortOfMemory {
  explicit ShortOfMemory(size_t from = 0) {
    g_short_from = from;
    g_short = true;
    memory_for_test = [](size_t block, size_t total) {
      g_block = block;
      g_total = total;
      return !g_short || block < g_short_from;
    };
  }
  ~ShortOfMemory() { memory_for_test = nullptr; }
  void over() { g_short = false; }
};

// What the check asks for is what the layout takes.
void test_layout_fits() {
  const long texts = 256;
  const size_t room = sizeof(RoomState), group = sizeof(GroupState);
  Controller ctl(Rig::config());
  ShortOfMemory ram;
  CHECK(!ControllerTest::fits(ctl, H1, room_list(8, false)));
  CHECK(g_block == 8 * group && g_total == 8 * (room + group + 2 * texts));
  const Used used = ControllerTest::layout(ctl, H1, room_list(8, false));
  CHECK_RAM(used.largest <= g_block && used.peak <= static_cast<long>(g_total));
  // One group: nothing grows, but some RAM must be free.
  CHECK(!ControllerTest::fits(ctl, H1, room_list(8, true)) && g_block == 0 && g_total == 0);
  // The groups come back into the block that is there.
  ControllerTest::layout(ctl, H1, room_list(8, true));
  CHECK(!ControllerTest::fits(ctl, H1, room_list(8, false)) && g_block == 0 && g_total == 7 * texts);
  // A second household counts with the first one.
  CHECK(!ControllerTest::fits(ctl, H2, room_list(4, false, "RINCON_OTHER")));
  CHECK(g_block == 12 * room && g_total == 12 * room + 4 * texts + 4 * texts);
  ram.over();
  CHECK(ControllerTest::fits(ctl, H1, room_list(8, false)));
}

// Too little RAM for a new list: the old state and the chosen room stay, and
// commands work. It tries again, less often each time, until there is enough.
void test_short_of_memory() {
  Rig r;
  r.ctl.set_default_room(B);
  r.boot();
  CHECK(!r.ctl.short_of_memory());
  const std::string asked = r.net.alive()[0].first;  // the speaker that gives the list
  const int lists = r.count(asked, "GetZoneGroupState");
  auto tries = [&] { return r.count(asked, "GetZoneGroupState") - lists; };
  auto old_state = [&] {
    const State s = r.ctl.snapshot();
    const RoomView v = r.ctl.view(B);
    return s.rooms.size() == 5 && s.groups.size() == 4 && s.default_room == B && v.found && v.room.volume == 40 &&
           v.members == 2 && v.group.coordinator == K && v.group.display_name == "Kitchen + 1";
  };
  ShortOfMemory ram;
  r.net.leave(K);  // Bath takes the music over
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  r.settle();
  CHECK(old_state() && r.logged("Not enough RAM"));
  CHECK(!r.changed(Change::TOPOLOGY, "") && tries() == 0);
  r.ctl.set_room_volume(D, 33);
  CHECK(r.until([](const State &s) { return s.room(D)->volume == 33; }));
  // After 5, 10 and 20 s more.
  for (int wait_s : {5, 10, 20}) {
    const int before = tries();
    r.advance(wait_s * 1000 - 1);
    r.step();
    CHECK(tries() == before);
    r.advance(1);
    r.step();
    CHECK(tries() == before + 1 && old_state() && r.ctl.short_of_memory());
  }
  ram.over();
  r.advance(39000);
  r.step();
  CHECK(old_state());
  r.advance(1000);
  r.step();
  CHECK(!r.ctl.short_of_memory() && r.changed(Change::TOPOLOGY, "") && r.logged("Enough RAM"));
  // The new group is read and subscribed in the same step.
  CHECK(r.group(B).title == "First" && r.group(B).subscribed && r.group(K).members.size() == 1);
  CHECK(r.ctl.snapshot().default_room == B && r.ctl.view(B).members == 1);
  const int done = tries();
  r.advance(60000);
  r.step();
  CHECK(tries() == done);
}

// The wait does not grow without end, and starts again at 5 s the next time.
void test_short_of_memory_for_long() {
  Rig r;
  r.boot();
  const std::string asked = r.net.alive()[0].first;
  ShortOfMemory ram;
  r.net.rename(D, "Study");
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  for (int wait_s : {5, 10, 20, 40})
    r.wait(wait_s, [](const State &) { return false; }, wait_s);
  for (int i = 0; i < 2; i++) {
    const int before = r.count(asked, "GetZoneGroupState");
    r.advance(59000);
    r.step();
    CHECK(r.count(asked, "GetZoneGroupState") == before);
    r.advance(1000);
    r.step();
    CHECK(r.count(asked, "GetZoneGroupState") == before + 1);
  }
  ram.over();
  r.advance(60000);
  r.step();
  CHECK(r.room(D).label == "Study" && !r.ctl.short_of_memory());
  g_short = true;
  r.net.rename(D, "Den");
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  g_short = false;
  r.advance(5000);
  r.step();
  CHECK(r.room(D).label == "Den" && !r.ctl.short_of_memory());
}

// The list went back to what is shown: nothing to do, and no longer short.
void test_short_of_memory_and_back() {
  Rig r;
  r.boot();
  ShortOfMemory ram;
  r.net.rename(D, "Study");
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  r.net.rename(D, "Den");
  CHECK(r.until([&](const State &) { return !r.ctl.short_of_memory(); }));
  CHECK(r.room(D).label == "Den" && r.ctl.snapshot().rooms.size() == 5);
}

// At the start there is no old state: the rooms come seconds later, and not
// with the next full read after 5 minutes.
void test_short_of_memory_at_start() {
  Rig r;
  ShortOfMemory ram;
  r.step();
  CHECK(r.ctl.snapshot().rooms.empty() && r.ctl.short_of_memory());
  ram.over();
  r.advance(5000);
  r.step();
  r.step();  // one household for each step
  r.settle();
  CHECK(r.ctl.snapshot().rooms.size() == 5 && !r.ctl.short_of_memory());
  CHECK(r.group(K).title == "First" && r.group(K).subscribed && r.group(O).subscribed);
  CHECK(r.room(B).volume == 40 && r.room(L).fixed_volume);
}

// The same when the message with the list does not fit.
void test_short_of_memory_for_message() {
  Rig r(16);
  ShortOfMemory ram(4096);
  r.step();
  CHECK(r.ctl.snapshot().rooms.empty() && r.ctl.short_of_memory() && r.logged("no memory for a body"));
  ram.over();
  r.advance(5000);
  r.step();
  CHECK(r.ctl.snapshot().rooms.size() == 16 && !r.ctl.short_of_memory());
}

// The speaker does not give the list: the next try is after a minute, because
// each one can hold the worker for seconds.
void test_short_of_memory_no_answer() {
  Rig r;
  r.boot();
  const std::string asked = r.net.alive()[0].first;
  ShortOfMemory ram;
  r.net.rename(D, "Study");
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  ram.over();
  r.net.with(asked, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetZoneGroupState";
  });
  const int before = r.count(asked, "GetZoneGroupState");
  r.advance(5000);
  r.step();
  CHECK(r.count(asked, "GetZoneGroupState") == before + 1 && r.ctl.short_of_memory());
  r.net.with(asked, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.advance(59000);
  r.step();
  CHECK(r.room(D).label == "Den");
  r.advance(1000);
  r.step();
  CHECK(r.room(D).label == "Study" && !r.ctl.short_of_memory());
}

// A household that is gone has no list to wait for.
void test_short_of_memory_household_gone() {
  Rig r;
  r.boot();
  ShortOfMemory ram;
  r.net.rename(O, "Studio");
  CHECK(r.until([&](const State &) { return r.ctl.short_of_memory(); }));
  r.net.with(O, [](fake::Speaker &s) { s.dead = true; });
  r.advance(300000);
  r.step();
  r.step();
  CHECK(!r.ctl.short_of_memory());
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.room(O).label == "Office");
}

// Favorites that do not fit: the old ones stay until the next full read.
void test_short_of_memory_favorites() {
  Rig r;
  r.boot();
  std::vector<fake::Favorite> many;
  for (int i = 0; i < 20; i++)
    many.push_back({"FV:2/" + std::to_string(i + 20), "New " + std::to_string(i), "x-sonosapi-stream:n" + std::to_string(i)});
  auto shown = [&](const std::string &room) { return r.ctl.snapshot().favorites_for(room).size(); };
  {
    // Enough for the first 8, and not for 16.
    ShortOfMemory ram(9 * sizeof(Favorite));
    r.net.set_favorites(H1, many);
    CHECK(r.until([&](const State &) { return r.logged("Favorites from"); }));
    r.settle();
    CHECK(shown(K) == 6 && shown(O) == 1 && !r.changed(Change::FAVORITES, H1));
    CHECK(g_block == 16 * sizeof(Favorite));  // it asked before the list grew
  }
  {
    // Enough for each list, but not for both together.
    r.log.clear();
    ShortOfMemory ram(33 * sizeof(Favorite) - 1);
    g_short_from = 21 * sizeof(Favorite);
    r.net.set_favorites(H1, std::vector<fake::Favorite>(many.begin(), many.begin() + 16));
    CHECK(r.until([&](const State &) { return shown(K) == 16; }));
    CHECK(g_block == 17 * sizeof(Favorite) && g_total == 17 * sizeof(Favorite) + 512);
    g_short_from = 17 * sizeof(Favorite);
    r.net.set_favorites(H1, std::vector<fake::Favorite>(many.begin() + 1, many.begin() + 17));
    r.settle();
    r.net.set_favorites(H1, std::vector<fake::Favorite>(many.begin() + 2, many.begin() + 18));
    CHECK(r.until([&](const State &) { return r.logged("Favorites from"); }));
    CHECK(shown(K) == 16 && shown(O) == 1 && r.ctl.snapshot().favorites_for(K)[0]->title == "New 0");
  }
  r.advance(300000);
  r.step();
  CHECK(shown(K) == 16 && r.ctl.snapshot().favorites_for(K)[0]->title == "New 2");
}

// The RAM is short for a moment, and then the read starts over: the second one
// counts, and not what the first one lacked.
void test_short_of_memory_favorites_change_in_read() {
  Rig r;
  auto favs = favorites();
  favs.insert(favs.begin(), {"FV:2/8", "Eight", "x-sonosapi-stream:s8"});
  r.net.change_favorites_in_read(H1, favs);
  static std::atomic<int> refused;
  refused = 0;
  memory_for_test = [](size_t block, size_t) { return block != 8 * sizeof(Favorite) || refused++ > 0; };
  r.boot();
  memory_for_test = nullptr;
  CHECK(refused >= 2);  // once "no", then asked again
  const State s = r.ctl.snapshot();
  const auto f = s.favorites_for(K);
  CHECK(f.size() == 7 && f[0]->id == "FV:2/8");
}

// The message of an event is gone when the controller works on the event.
void test_ram_event_body() {
  Rig r;
  GenaClient client;
  client.set_callback_host("127.0.0.1");
  CHECK(client.start(0) && client.subscribe("10.0.0.3", Service::GROUP_RENDERING_CONTROL));
  std::string sid;
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (sid.empty() && std::chrono::steady_clock::now() < end)
    client.poll(100, [&](GenaEvent &ev) { sid = ev.sid; });
  CHECK(!sid.empty());
  const std::string body = "<propertyset>" + std::string(30000, ' ') +
                           "<property><GroupVolume>40</GroupVolume></property></propertyset>";
  const int fd = fake::connect_local(client.port());
  fake::send_text(fd, "NOTIFY / HTTP/1.1\r\nSID: " + sid + "\r\nContent-Length: " + std::to_string(body.size()) +
                          "\r\n\r\n" + body);
  long in_use = -1;
  bool read = false;
  const Used u = measure([&] {
    client.poll(1000, [&](GenaEvent &ev) {
      in_use = t_heap.now;
      read = ev.kept == body.size() && ev.property("GroupVolume") == "40";
    });
  });
  ::close(fd);
  CHECK(read);
  CHECK_RAM(u.largest >= body.size());
  CHECK_RAM(in_use >= 0 && in_use < 5000);
  client.stop();
}

// The log and "group all" copy no list of rooms or groups.
void test_ram_log_and_group_all() {
  Controller ctl(Rig::config());
  const Topology t = room_list(32, false);
  ControllerTest::layout(ctl, H1, t);
  for (auto &g : ControllerTest::state(ctl).groups)
    g.title = "Song";
  int lines = 0;
  ctl.set_log([&](LogLevel, const char *m) { lines += strstr(m, "Song") != nullptr; });
  Used u = measure([&] { ctl.log_state(); });
  CHECK(lines == 32);
  CHECK_RAM(u.peak < 1000);
  u = measure([&] { ctl.group_all(t.rooms[0].uuid); });
  CHECK(ControllerTest::queued(ctl) == 31);
  CHECK_RAM(u.largest < 32 * sizeof(GroupState) / 2);
}

const Test TESTS[] = {
    {"ram_layout", test_ram_layout},
    {"layout_keeps_values", test_layout_keeps_values},
    {"layout_in_two_households", test_layout_in_two_households},
    {"ram_view", test_ram_view},
    {"view", test_view},
    {"hidden_rooms_at_once", test_hidden_rooms_at_once},
    {"ram_regroup", test_ram_regroup},
    {"layout_fits", test_layout_fits},
    {"short_of_memory", test_short_of_memory},
    {"short_of_memory_for_long", test_short_of_memory_for_long},
    {"short_of_memory_and_back", test_short_of_memory_and_back},
    {"short_of_memory_at_start", test_short_of_memory_at_start},
    {"short_of_memory_for_message", test_short_of_memory_for_message},
    {"short_of_memory_no_answer", test_short_of_memory_no_answer},
    {"short_of_memory_household_gone", test_short_of_memory_household_gone},
    {"short_of_memory_favorites", test_short_of_memory_favorites},
    {"short_of_memory_favorites_change_in_read", test_short_of_memory_favorites_change_in_read},
    {"ram_event_body", test_ram_event_body},
    {"ram_log_and_group_all", test_ram_log_and_group_all},
    {"start", test_start},
    {"no_speakers_then_one", test_no_speakers_then_one},
    {"first_speaker_broken", test_first_speaker_broken},
    {"hidden_and_default_room", test_hidden_and_default_room},
    {"transport", test_transport},
    {"volume", test_volume},
    {"favorites_play", test_favorites_play},
    {"groups", test_groups},
    {"group_all", test_group_all},
    {"coordinator_leaves", test_coordinator_leaves},
    {"rename", test_rename},
    {"new_address", test_new_address},
    {"track_event", test_track_event},
    {"favorites_event", test_favorites_event},
    {"favorites_change_in_read", test_favorites_change_in_read},
    {"alarm", test_alarm},
    {"renewal", test_renewal},
    {"renewal_command", test_renewal_command},
    {"renewal_event", test_renewal_event},
    {"renewal_in_time", test_renewal_in_time},
    {"renewal_slow", test_renewal_slow},
    {"renewal_silent", test_renewal_silent},
    {"renewal_before_read", test_renewal_before_read},
    {"renewal_offline", test_renewal_offline},
    {"renewal_refused", test_renewal_refused},
    {"renewal_hold", test_renewal_hold},
    {"renewal_stop", test_renewal_stop},
    {"renewal_granted_time", test_renewal_granted_time},
    {"renewal_short_time", test_renewal_short_time},
    {"lost_subscription", test_lost_subscription},
    {"unreadable_event", test_unreadable_event},
    {"unknown_event", test_unknown_event},
    {"unreadable_unknown_event", test_unreadable_unknown_event},
    {"event_from_address", test_event_from_address},
    {"command_beside_broken_sender", test_command_beside_broken_sender},
    {"offline_by_silence", test_offline_by_silence},
    {"offline_last_limit", test_offline_last_limit},
    {"one_failure", test_one_failure},
    {"failures_together", test_failures_together},
    {"offline_after_command", test_offline_after_command},
    {"errors_stay_online", test_errors_stay_online},
    {"full_read_hanging", test_full_read_hanging},
    {"two_dead_rooms", test_two_dead_rooms},
    {"dead_subscriptions", test_dead_subscriptions},
    {"dead_leaves_group", test_dead_leaves_group},
    {"gap_in_steps", test_gap_in_steps},
    {"gap_forgets_failure", test_gap_forgets_failure},
    {"offline_turns", test_offline_turns},
    {"slow_start", test_slow_start},
    {"offline_restart_in_list", test_offline_restart_in_list},
    {"renewal_lost_once", test_renewal_lost_once},
    {"fixed_volume_stays", test_fixed_volume_stays},
    {"false_alive", test_false_alive},
    {"renewal_not_sent", test_renewal_not_sent},
    {"group_read_in_part", test_group_read_in_part},
    {"fixed_volume_later", test_fixed_volume_later},
    {"many_return", test_many_return},
    {"return_after_silence", test_return_after_silence},
    {"quiet_requests", test_quiet_requests},
    {"byebye", test_byebye},
    {"unknown_players", test_unknown_players},
    {"unknown_silent_players", test_unknown_silent_players},
    {"volume_after_return", test_volume_after_return},
    {"events_after_restart", test_events_after_restart},
    {"restart_without_byebye", test_restart_without_byebye},
    {"restart_retries", test_restart_retries},
    {"restart_gives_up", test_restart_gives_up},
    {"return_without_restart", test_return_without_restart},
    {"return_hanging", test_return_hanging},
    {"return_volume_retry", test_return_volume_retry},
    {"return_volume_by_event", test_return_volume_by_event},
    {"return_one_per_step", test_return_one_per_step},
    {"repeated_alive", test_repeated_alive},
    {"command_failures", test_command_failures},
    {"hanging_speaker", test_hanging_speaker},
    {"typed_calls", test_typed_calls},
    {"threads", test_threads},
    {"hide_race", test_hide_race},
};

}  // namespace

int main(int argc, char **argv) { return run_tests(TESTS, argc > 1 ? argv[1] : nullptr); }
