// Scenarios: the real Controller against fake speakers (fake_sonos.h).
//
// The test calls step() itself and moves the clock by hand, so nothing here
// waits for a poll or a timeout. No request leaves this computer: the route
// refuses every address that is not a fake speaker.
//
//   test_controller [part of a test name]
#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <thread>

#include <sys/select.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "clock.h"
#include "controller.h"
#include "fake_sonos.h"
#include "http.h"
#include "memory.h"
#include "xml.h"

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
  static void discover(Controller &c) { c.start_read_(); }
  // As its event would do: only the room list, and nothing of a full read.
  static void new_list(Controller &c, const std::string &household) {
    c.households_[household].rooms_due = c.households_[household].alarms_due = false;
    if (c.refresh_topology_(household, c.household_ip_[household], nullptr))
      c.layout_changed_(household);
  }
  static bool marks(Controller &c) { return c.parts_left_(); }
  static bool searching(Controller &c) { return c.search_.running(); }
  static size_t households(Controller &c) { return c.household_ip_.size(); }
  // Each event comes from the address that its speaker has at that moment.
  static void senders(Controller &c, fake::Network &net) {
    c.gena_.set_sender_for_test([&net](const std::string &sid) { return net.get(sid.substr(5, sid.find("_sub") - 5)).ip; });
  }
  static bool has_events(Controller &c, const std::string &uuid) {
    return c.gena_.is_subscribed(c.ip_of_(uuid), Service::AV_TRANSPORT) &&
           c.gena_.is_subscribed(c.ip_of_(uuid), Service::GROUP_RENDERING_CONTROL);
  }
  static size_t rooms_subscribed(Controller &c) { return c.room_subscribed_.size(); }
  static size_t rooms_with_events(Controller &c) {
    const auto subs = c.gena_.subscriptions();
    return static_cast<size_t>(std::count_if(subs.begin(), subs.end(), [](const auto &s) {
      return s.second == Service::RENDERING_CONTROL;
    }));
  }
  static bool renewal_due(Controller &c) { return c.gena_.renewal_due(); }
  static void event(Controller &c, GenaEvent ev) { c.handle_event_(ev); }
  static size_t raw_groups(Controller &c) { return c.raw_.size(); }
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
  static bool hold_asked(Controller &c) { return c.hold_; }
  static size_t known_players(Controller &c) { return c.household_of_uuid_.size(); }
  static std::string list_speaker(Controller &c, const std::string &household) {
    auto it = c.household_ip_.find(household);
    return it == c.household_ip_.end() ? "" : it->second;
  }
  static std::mutex &lock(Controller &c) { return c.lock_; }
  static const RoomChoices &choices(Controller &c) { return c.choices_; }
  static void discover_soon(Controller &c) { c.read_soon_ = 0; }
  // A room list that has the speaker in another system, with nothing else in it.
  static void list_moved(Controller &c, const std::string &uuid, const std::string &household) {
    for (const auto &hk : c.topology_)
      if (const Room *r = hk.second.room(uuid)) {
        Topology list;
        list.rooms.push_back(*r);
        c.list_inputs_(household, list);
        return;
      }
  }
  // A speaker that can answer is still to be asked for its inputs.
  static bool asks_inputs(Controller &c) {
    const auto offline = c.offline_ips_();
    for (const auto &x : c.input_checks_) {
      in_addr a{};
      a.s_addr = x.ip;
      if (x.due <= now_ms() && !(x.silent && now_ms() < c.input_gap_) && !offline.count(inet_ntoa(a)))
        return true;
    }
    return c.input_found_ != nullptr || c.inputs_changed_ != 0;
  }
  static const std::set<std::string> &silent(Controller &c) { return c.silent_ips_; }
};
}  // namespace sonos_core

using namespace sonos_core;

namespace {

std::atomic<int64_t> g_now{1000000};
int64_t test_clock() { return g_now; }
// real time: not looked at yet
int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
// The same clock, but it runs: for hold(). Set g_started first.
std::atomic<int64_t> g_started{0};
// real time: not looked at yet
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

// A room or group that must be there: without this, a test that finds none ends the
// program, and the other tests do not run.
template<typename T> const T &known(const T *there) {
  static const T none{};
  CHECK(there != nullptr);
  return there != nullptr ? *there : none;
}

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
  std::string silent;                // this address gives no answer after `replies` more requests
  int replies = 0;

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    c.renew_often_ms = 0;
    return c;
  }

  // As on a device, where the renewals come sooner after a start. The tests of
  // the renewals want the time that the speakers grant.
  static ControllerConfig start_config() {
    ControllerConfig c = config();
    c.renew_often_ms = ControllerConfig{}.renew_often_ms;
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
  // Other homes: `fill` adds the speakers.
  explicit Rig(const std::function<void(fake::Network &)> &fill, const ControllerConfig &c = config()) : ctl(c) {
    fill(net);
    begin();
  }
  explicit Rig(const ControllerConfig &c = config()) : ctl(c) {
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
      if (host == this->silent && this->replies-- <= 0)
        return false;
      port = this->net.port_of(host);
      host = "127.0.0.1";
      g_now += port != 0 ? this->answer_ms : this->silence_ms;
      return port != 0;
    });
    clock_for_test = test_clock;
    ctl.set_callback_host("127.0.0.1");
    ControllerTest::senders(ctl, net);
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

  // One step of the controller: at most one part of a full read.
  void one() {
    ctl.step();
    for (auto &c : ctl.take_changes())
      changes.push_back(c);
  }
  // A step, and what is left to read after it. The renewals come before that,
  // so it does not wait for them.
  void step() {
    one();
    for (int i = 0; i < 2000 && ctl.parts_left_for_test() && !ControllerTest::renewal_due(ctl); i++)
      one();
  }
  // Steps until `ok` is true; false after 10 s of real time.
  // real time: the long limit of a wait for an event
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
  // With the questions for the inputs, one for each speaker after the start:
  // else they come between the requests of a test.
  void boot() {
    step();
    settle();
    for (int i = 0; i < 400 && ControllerTest::asks_inputs(ctl); i++)
      one();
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
      one();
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

  // Sends one event of a speaker, with this body, and gives the reply.
  std::string event(const std::string &uuid, const std::string &service, const std::string &body) {
    int fd = fake::connect_local(ctl.event_port());
    fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: " + net.sid_of(uuid, service) +
                            "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
    step();
    std::string reply = fake::read_all(fd);
    ::close(fd);
    return reply;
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
  r.ctl.step();
  CHECK(r.ctl.subscriptions() == r.ctl.subscription_count());  // for other threads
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
  CHECK(r.until([](const State &s) { return known(s.group(K)).play_state == PlayState::PAUSED; }));
  CHECK(r.net.get(K).state == "PAUSED_PLAYBACK" && r.changed(Change::GROUP, K));
  r.ctl.play(K);
  CHECK(r.until([](const State &s) { return known(s.group(K)).play_state == PlayState::PLAYING; }));
  r.ctl.next(K);
  CHECK(r.until([](const State &s) { return known(s.group(K)).title == "Second & last"; }));
  CHECK(!r.group(K).actions.next && r.group(K).actions.previous);
  r.ctl.previous(K);
  CHECK(r.until([](const State &s) { return known(s.group(K)).title == "First"; }));
  r.ctl.set_play_mode(K, true, Repeat::ALL);
  CHECK(r.until([](const State &s) { return known(s.group(K)).shuffle && known(s.group(K)).repeat == Repeat::ALL; }));
  CHECK(r.net.get(K).play_mode == "SHUFFLE");
  r.ctl.set_crossfade(K, true);
  CHECK(r.until([](const State &s) { return known(s.group(K)).crossfade; }));
  r.ctl.stop_playback(K);
  CHECK(r.until([](const State &s) { return known(s.group(K)).play_state == PlayState::STOPPED; }));
  CHECK(r.failure(K).empty());
}

void test_volume() {
  Rig r;
  r.boot();
  // Only the newest value goes out.
  for (int v = 21; v <= 35; v++)
    r.ctl.set_room_volume(K, v);
  CHECK(r.until([](const State &s) { return known(s.room(K)).volume == 35; }));
  CHECK(r.count(K, "SetVolume") == 1 && r.changed(Change::ROOM_VOLUME, K));
  r.ctl.set_room_volume(K, 20);
  CHECK(r.until([](const State &s) { return known(s.room(K)).volume == 20 && known(s.group(K)).group_volume == 30; }));
  // The group keeps the ratio of its rooms (20 and 40).
  r.ctl.begin_group_volume(K);
  for (int v = 31; v <= 60; v++)
    r.ctl.set_group_volume(K, v);
  CHECK(r.until([](const State &s) {
    return known(s.room(K)).volume == 40 && known(s.room(B)).volume == 80 && known(s.group(K)).group_volume == 60;
  }));
  CHECK(r.count(K, "SnapshotGroupVolume") == 1 && r.count(K, "SetGroupVolume") == 1);
  // Out of range.
  r.ctl.set_room_volume(D, 140);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 100; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(O)).play_state == PlayState::PLAYING; }));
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
  CHECK(r.until([](const State &s) { return s.group(D) == nullptr && known(s.group(K)).members.size() == 3; }));
  CHECK(r.group(K).display_name == "Kitchen + 2" && r.changed(Change::TOPOLOGY, ""));
  CHECK(r.room(D).coordinator == K && !r.room(D).is_coordinator);
  r.settle();
  CHECK(r.ctl.subscription_count() == 3 * 2 + 5 + 2 * 3);  // Den has no group now
  r.ctl.leave(D);
  CHECK(r.until([](const State &s) { return s.group(D) != nullptr && known(s.group(K)).members.size() == 2; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(K)).members.size() == 3; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(B)).title == "Second & last"; }));
}

void test_rename() {
  Rig r;
  r.boot();
  r.net.rename(D, "Study");
  CHECK(r.until([](const State &s) { return known(s.room(D)).label == "Study"; }));
  CHECK(r.group(D).display_name == "Study");
}

void test_new_address() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.ip = "10.0.0.33"; });
  r.net.send_topology(H1);
  CHECK(r.until([](const State &s) { return known(s.room(D)).ip == "10.0.0.33"; }));
  r.settle();
  r.ctl.set_room_volume(D, 44);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 44; }));
}

// ---- Events ----

void test_track_event() {
  Rig r;
  r.boot();
  int polls = r.count(K, "GetPositionInfo");
  r.net.play_track(K, 1);
  CHECK(r.until([](const State &s) { return known(s.group(K)).title == "Second & last"; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm_running; }));
  GroupState g = r.group(D);
  CHECK(g.alarm.id == "12" && g.alarm.start_time == "08:30:00" && g.alarm.room_label == "Den");
  CHECK(r.changed(Change::ALARM_STARTED, D));
  r.ctl.snooze_alarm(D, 9);
  CHECK(r.until([](const State &s) { return known(s.group(D)).snooze_running; }));
  CHECK(r.group(D).alarm_running && r.net.get(D).snooze_duration == "00:09:00");
  r.ctl.stop_alarm(D);
  CHECK(r.until([](const State &s) { return !known(s.group(D)).alarm_running && !known(s.group(D)).snooze_running; }));
  CHECK(r.changed(Change::ALARM_ENDED, D) && r.group(D).alarm.id.empty());
  // One that ends by itself.
  r.changes.clear();
  r.net.start_alarm(K, "11");
  CHECK(r.until([](const State &s) { return known(s.group(K)).alarm_running; }));
  CHECK(r.group(K).alarm.room_label == "Bath");
  r.net.end_alarm(K);
  CHECK(r.until([](const State &s) { return !known(s.group(K)).alarm_running; }));
}

// The events between two alarms got lost: the full read finds the new one.
void test_next_alarm() {
  Rig r;
  r.net.set_alarms(H1, {{"11", "07:00:00", B}, {"12", "08:30:00", D}});
  r.boot();
  r.net.start_alarm(D, "11");
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm.id == "11"; }));
  r.changes.clear();
  r.net.with(D, [](fake::Speaker &s) { s.alarm_id = "12"; });
  r.advance(300000);
  r.step();
  GroupState g = r.group(D);
  CHECK(g.alarm_running && g.alarm.id == "12" && g.alarm.start_time == "08:30:00" && g.alarm.room_label == "Den");
  CHECK(r.changed(Change::ALARM_ENDED, D) && r.changed(Change::ALARM_STARTED, D));
  // The same alarm again is no change.
  r.changes.clear();
  r.advance(300000);
  r.step();
  CHECK(r.group(D).alarm.id == "12" && !r.changed(Change::ALARM_ENDED, D) && !r.changed(Change::ALARM_STARTED, D));
}

// The full read gets no ID for an alarm that has one: it is the same alarm.
void test_alarm_id_gone() {
  Rig r;
  r.net.set_alarms(H1, {{"11", "07:00:00", B}});
  r.boot();
  r.net.start_alarm(D, "11");
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm.id == "11"; }));
  r.net.snooze(D);
  CHECK(r.until([](const State &s) { return known(s.group(D)).snooze_running; }));
  r.settle();
  r.changes.clear();
  r.net.with(D, [](fake::Speaker &s) { s.alarm_id = ""; });
  const int asked = r.count(D, "GetRunningAlarmProperties");
  r.advance(300000);
  r.step();
  CHECK(r.count(D, "GetRunningAlarmProperties") > asked);
  GroupState g = r.group(D);
  CHECK(g.alarm_running && g.snooze_running && g.alarm.id == "11" && g.alarm.start_time == "07:00:00" &&
        g.alarm.room_label == "Bath");
  CHECK(!r.changed(Change::ALARM_ENDED, D) && !r.changed(Change::ALARM_STARTED, D));
}

// The speaker did not say which alarm it is when it started. The full read
// finds that out, and it is still the same alarm.
void test_alarm_id_later() {
  Rig r;
  r.net.set_alarms(H1, {{"11", "07:00:00", B}});
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetRunningAlarmProperties";
  });
  r.net.start_alarm(D, "11");
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm_running; }));
  r.settle();
  CHECK(r.group(D).alarm.id.empty());
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.net.snooze(D);
  CHECK(r.until([](const State &s) { return known(s.group(D)).snooze_running; }));
  r.settle();
  r.changes.clear();
  r.advance(300000);
  r.step();
  GroupState g = r.group(D);
  CHECK(g.alarm_running && g.snooze_running && g.alarm.id == "11" && g.alarm.start_time == "07:00:00" &&
        g.alarm.room_label == "Bath");
  CHECK(!r.changed(Change::ALARM_ENDED, D) && !r.changed(Change::ALARM_STARTED, D) && r.changed(Change::GROUP, D));
}

// ---- Addresses ----

// The router gives a speaker another address. It keeps its subscriptions.
void test_events_after_move() {
  Rig r;
  r.boot();
  const size_t subscriptions = r.ctl.subscription_count();
  r.asked.clear();
  r.net.set_ip(D, "10.0.0.33");
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.room(D).ip == "10.0.0.33" && r.room(D).online);
  r.net.set_volume(D, 61);
  r.net.play_queue(D, {{"New", "Ann", "LP", "x-sonos-http:9"}}, 0);
  r.ctl.set_crossfade(D, true);
  r.settle();
  CHECK(r.room(D).volume == 61 && r.group(D).title == "New" && r.group(D).crossfade);
  CHECK(r.asked["10.0.0.3"] == 0);  // nobody is there, and each request can wait for seconds
  CHECK(r.ctl.subscription_count() == subscriptions);
}

// The same for the speaker that the household is read from. Its events must
// come from the new address, with no full read.
void test_new_household_address() {
  Rig r;
  r.boot();
  const size_t subscriptions = r.ctl.subscription_count();
  r.net.set_ip(B, "10.0.0.22");
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.ctl.subscription_count() == subscriptions);
  r.net.rename(D, "Study");
  r.net.set_favorites(H1, {{"FV:2/1", "New radio", RADIO}});
  r.settle();
  State s = r.ctl.snapshot();
  CHECK(r.room(D).label == "Study");
  CHECK(s.favorites_for(K).size() == 1 && s.favorites_for(K)[0]->title == "New radio");
}

// It takes no subscriptions right after it moved: the next try is soon.
void test_new_address_retry() {
  Rig r;
  r.boot();
  const size_t subscriptions = r.ctl.subscription_count();
  r.net.set_ip(D, "10.0.0.33");
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = true; });
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.ctl.subscription_count() < subscriptions);
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = false; });
  CHECK(r.wait(10, [&](const State &) { return r.ctl.subscription_count() == subscriptions; }) > 0);
}

