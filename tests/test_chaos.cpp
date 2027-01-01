// Many things at once: the real Controller, while random things happen to the
// fake speakers (chaos.h). Then the faults stop, the controller reads
// everything once, and it must show what the speakers say.
//
//   test_chaos [part of a test name]                 the short run, in make check
//   test_chaos long <players> <seconds> [first seed] new seeds; 0 seconds: until it is stopped
//
// A seed gives the same actions each time, but not the same timing between
// the threads: a failure can need more than one run to come back.
#include <sanitizer/allocator_interface.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include <unistd.h>

#include "chaos.h"
#include "check.h"
#include "clock.h"
#include "controller.h"
#include "fake_sonos.h"
#include "http.h"

namespace sonos_core {
struct ControllerTest {
  static void ssdp(Controller &c, const SsdpNotify &n) { c.handle_ssdp_(n); }
  static size_t commands(Controller &c) {
    std::lock_guard<std::mutex> g(c.lock_);
    return c.queue_.size();
  }
  // Each event comes from the address that its speaker has at that moment.
  static void senders(Controller &c, fake::Network &net) {
    c.gena_.set_sender_for_test([&net](const std::string &sid) { return net.get(sid.substr(5, sid.find("_sub") - 5)).ip; });
  }
  // The rest is for the thread that calls step().
  static size_t recoveries(Controller &c) { return c.recover_.size(); }
  static const std::map<std::string, Alarms> &alarms(Controller &c) { return c.alarms_; }
  // The largest of the lists with one entry for each room or speaker.
  static size_t kept(Controller &c) {
    return std::max({c.last_seen_.size(), c.last_probe_.size(), c.confirm_at_.size(), c.silent_ips_.size(),
                     c.fixed_open_.size(), c.household_of_uuid_.size(), c.raw_.size(), c.room_subscribed_.size(),
                     c.pending_group_volume_.size(), c.pending_room_volume_.size()});
  }
};
}  // namespace sonos_core

using namespace sonos_core;

