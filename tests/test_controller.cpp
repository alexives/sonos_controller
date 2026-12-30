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

#include <unistd.h>

#include "check.h"
#include "clock.h"
#include "controller.h"
#include "fake_sonos.h"
#include "http.h"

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
    return c.last_probe_.size() + c.confirm_at_.size() + c.fixed_open_.size() + c.silent_ips_.size() + c.cut_by_.size();
  }
  static size_t known_players(Controller &c) { return c.household_of_uuid_.size(); }
};
}  // namespace sonos_core

using namespace sonos_core;

namespace {

std::atomic<int64_t> g_now{1000000};
int64_t test_clock() { return g_now; }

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

struct Rig {
  fake::Network net;
  Controller ctl;
  std::vector<ChangeEvent> changes;
  std::vector<std::string> log;
  std::map<std::string, int> asked;  // address -> requests, also to a dead speaker
  std::string not_sent;              // requests to this address fail on this side

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    return c;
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
    net.start();
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      this->asked[host]++;
      if (host == this->not_sent) {
        host = "none";
        return true;
      }
      port = this->net.port_of(host);
      host = "127.0.0.1";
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
  r.advance(1141 * 1000);  // a minute before the 20 minutes end
  r.step();
  r.settle();
  CHECK(r.ctl.subscription_count() == n && r.net.subscriptions() == n && !r.logged("Lost the"));
}

void test_lost_subscription() {
  Rig r;
  r.boot();
  r.net.with(K, [](fake::Speaker &s) { s.refuse_renew = s.refuse_subscribe = true; });
  r.advance(1141 * 1000);
  r.step();
  CHECK(r.logged("Lost the AVTransport subscription on 10.0.0.1") && !r.group(K).subscribed);
  CHECK(r.group(D).subscribed);
  r.settle();
  r.net.with(K, [](fake::Speaker &s) { s.track = 1; });
  r.advance(9000);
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
  fake::send_text(fd, "NOTIFY /notify/1 HTTP/1.1\r\nSID: x\r\nContent-Length: 500\r\n\r\ncut");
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

int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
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
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.asked.clear();
  r.advance(1141 * 1000);  // everything is due
  r.step();
  printf("  %d requests in the step\n", r.asked["10.0.0.3"]);
  CHECK(r.asked["10.0.0.3"] >= 3 && r.asked["10.0.0.3"] <= 5);
  CHECK(!r.group(D).subscribed && r.group(K).subscribed);
  CHECK(r.wait(20, [](const State &s) { return !s.room(D)->online; }) > 0);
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

// The speaker that the household is read from dies just before the read.
void test_full_read_dead_household() {
  Rig r;
  r.boot();
  r.ctl.set_discover_for_test([] {
    return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""}, {"10.0.0.1", K, ""}, {"10.0.0.7", O, ""}};
  });
  r.net.with(B, [](fake::Speaker &s) { s.dead = true; });
  r.net.with(D, [](fake::Speaker &s) { s.uri = RADIO; });
  r.asked.clear();
  r.advance(300000);
  r.step();
  CHECK(r.asked["10.0.0.2"] >= 1 && r.asked["10.0.0.2"] <= 2);  // the topology, and at most one probe
  CHECK(r.group(D).source == Source::STREAM);  // the other speakers are read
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
  // Only the renewals are due in this step: a full read a moment ago.
  r.advance(1139 * 1000);
  r.step();
  r.settle();
  CHECK(r.ctl.subscription_count() == before);
  r.not_sent = "10.0.0.3";
  r.advance(2000);
  r.asked.clear();
  r.step();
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

// One speaker never gives the alarm list: the favorites come from another one.
void test_cut_by_alarms() {
  Rig r;
  r.net.with(B, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "ListAlarms";
  });
  CHECK(r.wait(30, [&](const State &s) {
    // The fake speaker takes one call at a time, a real one answers the others.
    ControllerTest::http(r.ctl, "10.0.0.2", HttpOutcome::ANSWER);
    return s.favorites_for(K).size() == 6;
  }, 5) > 0);
  r.net.with(B, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
}

// Every speaker goes away in a full read: no endless search every 10 s.
void test_cut_then_no_players() {
  Rig r;
  bool found = true;
  r.ctl.set_discover_for_test([&] {
    return found ? std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""}} : std::vector<DiscoveredPlayer>{};
  });
  r.boot();
  for (const auto &u : {K, B, D, L, O})
    r.net.with(u, [](fake::Speaker &s) { s.dead = true; });
  r.log.clear();
  r.advance(300000);
  r.step();
  found = false;
  r.wait(200, [](const State &) { return false; }, 10);
  CHECK(std::count_if(r.log.begin(), r.log.end(),
                      [](const std::string &l) { return l.find("Discovery:") == 0; }) == 4);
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

// One timeout at the start: what was not read is read soon, not in 5 minutes.
void test_cut_read_again() {
  Rig r;
  r.net.with(B, [](fake::Speaker &s) {  // the household is read from it
    s.fault = fake::Fault::HANG;
    s.fault_action = "ListAlarms";
  });
  r.step();
  CHECK(r.ctl.snapshot().rooms.size() == 5 && r.ctl.snapshot().favorites_for(K).empty());
  r.net.with(B, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  CHECK(r.wait(20, [](const State &s) { return s.favorites_for(K).size() == 6; }) > 0);
}

// A speaker that never answers does not start a full read every 10 s.
void test_cut_read_limit() {
  Rig r;
  r.ctl.set_discover_for_test([] { return std::vector<DiscoveredPlayer>{{"10.0.0.2", B, ""}}; });
  r.boot();
  r.net.with(B, [](fake::Speaker &s) { s.dead = true; });
  auto reads = [&] {
    return std::count_if(r.log.begin(), r.log.end(), [](const std::string &l) { return l.find("Discovery:") == 0; });
  };
  auto before = reads();
  r.advance(300000);
  r.step();
  r.wait(200, [](const State &) { return false; }, 10);
  CHECK(reads() - before == 4);  // the first, and 3 more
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
    r.step();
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

const Test TESTS[] = {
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
    {"track_event", test_track_event},
    {"favorites_event", test_favorites_event},
    {"favorites_change_in_read", test_favorites_change_in_read},
    {"alarm", test_alarm},
    {"renewal", test_renewal},
    {"lost_subscription", test_lost_subscription},
    {"unreadable_event", test_unreadable_event},
    {"unknown_event", test_unknown_event},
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
    {"full_read_dead_household", test_full_read_dead_household},
    {"gap_in_steps", test_gap_in_steps},
    {"gap_forgets_failure", test_gap_forgets_failure},
    {"offline_turns", test_offline_turns},
    {"slow_start", test_slow_start},
    {"false_alive", test_false_alive},
    {"renewal_not_sent", test_renewal_not_sent},
    {"group_read_in_part", test_group_read_in_part},
    {"fixed_volume_later", test_fixed_volume_later},
    {"cut_by_alarms", test_cut_by_alarms},
    {"cut_then_no_players", test_cut_then_no_players},
    {"many_return", test_many_return},
    {"cut_read_again", test_cut_read_again},
    {"cut_read_limit", test_cut_read_limit},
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