// Two rooms swap their addresses: each one keeps its own state and events.
void test_address_swap() {
  Rig r;
  r.boot();
  r.net.swap_ips(D, B);
  r.net.send_topology(H1);
  r.settle();
  CHECK(r.room(D).ip == "10.0.0.2" && r.room(B).ip == "10.0.0.3");
  CHECK(r.room(D).volume == 20 && r.room(B).volume == 40);
  r.net.set_volume(D, 61);
  r.net.set_volume(B, 72);
  r.settle();
  CHECK(r.room(D).volume == 61 && r.room(B).volume == 72);
  r.net.play_queue(D, {{"New", "Ann", "LP", "x-sonos-http:9"}}, 0);
  r.settle();
  CHECK(r.group(D).title == "New" && r.group(K).title == "First");
}

// The same with the speakers that send the room lists of two households.
void test_address_swap_households() {
  Rig r;
  r.boot();
  r.net.swap_ips(B, O);  // B is the first in the player list, so H1 is read from it
  // The one that has the address of B now is asked for the room list of H1.
  r.net.send_topology(H2);
  r.net.send_topology(H1);
  r.settle();
  // The favorites can be the ones of the other household until the next full read.
  auto apart = [&] {
    return r.ctl.snapshot().rooms.size() == 5 && r.room(K).household_id == H1 && r.room(B).household_id == H1 &&
           r.room(O).household_id == H2;
  };
  CHECK(apart());
  r.advance(300000);
  r.step();
  r.settle();
  CHECK(apart() && r.room(B).ip == "10.0.0.7" && r.room(O).ip == "10.0.0.2");
  State s = r.ctl.snapshot();
  CHECK(s.favorites_for(K).size() == 6 && s.favorites_for(O).size() == 1);
  r.net.set_volume(B, 61);
  r.net.set_volume(O, 72);
  r.net.rename(O, "Study");
  r.settle();
  CHECK(apart() && r.room(B).volume == 61 && r.room(O).volume == 72 && r.room(O).label == "Study");
}

// Discovery still has the old addresses: the full read asks the wrong household.
void test_read_of_other_household() {
  Rig r;
  r.boot();
  r.net.swap_ips(B, O);
  r.ctl.set_discover_for_test([] {
    return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""}, {"10.0.0.7", O, ""}};
  });
  ControllerTest::discover(r.ctl);
  r.step();
  CHECK(r.logged("is of another household"));
  State s = r.ctl.snapshot();
  CHECK(s.rooms.size() == 5 && r.room(K).household_id == H1 && r.room(O).household_id == H2);
  CHECK(s.favorites_for(K).size() == 6 && s.favorites_for(O).size() == 1);
  CHECK(r.asked[""] == 0);  // the Office has no speaker to ask now
}

// Only one household is read from the wrong speaker, so its rooms are in no
// other list: a command still finds them.
void test_refused_list_changes_nothing() {
  Rig r;
  r.boot();
  r.net.swap_ips(B, O);
  r.ctl.set_discover_for_test([] { return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""}}; });
  ControllerTest::discover(r.ctl);
  r.step();
  CHECK(r.logged("is of another household"));
  r.ctl.set_room_volume(K, 33);
  r.settle();
  CHECK(r.net.get(K).volume == 33 && r.room(K).volume == 33 && r.failure(K).empty());
}

// Two rooms have swapped their addresses, and no room list has said so yet.
// Real speakers need some seconds for that.
void test_command_after_swap() {
  for (bool moved_first : {false, true}) {  // whether the speaker of the room lists is one of the two
    Rig r;
    r.boot();
    const std::string other = moved_first ? B : L, old = r.net.get(D).ip;
    if (moved_first)
      CHECK(ControllerTest::list_speaker(r.ctl, H1) == r.net.get(B).ip);
    const int volume = r.net.get(other).volume;
    r.net.swap_ips(D, other);
    r.advance(2000);
    r.ctl.set_room_volume(D, 5);
    r.settle();
    CHECK(r.net.get(D).volume == 5 && r.failure(D).empty());
    CHECK(r.net.get(other).volume == volume);
    CHECK(r.room(D).ip != old && r.room(other).ip == old);
    // The next one needs nothing more, and the screens follow both rooms.
    r.ctl.set_room_volume(D, 6);
    r.net.set_volume(other, 44);
    r.settle();
    CHECK(r.net.get(D).volume == 6 && r.room(D).volume == 6 && r.room(other).volume == 44);
  }
}

// The same with a speaker of another household, which has no list with the room.
void test_command_after_swap_households() {
  Rig r;
  r.boot();
  CHECK(ControllerTest::list_speaker(r.ctl, H1) == r.net.get(B).ip);
  r.net.swap_ips(B, O);
  r.advance(2000);
  r.ctl.set_room_volume(B, 5);
  r.settle();
  CHECK(r.net.get(B).volume == 5 && r.net.get(O).volume == 20 && r.failure(B).empty());
}

// Nobody knows the new address: the command fails, and no other room obeys it.
void test_command_no_new_address() {
  Rig r;
  r.boot();
  r.net.swap_ips(D, L);
  for (const auto &u : {K, B, D, L})
    r.net.with(u, [](fake::Speaker &s) {
      s.fault = fake::Fault::UPNP;
      s.fault_action = "GetZoneGroupState";
    });
  r.advance(2000);
  r.ctl.play(D);
  r.one();
  CHECK(r.failure(D) == "Play: another device has its address");
  CHECK(r.count(D, "Play") == 0 && r.count(L, "Play") == 0);
  for (const auto &u : {K, B, D, L})
    r.net.with(u, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  // The address is looked for at once.
  r.step();
  CHECK(r.room(D).ip == r.net.get(D).ip && r.room(L).ip == r.net.get(L).ip);
  r.ctl.play(D);
  r.settle();
  CHECK(r.count(D, "Play") == 1 && r.count(L, "Play") == 0);
}

// The addresses change again while the new one is looked for.
void test_command_moved_twice() {
  Rig r;
  r.boot();
  r.net.swap_ips(D, L);
  r.advance(2000);
  // The renewal, the speaker ID, the room list, the speaker ID at the new address.
  int requests = 0;
  r.on_request = [&] {
    if (++requests == 4)
      r.net.swap_ips(D, K);
  };
  r.ctl.play(D);
  r.one();
  r.on_request = nullptr;
  CHECK(requests >= 4 && !r.failure(D).empty());
  CHECK(r.count(D, "Play") == 0 && r.count(L, "Play") == 0 && r.count(K, "Play") == 0);
}

// What a command costs: one small request after 2 s with no event of its
// speaker, else nothing.
void test_command_requests() {
  using Calls = std::vector<std::string>;
  Rig r;
  r.boot();
  auto calls = [&](const std::string &uuid) {
    r.net.take_calls();
    r.ctl.next(uuid);
    r.one();
    Calls out = r.net.take_calls();
    r.settle();
    return out;
  };
  r.advance(2000);
  CHECK(calls(K) == (Calls{"RENEW", "Next"}));
  r.advance(1999);
  CHECK(calls(K) == Calls{"Next"});  // it was asked, or its event came
  r.advance(1999);
  r.net.set_volume(K, 31);
  r.settle();
  r.advance(1999);
  CHECK(calls(K) == Calls{"Next"});
  r.advance(1999);
  r.net.set_volume(D, 32);  // the event of another room says nothing about this one
  r.settle();
  r.advance(1);
  CHECK(calls(K) == (Calls{"RENEW", "Next"}));
  // No event: then the question counts.
  r.net.with(D, [](fake::Speaker &s) { s.mute_events = true; });
  r.advance(2000);
  CHECK(calls(D) == (Calls{"RENEW", "Next"}));
  r.advance(1999);
  CHECK(calls(D) == Calls{"Next"});
  r.net.with(D, [](fake::Speaker &s) { s.mute_events = false; });
  // A drag: the events of its own changes are enough.
  r.advance(2000);
  r.net.take_calls();
  for (int v = 10; v < 20; v++) {
    r.ctl.set_room_volume(D, v);
    r.settle();
    r.advance(300);
  }
  Calls drag = r.net.take_calls();
  CHECK(drag.size() == 11 && drag[0] == "RENEW" && std::count(drag.begin(), drag.end(), "SetVolume") == 10);
}

// What says that an address can be of another speaker now. The next command asks,
// also within the 2 s.
void test_command_doubt() {
  using Calls = std::vector<std::string>;
  Rig r;
  r.boot();
  auto asks = [&](const std::function<void()> &what) {
    r.net.set_volume(D, r.net.get(D).volume + 1);
    r.settle();
    r.net.take_calls();
    r.ctl.pause(D);
    r.one();
    CHECK(r.net.take_calls() == Calls{"Pause"});
    what();
    r.net.take_calls();
    r.ctl.pause(D);
    r.one();
    const Calls calls = r.net.take_calls();
    return calls.size() >= 2 && calls[0] == "RENEW" && calls[1] == "Pause";
  };
  CHECK(!asks([] {}));
  SsdpNotify n;
  n.alive = true;
  n.uuid = D;
  n.ip = r.net.get(D).ip;
  CHECK(!asks([&] { ControllerTest::ssdp(r.ctl, n); }));
  n.ip = "10.0.0.99";  // it says a new address
  CHECK(asks([&] { ControllerTest::ssdp(r.ctl, n); }));
  n.uuid = L;  // another one says this address
  n.ip = r.net.get(D).ip;
  CHECK(asks([&] { ControllerTest::ssdp(r.ctl, n); }));
  CHECK(asks([&] { r.ctl.no_network(); }));
  CHECK(asks([&] { ControllerTest::http(r.ctl, r.net.get(D).ip, HttpOutcome::NO_ANSWER); }));
  CHECK(!asks([&] { ControllerTest::http(r.ctl, r.net.get(L).ip, HttpOutcome::NO_ANSWER); }));
  // An event of Den from another address.
  const std::string ip = r.net.get(D).ip;
  CHECK(asks([&] {
    r.net.set_ip(D, "10.0.0.98");
    r.net.set_volume(D, 3);
    r.settle();
    r.net.set_ip(D, ip);
  }));
}

// Without a subscription the speaker says its ID. One that forgot them gets new ones.
void test_command_no_subscription() {
  Rig r;
  r.net.with(D, [](fake::Speaker &s) { s.refuse_subscribe = true; });
  r.boot();
  r.net.take_calls();
  r.ctl.play(D);
  r.one();
  const auto calls = r.net.take_calls();
  CHECK(calls.size() >= 2 && calls[0] == "description" && calls[1] == "Play");
  // The same with a swap.
  r.net.swap_ips(D, L);
  r.ctl.pause(D);
  r.settle();
  CHECK(r.count(D, "Pause") == 1 && r.count(L, "Pause") == 0);

  const size_t n = r.ctl.subscription_count();
  // It lost only the one that the command asks for.
  r.net.with(O, [](fake::Speaker &s) { s.refuse_renew = true; });
  r.on_request = [&, asked = 0]() mutable {
    if (++asked == 2)
      r.net.with(O, [](fake::Speaker &s) { s.refuse_renew = false; });
  };
  r.advance(2000);
  r.ctl.pause(O);
  r.one();
  r.on_request = nullptr;
  for (int i = 0; i < 4; i++)
    r.step();
  CHECK(r.count(O, "Pause") == 1 && r.ctl.subscription_count() == n);
  // All of them.
  r.net.reboot(K);
  r.advance(2000);
  r.ctl.pause(K);
  r.settle();
  CHECK(r.count(K, "Pause") == 1 && r.failure(K).empty());
  r.net.set_volume(K, 12);
  r.net.play_track(K, 1);
  CHECK(r.until([&](const State &s) { return r.ctl.subscription_count() == n && known(s.room(K)).volume == 12; }));
}

// No network here says nothing about the speaker: its subscription stays.
void test_command_not_sent() {
  Rig r;
  r.boot();
  const size_t n = r.ctl.subscription_count();
  r.advance(2000);
  r.not_sent = r.net.get(D).ip;
  r.ctl.play(D);
  r.one();
  CHECK(!r.failure(D).empty() && r.ctl.subscription_count() == n && r.room(D).online);
  r.not_sent.clear();
  r.ctl.play(D);
  r.one();
  CHECK(r.count(D, "Play") == 1);
}

// A volume command that finds no speaker does not stop the ones after it.
void test_volume_after_failure() {
  Rig r;
  r.boot();
  auto volumes = [&](int v, int group) {
    r.ctl.set_room_volume(D, v);
    r.ctl.set_group_volume(K, group);
    r.one();
  };
  r.advance(2000);
  r.not_sent = r.net.get(D).ip;
  volumes(5, 25);
  r.advance(2000);
  r.not_sent = r.net.get(K).ip;
  volumes(6, 26);
  CHECK(r.net.get(D).volume == 6 && !r.failure(K).empty());
  r.not_sent.clear();
  volumes(7, 27);
  CHECK(r.net.get(D).volume == 7 && r.count(K, "SetGroupVolume") == 2);
}

// ---- Lost events ----

// A speaker that got no reply sends the event again, after a newer one.
void test_old_event_last() {
  Rig r;
  r.net.options.event_late_ms = 300;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.event_fault = fake::EventFault::OVERTAKEN;
    s.faulty_events = 1;
  });
  r.net.set_volume(D, 61);
  r.net.set_volume(D, 72);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 72; }));
  r.settle();
  CHECK(r.room(D).volume == 72);
}

// Sends one event for a subscription of this speaker and steps until it is read.
void send_event(Rig &r, const std::string &uuid, const std::string &service, uint32_t seq, const std::string &values) {
  std::string body = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property>";
  if (service == "ZoneGroupTopology" || service == "GroupRenderingControl" || service == "ContentDirectory" ||
      service == "AudioIn")
    body += values;
  else
    body += "<LastChange>" + xml_escape("<Event><InstanceID val=\"0\">" + values + "</InstanceID></Event>") + "</LastChange>";
  body += "</e:property></e:propertyset>";
  int fd = fake::connect_local(r.ctl.event_port());
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: " + r.net.sid_of(uuid, service) + "\r\nSEQ: " +
                          std::to_string(seq) + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
  std::string reply;
  // real time: the long limit of a wait for a reply over a real connection
  for (const int64_t end = real_ms() + 5000; reply.empty() && real_ms() < end;) {
    r.one();
    reply = fake::read_all(fd, 10);
  }
  ::close(fd);
  CHECK(reply.find(" 200 ") != std::string::npos);
}
std::string volume_is(int v) { return "<Volume channel=\"Master\" val=\"" + std::to_string(v) + "\"/>"; }

// The numbers of the events. The speaker itself says 7, so that a read shows.
void test_event_numbers() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.volume = 7; });
  auto shows = [&](uint32_t seq, int volume) {
    send_event(r, D, "RenderingControl", seq, volume_is(volume));
    r.step();
    return r.room(D).volume;
  };
  CHECK(shows(5, 41) == 41);
  const int reads = r.count(D, "GetVolume");
  CHECK(shows(5, 99) == 41);  // the same one again
  CHECK(shows(9, 42) == 42);  // some got lost
  CHECK(r.count(D, "GetVolume") == reads);
  // Old ones: read again, at once.
  CHECK(shows(8, 99) == 7 && r.count(D, "GetVolume") == reads + 1);
  CHECK(shows(10, 43) == 43 && shows(7, 99) == 7 && shows(11, 44) == 44);
  // From the largest number to 1.
  CHECK(shows(3000000000u, 49) == 49 && shows(4294967294u, 50) == 50 && shows(4294967295u, 51) == 51 && shows(1, 52) == 52);
  CHECK(shows(4294967295u, 98) == 7 && shows(4294967294u, 98) == 7 && shows(2, 53) == 53);
  // The speaker counts from 0 again, from a high number and from a low one: its
  // events must not stay away.
  CHECK(shows(5000, 54) == 54 && shows(0, 55) == 55 && shows(1, 56) == 56);
  CHECK(shows(10, 57) == 57);
  for (uint32_t seq : {0u, 1u, 2u})
    CHECK(shows(seq, 97) == 7);
  CHECK(shows(3, 58) == 58 && shows(4, 59) == 59);
}

// An event holds only what changed: what an old one said is not lost.
void test_old_event_says_more() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.volume = 33;
    s.mute = true;
  });
  send_event(r, D, "RenderingControl", 9, "<Mute channel=\"Master\" val=\"1\"/>");
  CHECK(r.room(D).mute && r.room(D).volume == 20);
  send_event(r, D, "RenderingControl", 8, volume_is(33));
  r.step();
  CHECK(r.room(D).volume == 33 && r.room(D).mute);

  // The snooze is in no read.
  r.net.start_alarm(D, "11");
  r.settle();
  CHECK(r.group(D).alarm_running && !r.group(D).snooze_running);
  send_event(r, D, "AVTransport", 21, "<CurrentCrossfadeMode val=\"0\"/>");
  send_event(r, D, "AVTransport", 20, "<SnoozeRunning val=\"1\"/>");
  r.step();
  CHECK(r.group(D).alarm_running && r.group(D).snooze_running);
  send_event(r, D, "AVTransport", 24, "<SnoozeRunning val=\"0\"/>");
  send_event(r, D, "AVTransport", 23, "<SnoozeRunning val=\"1\"/>");
  r.step();
  CHECK(r.group(D).alarm_running && !r.group(D).snooze_running);
}