namespace {

// Real time, plus what the test skips.
std::atomic<int64_t> g_skip{0};
// real time: a run that never ends must stop, and the threads act while the controller works
int64_t real_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
// real time: a run that never ends must stop, and the threads act while the controller works
int64_t test_clock() { return real_ms() + g_skip; }
// real time: a run that never ends must stop, and the threads act while the controller works
void pause_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::atomic<int64_t> g_longest_step{0};  // of the whole run

struct Size {
  int players = 4;       // in each of the two households
  int actions = 60;      // before each comparison
  int pause = 12;        // ms, the longest one between two actions
  int reply_ms = 0;      // before each reply of a speaker
  int hang_ms = 60;      // Fault::HANG
  int slow_ms = 200;     // a slow message to the event port
  int event_ms = 4000;   // a speaker waits so long to deliver an event
  int resend_ms = 200;   // and then sends it once more
  int retry_ms = 40;     // after a reset
  int64_t longest_step_ms = 3000;  // a command waits so long at most
  unsigned limit_s = 900;  // real time; a very busy computer needs more than 100 s
};

// What the controller shows, as the lines of chaos::truth().
chaos::Lines shown(Controller &ctl) {
  chaos::Lines out;
  const State s = ctl.snapshot();
  std::vector<std::string> rooms, groups;
  std::map<std::string, std::vector<std::string>> favorites;
  auto join = [](std::vector<std::string> v, bool sort) {
    if (sort)
      std::sort(v.begin(), v.end());
    std::string text;
    for (const auto &x : v)
      text += (text.empty() ? "" : ",") + x;
    return text;
  };
  for (const auto &r : s.rooms) {
    const std::string id = r.uuid + " ";
    rooms.push_back(r.uuid);
    out[id + "name"] = r.name;
    out[id + "address"] = r.ip;
    out[id + "household"] = r.household_id;
    out[id + "coordinator"] = r.coordinator;
    out[id + "online"] = r.online ? "1" : "0";
    out[id + "volume"] = r.volume_available ? std::to_string(r.volume) : "none";
    out[id + "mute"] = r.mute ? "1" : "0";
  }
  for (const auto &g : s.groups) {
    const std::string id = g.coordinator + " group ";
    groups.push_back(g.coordinator);
    out[id + "members"] = join(g.members, true);
    out[id + "volume"] = std::to_string(g.group_volume);
    out[id + "mute"] = g.group_mute ? "1" : "0";
    out[id + "state"] = g.transport_state;
    out[id + "title"] = g.title;
    out[id + "artist"] = g.artist;
    out[id + "album"] = g.album;
    out[id + "shuffle"] = make_play_mode(g.shuffle, g.repeat);
    out[id + "crossfade"] = g.crossfade ? "1" : "0";
    out[id + "alarm"] = !g.alarm_running ? "" : g.alarm.id.empty() ? "not known" : g.alarm.id;
    out[id + "snooze"] = g.snooze_running ? "1" : "0";
    favorites[g.household_id];
  }
  out["all rooms"] = join(rooms, true);
  out["all groups"] = join(groups, true);
  for (const auto &f : s.favorites)
    favorites[f.household_id].push_back(f.id + "=" + f.title);
  for (const auto &kv : favorites)
    out[kv.first + " favorites"] = join(kv.second, false);
  for (const auto &kv : ControllerTest::alarms(ctl)) {
    std::vector<std::string> alarms;
    for (const auto &a : kv.second.items)
      alarms.push_back(a.id + "=" + a.start_time + "@" + a.room_uuid);
    out[kv.first + " alarms"] = join(alarms, false);
  }
  return out;
}

// A test that never ends says nothing. The abort leaves a crash report with
// the stack of each thread.
void too_long(int) {
  static const char TEXT[] = "FAIL: the test does not end\n";
  (void) !::write(STDERR_FILENO, TEXT, sizeof(TEXT) - 1);
  abort();
}

class Home {
 public:
  fake::Network net;
  Controller ctl;
  std::vector<std::string> uuids;
  std::unique_ptr<chaos::Actions> actions;