// Old events of the group and of the household.
void test_old_events_of_all() {
  Rig r;
  r.net.options.event_late_ms = 300;
  r.net.options.retry_reset = true;  // none may get lost
  r.net.options.resend_after_ms = 100;
  r.boot();
  auto late = [&](const std::string &uuid) {
    r.net.with(uuid, [](fake::Speaker &s) {
      s.event_fault = fake::EventFault::OVERTAKEN;
      s.faulty_events = 1;
    });
  };
  late(K);
  r.net.play_track(K, 1);
  r.net.play_track(K, 0);
  r.settle();
  CHECK(r.group(K).title == "First");
  // The room lists come from the first speaker of the household.
  const std::string lists = r.net.get(K).ip == ControllerTest::list_speaker(r.ctl, H1) ? K : B;
  late(lists);
  r.net.rename(D, "Old");
  r.net.rename(D, "New");
  CHECK(r.until([](const State &s) { return known(s.room(D)).label == "New"; }));
  r.settle();
  CHECK(r.room(D).label == "New");
  send_event(r, D, "GroupRenderingControl", 9, "<GroupVolume>71</GroupVolume>");
  CHECK(r.group(D).group_volume == 71);
  send_event(r, D, "GroupRenderingControl", 8, "<GroupVolume>72</GroupVolume>");
  r.step();
  CHECK(r.group(D).group_volume == 20);  // what the speaker says
}

// An old event of the household only says that there is something to read, and
// one of a group can be the first one that has the play modes.
void test_old_event_means_read() {
  Rig r;
  r.net.with(D, [](fake::Speaker &s) { s.mute_events = true; });
  r.boot();
  const std::string lists = r.net.get(K).ip == ControllerTest::list_speaker(r.ctl, H1) ? K : B;
  r.net.with(D, [](fake::Speaker &s) { s.name = "New"; });
  send_event(r, lists, "ZoneGroupTopology", 9, "<ThirdPartyMediaServersX>1</ThirdPartyMediaServersX>");
  send_event(r, lists, "ZoneGroupTopology", 8, "<ThirdPartyMediaServersX>1</ThirdPartyMediaServersX>");
  r.step();
  CHECK(r.room(D).label == "New");

  send_event(r, lists, "ContentDirectory", 9, "<FavoritesUpdateID>RINCON_1,50</FavoritesUpdateID>");
  r.settle();
  const int reads = r.net.get(K).count("Browse") + r.net.get(B).count("Browse");
  send_event(r, lists, "ContentDirectory", 8, "<FavoritesUpdateID>RINCON_1,49</FavoritesUpdateID>");
  r.settle();
  CHECK(r.net.get(K).count("Browse") + r.net.get(B).count("Browse") > reads);

  send_event(r, D, "AVTransport", 9, "<CurrentCrossfadeMode val=\"0\"/>");
  const bool shuffle = r.group(D).play_modes.shuffle;
  send_event(r, D, "AVTransport", 8, std::string("<r:CurrentValidPlayModes val=\"") + (shuffle ? "" : "SHUFFLE") + "\"/>");
  r.step();
  CHECK(r.group(D).play_modes.shuffle != shuffle);
}

// What no read gives, or not each one: the newest event that has it counts.
void test_old_event_has_the_newest() {
  Rig r;
  r.boot();
  const std::string modes = "<r:CurrentValidPlayModes val=\"";
  auto volume_fixed = [&] { return !r.group(D).group_volume_changeable; };
  send_event(r, D, "AVTransport", 9, modes + "SHUFFLE\"/>");
  send_event(r, D, "AVTransport", 12, "<CurrentCrossfadeMode val=\"0\"/>");
  CHECK(r.group(D).play_modes.shuffle);
  send_event(r, D, "AVTransport", 11, modes + "\"/><r:EnqueuedTransportURI val=\"" + xml_escape(ALBUM) + "\"/>");
  r.step();
  CHECK(!r.group(D).play_modes.shuffle && r.group(D).playing_favorite == "FV:2/2");
  send_event(r, D, "AVTransport", 10, modes + "SHUFFLE\"/><r:EnqueuedTransportURI val=\"\"/>");
  r.step();
  CHECK(!r.group(D).play_modes.shuffle && r.group(D).playing_favorite == "FV:2/2");

  send_event(r, D, "GroupRenderingControl", 9, "<GroupVolume>20</GroupVolume>");
  CHECK(!volume_fixed());
  send_event(r, D, "GroupRenderingControl", 8, "<GroupVolumeChangeable>0</GroupVolumeChangeable>");
  CHECK(volume_fixed());
  send_event(r, D, "GroupRenderingControl", 7, "<GroupVolumeChangeable>1</GroupVolumeChangeable>");
  CHECK(volume_fixed());

  r.net.with(D, [](fake::Speaker &s) { s.fixed = true; });
  send_event(r, D, "RenderingControl", 9, "<Mute channel=\"Master\" val=\"0\"/>");
  r.step();
  CHECK(!r.room(D).fixed_volume);
  send_event(r, D, "RenderingControl", 8, "<OutputFixed val=\"1\"/>");
  r.step();
  CHECK(r.room(D).fixed_volume);
}

// The device starts again, and nobody ends its subscriptions from before that.
// Their time is over two minutes later, and the speakers drop the new ones too.
void test_lost_after_restart() {
  Rig r(Rig::start_config());
  r.net.options.clock = test_clock;
  r.net.options.end_takes_others = true;
  r.ctl.start();
  // No event of them comes, or the 412 would end them.
  auto mute = [&](bool on) {
    for (const auto &p : r.net.alive())
      r.net.with(p.first, [&](fake::Speaker &s) { s.mute_events = on; });
  };
  mute(true);
  for (const auto &p : r.net.alive())
    for (const char *path : {"/MediaRenderer/AVTransport/Event", "/MediaRenderer/RenderingControl/Event"}) {
      HttpResponse resp;
      CHECK(http_request(p.second, 1400, "SUBSCRIBE", path,
                         {{"CALLBACK", "<http://127.0.0.1:" + std::to_string(r.ctl.event_port()) + "/notify/900>"},
                          {"NT", "upnp:event"},
                          {"TIMEOUT", "Second-1200"}},
                         "", resp) && resp.status == 200);
    }
  mute(false);
  r.advance(18 * 60000);
  r.boot();
  const size_t n = r.ctl.subscription_count();
  const int64_t end = g_now + 2 * 60000;
  while (g_now < end - 10000) {
    r.advance(10000);
    r.step();
  }
  r.settle();
  CHECK(r.net.subscriptions() >= n);
  r.advance(10000);
  CHECK(r.net.subscriptions() == 0);
  // All of them are back within a few minutes.
  const int t = r.wait(400, [&](const State &) { return r.net.subscriptions() == n && r.ctl.subscription_count() == n; }, 10);
  printf("  subscribed again after %d s\n", t);
  CHECK(t > 0 && t <= 310);
  r.settle();
  r.net.set_volume(D, 61);
  r.net.play_track(K, 1);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 61 && known(s.group(K)).title == "Second & last"; }));
}

// After 25 minutes the renewals go back to the time that the speaker grants.
void test_renewals_after_start() {
  ControllerConfig c = Rig::start_config();
  c.offline_after_ms = c.probe_after_ms = 100000000;  // one step for each minute is enough
  Rig r(c);
  r.boot();
  const int n = static_cast<int>(r.ctl.subscription_count());
  std::vector<int> minutes;
  for (int t = 1; t <= 45; t++) {
    r.net.take_calls();
    r.advance(60000);
    r.one();
    const auto calls = r.net.take_calls();
    const int renewed = static_cast<int>(std::count(calls.begin(), calls.end(), "RENEW"));
    if (renewed != 0) {
      minutes.push_back(t);
      CHECK(r.renew(n - renewed) == (n - renewed + 3) / 4);
      r.step();
    }
  }
  CHECK(minutes == (std::vector<int>{5, 10, 15, 20, 25, 44}) && r.net.subscriptions() == r.ctl.subscription_count());
}

// The speaker takes the renewals and sends no events, whatever the cause. A read
// shows the change, and then there is a new subscription.
void test_untold_changes() {
  struct Case {
    const char *service, *what;
    std::string uuid;  // empty: the speaker of the room lists
    std::function<void(Rig &, int)> change;  // another one for each number
  };
  const std::vector<Case> cases = {
      {"RenderingControl", "volume", D, [](Rig &r, int i) { r.net.set_volume(D, 60 + i); }},
      {"RenderingControl", "mute", D, [](Rig &r, int i) { r.net.set_mute(D, i % 2 == 1); }},
      {"GroupRenderingControl", "group volume", D, [](Rig &r, int i) { r.net.set_volume(D, 60 + i); }},
      {"AVTransport", "song", K, [](Rig &r, int i) { r.net.play_track(K, i % 2); }},
      {"AVTransport", "state", K,
       [](Rig &r, int i) { r.net.with(K, [&](fake::Speaker &s) { s.state = i % 2 == 1 ? "STOPPED" : "PLAYING"; }); }},
      {"ZoneGroupTopology", "room name", "", [](Rig &r, int i) { r.net.rename(L, "Lounge " + std::to_string(i)); }},
      {"AlarmClock", "alarms", "", [](Rig &r, int i) { r.net.set_alarms(H1, {{std::to_string(i), "08:00:00", D}}); }},
  };
  ControllerConfig config = Rig::config();
  config.offline_after_ms = 100000000;  // the clock jumps
  for (const Case &c : cases) {
    Rig r(config);
    r.boot();
    const std::string uuid = !c.uuid.empty() ? c.uuid : r.net.get(K).ip == ControllerTest::list_speaker(r.ctl, H1) ? K : B;
    const size_t n = r.ctl.subscription_count();
    std::string sid = r.net.sid_of(uuid, c.service);
    auto replaced = [&](int max_s) {
      const int t = r.wait(max_s, [&](const State &) { return r.net.sid_of(uuid, c.service) != sid; }, 20);
      sid = r.net.sid_of(uuid, c.service);
      return t;
    };
    r.net.with(uuid, [](fake::Speaker &s) { s.mute_events = true; });
    c.change(r, 1);
    const int t = replaced(400);
    printf("  %s: a new subscription after %d s\n", c.what, t);
    CHECK(t >= 20 && t <= 340 && r.logged(("No " + std::string(c.service) + " event from ").c_str()));
    CHECK(r.ctl.subscription_count() == n && r.net.subscriptions() == n);
    // It still sends none: no new subscription for each change.
    if (&c == &cases[0]) {
      c.change(r, 2);
      CHECK(replaced(200) == -1 && r.room(D).volume == 62);
      r.advance(1200000 - 200000 - 10000);
      c.change(r, 3);
      CHECK(replaced(400) > 0);
    }
  }
}

// A speaker lost all of its subscriptions, and only some are due: the refusal
// says enough about the others.
void test_refused_renewal_means_all() {
  ControllerConfig c = Rig::config();
  c.offline_after_ms = 100000000;  // the clock jumps
  Rig r(c);
  r.boot();
  const size_t n = r.ctl.subscription_count();
  r.advance(600000);
  r.step();
  r.settle();
  r.net.take_calls();
  r.ctl.play(D);  // renews one of the three: that one is due 10 minutes later than the others
  r.step();
  const auto calls = r.net.take_calls();
  CHECK(!calls.empty() && calls[0] == "RENEW");
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) { s.boot_seq--; });  // the room list does not tell it
  CHECK(r.net.subscriptions() == n - 3);
  r.advance(1141000 - 600000);
  for (int i = 0; i < 20 && r.net.subscriptions() != n; i++)
    r.step();
  CHECK(r.net.subscriptions() == n && r.ctl.subscription_count() == n);
}

// A fault on this side says nothing about the other subscriptions of the speaker.
void test_renewal_fault_here() {
  ControllerConfig c = Rig::config();
  c.offline_after_ms = 100000000;  // the clock jumps
  Rig r(c);
  r.boot();
  const size_t n = r.ctl.subscription_count();
  r.advance(600000);
  r.step();
  r.settle();
  r.ctl.play(D);  // renews one of the three
  r.step();
  r.advance(1141000 - 600000);
  r.not_sent = r.net.get(D).ip;
  for (int i = 0; i < 20; i++)
    r.one();
  CHECK(r.ctl.subscription_count() == n - 2);
}

// An event can be late, and one that got lost says nothing about the others.
void test_late_event_is_told() {
  Rig r;
  r.boot();
  const std::string sid = r.net.sid_of(D, "RenderingControl");
  auto change = [&](int volume) {  // with no event
    r.net.with(D, [&](fake::Speaker &s) { s.volume = volume; });
    CHECK(r.wait(70, [&](const State &s) { return known(s.room(D)).volume == volume; }, 5) > 0);
  };
  change(33);
  r.advance(15000);
  send_event(r, D, "RenderingControl", 50, volume_is(33));
  r.wait(60, [](const State &) { return false; }, 5);
  CHECK(r.net.sid_of(D, "RenderingControl") == sid && !r.logged("for a change"));
  // The read comes right after an event: that one works.
  send_event(r, D, "RenderingControl", 51, volume_is(34));
  r.net.with(D, [](fake::Speaker &s) { s.volume = 35; });
  send_event(r, D, "RenderingControl", 50, volume_is(33));  // an old one: read again
  r.step();
  CHECK(r.room(D).volume == 35);
  r.wait(60, [](const State &) { return false; }, 5);
  CHECK(r.net.sid_of(D, "RenderingControl") == sid && !r.logged("for a change"));
  // A room that goes offline in the meantime gets no request.
  change(36);
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  ControllerTest::http(r.ctl, r.net.get(D).ip, HttpOutcome::NO_ANSWER);
  r.advance(6000);
  ControllerTest::http(r.ctl, r.net.get(D).ip, HttpOutcome::NO_ANSWER);
  CHECK(!r.room(D).online);
  r.advance(20000);
  r.one();
  CHECK(!r.logged("for a change"));
}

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

// An event too, and it does not change how many steps the renewals take.
// That no step waits for one: renewals_do_not_wait in test_http.cpp.
// real time: not looked at yet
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
  CHECK(r.renew(LARGE_SUBS - done) == (LARGE_SUBS - done + 3) / 4);
}

// Each reply takes 50 ms, and a full read starts a second before the first
// renewal is due: all are still in time, again and again.
void test_renewal_in_time() {
  Rig r(TwoHouseholds{LARGE});
  // The clock jumps, and no room was asked in that time.
  ControllerTest::config(r.ctl).offline_after_ms = 100000000;
  r.answer_ms = 50;
  // Steps until all have been subscribed or renewed. Returns when the first one was.
  int steps = 0;
  auto round_of = [&](const char *action) {
    int64_t first = 0;
    int done = 0;
    for (steps = 0; steps < 600 && done < LARGE_SUBS; steps++) {
      const int64_t t = g_now;
      r.one();
      const auto calls = r.net.take_calls();
      if (calls.empty())
        r.advance(1000);  // the ones for the lists are due before the others
      done += static_cast<int>(std::count(calls.begin(), calls.end(), action));
      if (first == 0 && done > 0)
        first = t;
    }
    CHECK(done == LARGE_SUBS);
    r.settle();  // the rest of a read
    r.net.take_calls();
    return first;
  };
  int64_t first = round_of("SUBSCRIBE");
  CHECK(r.net.subscriptions() == LARGE_SUBS);
  for (int round = 1; round <= 4; round++) {
    const int64_t due = first + 1139 * 1000;
    CHECK(g_now < due);
    g_now = due;
    const int reads = r.count(r.uuids[0], "GetTransportInfo");
    first = round_of("RENEW");
    printf("  round %d: %d steps, the first one after %lld ms\n", round, steps, static_cast<long long>(first - due));
    CHECK(first - due < 2000 && r.count(r.uuids[0], "GetTransportInfo") == reads + 1);
    CHECK(r.ctl.subscription_count() == LARGE_SUBS && r.net.subscriptions() == LARGE_SUBS);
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
  const auto lost = std::count_if(r.log.begin(), r.log.end(), [&](const std::string &l) {
    return l.find("Lost the") == 0 && l.find(" on " + r.net.get(gone).ip + ";") != std::string::npos;
  });
  const auto all_lost = std::count_if(r.log.begin(), r.log.end(), [](const std::string &l) { return l.find("Lost the") == 0; });
  CHECK(lost == 3 && all_lost == 3);
  // New ones, with no wait.
  r.step();
  CHECK(r.ctl.subscription_count() == LARGE_SUBS && r.net.subscriptions() == LARGE_SUBS && r.group(gone).subscribed);
}

// Nothing goes out while the controller holds, and the rest is renewed after it.
// real time: not looked at yet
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
  CHECK(r.until([](const State &s) { return known(s.group(K)).title == "First"; }));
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

// An event for a subscription that is not known, from before a restart: its
// sender gets the 412, also when the RAM has no room for the body.
void test_unknown_event_keeps_nothing() {
  Rig r;
  r.boot();
  static std::atomic<int> asked;
  asked = 0;
  memory_for_test = [](size_t, size_t) {
    asked++;
    return false;
  };
  const std::string body(60000, 'x');
  for (const char *sid : {"SID: uuid:RINCON_D_sub99\r\n", ""}) {
    int fd = fake::connect_local(r.ctl.event_port());
    std::thread sender([&] {
      fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\n" + std::string(sid) + "Content-Length: 60000\r\n\r\n" + body);
    });
    std::string reply;
    // real time: the long limit of a wait for a reply over a real connection
    for (const int64_t end = real_ms() + 5000; reply.empty() && real_ms() < end;) {
      r.one();
      reply = fake::read_all(fd, 10);
    }
    sender.join();
    ::close(fd);
    CHECK(reply.find(" 412 ") != std::string::npos);
  }
  CHECK(asked == 0);
  memory_for_test = nullptr;
  CHECK(!r.logged("Could not read an event"));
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
// real time: not looked at yet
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
  int t = r.wait(90, [](const State &s) { return known(s.room(D)).online; }, 5);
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
  int t = r.wait(20, [](const State &s) { return !known(s.room(D)).online; }, 1);
  CHECK(t > 0 && t <= 6);
}

// A UPnP error is an answer.
void test_errors_stay_online() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::UPNP; });
  int asked = r.count(D, "GetVolume");
  CHECK(r.wait(290, [](const State &s) { return !known(s.room(D)).online; }, 10) == -1);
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
  r.step();
  CHECK(r.count(D, "GetTransportInfo") == reads + 1 && r.count(D, "GetPositionInfo") == reads);
  CHECK(r.net.get(D).calls.size() <= calls + 2);  // the read, and at most one probe
  CHECK(r.count(K, "Pause") == 1);
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// Two rooms give no answer: no step waits for both.
void test_two_dead_rooms() {
  Rig r;
  r.boot();
  r.silence_ms = 4000;
  for (const auto &u : {D, L})
    r.net.with(u, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  r.advance(120000);
  int64_t longest = 0;
  for (int i = 1; i <= 6; i++) {
    r.ctl.set_room_volume(K, i);
    const int64_t t0 = g_now;
    r.step();
    longest = std::max(longest, g_now - t0);
    CHECK(r.count(K, "SetVolume") == i);
  }
  printf("  the longest step took %lld ms\n", static_cast<long long>(longest));
  CHECK(r.asked["10.0.0.3"] > 0 && r.asked["10.0.0.5"] > 0);
  CHECK(longest == 4000);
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
  CHECK(r.wait(20, [](const State &s) { return !known(s.room(D)).online; }) > 0);
  printf("  %d requests until it was offline\n", r.asked["10.0.0.3"]);
  CHECK(r.asked["10.0.0.3"] <= 5);
  r.asked.clear();
  r.wait(120, [](const State &) { return false; }, 10);
  printf("  %d requests in 2 minutes offline\n", r.asked["10.0.0.3"]);
  CHECK(r.asked["10.0.0.3"] >= 1 && r.asked["10.0.0.3"] <= 2);  // only the probes
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  CHECK(r.wait(90, [](const State &s) { return known(s.room(D)).online && known(s.group(D)).subscribed; }, 5) > 0);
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
  CHECK(r.wait(60, [](const State &s) { return !known(s.room(D)).online; }) > 0);
}

// A step that first waits in hold() for that time.
void held_step(Rig &r, int ms) {
  std::atomic<bool> done{false};
  std::thread other([&] {
    CHECK(r.ctl.hold(true));
    r.advance(ms);
    r.ctl.hold(false);
    done = true;
  });
  while (!ControllerTest::hold_asked(r.ctl))  // no step before it
    std::this_thread::yield();
  while (!done)
    r.ctl.step();
  other.join();
}

// An install of new firmware held the worker for longer than a room can be
// silent, and the renewals are due after it: nobody was asked yet.
void test_long_hold() {
  Rig r;
  r.boot();
  r.to_renewals();
  held_step(r, 300000);
  for (int i = 0; i < 8; i++)
    r.step();
  for (const auto &room : r.ctl.snapshot().rooms)
    CHECK(room.online);
  CHECK(!r.logged("offline"));
  // One that is gone is still found.
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(60, [](const State &s) { return !known(s.room(D)).online; }) > 0);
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
    return std::none_of(gone.begin(), gone.end(), [&](const std::string &u) { return known(s.room(u)).online; });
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
  CHECK(r.wait(14, [](const State &s) { return !known(s.room(D)).online; }, 1) == -1);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  CHECK(r.wait(20, [](const State &s) { return known(s.group(D)).subscribed; }, 1) > 0);
  CHECK(r.logged("Den: subscribed and read again") && !r.logged("does not answer"));
}

// Its alive is lost, but the room list shows the restart: no wait of 60 s.
void test_offline_restart_in_list() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  CHECK(r.wait(60, [](const State &s) { return !known(s.room(D)).online; }) > 0);
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  r.net.send_topology(H1);
  CHECK(r.wait(5, [](const State &s) { return known(s.room(D)).online; }, 1) > 0);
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
  int t = r.wait(120, [](const State &s) { return !known(s.room(D)).online; });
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
  CHECK(r.wait(20, [](const State &s) { return known(s.room(L)).fixed_volume && known(s.room(L)).volume_available; }) > 0);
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
    return std::count_if(gone.begin(), gone.end(), [&](const std::string &u) { return known(s.room(u)).online; });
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
  CHECK(r.wait(60, [](const State &s) { return !known(s.room(D)).online; }) > 0);
  r.net.reboot(D);
  r.net.with(D, [](fake::Speaker &s) {
    s.dead = false;
    s.volume = 33;
    s.queue = {{"New", "Ann", "LP", "x-sonos-http:9"}, {"Newer", "Ann", "LP", "x-sonos-http:8"}};
    s.uri = "x-rincon-queue:" + D + "#0";
    s.state = "PLAYING";
  });
  CHECK(r.wait(90, [](const State &s) { return known(s.room(D)).online; }, 5) > 0);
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
  CHECK(r.asked["10.9.9.0"] == 0);  // both systems are here: nobody else is asked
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
  CHECK(r.until([](const State &s) { return known(s.group(D)).play_state == PlayState::PLAYING; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(D)).play_state == PlayState::STOPPED; }));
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
  CHECK(r.until([](const State &s) { return known(s.group(K)).title == "Second & last"; }));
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

// real time: not looked at yet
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
// real time: not looked at yet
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
  CHECK(ctl.snapshot().rooms.size() == 3 && known(ctl.snapshot().room(moved)).household_id == H2);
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
    return v.found && v.room.uuid == uuid && v.room.volume == known(s.room(uuid)).volume && v.group.coordinator == g->coordinator &&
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
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 33; }));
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
  SsdpNotify n;
  n.uuid = O;
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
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
  // real time: not looked at yet
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  // real time: not looked at yet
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

// ---- The real network, on this computer only ----

uint16_t port_of(int fd) {
  sockaddr_in a{};
  socklen_t len = sizeof(a);
  getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
  return ntohs(a.sin_port);
}
int udp_socket(uint32_t address) {
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(address);
  CHECK(::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0);
  return fd;
}

// No search leaves this computer: main() starts with this one.
void no_search() {
  set_udp_route_for_test([](std::string &host, uint16_t &port) {
    host = "127.0.0.1";
    port = 9;
  });
}

// Moves on by itself with each look, so that a search takes no real time: it
// waits for the next packet, looks at the clock, and so on.
int64_t search_clock() { return g_now += 10; }

// Answers the searches: the same packet again and again, from the first
// question on, so that a search never waits for long.
struct Search {
  std::string mdns, ssdp;  // the packets
  int mdns_fd = udp_socket(INADDR_LOOPBACK), ssdp_fd = udp_socket(INADDR_LOOPBACK);
  std::atomic<int> mdns_asked{0}, ssdp_asked{0};
  std::atomic<bool> stop{false};
  std::thread thread;

  Search(std::string mdns_packet, std::string ssdp_packet) : mdns(std::move(mdns_packet)), ssdp(std::move(ssdp_packet)) {
    set_udp_route_for_test([this](std::string &host, uint16_t &port) {
      const bool is_mdns = host == "224.0.0.251" && port == 5353, is_ssdp = host == "239.255.255.250" && port == 1900;
      CHECK(is_mdns || is_ssdp);
      host = "127.0.0.1";
      port = port_of(is_mdns ? this->mdns_fd : this->ssdp_fd);
    });
    this->thread = std::thread([this] {
      sockaddr_in mdns_to{}, ssdp_to{};
      while (!this->stop) {
        this->answer_(this->mdns_fd, this->mdns, mdns_to, this->mdns_asked);
        this->answer_(this->ssdp_fd, this->ssdp, ssdp_to, this->ssdp_asked);
        // real time: not looked at yet
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    });
    clock_for_test = search_clock;
  }
  ~Search() {
    clock_for_test = test_clock;
    this->stop = true;
    this->thread.join();
    no_search();
    ::close(this->mdns_fd);
    ::close(this->ssdp_fd);
  }

 private:
  static void answer_(int fd, const std::string &packet, sockaddr_in &to, std::atomic<int> &asked) {
    char buf[1024];
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    if (recvfrom(fd, buf, sizeof(buf), MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &len) > 0) {
      asked++;
      to = from;
    }
    if (to.sin_port != 0)
      sendto(fd, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr *>(&to), sizeof(to));
  }
};

std::string be16(size_t v) { return {static_cast<char>(v >> 8), static_cast<char>(v & 0xFF)}; }
std::string dns_name(const std::vector<std::string> &labels) {
  std::string out;
  for (const auto &l : labels)
    out += static_cast<char>(l.size()) + l;
  return out + '\0';
}
// The records of one player at 10.0.0.<last>: PTR, SRV and A.
std::string mdns_player(const std::string &uuid, int last) {
  const std::string service = dns_name({"_sonos", "_tcp", "local"}), host = dns_name({uuid, "local"}),
                    name = dns_name({uuid + "@Room", "_sonos", "_tcp", "local"});
  auto record = [](const std::string &of, int type, const std::string &data) {
    return of + be16(static_cast<size_t>(type)) + be16(1) + be16(0) + be16(120) + be16(data.size()) + data;
  };
  return record(service, 12, name) + record(name, 33, std::string(6, '\0') + host) +
         record(host, 1, std::string("\x0a\0\0", 3) + static_cast<char>(last));
}
std::string mdns_packet(int players, const std::string &records) {
  return be16(0) + be16(0x8400) + be16(0) + be16(static_cast<size_t>(3 * players)) + be16(0) + be16(0) + records;
}

void test_search_mdns() {
  Rig r;
  r.ctl.set_discover_for_test(nullptr);
  {
    // One of them does not answer: the others count.
    Search search(mdns_packet(3, mdns_player("RINCON_X", 99) + mdns_player(D, 3) + mdns_player(O, 7)), "");
    r.step();
    CHECK(search.mdns_asked > 0 && search.ssdp_asked == 0);
  }
  CHECK(r.logged("Discovery: 3 players by mDNS in ") && r.logged("10.0.0.99: "));
  // mDNS does not tell the household, so both were asked for it.
  CHECK(r.count(D, "GetHouseholdID") == 1 && r.count(O, "GetHouseholdID") == 1 && r.count(K, "GetHouseholdID") == 0);
  const bool found = !r.ctl.snapshot().rooms.empty();
  CHECK(found);
  if (!found)
    return;  // the next step would search again, with a clock that stands still
  r.settle();
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.room(K).household_id == H1 && r.room(O).household_id == H2);
}

void test_search_ssdp() {
  Rig r;
  r.ctl.set_discover_for_test(nullptr);
  {
    Search search("no answer", "HTTP/1.1 200 OK\r\nLOCATION: http://10.0.0.7:1400/xml/device_description.xml\r\n"
                               "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                               "USN: uuid:" + O + "::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                               "X-RINCON-HOUSEHOLD: " + H2 + "\r\n\r\n");
    r.step();
    CHECK(search.mdns_asked > 0 && search.ssdp_asked > 0);
  }
  CHECK(r.logged("Discovery: 1 players by SSDP in "));
  CHECK(r.count(O, "GetHouseholdID") == 1);  // the answer has it, but the speaker has to confirm a new one
  CHECK(r.ctl.snapshot().rooms.size() == 1 && r.room(O).label == "Office");
}

// The byebye of a speaker comes in through the listener.
void test_listener() {
  Rig r;
  int fd = udp_socket(INADDR_LOOPBACK);
  int free_port = udp_socket(INADDR_ANY);
  const uint16_t port = port_of(free_port);
  ::close(free_port);
  set_udp_route_for_test([port](std::string &, uint16_t &to) { to = port; });
  ControllerTest::config(r.ctl).listen_ssdp = true;
  r.boot();
  CHECK(!r.logged("found by timeout only") && r.room(D).online);
  in_addr lo{htonl(INADDR_LOOPBACK)};
  unsigned char ttl = 0;  // not past this computer
  CHECK(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &lo, sizeof(lo)) == 0);
  CHECK(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) == 0);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(port);
  inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
  const std::string bye = "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNTS: ssdp:byebye\r\nUSN: uuid:" + D +
                          "::urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n";
  CHECK(sendto(fd, bye.data(), bye.size(), 0, reinterpret_cast<sockaddr *>(&to), sizeof(to)) > 0);
  ::close(fd);
  CHECK(r.until([](const State &s) { return !known(s.room(D)).online; }));
  CHECK(r.logged("Den said byebye; offline") && r.room(K).online);
  no_search();
}

void test_no_listener() {
  Rig r;
  set_udp_route_for_test([](std::string &group, uint16_t &port) {
    group = "10.0.0.1";  // no group that it can join
    port = 0;
  });
  ControllerTest::config(r.ctl).listen_ssdp = true;
  r.boot();
  CHECK(r.logged("multicast join failed; offline rooms are found by timeout only"));
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.group(K).title == "First");
  no_search();
}

// Another program has the event port: no subscriptions, and the state is read.
void test_no_event_port() {
  Rig r;
  HttpServer other;
  CHECK(other.start(0));
  ControllerTest::config(r.ctl).event_port = other.port();
  r.boot();
  CHECK(r.logged(("Could not open the event server on port " + std::to_string(other.port())).c_str()));
  CHECK(r.ctl.event_port() == 0 && r.ctl.subscription_count() == 0 && r.net.subscriptions() == 0);
  CHECK(!r.logged("subscriptions failed"));  // it does not try
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.group(K).title == "First" && !r.group(K).subscribed);
  CHECK(r.room(B).volume == 40);
  // What a command did shows at once, a change from another app with the next poll.
  r.ctl.pause(K);
  r.step();
  CHECK(r.group(K).play_state == PlayState::PAUSED);
  r.net.with(K, [](fake::Speaker &s) { s.track = 1; });
  r.advance(9000);
  r.step();
  CHECK(r.group(K).title == "First");
  r.advance(1000);
  r.step();
  CHECK(r.group(K).title == "Second & last");
}

void test_start_twice() {
  Rig r;
  r.ctl.start();
  const uint16_t port = r.ctl.event_port();
  CHECK(port != 0);
  r.ctl.start();
  CHECK(r.ctl.event_port() == port && r.log.size() == 1);
  r.boot();
  CHECK(r.ctl.event_port() == port && r.ctl.subscription_count() == 4 * 2 + 5 + 2 * 3);
}

void test_change_names() {
  const std::pair<Change, const char *> names[] = {
      {Change::TOPOLOGY, "topology"},           {Change::GROUP, "group"},
      {Change::ROOM_VOLUME, "room_volume"},     {Change::FAVORITES, "favorites"},
      {Change::ALARM_STARTED, "alarm_started"}, {Change::ALARM_ENDED, "alarm_ended"},
      {Change::COMMAND_FAILED, "command_failed"}, {static_cast<Change>(99), "?"},
  };
  for (const auto &n : names)
    CHECK(std::string(change_name(n.first)) == n.second);
}