  Home(uint64_t seed, const Size &size) : ctl(config_()), seed_(seed), size_(size) {
    signal(SIGALRM, too_long);
    ::alarm(size.limit_s);
    fake::Options &o = this->net.options;
    o.full_topology = o.parallel_events = o.retry_reset = true;
    o.reply_delay_ms = size.reply_ms;
    o.clock = test_clock;
    o.hang_ms = size.hang_ms;
    o.event_timeout_ms = size.event_ms;
    o.resend_after_ms = size.resend_ms;
    o.retry_ms = size.retry_ms;
    this->uuids = fake::add_large(this->net, size.players);
    this->actions = std::make_unique<chaos::Actions>(this->net, this->uuids, seed);
    this->net.start();
    this->actions->slow_ms = size.slow_ms;
    this->actions->command = [this](const chaos::Command &c) { this->command(c); };
    this->actions->skip_time = [this](int64_t ms) { this->skip(ms); };
    this->actions->ssdp = [this](const std::string &uuid, const std::string &ip, bool alive) {
      SsdpNotify n;
      n.uuid = uuid;
      n.ip = ip;
      n.alive = alive;
      std::lock_guard<std::mutex> g(this->lock_);
      this->ssdp_.push_back(n);
    };
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      port = this->net.port_of(host);
      host = "127.0.0.1";
      return port != 0;
    });
    clock_for_test = test_clock;
    this->ctl.set_callback_host("127.0.0.1");
    ControllerTest::senders(this->ctl, this->net);
    this->ctl.set_log([this](LogLevel, const char *m) { this->read_log_(m); });
    this->ctl.set_discover_for_test([this] {
      std::vector<DiscoveredPlayer> out;
      for (const auto &p : this->net.alive())
        out.push_back({p.second, p.first, ""});
      return out;
    });
    const int failed = g_fail;
    this->step_();
    CHECK(this->settle_());
    this->compare("after the start");
    this->explain_(failed);
  }
  ~Home() {
    this->stop_threads_();
    this->actions.reset();
    this->ctl.stop();
    clock_for_test = nullptr;
    set_http_route_for_test(nullptr);
    ::alarm(120);  // for the threads of the speakers; the next home sets it again
  }

  void note(const std::string &text) { this->history_.push_back(text); }

  void act() { this->note(this->actions->next()); }

  void command(const chaos::Command &c) {
    using chaos::Command;
    const State s = this->ctl.snapshot();
    const GroupState *g = s.group_of_room(c.room);
    if (g == nullptr)
      return;  // the screen does not show the room, so nobody can touch it
    const std::string to = g->coordinator;
    auto ask = [&](const std::string &label, const std::string &target) {
      std::lock_guard<std::mutex> l(this->lock_);
      this->asked_[label + " on " + target]++;
    };
    switch (c.kind) {
      case Command::PLAY:
        ask("Play", to);
        return this->ctl.play(to);
      case Command::PAUSE:
        ask("Pause", to);
        return this->ctl.pause(to);
      case Command::STOP:
        ask("Stop", to);
        return this->ctl.stop_playback(to);
      case Command::NEXT:
        ask("Next", to);
        return this->ctl.next(to);
      case Command::PREVIOUS:
        ask("Previous", to);
        return this->ctl.previous(to);
      case Command::GROUP_DRAG:
        ask("SnapshotGroupVolume", to);
        this->ctl.begin_group_volume(to);
        for (int v : c.volumes) {
          ask("SetGroupVolume", to);
          this->ctl.set_group_volume(to, v);
        }
        this->newest_["SetGroupVolume on " + to] = c.volumes.back();
        return;
      case Command::ROOM_DRAG:
        for (int v : c.volumes) {
          ask("SetVolume", c.room);
          this->ctl.set_room_volume(c.room, v);
        }
        this->newest_["SetVolume on " + c.room] = c.volumes.back();
        return;
      case Command::SHUFFLE:
        ask("SetPlayMode " + make_play_mode(c.on, Repeat::OFF), to);
        return this->ctl.set_play_mode(to, c.on, Repeat::OFF);
      case Command::CROSSFADE:
        ask("SetCrossfadeMode", to);
        return this->ctl.set_crossfade(to, c.on);
      case Command::FAVORITE:
        ask("PlayFavorite " + c.other, to);
        return this->ctl.play_favorite(to, c.other);
      case Command::JOIN: {
        const GroupState *other = s.group_of_room(c.other);
        if (other == nullptr || !s.eligibility(c.room, other->coordinator).can_join)
          return;
        ask("Join", c.room);
        return this->ctl.join(c.room, other->coordinator);
      }
      case Command::LEAVE:
        ask("Leave", c.room);
        return this->ctl.leave(c.room);
      case Command::GROUP_ALL:
        this->group_all_ = true;
        return this->ctl.group_all(to);
      case Command::SNOOZE:
        ask("SnoozeAlarm", to);
        return this->ctl.snooze_alarm(to);
      case Command::STOP_ALARM:
        ask("StopAlarm", to);
        return this->ctl.stop_alarm(to);
    }
  }

  // The worker moves the clock, in small parts: a jump over the time to renew
  // a subscription would be a fault of the test.
  void skip(int64_t ms) { this->skip_ += ms; }

  // The worker calls step(), and a screen reads the state, as on a device.
  void start_threads() {
    this->run_ = true;
    this->worker_ = std::thread([this] {
      while (this->run_) {
        std::vector<SsdpNotify> ssdp;
        {
          std::lock_guard<std::mutex> g(this->lock_);
          ssdp.swap(this->ssdp_);
        }
        for (const auto &n : ssdp)
          ControllerTest::ssdp(this->ctl, n);
        if (this->skip_ > 0) {
          this->skip_part_();
          this->hurry_step_();
        } else {
          this->step_();
        }
        size_t most = this->most_subscriptions_;
        this->most_subscriptions_ = std::max({most, this->ctl.subscription_count(), this->net.subscriptions()});
      }
    });
    this->screen_ = std::thread([this] {
      uint32_t version = 0;
      while (this->run_) {
        const State s = this->ctl.snapshot();
        if (s.version < version)
          CHECK(s.version >= version);
        version = s.version;
        this->take_changes_();
        // real time: the threads of this test act while the controller works
        pause_ms(3);
      }
    });
  }

  // The faults stop. Everything that is under way ends, then one full read.
  void check() {
    const int failed = g_fail;
    this->note(this->actions->calm());
    this->stop_threads_();
    for (const auto &n : this->ssdp_)
      ControllerTest::ssdp(this->ctl, n);
    this->ssdp_.clear();
    this->pass_(0);  // what is left of the last skip
    CHECK(this->settle_());
    this->check_commands_();
    // What the events alone did not bring. No failure: they were lost on purpose.
    const auto before = chaos::differences(chaos::truth(this->net, this->uuids), shown(this->ctl));
    if (!before.empty())
      printf("    wrong before the full read: %s\n", chaos::count_kinds(before).c_str());

    const chaos::Lines seen = shown(this->ctl);
    const int unreadable = this->unreadable_;
    this->full_read_();
    this->compare("after the full read", &seen);
    // Every speaker must have its subscriptions again: these changes come
    // with events only.
    const int reads = this->full_reads_;
    this->actions->touch();
    CHECK(this->settle_());
    this->compare("after a change on each speaker");
    // The same with new addresses, which only the room lists tell.
    this->actions->move();
    CHECK(this->settle_());
    this->compare("after new addresses");
    this->actions->touch();
    CHECK(this->settle_());
    this->compare("after a change on each speaker with a new address");
    // A large event can be cut off when the controller is busy for too long;
    // then it reads everything again.
    if (this->unreadable_ != unreadable)
      printf("    an event was cut off: this part shows less\n");
    CHECK(this->full_reads_ == reads || this->unreadable_ != unreadable);
    this->check_sizes_();
    this->explain_(failed);
  }

  // `before`: what was shown before a full read. That does not read the snooze,
  // so one that was wrong, or of another alarm, stays out of the comparison.
  // One that was right must stay right.
  void compare(const char *when, const chaos::Lines *before = nullptr) {
    chaos::Lines want = chaos::truth(this->net, this->uuids);
    if (before != nullptr) {
      for (const auto &u : this->uuids) {
        const std::string snooze = u + " group snooze", alarm = u + " group alarm";
        const auto s = before->find(snooze), a = before->find(alarm);
        if (s == before->end() || s->second != want[snooze] || (a->second != want[alarm] && a->second != "not known"))
          want.erase(snooze);
      }
    }
    const auto wrong = chaos::differences(want, shown(this->ctl));
    CHECK(wrong.empty());
    if (wrong.empty())
      return;
    printf("    %s: %s\n", when, chaos::count_kinds(wrong).c_str());
    for (size_t i = 0; i < wrong.size() && i < 8; i++)
      printf("      %s\n", wrong[i].c_str());
  }

  // Steps until `ok`, with the threads stopped.
  // real time: the long limit of a wait for an event
  template<typename F> bool until(F ok) {
    const int64_t end = real_ms() + 180000;
    while (real_ms() < end) {
      if (ok())
        return true;
      this->quick_step_();
    }
    return false;
  }

  size_t bytes() const { return this->bytes_; }

 private:
  static ControllerConfig config_() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    return c;
  }

  // real time: says how long a step takes, and checks nothing
  void step_() {
    const int64_t t0 = real_ms();
    this->ctl.step();
    const int64_t took = real_ms() - t0;
    g_longest_step = std::max<int64_t>(g_longest_step, took);
    CHECK(took <= this->size_.longest_step_ms);
  }
  // An event for nobody comes with it, so that step() does not wait 200 ms.
  void hurry_step_() {
    const int fd = fake::connect_to("127.0.0.1", this->ctl.event_port(), 1000);
    if (fd >= 0)
      fake::send_text(fd, "NOTIFY / HTTP/1.1\r\nSID: uuid:nobody\r\nContent-Length: 0\r\n\r\n");
    this->step_();
    if (fd >= 0)
      ::close(fd);
  }
  void quick_step_() {
    this->hurry_step_();
    this->take_changes_();
  }
  void skip_part_() {
    // Each quiet room is asked every 30 s, one in each step: a clock that is
    // too fast for that would make rooms offline.
    const int64_t part = std::min<int64_t>(this->skip_, 24000 / static_cast<int64_t>(this->uuids.size()));
    g_skip += part;
    this->skip_ -= part;
  }
  // With the threads stopped.
  void pass_(int64_t ms) {
    this->skip(ms);
    while (this->skip_ > 0) {
      this->skip_part_();
      this->quick_step_();
    }
  }

  // Until no event, command or recovery waits.
  bool settle_() {
    const bool ok = this->until([this] {
      if (!this->net.idle() || ControllerTest::commands(this->ctl) != 0) {
        // real time: the long limit of a wait for an event
        pause_ms(1);
        return false;
      }
      if (this->ctl.parts_left_for_test())
        return false;
      if (ControllerTest::recoveries(this->ctl) == 0)
        return true;
      g_skip += 1000;  // the next try waits up to 30 s
      return false;
    });
    this->quick_step_();
    return ok;
  }

  void full_read_() {
    // No longer than to its end, so that the next one is far away.
    const int reads = this->full_reads_;
    CHECK(this->until([&] {
      if (this->full_reads_ == reads)
        this->pass_(1000);
      return this->full_reads_ > reads;
    }));
    CHECK(this->settle_());
    // The volume of a room is no part of it: each room that was quiet for
    // 30 s is asked, one in each step.
    this->pass_(35000);
    for (size_t i = 0; i < this->uuids.size() + 4; i++)
      this->quick_step_();
    CHECK(this->settle_());
  }

  void stop_threads_() {
    this->run_ = false;
    if (this->worker_.joinable())
      this->worker_.join();
    if (this->screen_.joinable())
      this->screen_.join();
  }

  // On the worker: "Pause on RINCON_1: OK" or "Pause on RINCON_1 failed: why".
  void read_log_(const std::string &line) {
    if (line.find(" households, ") != std::string::npos)
      this->full_reads_++;  // the last line of a full read
    if (line.find("Could not read an event") != std::string::npos)
      this->unreadable_++;
    this->last_lines_.push_back(line);
    if (this->last_lines_.size() > 40)
      this->last_lines_.pop_front();
    if (line.find(" on ") == std::string::npos)
      return;
    const size_t ok = line.size() > 4 && line.substr(line.size() - 4) == ": OK" ? line.size() - 4 : std::string::npos;
    const size_t bad = line.find(" failed: ");
    if (ok == std::string::npos && bad == std::string::npos)
      return;
    std::lock_guard<std::mutex> g(this->lock_);
    this->worked_[line.substr(0, std::min(ok, bad))] = ok != std::string::npos;
    if (ok != std::string::npos)
      this->results_[line.substr(0, ok)]++;
  }

  void take_changes_() {
    for (const auto &c : this->ctl.take_changes()) {
      if (c.kind != Change::COMMAND_FAILED)
        continue;
      std::lock_guard<std::mutex> g(this->lock_);
      this->results_[c.text.substr(0, c.text.find(": ")) + " on " + c.id]++;
    }
  }

  // Each command has one result. A volume that moves can have fewer: only the
  // newest value is sent.
  void check_commands_() {
    this->take_changes_();
    std::lock_guard<std::mutex> g(this->lock_);
    std::map<std::string, std::pair<int, int>> both;  // asked, results
    for (const auto &kv : this->asked_)
      both[kv.first].first = kv.second;
    for (const auto &kv : this->results_)
      both[kv.first].second = kv.second;
    for (const auto &kv : both) {
      const int asked = kv.second.first, results = kv.second.second;
      const bool volume = kv.first.rfind("SetVolume on ", 0) == 0 || kv.first.rfind("SetGroupVolume on ", 0) == 0;
      // Group all joins the rooms that can join at that moment.
      const bool more = this->group_all_ && kv.first.rfind("Join on ", 0) == 0;
      const bool ok = volume ? results >= 1 && results <= asked : more ? results >= asked : results == asked;
      CHECK(ok);
      if (!ok)
        printf("    %s: asked %d times, %d results\n", kv.first.c_str(), asked, results);
    }
    for (const auto &kv : this->newest_) {
      const std::string uuid = kv.first.substr(kv.first.find(" on ") + 4);
      if (!this->worked_[kv.first] || this->actions->moved.count(uuid) != 0)
        continue;
      const fake::Speaker s = this->net.get(uuid);
      const int sent = kv.first.rfind("SetVolume", 0) == 0 ? s.asked_volume : s.asked_group_volume;
      CHECK(sent == kv.second);
      if (sent != kv.second)
        printf("    %s: the last value was %d, the speaker got %d\n", kv.first.c_str(), kv.second, sent);
    }
    this->asked_.clear();
    this->results_.clear();
    this->newest_.clear();
    this->group_all_ = false;
    this->actions->moved.clear();
  }

  void check_sizes_() {
    const State s = this->ctl.snapshot();
    size_t want = 0, offline = 0;
    std::set<std::string> households;
    for (const auto &r : s.rooms) {
      if (!r.online) {
        offline++;
        continue;
      }
      want += r.is_coordinator ? 3 : 1;
      households.insert(r.household_id);
    }
    want += 3 * households.size();
    // A speaker can have some that were given up here, and that got no event
    // since then. They end after 20 minutes, because nobody renews them.
    if (this->net.subscriptions() > want) {
      this->pass_(1300 * 1000);
      CHECK(this->settle_());
    }
    // A room without power keeps the ones it had here, until they are renewed.
    const size_t have = this->ctl.subscription_count();
    CHECK(have >= want && have <= want + 6 * offline);
    CHECK(this->net.subscriptions() == want);
    if (have < want || have > want + 6 * offline || this->net.subscriptions() != want)
      printf("    subscriptions: %zu here, %zu on the speakers, %zu expected\n", have,
             this->net.subscriptions(), want);
    // During the faults a speaker can have some that this side gave up.
    const size_t all = 3 * this->uuids.size() + 6;
    CHECK(this->most_subscriptions_ <= 4 * all);
    CHECK(ControllerTest::kept(this->ctl) <= this->uuids.size());
    for (const auto &u : this->uuids)
      this->net.with(u, [](fake::Speaker &x) { std::vector<std::string>().swap(x.calls); });
    this->net.take_calls();
    this->bytes_ = __sanitizer_get_current_allocated_bytes();
  }

  // What is needed to run it again. `failed`: g_fail before the checks.
  void explain_(int failed) {
    if (g_fail == failed)
      return;
    printf("    the last lines of the log:\n");
    for (const auto &line : this->last_lines_)
      printf("      %s\n", line.c_str());
    printf("    seed %llu, 2 x %d players, %zu actions:\n", static_cast<unsigned long long>(this->seed_),
           this->size_.players, this->history_.size());
    for (size_t i = 0; i < this->history_.size(); i++)
      printf("    %4zu %s\n", i + 1, this->history_[i].c_str());
  }

  uint64_t seed_;
  Size size_;
  std::vector<std::string> history_;
  std::atomic<bool> run_{false};
  std::atomic<int64_t> skip_{0};  // still to do
  std::thread worker_, screen_;
  std::atomic<int> full_reads_{0}, unreadable_{0};
  std::deque<std::string> last_lines_;  // of the log; the thread that calls step()
  std::atomic<size_t> most_subscriptions_{0};
  size_t bytes_ = 0;

  std::mutex lock_;  // guards what follows
  std::vector<SsdpNotify> ssdp_;
  std::map<std::string, int> asked_, results_;  // "Pause on RINCON_1" -> how often
  std::map<std::string, bool> worked_;          // the last result
  // Only the thread with the actions.
  std::map<std::string, int> newest_;  // of the volumes
  bool group_all_ = false;
};