// The settings page sends every setting again: no change, no new version.
void test_same_settings() {
  Rig r;
  r.boot();
  r.ctl.set_hidden_rooms({D});
  r.ctl.set_default_room(K);
  CHECK(r.ctl.take_changes().size() == 1 && r.room(D).hidden);
  const uint32_t version = r.ctl.version();
  r.ctl.set_hidden_rooms({D});
  r.ctl.set_room_hidden(D, true);
  r.ctl.set_default_room(K);
  CHECK(r.ctl.version() == version && r.ctl.take_changes().empty() && r.room(D).hidden);
}

// ---- Odd events ----

std::string property(const std::string &name, const std::string &value) {
  return "<e:propertyset><e:property><" + name + ">" + xml_escape(value) + "</" + name + "></e:property></e:propertyset>";
}
std::string last_change(const std::string &values) {
  return property("LastChange", "<Event><InstanceID val=\"0\">" + values + "</InstanceID></Event>");
}
std::string didl(const std::string &inner) {
  return xml_escape("<DIDL-Lite><item id=\"-1\">" + inner + "</item></DIDL-Lite>");
}

// Radio with the song in one text: that is the title, and nobody is the artist.
void test_song_on_the_radio() {
  Rig r;
  r.boot();
  const std::string head = "<TransportState val=\"PLAYING\"/><AVTransportURI val=\"" + RADIO +
                           "\"/><AVTransportURIMetaData val=\"" + didl("<dc:title>Radio One</dc:title>") +
                           "\"/><CurrentTrackMetaData val=\"";
  const std::string file = "<dc:title>stream.mp3</dc:title><dc:creator>Host</dc:creator><r:streamContent>";
  CHECK(r.event(D, "AVTransport", last_change(head + didl(file + "Ann - Song</r:streamContent>") + "\"/>")).find(" 200 ") !=
        std::string::npos);
  GroupState g = r.group(D);
  CHECK(g.title == "Ann - Song" && g.artist.empty() && g.station == "Radio One" && g.play_state == PlayState::PLAYING);
}

// Events with XML that is cut or that has not what the event is for: the
// speaker gets its reply, and nothing is read again or taken away.
void test_bad_events() {
  Rig r;
  r.boot();
  const uint32_t version = r.ctl.version();
  const std::string list = property("ZoneGroupState", "<ZoneGroupState><ZoneGroups></ZoneGroups></ZoneGroupState>");
  const int alarms = r.count(B, "ListAlarms"), favorites_read = r.count(B, "Browse");
  for (const char *service : {"ZoneGroupTopology", "AlarmClock", "ContentDirectory", "RenderingControl", "GroupRenderingControl"})
    for (const std::string &body :
         {std::string(), std::string("no XML"), property("Other", "1"), property("ZoneGroupState", "<ZoneGroupState><ZoneGr"),
          property("LastChange", "<Event><InstanceID val=\"0\"><Volume channel=\"Mas"), list.substr(0, list.size() / 2)}) {
      // These services are on Bath, the first player of the list, but the group is Kitchen's.
      const std::string uuid = std::string(service) == "GroupRenderingControl" ? K : B;
      CHECK(r.event(uuid, service, body).find("HTTP/1.1 200 ") == 0);
    }
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.ctl.snapshot().favorites_for(K).size() == 6);
  CHECK(r.count(B, "ListAlarms") == alarms && r.count(B, "Browse") == favorites_read);
  CHECK(r.room(B).volume == 40 && r.group(K).group_volume == 30 && r.group(K).title == "First");
  // The events of the group each count as a change; no other one does.
  CHECK(r.ctl.version() == version + 6 && !r.logged("Could not read an event"));
}

// A speaker that is no coordinator (any more) still sends an event for its
// group, and one that is in no room list sends one: they change nothing.
void test_events_with_no_group() {
  Rig r;
  r.boot();
  const uint32_t version = r.ctl.version();
  const size_t groups = ControllerTest::raw_groups(r.ctl);
  for (const char *ip : {"10.0.0.2", "10.0.0.99"})
    for (Service service : {Service::AV_TRANSPORT, Service::GROUP_RENDERING_CONTROL}) {
      GenaEvent ev;
      ev.ip = ip;
      ev.service = service;
      ev.properties = {{"GroupVolume", "77"}};
      ev.last_change = {{"TransportState", "STOPPED", ""}, {"AlarmRunning", "1", ""}};
      ControllerTest::event(r.ctl, ev);
    }
  CHECK(r.ctl.version() == version && ControllerTest::raw_groups(r.ctl) == groups);
  CHECK(r.group(K).group_volume == 30 && r.group(K).play_state == PlayState::PLAYING && !r.group(K).alarm_running);
}

// The events of a household can come from a speaker that is not the one it is
// asked with: the room list tells the household.
void test_household_of_other_speaker() {
  Rig r;
  r.boot();
  const int read = r.count(B, "Browse"), other = r.count(O, "Browse");
  GenaEvent ev;
  ev.service = Service::CONTENT_DIRECTORY;
  ev.properties = {{"FavoritesUpdateID", "new,1"}};
  ev.ip = "10.0.0.99";  // in no list
  ControllerTest::event(r.ctl, ev);
  CHECK(!r.logged("Favorites changed"));
  r.net.set_favorites(H1, {{"FV:2/9", "New", "x-sonosapi-stream:n"}});
  ev.ip = "10.0.0.3";
  ControllerTest::event(r.ctl, ev);
  CHECK(r.logged("Favorites changed"));
  r.step();
  CHECK(r.count(B, "Browse") > read && r.count(O, "Browse") == other);
  CHECK(r.ctl.snapshot().favorites_for(K).size() == 1 && r.ctl.snapshot().favorites_for(O).size() == 1);
}

std::string room_list(const std::vector<std::pair<std::string, std::vector<fake::Speaker>>> &groups) {
  std::string out = "<ZoneGroupState><ZoneGroups>";
  for (const auto &g : groups) {
    out += "<ZoneGroup Coordinator=\"" + g.first + "\" ID=\"" + g.first + ":1\">";
    for (const auto &s : g.second)
      out += "<ZoneGroupMember UUID=\"" + s.uuid + "\" Location=\"http://" + s.ip +
             ":1400/xml/device_description.xml\" ZoneName=\"" + s.name + "\" BootSeq=\"33\"/>";
    out += "</ZoneGroup>";
  }
  return property("ZoneGroupState", out + "</ZoneGroups></ZoneGroupState>");
}

// A room list where the coordinator of a group is missing: its rooms and the
// other groups still work.
void test_group_without_coordinator() {
  Rig r;
  r.boot();
  r.event(B, "ZoneGroupTopology",
          room_list({{"RINCON_GONE", {r.net.get(B)}}, {K, {r.net.get(K)}}, {D, {r.net.get(D)}}}));
  CHECK(r.ctl.snapshot().rooms.size() == 4 && r.ctl.snapshot().groups.size() == 4);
  GroupState g = r.group("RINCON_GONE");
  CHECK(!g.members.empty() && g.members.back() == B && !g.subscribed && g.transport_state.empty());
  CHECK(r.group(K).subscribed && r.group(D).subscribed);
  // 2 for each of the 3 groups with a coordinator, 1 for each room, 3 for each household.
  CHECK(r.ctl.subscription_count() == 3 * 2 + 4 + 2 * 3);
  r.advance(10000);  // the poll of groups with no events
  r.ctl.set_room_volume(B, 12);
  CHECK(r.until([](const State &s) { return known(s.room(B)).volume == 12; }));
  CHECK(r.net.get(B).volume == 12);
}

// The volume of a room that is not in the list (any more) cannot be set. When
// the room is back, it can.
void test_volume_after_room_was_gone() {
  Rig r;
  r.boot();
  r.event(B, "ZoneGroupTopology", room_list({{K, {r.net.get(K), r.net.get(B)}}}));
  CHECK(r.ctl.snapshot().room(D) == nullptr);
  r.ctl.set_room_volume(D, 11);
  r.ctl.set_group_volume(D, 11);
  r.step();
  CHECK(r.changed(Change::COMMAND_FAILED, D) && r.failure(D) == "SetVolume: unknown speaker");
  r.net.send_topology(H1);
  CHECK(r.until([](const State &s) { return s.room(D) != nullptr && s.group(D) != nullptr; }));
  r.settle();
  CHECK(r.net.get(D).volume == 20);  // not the old value
  r.ctl.set_room_volume(D, 33);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 33; }));
  r.ctl.set_group_volume(D, 44);
  CHECK(r.until([](const State &s) { return known(s.room(D)).volume == 44; }));
}

// ---- Reads that fail ----

// The volume is read, and then the speaker is silent: the mute stays as it was.
void test_mute_not_read() {
  Rig r;
  r.net.with(D, [](fake::Speaker &s) { s.mute = true; });
  r.boot();
  CHECK(r.room(D).mute && r.room(D).volume == 20);
  r.net.with(D, [](fake::Speaker &s) {
    s.mute = false;
    s.volume = 33;
  });
  r.silent = "10.0.0.3";
  r.replies = 1;
  r.advance(28000);  // a quiet room is asked after 30 s
  CHECK(r.wait(10, [](const State &s) { return known(s.room(D)).volume == 33; }) > 0);
  CHECK(r.room(D).mute && r.room(D).online && r.room(D).volume_available);
  r.silent.clear();
  CHECK(r.wait(20, [](const State &s) { return !known(s.room(D)).mute; }) > 0);
}

// The favorites change while one of them plays: only that group changes.
void test_playing_favorite_new_id() {
  Rig r;
  r.boot();
  r.ctl.play_favorite(D, "FV:2/1");
  CHECK(r.until([](const State &s) { return known(s.group(D)).playing_favorite == "FV:2/1"; }));
  r.settle();
  r.changes.clear();
  r.net.set_favorites(H1, {{"FV:2/20", "Radio One", RADIO}});
  CHECK(r.until([](const State &s) { return known(s.group(D)).playing_favorite == "FV:2/20"; }));
  CHECK(r.changed(Change::FAVORITES, H1) && r.changed(Change::GROUP, D) && !r.changed(Change::GROUP, K));
}

void test_alarm_list_not_read() {
  Rig r;
  r.boot();
  r.net.with(B, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "ListAlarms";
  });
  r.net.set_alarms(H1, {{"11", "09:00:00", D}});
  CHECK(r.until([&](const State &) { return r.logged("Alarms from 10.0.0.2: "); }));
  // The old list stays.
  r.net.start_alarm(K, "11");
  CHECK(r.until([](const State &s) { return known(s.group(K)).alarm_running; }));
  CHECK(r.group(K).alarm.start_time == "07:00:00" && r.group(K).alarm.room_label == "Bath");
}

// An alarm rings, and the speaker does not say which: it shows with the name
// of the room, and can be stopped.
void test_alarm_without_details() {
  Rig r;
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetRunningAlarmProperties";
  });
  r.net.start_alarm(D, "11");
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm_running; }));
  CHECK(r.logged("Running alarm on 10.0.0.3: ") && r.changed(Change::ALARM_STARTED, D));
  GroupState g = r.group(D);
  CHECK(g.alarm.id.empty() && g.alarm.start_time.empty() && g.alarm.room_uuid == D && g.alarm.room_label == "Den");
  r.ctl.stop_alarm(D);
  CHECK(r.until([](const State &s) { return !known(s.group(D)).alarm_running; }));
}

// ---- Subscriptions ----

void test_subscribe_errors() {
  Rig r;
  GenaClient gena;
  std::string err;
  CHECK(!gena.subscribe("10.0.0.3", Service::RENDERING_CONTROL, &err) && err == "NOTIFY server not started");
  CHECK(!gena.subscribe("10.0.0.3", Service::RENDERING_CONTROL));
  CHECK(gena.start(0));
  CHECK(!gena.subscribe("kitchen", Service::RENDERING_CONTROL, &err) && err == "no local address for kitchen");
  CHECK(!gena.subscribe("kitchen", Service::RENDERING_CONTROL));
  CHECK(r.asked.empty() && gena.count() == 0);
}

// A subscription is renewed before the time that the speaker gave ends: 60 s
// for a long one, a fifth for a short one. No number: the time that was asked for.
void test_renewal_times() {
  Rig r;
  for (const auto &t : std::vector<std::pair<std::string, int>>{
           {"Second-1800", 1740}, {"Second-100", 80}, {"infinite", 1140}, {"Second-x", 1140}, {"Second-0", 1140}}) {
    r.net.with(D, [&](fake::Speaker &s) { s.grant = t.first; });
    GenaClient gena;
    CHECK(gena.start(0));
    gena.set_callback_host("127.0.0.1");
    CHECK(gena.subscribe("10.0.0.3", Service::RENDERING_CONTROL));
    for (int i = 0; i < 2; i++) {  // a renewal gives a new time
      r.asked.clear();
      r.advance(t.second * 1000 - 1);
      gena.poll(0, nullptr);
      CHECK(r.asked["10.0.0.3"] == 0);
      r.advance(1);
      gena.poll(0, nullptr);
      CHECK(r.asked["10.0.0.3"] == 1 && gena.count() == 1);
    }
    gena.stop();
  }
}

// ---- The full read in parts ----

// A port that another program has: no events, and all groups are polled.
struct TakenPort {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  uint16_t port = 0;
  TakenPort() {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    socklen_t len = sizeof(a);
    CHECK(::bind(this->fd, reinterpret_cast<sockaddr *>(&a), len) == 0 && ::listen(this->fd, 1) == 0);
    ::getsockname(this->fd, reinterpret_cast<sockaddr *>(&a), &len);
    this->port = ntohs(a.sin_port);
  }
  ~TakenPort() { ::close(this->fd); }
};

// Runs `work` with a pause from a person at every 23rd request, and returns
// the most requests that one of them waited for. `taps`: how many there were.
template<typename F> int longest_wait(Rig &r, const std::string &coordinator, int &taps, F work) {
  r.net.take_calls();
  std::vector<size_t> at;  // the requests before each tap
  size_t requests = 0;
  r.on_request = [&] {
    if (requests++ % 23 == 11) {
      at.push_back(requests - 1);
      r.ctl.pause(coordinator);
    }
  };
  work();
  r.on_request = nullptr;
  const auto calls = r.net.take_calls();
  CHECK(calls.size() == requests);
  if (calls.size() != requests) {  // say why, for a computer that nobody can look at
    printf("  %d requests, %d arrived\n", static_cast<int>(requests), static_cast<int>(calls.size()));
    for (size_t i = r.log.size() - std::min<size_t>(r.log.size(), 40); i < r.log.size(); i++)
      printf("  log: %s\n", r.log[i].c_str());
  }
  size_t longest = 0;
  taps = 0;
  if (calls.size() != requests)
    return -1;  // a request did not arrive, so the places do not fit
  for (size_t from : at) {
    const auto to = std::find(calls.begin() + static_cast<long>(from), calls.end(), "Pause");
    if (to == calls.end())
      continue;  // after the end
    taps++;
    longest = std::max(longest, static_cast<size_t>(to - calls.begin()) - from);
  }
  return static_cast<int>(longest);
}

long count_of(const std::vector<std::string> &calls, const char *action) {
  return std::count(calls.begin(), calls.end(), action);
}

// 9 requests read one group.
void test_read_command() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.advance(300000);
  int taps = 0;
  const int wait = longest_wait(r, r.uuids[0], taps, [&] { r.step(); });
  printf("  %d commands, at most %d requests before one\n", taps, wait);
  CHECK(taps >= 20 && wait <= 9);
}

// The first start: the read, then the subscriptions.
// A song with a picture on another server: its address arrives as it is.
void test_song_picture() {
  Rig r;
  r.boot();
  const std::string art = "http://x/a?b=1&c=2";
  r.net.play_queue(D, {{"New", "Ann", "LP", "x-sonos-http:9", art}}, 0);
  r.settle();
  CHECK(r.group(D).title == "New" && r.group(D).art_url == art);
}

void test_start_command() {
  Rig r(TwoHouseholds{LARGE});
  while (r.group(r.uuids[0]).transport_state.empty())
    r.one();
  int taps = 0, wait = longest_wait(r, r.uuids[0], taps, [&] {
    while (r.ctl.subscription_count() <= 6)  // the ones for the lists come before the read
      r.one();
  });
  printf("  read: %d commands, at most %d requests before one\n", taps, wait);
  CHECK(taps >= 20 && wait <= 9);
  wait = longest_wait(r, r.uuids[1], taps, [&] { r.step(); });
  printf("  subscriptions: %d commands, at most %d requests before one\n", taps, wait);
  CHECK(taps >= 6 && wait <= 9 && r.ctl.subscription_count() == LARGE_SUBS);
}