// ---- Random ----

// `rounds` times: the actions, then the comparison.
void random_actions(uint64_t seed, const Size &size, int rounds) {
  Home h(seed, size);
  std::mt19937_64 wait(seed);
  size_t bytes = 0;
  for (int i = 0; i < rounds; i++) {
    h.start_threads();
    for (int n = 0; n < size.actions; n++) {
      h.act();
      // real time: the threads of this test act while the controller works
      pause_ms(static_cast<int>(wait() % static_cast<uint64_t>(size.pause)));
    }
    h.check();
    // The first rounds fill what stays: names, lists, the memory of the threads.
    if (i == 1)
      bytes = h.bytes();
    const size_t more = 100000 + 4000 * h.uuids.size();
    CHECK(i < 2 || h.bytes() < bytes + more);
    if (i >= 2 && h.bytes() >= bytes + more)
      printf("    memory: %zu bytes after round 2, %zu after round %d\n", bytes, h.bytes(), i + 1);
  }
}

template<int SEED> void test_seed() { random_actions(SEED, Size{}, 2); }

// The same seed must give the same actions, or a failure cannot be repeated.
void test_same_actions() {
  std::string first;
  for (int run = 0; run < 2; run++) {
    fake::Network net;
    chaos::Actions actions(net, fake::add_large(net, 4), 7);
    std::string log;
    for (int i = 0; i < 300; i++)
      log += actions.next() + "\n";
    log += actions.calm();
    if (run == 0)
      first = log;
    else
      CHECK(log == first);
  }
  fake::Network net;
  chaos::Actions other(net, fake::add_large(net, 4), 8);
  CHECK(first.rfind(other.next() + "\n" + other.next() + "\n", 0) != 0);
}

// ---- Fixed stories ----

// real time: the threads of this test act while the controller works
void test_power_cut() {
  Home h(1, Size{});
  h.start_threads();
  h.note("power cut");
  h.actions->power_cut();
  h.skip(40000);
  pause_ms(300);
  h.command({chaos::Command::PAUSE, h.uuids[0], "", {}, false});
  h.command({chaos::Command::ROOM_DRAG, h.uuids[1], "", {10, 20, 30}, false});
  h.skip(60000);
  pause_ms(300);
  h.note("power returns");
  h.actions->power_returns();
  h.check();
}

// real time: the threads of this test act while the controller works
void test_router_restart() {
  Home h(2, Size{});
  h.start_threads();
  h.note("router off");
  h.actions->router_off();
  h.skip(40000);
  pause_ms(300);
  h.command({chaos::Command::PLAY, h.uuids[4], "", {}, false});
  h.skip(280000);  // longer than offline_after_ms
  pause_ms(300);
  h.note("router returns");
  h.actions->router_returns();
  h.check();
}

// real time: the long limit of a wait for an event
void test_group_all_then_split() {
  Home h(3, Size{});
  h.start_threads();
  auto members = [&] {
    const fake::Speaker s = h.net.get(h.uuids[0]);
    return std::count_if(h.uuids.begin(), h.uuids.begin() + 4,
                         [&](const std::string &u) { return h.net.get(u).coordinator == s.coordinator; });
  };
  auto wait = [&](long n) {
    const int64_t end = real_ms() + 60000;
    while (members() != n && real_ms() < end)
      pause_ms(1);
    return members() == n;
  };
  for (int i = 0; i < 5; i++) {
    h.note("group all, then each one leaves");
    h.command({chaos::Command::GROUP_ALL, h.uuids[0], "", {}, false});
    CHECK(wait(4));  // the events of this are still on their way
    for (size_t r = 1; r < 4; r++)
      h.command({chaos::Command::LEAVE, h.uuids[r], "", {}, false});
    CHECK(wait(1));
    // The next one starts when the controller shows them apart.
    const int64_t end = real_ms() + 60000;
    while (h.ctl.snapshot().groups.size() != h.uuids.size() && real_ms() < end)
      pause_ms(1);
  }
  h.check();
}