// All rooms join one group, then each one leaves: the old subscriptions end,
// and the new groups are read and subscribed.
void test_regroup_command() {
  Rig r(LARGE);
  r.boot();
  const auto rooms = r.ctl.snapshot().rooms;
  auto regroup = [&](bool together) {
    for (const auto &x : rooms)
      r.net.with(x.uuid, [&](fake::Speaker &s) { s.coordinator = together ? rooms[0].uuid : x.uuid; });
    r.net.send_topology(rooms[0].household_id);
    CHECK(r.until([&](const State &s) { return s.groups.size() == (together ? 1 : rooms.size()); }));
    r.settle();
  };
  int taps = 0, wait = longest_wait(r, rooms[0].uuid, taps, [&] { regroup(true); });
  printf("  together: %d commands, at most %d requests before one\n", taps, wait);
  CHECK(taps >= 2 && wait <= 4 && r.net.subscriptions() == 2 + LARGE + 3);
  wait = longest_wait(r, rooms[0].uuid, taps, [&] { regroup(false); });
  printf("  apart: %d commands, at most %d requests before one\n", taps, wait);
  CHECK(taps >= 10 && wait <= 9 && r.net.subscriptions() == 3 * LARGE + 3);
  for (const auto &g : r.ctl.snapshot().groups)
    CHECK(g.title == "First" && g.subscribed);
}

// What a full read asks for, and when the first rooms are complete.
void test_read_requests() {
  Rig r(TwoHouseholds{LARGE});
  size_t requests = 0, second_list = 0, first_room = 0;
  r.on_request = [&] { requests++; };
  auto complete = [](const State &s, const std::string &u) {
    return s.room(u) != nullptr && s.room(u)->volume_available && !known(s.group(u)).title.empty();
  };
  for (int i = 0; i < 500 && r.ctl.subscription_count() <= 6; i++) {
    r.one();
    const State s = r.ctl.snapshot();
    if (second_list == 0 && s.room(r.uuids[LARGE]) != nullptr)
      second_list = requests;
    if (first_room == 0 && std::any_of(r.uuids.begin(), r.uuids.end(), [&](const auto &u) { return complete(s, u); }))
      first_room = requests;
  }
  printf("  rooms of the second household after %d requests, the first complete room after %d\n",
         static_cast<int>(second_list), static_cast<int>(first_room));
  CHECK(second_list == 5 && first_room <= 33);  // the second one is asked for its type
  r.step();
  const auto calls = r.net.take_calls();
  CHECK(calls.size() == requests && count_of(calls, "GetHouseholdID") == 2 && count_of(calls, "GetTransportInfo") == 2 * LARGE);
  CHECK(calls.size() == 2 + 1 + 2 * (1 + 1 + 4 + 12 * LARGE) + LARGE_SUBS && count_of(calls, "description") == 1);
  // The one after 5 minutes.
  r.settle();
  r.net.take_calls();
  r.advance(300000);
  // A step that wants to wait for an event waits its whole time here. Else it
  // would return at once when none can come, and the times would show nothing.
  event_can_come_for_test = nullptr;
  std::vector<int64_t> times;  // of each step
  do {
    // real time: the wait of a step is what this checks
    const int64_t t0 = real_ms();
    r.one();
    // real time: the same
    times.push_back(real_ms() - t0);
  } while (r.ctl.parts_left_for_test());
  r.on_request = nullptr;
  auto again = r.net.take_calls();
  // Not the probe that can come after it.
  while (!again.empty() && again.back().rfind("GetTransportInfo", 0) != 0 && count_of(again, "GetVolume") != 0)
    again.pop_back();
  CHECK(count_of(again, "GetTransportInfo") == 2 * LARGE && count_of(again, "GetRunningAlarmProperties") == 2 * LARGE);
  CHECK(again.size() == 2 * (1 + 1 + 4 + 9 * LARGE));
  std::sort(times.begin(), times.end());
  printf("  %d requests in %d steps\n", static_cast<int>(again.size()), static_cast<int>(times.size()));
  CHECK(times.size() > 2 * LARGE && times[times.size() / 2] < 150);  // a part does not wait 200 ms for an event
}

// A group goes away and a new one comes while the others are read.
void test_read_regroup() {
  Rig r(TwoHouseholds{LARGE});
  const std::string leaves = r.uuids[LARGE - 1], joins = r.uuids[20], other = r.uuids[21];
  r.net.with(leaves, [&](fake::Speaker &s) { s.coordinator = r.uuids[LARGE - 2]; });
  r.boot();
  CHECK(r.group(leaves).coordinator.empty());
  r.advance(300000);
  for (int i = 0; i < 12; i++)
    r.one();
  auto reads = [&](const std::string &u) { return r.count(u, "GetTransportInfo"); };
  const int before = reads(joins);
  r.net.with(joins, [&](fake::Speaker &s) { s.coordinator = other; });
  r.net.with(leaves, [&](fake::Speaker &s) { s.coordinator = s.uuid; });
  r.net.send_topology(r.net.get(leaves).household);
  CHECK(r.net.get(joins).calls.size() != 0 && reads(leaves) == 0);
  for (int i = 0; i < 20 && reads(leaves) == 0; i++)
    r.one();
  CHECK(reads(leaves) == 1 && reads(other) == 1);  // the new one comes before the rest
  r.step();
  CHECK(reads(leaves) == 1 && reads(other) == 2 && reads(joins) == before);
  CHECK(r.group(leaves).title == "First" && r.group(leaves).subscribed && r.group(joins).coordinator.empty());
  CHECK(!r.ctl.parts_left_for_test());
}

// A speaker changes while the controller reads it: its event comes after the
// old value, and is not kept waiting until the end of the read.
void test_read_event() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.advance(300000);
  const std::string u = r.uuids[2];
  const int reads = r.count(u, "GetGroupVolume");
  bool sent = false;
  r.on_request = [&] {
    if (!sent && r.count(u, "GetGroupVolume") == reads + 1) {  // it has given the old one
      sent = true;
      r.net.set_volume(u, 77);
      r.net.rename(u, "New name");
    }
  };
  for (int i = 0; i < 100 && !sent; i++)
    r.one();
  CHECK(r.until([&](const State &s) { (void) s; return r.net.idle(); }) && sent);
  CHECK(r.group(u).group_volume == 77 && r.room(u).volume == 77 && r.room(u).label == "New name");
  r.on_request = nullptr;

  // The same with single steps: before the last group is read.
  r.settle();
  r.advance(300000);
  for (int i = 0; i < 12; i++)
    r.one();
  const std::string last = r.uuids[2 * LARGE - 1];
  const int last_reads = r.count(last, "GetTransportInfo");
  r.net.play_track(u, 1);
  for (int i = 0; i < 40 && r.group(u).title != "Second"; i++)
    r.one();
  CHECK(r.group(u).title == "Second" && r.count(last, "GetTransportInfo") == last_reads);
  CHECK(r.ctl.parts_left_for_test());
}

void send_broken_event(Rig &r, const std::string &sid) {
  const int fd = fake::connect_local(r.ctl.event_port());
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: " + sid + "\r\nContent-Length: 500\r\n\r\ncut");
  ::close(fd);
}

// One in each step does not put the full read off for ever, and the reads do
// not pile up.
void test_unreadable_events() {
  Rig r;
  r.boot();
  const std::string sid = r.net.sid_of(K);
  const int reads = r.count(D, "GetTransportInfo");
  for (int s = 0; s < 60; s++) {
    send_broken_event(r, sid);
    r.step();
    r.advance(1000);
  }
  const int more = r.count(D, "GetTransportInfo") - reads;
  printf("  %d full reads in 60 s\n", more);
  CHECK(more >= 8 && more <= 12);
}

// Three of them during a full read: one more read, 5 s after its end.
void test_unreadable_in_read() {
  Rig r(TwoHouseholds{8});
  r.boot();
  r.advance(300000);
  const int reads = r.count(r.uuids[0], "GetTransportInfo");
  auto more = [&] { return r.count(r.uuids[0], "GetTransportInfo") - reads; };
  const std::string sid = r.net.sid_of(r.uuids[0]);
  for (int i = 0; i < 9; i++) {
    if (i % 3 == 0)
      send_broken_event(r, sid);
    r.one();
  }
  CHECK(r.ctl.parts_left_for_test() && r.logged("Could not read an event"));
  r.advance(6000);  // the read takes longer than the 5 s
  r.step();
  CHECK(more() == 1);
  r.advance(4900);
  r.step();
  CHECK(more() == 1);
  r.advance(100);
  r.step();
  CHECK(more() == 2);
  r.advance(200000);
  r.step();
  CHECK(more() == 2);
}

// hold() in the middle of a full read: nothing goes out, and then the rest.
// real time: the worker is a thread of its own, and hold() needs a clock that runs
void test_read_hold() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.advance(300000);
  g_started = real_ms();
  clock_for_test = running_clock;
  std::atomic<int> requests{0};
  std::atomic<bool> run{true};
  r.on_request = [&] { requests++; };
  std::thread worker([&] {
    while (run)
      r.ctl.step();
  });
  const int64_t end = real_ms() + 20000;
  while (requests < 50 && real_ms() < end)
    std::this_thread::yield();
  CHECK(r.ctl.hold(true));
  const int held = requests;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(requests == held && held < 300);
  r.ctl.hold(false);
  const int all = 2 * (1 + 1 + 4 + 9 * LARGE);
  while (requests < all && real_ms() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  run = false;
  worker.join();
  r.on_request = nullptr;
  for (const auto &u : r.uuids)
    CHECK(r.count(u, "GetTransportInfo") == 2);
}

// stop() in the middle of the first one: the next start reads everything.
void test_read_stop() {
  Rig r(TwoHouseholds{8});
  for (int i = 0; i < 12; i++)
    r.one();
  CHECK(r.ctl.parts_left_for_test() && r.group(r.uuids[15]).title.empty());
  r.ctl.stop();
  CHECK(r.net.subscriptions() == 0);
  r.boot();
  CHECK(r.count(r.uuids[0], "GetTransportInfo") == 2);
  const State s = r.ctl.snapshot();
  CHECK(s.groups.size() == 16 && r.net.subscriptions() == 2 * (3 * 8 + 3));
  for (const auto &u : r.uuids)
    CHECK(known(s.group(u)).title == "First" && known(s.group(u)).subscribed && known(s.room(u)).volume == 20);
}

// The speaker that gives the lists dies: another one of the household gives
// them, and its events, at the first failure.
void test_household_speaker_dies() {
  Rig r;
  r.boot();
  const std::string first = r.net.alive()[0].first, ip = r.net.alive()[0].second;
  CHECK(r.net.get(first).household == H1);
  r.net.with(first, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  r.net.set_favorites(H1, {{"FV:2/9", "Nine", "x-sonosapi-stream:s9"}});  // its last event
  r.settle();
  CHECK(r.ctl.snapshot().favorites_for(D).size() == 1 && r.logged("The lists of the household come from"));
  printf("  %d requests to the dead speaker\n", r.asked[ip]);
  CHECK(r.asked[ip] <= 4);
  r.net.set_alarms(H1, {{"15", "05:00:00", D}});
  r.net.rename(D, "Study");
  CHECK(r.until([](const State &s) { return known(s.room(D)).label == "Study"; }));
  r.settle();
  r.net.start_alarm(D, "15");
  CHECK(r.until([](const State &s) { return known(s.group(D)).alarm_running; }) && r.group(D).alarm.start_time == "05:00:00");
}

// In the middle of the read, after the room list.
void test_household_speaker_dies_in_read() {
  Rig r;
  const std::string first = r.net.alive()[0].first;
  r.on_request = [&] {
    if (r.count(first, "GetZoneGroupState") == 1 && !r.net.get(first).dead)
      r.net.with(first, [](fake::Speaker &s) { s.dead = true; });
  };
  r.boot();
  r.on_request = nullptr;
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.ctl.snapshot().favorites_for(D).size() == 6);
  CHECK(r.group(D).subscribed && r.group(D).title == r.net.get(D).meta);
}