void test_read_in_storm() {
  Home h(4, Size{});
  h.start_threads();
  h.note("a full read while every speaker changes again and again");
  for (int i = 0; i < 40; i++) {
    if (i % 10 == 3)
      h.skip(301000);
    h.actions->touch();
    // real time: the threads of this test act while the controller works
    pause_ms(5);
  }
  h.check();
}

const Test TESTS[] = {
    {"same_actions", test_same_actions},
    {"power_cut", test_power_cut},
    {"router_restart", test_router_restart},
    {"group_all_then_split", test_group_all_then_split},
    {"read_in_storm", test_read_in_storm},
    {"seed_1", test_seed<1>},
    {"seed_2", test_seed<2>},
    {"seed_3", test_seed<3>},
    {"seed_4", test_seed<4>},
};

// New seeds, in larger homes. Goes on after a failure: each seed that failed
// is in the list at the end.
// real time: the time that a person gives for a long run
int long_run(int players, int64_t seconds, uint64_t seed) {
  const int64_t end = seconds > 0 ? real_ms() + seconds * 1000 : INT64_MAX;
  std::string failed;
  int seeds = 0;
  for (; real_ms() < end; seed++, seeds++) {
    Size size;
    size.players = players;
    size.actions = 100 + 10 * players;
    size.pause = 30;
    size.event_ms = 15000;  // as a real speaker
    size.resend_ms = 4000;
    size.retry_ms = 1000;
    // Up to 5 s for slow events and 4 s for each request to a silent speaker.
    size.longest_step_ms = 20000;
    size.limit_s = 7200;
    size.reply_ms = seed % 3 == 0 ? 5 : 0;
    size.hang_ms = seed % 4 == 0 ? 0 : 300;  // 0: the controller gives up first, after 4 s
    size.slow_ms = seed % 2 == 0 ? 3000 : 300;
    const int before = g_fail;
    const int64_t t0 = real_ms();
    printf("seed %llu\n", static_cast<unsigned long long>(seed));
    random_actions(seed, size, 4);
    printf("  %s, %lld s, longest step so far %lld ms\n", g_fail == before ? "ok" : "FAIL",
           static_cast<long long>((real_ms() - t0) / 1000), static_cast<long long>(g_longest_step.load()));
    if (g_fail != before)
      failed += " " + std::to_string(seed);
  }
  printf("%d seeds, failed:%s\n", seeds, failed.empty() ? " none" : failed.c_str());
  return test_result();
}

}  // namespace

int main(int argc, char **argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc > 1 && strcmp(argv[1], "long") == 0) {
    const uint64_t seed = argc > 4 ? strtoull(argv[4], nullptr, 10) : static_cast<uint64_t>(::time(nullptr));
    return long_run(argc > 2 ? atoi(argv[2]) : 32, argc > 3 ? atoll(argv[3]) : 0, seed);
  }
  const int result = run_tests(TESTS, argc > 1 ? argv[1] : nullptr);
  printf("longest step %lld ms\n", static_cast<long long>(g_longest_step.load()));
  return result;
}