// Nobody of the household answers: the tries end.
void test_household_silent() {
  Rig r;
  r.boot();
  r.advance(300000);
  r.silence_ms = 4000;
  for (const auto &u : {K, B, D, L})
    r.net.with(u, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  int steps = 0;
  int64_t longest = 0;
  do {
    const int64_t t = g_now;
    r.one();
    longest = std::max<int64_t>(longest, g_now - t);
  } while (r.ctl.parts_left_for_test() && ++steps < 200);
  int asked = 0;
  for (const char *ip : {"10.0.0.1", "10.0.0.2", "10.0.0.3", "10.0.0.5"})
    asked += r.asked[ip];
  printf("  %d requests, %d steps, the longest %lld ms\n", asked, steps, static_cast<long long>(longest));
  CHECK(steps < 100 && asked <= 12 && longest <= 4000);
}

// In a large household 3 speakers are asked for the lists, not all of them.
void test_household_silent_large() {
  Rig r(TwoHouseholds{16});
  r.boot();
  r.wait(290, [](const State &) { return false; }, 5);
  for (int i = 0; i < 16; i++)
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  r.advance(10000);
  int before_groups = 0;
  const int reads = r.count(r.uuids[16], "GetZoneGroupState");
  for (int i = 0; i < 50 && r.count(r.uuids[16], "GetZoneGroupState") == reads; i++)
    r.one();
  for (const auto &a : r.asked)
    before_groups += a.first.rfind("10.0.1.", 0) == 0 ? a.second : 0;
  printf("  %d requests for the room list\n", before_groups);
  CHECK(before_groups == 3);
}

// Lists that were never read come a minute later, without a full read, and
// the tries end after 3.
void test_lists_never_read() {
  Rig r;
  for (const auto &u : {K, B, D, L, std::string("RINCON_D2"), std::string("RINCON_L2")})
    r.net.with(u, [](fake::Speaker &s) {
      s.fault = fake::Fault::UPNP;
      s.fault_action = "Browse";
    });
  r.boot();
  CHECK(r.ctl.snapshot().favorites_for(K).empty() && r.ctl.snapshot().favorites_for(O).size() == 1);
  const std::string speaker = r.net.alive()[0].first;
  const int reads = r.count(D, "GetTransportInfo"), alarms = r.count(speaker, "ListAlarms");
  for (int i = 1; i <= 3; i++) {
    r.advance(59000);
    r.step();
    CHECK(r.count(speaker, "Browse") == i);
    r.advance(1000);
    r.step();
    CHECK(r.count(speaker, "Browse") == i + 1);
  }
  r.advance(100000);
  r.step();
  CHECK(r.count(speaker, "Browse") == 4 && r.count(D, "GetTransportInfo") == reads && r.count(speaker, "ListAlarms") == alarms);
  r.advance(20000);  // the full read
  r.step();
  CHECK(r.count(speaker, "Browse") == 5 && r.count(D, "GetTransportInfo") == reads + 1);
  for (const auto &p : r.net.alive())
    r.net.with(p.first, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  r.advance(60000);
  r.step();
  CHECK(r.ctl.snapshot().favorites_for(K).size() == 6);
  r.advance(60000);
  r.step();
  CHECK(r.count(speaker, "Browse") == 7);  // two pages
}

// Too little RAM is no reason for that.
void test_lists_no_ram() {
  Rig r;
  {
    memory_for_test = [](size_t block, size_t) { return block != 8 * sizeof(Favorite); };
    r.boot();
    memory_for_test = nullptr;
  }
  CHECK(r.logged("not enough RAM") && r.ctl.snapshot().favorites_for(K).empty());
  r.net.take_calls();
  r.advance(120000);
  r.step();
  CHECK(count_of(r.net.take_calls(), "Browse") == 0);
}

// Three silent speakers, and a full read that starts 30 s before the first
// renewal: no subscription ends.
void test_read_before_renewals() {
  Rig r(TwoHouseholds{LARGE});
  // The clock jumps, and no room was asked in that time.
  ControllerTest::config(r.ctl).offline_after_ms = 100000000;
  r.answer_ms = 50;
  int64_t first = 0;
  while (first == 0) {
    const int64_t t = g_now;
    r.one();
    if (r.ctl.subscription_count() > 6)  // the ones for the lists are due earlier
      first = t;
  }
  r.boot();
  r.silence_ms = 4000;
  g_now = first + (1140 - 30) * 1000;
  std::set<std::string> gone;
  for (int i : {5, 25, 45}) {
    gone.insert(r.net.get(r.uuids[i]).ip);
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
  }
  const int reads = r.count(r.uuids[63], "GetTransportInfo");
  r.net.take_calls();
  int renewed = 0;
  int64_t longest = 0;
  for (int i = 0; i < 600 && renewed < LARGE_SUBS - 9; i++) {
    const int64_t t = g_now;
    r.one();
    longest = std::max<int64_t>(longest, g_now - t);
    const auto calls = r.net.take_calls();
    renewed += static_cast<int>(count_of(calls, "RENEW"));
    if (calls.empty() && g_now == t)
      r.advance(1000);
  }
  printf("  the last renewal %lld s after the first was due, the longest step %lld ms\n",
         static_cast<long long>((g_now - first) / 1000 - 1140), static_cast<long long>(longest));
  CHECK(renewed == LARGE_SUBS - 9 && g_now - first < 1200 * 1000 && longest < 4700);
  r.settle();
  CHECK(r.count(r.uuids[63], "GetTransportInfo") > reads);
  for (const auto &l : r.log)
    if (l.find("Lost the") != std::string::npos)
      CHECK(std::any_of(gone.begin(), gone.end(), [&](const std::string &ip) { return l.find(ip + ";") != std::string::npos; }));
  CHECK(r.ctl.subscription_count() == LARGE_SUBS - 9);
}

// The renewals become due in the middle of a full read: all of them come
// before the next part.
void test_renewals_in_read() {
  Rig r(TwoHouseholds{LARGE});
  r.boot();
  r.advance(1139 * 1000);
  for (int i = 0; i < 10; i++)
    r.one();
  CHECK(r.ctl.parts_left_for_test());
  r.net.take_calls();
  r.advance(2000);
  for (int i = 0; i < 200 && ControllerTest::renewal_due(r.ctl); i++)
    r.one();
  auto calls = r.net.take_calls();
  calls.resize(LARGE_SUBS - 1);  // the step with the last one can go on
  CHECK(calls == std::vector<std::string>(LARGE_SUBS - 1, "RENEW"));
  r.step();
  CHECK(r.count(r.uuids[63], "GetTransportInfo") == 2);
}

// Slow speakers: a part does not wait for 4 of their replies.
void test_subscribe_slow() {
  Rig r(TwoHouseholds{8});
  while (r.ctl.subscription_count() <= 6)  // the ones for the lists come before the read
    r.one();
  r.answer_ms = 150;
  r.net.take_calls();
  r.one();
  CHECK(r.net.take_calls() == std::vector<std::string>(2, "SUBSCRIBE"));
}

// A search that misses a household does not remove it while a room is online.
void test_search_misses_household() {
  Rig r;
  r.boot();
  const size_t subs = r.net.subscriptions();
  r.ctl.set_discover_for_test([] { return std::vector<DiscoveredPlayer>{{"10.0.0.3", D, ""}}; });
  const int office = r.count(O, "GetTransportInfo");
  r.wait(290, [](const State &) { return false; }, 10);  // with the probes
  r.net.take_calls();
  r.advance(10000);
  r.step();
  auto calls = r.net.take_calls();
  CHECK(count_of(calls, "UNSUBSCRIBE") == 0 && count_of(calls, "SUBSCRIBE") == 0 && r.net.subscriptions() == subs);
  CHECK(r.count(O, "GetTransportInfo") == office + 1);
  r.net.set_favorites(H2, {{"FV:2/9", "Nine", "x-sonosapi-stream:s9"}});
  CHECK(r.until([](const State &s) { return s.favorites_for(O)[0]->title == "Nine"; }));
  // All its rooms are offline: it goes, and comes back with the next answer.
  r.net.with(O, [](fake::Speaker &s) { s.dead = true; });
  SsdpNotify n;
  n.uuid = O;
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  auto next_read = [&] { r.wait(300, [](const State &) { return false; }, 10); };
  next_read();
  CHECK(ControllerTest::households(r.ctl) == 1);
  r.net.with(O, [](fake::Speaker &s) { s.dead = false; });
  r.ctl.set_discover_for_test([] {
    return std::vector<DiscoveredPlayer>{{"10.0.0.3", D, ""}, {"10.0.0.7", O, ""}};
  });
  next_read();
  r.settle();
  CHECK(ControllerTest::households(r.ctl) == 2 && r.ctl.subscription_count() == subs && r.group(O).subscribed);
}

// The speakers that give the lists of two households change their addresses:
// each household asks one of its own.
void test_households_swap_addresses() {
  Rig r;
  r.boot();
  CHECK(r.net.alive()[0].first == B);
  r.net.with(B, [](fake::Speaker &s) { s.ip = "10.0.0.7"; });
  r.net.with(O, [](fake::Speaker &s) { s.ip = "10.0.0.2"; });
  r.advance(300000);
  r.step();
  CHECK(r.room(B).household_id == H1 && r.room(O).household_id == H2 && r.ctl.snapshot().rooms.size() == 5);
  CHECK(r.room(B).ip == "10.0.0.7" && r.room(O).ip == "10.0.0.2");
  CHECK(r.ctl.snapshot().favorites_for(O).size() == 1 && r.ctl.snapshot().favorites_for(K).size() == 6);
}

// Two of the same household say they are players, and the first one is dead:
// the other one gives the rooms.
void test_first_player_dead() {
  Rig r;
  r.net.with(B, [](fake::Speaker &s) { s.dead = true; });
  r.ctl.set_discover_for_test([] { return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, H1}, {"10.0.0.1", K, H1}}; });
  r.boot();
  CHECK(r.ctl.snapshot().rooms.size() == 4 && r.group(K).title == "First" && r.asked["10.0.0.2"] <= 6);
}

// A room that goes offline before its first read: its return reads it, also
// if its volume is fixed.
void test_new_room_offline() {
  TakenPort taken;  // an event would say that it is fixed
  Rig r;
  ControllerTest::config(r.ctl).event_port = taken.port;
  r.one();
  r.one();
  CHECK(r.ctl.snapshot().rooms.size() == 4 && r.count(L, "GetVolume") == 0);
  r.net.with(L, [](fake::Speaker &s) { s.dead = true; });
  SsdpNotify n;
  n.uuid = L;
  n.ip = "10.0.0.5";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.asked.clear();
  r.step();
  CHECK(r.asked["10.0.0.5"] == 0 && !r.room(L).online);
  r.net.with(L, [](fake::Speaker &s) { s.dead = false; });
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.settle();
  CHECK(r.room(L).fixed_volume && r.room(L).volume_available);
}

// Players with no answer about their household: one is asked before the
// groups are read, the others after that.
void test_silent_lookups() {
  Rig r;
  r.ctl.set_discover_for_test([] {
    return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""},          {"10.9.9.1", "RINCON_X1", ""},
                                         {"10.9.9.2", "RINCON_X2", ""}, {"10.9.9.3", "RINCON_X3", ""},
                                         {"10.0.0.7", O, ""}};
  });
  bool early = true;
  int silent = 0;
  for (int i = 0; i < 200 && (i == 0 || r.ctl.parts_left_for_test()); i++) {
    r.one();
    if (early && !r.group(K).title.empty() && r.count(D, "GetTransportInfo") == 1 && r.count(L, "GetTransportInfo") == 1) {
      early = false;
      silent = r.asked["10.9.9.1"] + r.asked["10.9.9.2"] + r.asked["10.9.9.3"];
    }
  }
  CHECK(!early && silent == 1);
  CHECK(r.asked["10.9.9.1"] == 1 && r.asked["10.9.9.2"] == 1 && r.asked["10.9.9.3"] == 1);
  CHECK(r.group(O).subscribed && r.ctl.snapshot().rooms.size() == 5);
}

// An offline coordinator gets no request in a full read, and its return reads it.
void test_read_offline_group() {
  Rig r;
  r.boot();
  SsdpNotify n;
  n.uuid = D;
  n.ip = "10.0.0.3";
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.ctl.set_discover_for_test([] { return std::vector<DiscoveredPlayer>{{"10.0.0.1", K, ""}, {"10.0.0.7", O, ""}}; });
  const int reads = r.count(D, "GetTransportInfo");
  r.wait(290, [](const State &) { return false; }, 10);
  r.advance(10000);
  r.one();
  while (r.ctl.parts_left_for_test())
    r.one();
  CHECK(r.count(D, "GetTransportInfo") == reads && r.count(L, "GetTransportInfo") == 2);
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.step();
  CHECK(r.count(D, "GetTransportInfo") == reads + 1);
}

// One round of the poll takes longer than its 10 s. The rooms still get their
// probes in between, and a silent member of a group goes offline.
void test_poll_and_probes() {
  TakenPort taken;
  Rig r(TwoHouseholds{LARGE});
  ControllerTest::config(r.ctl).event_port = taken.port;
  const std::string member = r.uuids[40];
  r.net.with(member, [&](fake::Speaker &s) { s.coordinator = r.uuids[39]; });
  r.answer_ms = 50;
  r.silence_ms = 4000;
  // Not boot(): each room gets a probe in about 125 s here, so how many fit in
  // the 200 s below depends on when they begin.
  r.step();
  r.settle();
  CHECK(r.ctl.event_port() == 0 && r.ctl.subscription_count() == 0);
  std::vector<int> probes;
  for (const auto &u : r.uuids)
    probes.push_back(r.count(u, "GetVolume"));
  const int reads = r.count(r.uuids[0], "GetTransportInfo");
  int taps = 0;
  const int wait = longest_wait(r, r.uuids[0], taps, [&] {
    for (const int64_t end = g_now + 200000; g_now < end; r.advance(200))
      r.one();
  });
  int least = 1000;
  for (size_t i = 0; i < probes.size(); i++)
    least = std::min(least, r.count(r.uuids[i], "GetVolume") - probes[i]);
  printf("  %d rounds of the poll and at least %d probes of each room in 200 s; %d requests before a command\n",
         r.count(r.uuids[0], "GetTransportInfo") - reads, least, wait);
  CHECK(least >= 2 && taps > 20 && wait <= 18);  // the command reads its group too
  CHECK(r.count(r.uuids[1], "GetTransportInfo") >= 3);
  r.net.with(member, [](fake::Speaker &s) { s.dead = true; });
  int s = 0;
  for (; s < 120000 && r.room(member).online; s += 200) {
    r.advance(200);
    r.one();
  }
  CHECK(!r.room(member).online && r.room(r.uuids[39]).online);
}

// What counts as subscribed is right after each part of the pass. A room that
// returns in the middle does not start the pass again.
void test_subscriptions_in_parts() {
  Rig r(TwoHouseholds{LARGE});
  const std::string refuses = r.uuids[0], returns = r.uuids[50];
  r.net.with(refuses, [](fake::Speaker &s) { s.refuse_subscribe = true; });
  while (r.ctl.subscription_count() <= 6)  // the ones for the lists come before the read
    r.one();
  size_t parts = 0, some = 0;
  bool returned = false;
  while (r.ctl.parts_left_for_test() && parts < 200) {
    const State s = r.ctl.snapshot();
    size_t subscribed = 0;
    for (const auto &g : s.groups) {
      const int events = r.count(g.coordinator, "SUBSCRIBE");
      subscribed += g.subscribed;
      CHECK(g.subscribed == ControllerTest::has_events(r.ctl, g.coordinator));
      CHECK(!g.subscribed || events >= 2);
    }
    CHECK(ControllerTest::rooms_subscribed(r.ctl) == ControllerTest::rooms_with_events(r.ctl));
    some += subscribed > 0 && subscribed < s.groups.size() - 1;
    if (++parts == 5) {
      r.leave_and_return(returns, r.net.get(returns).ip);
      returned = true;
    }
    r.one();
    if (parts == 5)
      CHECK(r.group(returns).subscribed);
  }
  CHECK(returned && parts >= (LARGE_SUBS - 6) / 4 - 2 && some > 10);
  CHECK(r.count(refuses, "SUBSCRIBE") <= 6);  // each one once: 2 as a group, 1 as a room, 3 for the household
  CHECK(!r.group(refuses).subscribed && r.group(returns).subscribed);
}

// The event about new favorites asks for nothing: a part reads them.
void test_favorites_event_marks() {
  Rig r;
  r.boot();
  r.net.set_favorites(H1, {{"FV:2/9", "Nine", "x-sonosapi-stream:s9"}});
  while (!r.net.idle())
    r.one();
  r.step();
  r.net.take_calls();
  GenaEvent ev;
  ev.ip = r.net.alive()[0].second;
  ev.service = Service::CONTENT_DIRECTORY;
  ev.properties = {{"FavoritesUpdateID", "RINCON_K,99"}};
  ControllerTest::event(r.ctl, ev);
  CHECK(r.net.take_calls().empty() && ControllerTest::marks(r.ctl));
  r.one();
  CHECK(count_of(r.net.take_calls(), "Browse") == 1 && !ControllerTest::marks(r.ctl));
}

// The favorites and the groups change while the first read goes on: the
// events for the lists are there before it.
void test_change_in_first_read() {
  Rig r(TwoHouseholds{8});
  while (r.group(r.uuids[0]).title.empty())
    r.one();
  CHECK(r.ctl.subscription_count() == 6 && r.group(r.uuids[15]).title.empty());
  r.net.set_favorites("Sonos_S1", {{"FV:2/9", "Nine", "x-sonosapi-stream:s9"}});
  r.net.rename(r.uuids[1], "New name");
  for (int i = 0; i < 400 && !r.net.idle(); i++) {
    // real time: the fake speakers send their events in real time
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (i % 100 == 99)
      r.one();
  }
  for (int i = 0; i < 4; i++)
    r.one();
  CHECK(r.room(r.uuids[1]).label == "New name" && r.group(r.uuids[15]).title.empty());
  r.settle();
  CHECK(r.ctl.snapshot().favorites_for(r.uuids[0]).size() == 1);
}

// 70 favorites are one part of 14 requests.
void test_many_favorites() {
  Rig r;
  std::vector<fake::Favorite> many;
  for (int i = 0; i < 70; i++)
    many.push_back({"FV:2/" + std::to_string(i), "Radio", "x-sonosapi-stream:n" + std::to_string(i)});
  r.net.set_favorites(H1, many);
  r.boot();
  r.advance(300000);
  int taps = 0;
  size_t most = 0;
  r.net.take_calls();
  for (int i = 0; i < 100 && (i == 0 || r.ctl.parts_left_for_test()); i++, taps++) {
    r.one();
    most = std::max(most, r.net.take_calls().size());
  }
  printf("  at most %d requests in a step\n", static_cast<int>(most));
  CHECK(most == 14 && r.ctl.snapshot().favorites_for(K).size() == 70);
}

std::vector<fake::Favorite> favorites_from(int first, int count) {
  std::vector<fake::Favorite> out;
  for (int i = first; i < first + count; i++)
    out.push_back({"FV:2/" + std::to_string(i), "Fav " + std::to_string(i), "x-sonosapi-stream:n" + std::to_string(i)});
  return out;
}

// A read that takes too long: the first ones, when there is no whole list.
void test_slow_favorites() {
  Rig r;
  r.net.set_favorites(H1, favorites_from(0, 250));
  r.answer_ms = 700;
  r.boot();
  auto shown = [&] { return r.ctl.snapshot().favorites_for(K).size(); };
  CHECK(shown() == 215 && r.logged("the first 215 of 250"));
  // Still too long: the new ones.
  r.net.set_favorites(H1, favorites_from(1, 250));
  CHECK(r.until([](const State &s) { return s.favorites_for(K)[0]->id == "FV:2/1"; }));
  CHECK(shown() == 215);
  r.answer_ms = 0;
  r.net.set_favorites(H1, favorites_from(0, 250));
  CHECK(r.until([&](const State &) { return shown() == 250; }));
  // A whole list stays.
  r.answer_ms = 700;
  r.log.clear();
  r.net.set_favorites(H1, favorites_from(1, 250));
  CHECK(r.until([&](const State &) { return r.logged("does not end"); }));
  CHECK(shown() == 250);
}

// ---- The search for players ----

std::atomic<int> g_speed{10};  // of the clock in SearchNet

// A socket that gets the questions of the search, and a clock that runs.
struct SearchNet {
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  uint16_t port = 0;
  std::vector<bool> questions;  // true: mDNS
  std::string answer;           // to SSDP
  // real time: a search waits at its socket in real time
  static int64_t clock() { return g_now + g_speed * (real_ms() - g_started); }

  explicit SearchNet(Rig &r) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(a);
    CHECK(::bind(this->fd, reinterpret_cast<sockaddr *>(&a), len) == 0);
    ::getsockname(this->fd, reinterpret_cast<sockaddr *>(&a), &len);
    this->port = ntohs(a.sin_port);
    set_udp_route_for_test([this](std::string &host, uint16_t &to) {
      host = "127.0.0.1";
      to = this->port;
    });
    r.ctl.set_discover_for_test(nullptr);
    // real time: the start of clock()
    g_started = real_ms();
    g_speed = 10;
    clock_for_test = clock;
  }
  ~SearchNet() {
    no_search();
    ::close(this->fd);
  }
  // Takes the questions that came, and answers.
  void poll() {
    char buf[1024];
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    ssize_t n;
    while ((n = ::recvfrom(this->fd, buf, sizeof(buf), MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &len)) > 0) {
      const bool ssdp = std::string(buf, static_cast<size_t>(n)).compare(0, 8, "M-SEARCH") == 0;
      this->questions.push_back(!ssdp);
      if (ssdp && !this->answer.empty())
        ::sendto(this->fd, this->answer.data(), this->answer.size(), 0, reinterpret_cast<sockaddr *>(&from), len);
    }
  }
};

const std::string KITCHEN_ANSWER =
    "HTTP/1.1 200 OK\r\nLOCATION: http://10.0.0.1:1400/xml/device_description.xml\r\n"
    "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\nUSN: uuid:RINCON_K::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
    "X-RINCON-HOUSEHOLD: Sonos_H1\r\n\r\n";

// No player: the next search starts at once. One comes, and it is found.
void test_search_again() {
  Rig r;
  SearchNet s(r);
  const int64_t t0 = SearchNet::clock();
  while (s.questions.size() < 9 && SearchNet::clock() - t0 < 100000) {
    r.one();
    s.poll();
  }
  const int64_t ms = SearchNet::clock() - t0;
  printf("  the third search began after %lld ms\n", static_cast<long long>(ms));
  s.questions.resize(9);
  CHECK(s.questions == (std::vector<bool>{true, true, false, false, true, true, false, false, true}));
  CHECK(ms >= 8000 && ms < 16000);
  s.answer = KITCHEN_ANSWER;
  for (int i = 0; i < 400 && r.ctl.snapshot().rooms.empty(); i++) {
    r.one();
    s.poll();
  }
  CHECK(r.ctl.snapshot().rooms.size() == 4);
}

// Commands run while the search of a full read goes on.
void test_search_command() {
  Rig r;
  r.boot();
  SearchNet s(r);
  r.advance(300000);
  g_speed = 1;
  int searching = 0, wait = 0;
  for (int i = 0; i < 400 && (i == 0 || ControllerTest::searching(r.ctl)); i++) {
    const int before = r.count(K, "Pause");
    if (i > 0 && ControllerTest::searching(r.ctl)) {
      r.ctl.pause(K);
      searching++;
      r.one();
      wait += r.count(K, "Pause") != before + 1;
    } else {
      r.one();
    }
    s.poll();
  }
  printf("  %d commands in the search\n", searching);
  CHECK(searching >= 10 && wait == 0);
  r.step();
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.net.subscriptions() == r.ctl.subscription_count());
}

// No network, or hold(), in the middle of a search: it starts again.
void test_search_cut_off() {
  for (bool hold : {false, true}) {
    Rig r;
    SearchNet s(r);
    g_speed = 1;
    r.one();
    r.one();
    s.poll();
    CHECK(s.questions == std::vector<bool>{true});
    if (hold) {
      std::atomic<bool> held{false};
      std::thread other([&] {
        held = r.ctl.hold(true, 100000);
        r.ctl.hold(false);
      });
      // real time: the long limit of a wait for the other thread
      const int64_t end = real_ms() + 10000;
      // real time: the same
      while (!held && real_ms() < end)
        r.ctl.step();
      other.join();
      CHECK(held);
    } else {
      r.ctl.no_network();
      r.one();
    }
    s.poll();
    const int64_t t0 = SearchNet::clock();
    while (std::count(s.questions.begin(), s.questions.end(), false) == 0 && SearchNet::clock() - t0 < 60000) {
      r.one();
      s.poll();
    }
    CHECK(std::count(s.questions.begin(), s.questions.end(), true) == 3);  // two of a whole search, and the one before
  }
}

// Opens no more sockets while it exists.
struct NoSockets {
  rlimit old{};
  NoSockets() {
    CHECK(getrlimit(RLIMIT_NOFILE, &this->old) == 0);
    rlimit none = this->old;
    none.rlim_cur = 0;
    CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0);
  }
  ~NoSockets() { setrlimit(RLIMIT_NOFILE, &this->old); }
};

// No socket is free, with and without an event port: the steps still wait, and
// the search starts again every 2 s.
void test_search_no_socket() {
  for (bool port : {true, false}) {
    Rig r;
    SearchNet s(r);
    g_speed = 1;
    // Each step waits its whole time for an event, as on a device. Else it would
    // return at once, because the fake speakers have none to send.
    event_can_come_for_test = nullptr;
    if (port)
      r.ctl.start();
    int steps = 0;
    {
      NoSockets none;
      // real time: the steps in a fixed time are what this counts
      for (const int64_t end = real_ms() + 3000; real_ms() < end; steps++)
        r.one();
    }
    CHECK(steps > 1 && steps <= 16);
    const auto tries = std::count_if(r.log.begin(), r.log.end(), [](const auto &l) {
      return l == "Discovery: socket failed; trying again in 2 s";
    });
    CHECK(tries == 2);
    r.advance(2000);
    r.one();
    s.poll();
    CHECK(s.questions == std::vector<bool>{true});
  }
}

// The same after hold() or a network loss in the search of a later read: it
// does not wait for the next one, 5 minutes later.
void test_search_cut_no_socket() {
  Rig r;
  r.boot();
  SearchNet s(r);
  g_speed = 1;
  r.advance(300000);
  r.one();
  CHECK(ControllerTest::searching(r.ctl));
  r.ctl.no_network();
  {
    NoSockets none;
    r.one();
  }
  CHECK(!ControllerTest::searching(r.ctl) && r.logged("Discovery: socket failed; trying again in 2 s"));
  s.poll();
  s.questions.clear();
  r.one();
  CHECK(!ControllerTest::searching(r.ctl));
  r.advance(2000);
  r.one();
  s.poll();
  CHECK(ControllerTest::searching(r.ctl) && s.questions == std::vector<bool>{true});
}

// Favorite pictures wait for the end of a full read.
void test_busy() {
  Rig r;
  CHECK(!r.ctl.busy());
  r.one();
  CHECK(r.ctl.busy());
  r.boot();
  CHECK(!r.ctl.busy());
  r.advance(300000);
  r.one();
  CHECK(r.ctl.busy());
  r.step();
  CHECK(!r.ctl.busy());
}

#include "controller_systems.h"

#include "controller_follow.h"

#include "controller_inputs.h"

const Test TESTS[] = {
    {"search_no_socket", test_search_no_socket},
    {"search_cut_no_socket", test_search_cut_no_socket},
    {"busy", test_busy},
    {"systems_two_types", test_systems_two_types},
    {"systems_many", test_systems_many},
    {"systems_saved_stays", test_systems_saved_stays},
    {"systems_default_room_first", test_systems_default_room_first},
    {"systems_default_room_missing", test_systems_default_room_missing},
    {"systems_room_limit", test_systems_room_limit},
    {"systems_known_grows", test_systems_known_grows},
    {"systems_large_one", test_systems_large_one},
    {"systems_switch", test_systems_switch},
    {"systems_switch_silent", test_systems_switch_silent},
    {"systems_forget", test_systems_forget},
    {"systems_forget_other", test_systems_forget_other},
    {"systems_new_id", test_systems_new_id},
    {"systems_new_id_while_on", test_systems_new_id_while_on},
    {"systems_new_id_seen_first", test_systems_new_id_seen_first},
    {"systems_player_moves", test_systems_player_moves},
    {"systems_type", test_systems_type},
    {"systems_type_changes", test_systems_type_changes},
    {"systems_bad_id", test_systems_bad_id},
    {"systems_wrong_household", test_systems_wrong_household},
    {"systems_lookup_time", test_systems_lookup_time},
    {"systems_lookup_order", test_systems_lookup_order},
    {"systems_switch_late", test_systems_switch_late},
    {"systems_no_place", test_systems_no_place},
    {"systems_room_limit_late", test_systems_room_limit_late},
    {"systems_type_changes_silent", test_systems_type_changes_silent},
    {"systems_last_player_moves", test_systems_last_player_moves},
    {"systems_off_silent", test_systems_off_silent},
    {"systems_first_is_bad", test_systems_first_is_bad},
    {"systems_labels", test_systems_labels},
    {"systems_speaker_replaced", test_systems_speaker_replaced},
    {"systems_saved_speakers", test_systems_saved_speakers},
    {"follow_subscriptions", test_follow_subscriptions},
    {"follow_same_state", test_follow_same_state},
    {"follow_requests", test_follow_requests},
    {"follow_no_room", test_follow_no_room},
    {"follow_choices", test_follow_choices},
    {"follow_page_searches", test_follow_page_searches},
    {"follow_group_changes", test_follow_group_changes},
    {"follow_group_volume", test_follow_group_volume},
    {"follow_room_changes", test_follow_room_changes},
    {"follow_command_at_once", test_follow_command_at_once},
    {"follow_command_with_no_list", test_follow_command_with_no_list},
    {"follow_room_returns", test_follow_room_returns},
    {"follow_room_returns_badly", test_follow_room_returns_badly},
    {"follow_hold_after_byebye", test_follow_hold_after_byebye},
    {"follow_coordinator_offline", test_follow_coordinator_offline},
    {"follow_not_found", test_follow_not_found},
    {"follow_found_later", test_follow_found_later},
    {"follow_other_system_seen", test_follow_other_system_seen},
    {"follow_renamed", test_follow_renamed},
    {"follow_bonded", test_follow_bonded},
    {"follow_address_taken", test_follow_address_taken},
    {"follow_room_moves", test_follow_room_moves},
    {"follow_new_id", test_follow_new_id},
    {"follow_other_speaker_gone", test_follow_other_speaker_gone},
    {"follow_line_of_another", test_follow_line_of_another},
    {"follow_group_volume_no_event", test_follow_group_volume_no_event},
    {"follow_favorites", test_follow_favorites},
    {"follow_favorites_fail", test_follow_favorites_fail},
    {"follow_no_partner", test_follow_no_partner},
    {"follow_address_taken_by_own", test_follow_address_taken_by_own},
    {"follow_gives_up", test_follow_gives_up},
    {"follow_short_at_start", test_follow_short_at_start},
    {"follow_choice_short", test_follow_choice_short},
    {"follow_picture_loads", test_follow_picture_loads},
    {"follow_back_later", test_follow_back_later},
    {"follow_title_short", test_follow_title_short},
    {"follow_favorites_and_picture", test_follow_favorites_and_picture},
    {"follow_slow_favorites", test_follow_slow_favorites},
    {"slow_favorites", test_slow_favorites},
    {"follow_back_in_part", test_follow_back_in_part},
    {"inputs_rows", test_inputs_rows},
    {"inputs_play", test_inputs_play},
    {"inputs_play_refused", test_inputs_play_refused},
    {"inputs_same_as_favorite", test_inputs_same_as_favorite},
    {"inputs_adapter", test_inputs_adapter},
    {"inputs_new_address", test_inputs_new_address},
    {"inputs_change_between_questions", test_inputs_change_between_questions},
    {"inputs_silent", test_inputs_silent},
    {"inputs_silent_gap", test_inputs_silent_gap},
    {"inputs_goodbye", test_inputs_goodbye},
    {"inputs_not_listed", test_inputs_not_listed},
    {"inputs_bad_answer", test_inputs_bad_answer},
    {"inputs_room_lists", test_inputs_room_lists},
    {"inputs_other_system", test_inputs_other_system},
    {"inputs_events", test_inputs_events},
    {"inputs_events_refused", test_inputs_events_refused},
    {"inputs_old_event", test_inputs_old_event},
    {"inputs_events_end", test_inputs_events_end},
    {"inputs_events_one_room", test_inputs_events_one_room},
    {"inputs_names", test_inputs_names},
    {"inputs_changes", test_inputs_changes},
    {"inputs_room_to_follow", test_inputs_room_to_follow},
    {"inputs_ram", test_inputs_ram},
    {"inputs_ram_of_a_gone_speaker", test_inputs_ram_of_a_gone_speaker},
    {"inputs_given_up", test_inputs_given_up},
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
    {"next_alarm", test_next_alarm},
    {"alarm_id_gone", test_alarm_id_gone},
    {"alarm_id_later", test_alarm_id_later},
    {"events_after_move", test_events_after_move},
    {"new_household_address", test_new_household_address},
    {"new_address_retry", test_new_address_retry},
    {"read_of_other_household", test_read_of_other_household},
    {"refused_list_changes_nothing", test_refused_list_changes_nothing},
    {"address_swap", test_address_swap},
    {"address_swap_households", test_address_swap_households},
    {"command_after_swap", test_command_after_swap},
    {"command_after_swap_households", test_command_after_swap_households},
    {"command_no_new_address", test_command_no_new_address},
    {"command_moved_twice", test_command_moved_twice},
    {"command_requests", test_command_requests},
    {"command_doubt", test_command_doubt},
    {"command_no_subscription", test_command_no_subscription},
    {"command_not_sent", test_command_not_sent},
    {"volume_after_failure", test_volume_after_failure},
    {"old_event_last", test_old_event_last},
    {"event_numbers", test_event_numbers},
    {"old_event_says_more", test_old_event_says_more},
    {"old_events_of_all", test_old_events_of_all},
    {"old_event_has_the_newest", test_old_event_has_the_newest},
    {"old_event_means_read", test_old_event_means_read},
    {"lost_after_restart", test_lost_after_restart},
    {"renewals_after_start", test_renewals_after_start},
    {"untold_changes", test_untold_changes},
    {"refused_renewal_means_all", test_refused_renewal_means_all},
    {"renewal_fault_here", test_renewal_fault_here},
    {"late_event_is_told", test_late_event_is_told},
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
    {"read_command", test_read_command},
    {"song_picture", test_song_picture},
    {"start_command", test_start_command},
    {"regroup_command", test_regroup_command},
    {"read_requests", test_read_requests},
    {"read_regroup", test_read_regroup},
    {"read_event", test_read_event},
    {"unreadable_events", test_unreadable_events},
    {"unreadable_in_read", test_unreadable_in_read},
    {"read_hold", test_read_hold},
    {"read_stop", test_read_stop},
    {"household_speaker_dies", test_household_speaker_dies},
    {"household_speaker_dies_in_read", test_household_speaker_dies_in_read},
    {"household_silent", test_household_silent},
    {"lists_never_read", test_lists_never_read},
    {"lists_no_ram", test_lists_no_ram},
    {"read_before_renewals", test_read_before_renewals},
    {"search_misses_household", test_search_misses_household},
    {"households_swap_addresses", test_households_swap_addresses},
    {"first_player_dead", test_first_player_dead},
    {"new_room_offline", test_new_room_offline},
    {"household_silent_large", test_household_silent_large},
    {"renewals_in_read", test_renewals_in_read},
    {"subscribe_slow", test_subscribe_slow},
    {"silent_lookups", test_silent_lookups},
    {"read_offline_group", test_read_offline_group},
    {"poll_and_probes", test_poll_and_probes},
    {"subscriptions_in_parts", test_subscriptions_in_parts},
    {"favorites_event_marks", test_favorites_event_marks},
    {"change_in_first_read", test_change_in_first_read},
    {"many_favorites", test_many_favorites},
    {"search_again", test_search_again},
    {"search_command", test_search_command},
    {"search_cut_off", test_search_cut_off},
    {"lost_subscription", test_lost_subscription},
    {"unreadable_event", test_unreadable_event},
    {"unknown_event", test_unknown_event},
    {"unknown_event_keeps_nothing", test_unknown_event_keeps_nothing},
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
    {"long_hold", test_long_hold},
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
    {"search_mdns", test_search_mdns},
    {"search_ssdp", test_search_ssdp},
    {"listener", test_listener},
    {"no_listener", test_no_listener},
    {"no_event_port", test_no_event_port},
    {"start_twice", test_start_twice},
    {"change_names", test_change_names},
    {"same_settings", test_same_settings},
    {"song_on_the_radio", test_song_on_the_radio},
    {"bad_events", test_bad_events},
    {"events_with_no_group", test_events_with_no_group},
    {"household_of_other_speaker", test_household_of_other_speaker},
    {"group_without_coordinator", test_group_without_coordinator},
    {"volume_after_room_was_gone", test_volume_after_room_was_gone},
    {"mute_not_read", test_mute_not_read},
    {"playing_favorite_new_id", test_playing_favorite_new_id},
    {"alarm_list_not_read", test_alarm_list_not_read},
    {"alarm_without_details", test_alarm_without_details},
    {"subscribe_errors", test_subscribe_errors},
    {"renewal_times", test_renewal_times},
};

}  // namespace

int main(int argc, char **argv) {
  no_search();
  return run_tests(TESTS, argc > 1 ? argv[1] : nullptr);
}
