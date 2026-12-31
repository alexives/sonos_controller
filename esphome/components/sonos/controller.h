// The Sonos controller: discovery, state, event subscriptions, polling
// fallback, liveness, and a command queue. Plain C++; the ESPHome layer
// and the Mac test program both run it.
//
// Threads: one worker thread calls start() once and then step() in a loop.
// Every speaker call runs there, so a slow speaker cannot block the UI.
// Any other thread may call snapshot(), view(), read(), take_changes(), the settings and
// the commands; commands only queue work for the worker.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "discovery.h"
#include "gena.h"
#include "model.h"
#include "services.h"
#include "topology.h"

namespace sonos_core {

enum class Change : uint8_t {
  TOPOLOGY,        // rooms or groups changed (layout, names, online, hidden); id ""
  GROUP,           // now playing / transport / play mode / group volume; id = coordinator
  ROOM_VOLUME,     // room volume, mute or fixed volume; id = room uuid
  FAVORITES,       // favorites list; id = household
  ALARM_STARTED,   // id = coordinator
  ALARM_ENDED,     // id = coordinator
  COMMAND_FAILED,  // id = target uuid; text = what failed
};
const char *change_name(Change c);

struct ChangeEvent {
  Change kind;
  std::string id;
  std::string text;
};

enum class LogLevel : uint8_t { ERROR, WARN, INFO, DEBUG };

struct ControllerConfig {
  uint32_t discovery_interval_ms = 300000;
  uint16_t event_port = 1401;  // 0: any free port
  uint32_t poll_interval_ms = 10000;
  uint32_t offline_after_ms = 270000;
  uint32_t probe_after_ms = 30000;  // a room this long without activity gets a GetVolume
  // A room that did not answer is asked again after this time. No answer then
  // either: it is offline.
  uint32_t confirm_after_ms = 5000;
  // An offline room is asked this often. A speaker that starts says so (SSDP,
  // topology), so this is for messages that got lost.
  uint32_t offline_probe_ms = 60000;
  // The wait after an offline room that is still gone. Each one holds the
  // worker for 4 s, so this keeps it to 20% of the time.
  uint32_t offline_gap_ms = 20000;
  bool listen_ssdp = true;           // ssdp:byebye marks a room offline at once
};

class Controller : private HttpObserver {
 public:
  using LogFn = std::function<void(LogLevel, const char *)>;

  explicit Controller(ControllerConfig cfg = {}) : cfg_(cfg) {}

  void set_log(LogFn fn) { this->log_fn_ = std::move(fn); }
  // The address the speakers send events to. Empty: found per speaker.
  void set_callback_host(const std::string &ip) { this->gena_.set_callback_host(ip); }

#ifdef SONOS_TEST_HOOKS
  // Tests give the players here, in place of mDNS and SSDP. Before start().
  void set_discover_for_test(std::function<std::vector<DiscoveredPlayer>()> fn) {
    this->discover_for_test_ = std::move(fn);
    this->cfg_.listen_ssdp = false;
  }
  // Group all fails with this text, and no room joins. Before start().
  void refuse_group_all_for_test(const std::string &why) { this->refuse_group_all_ = why; }
#endif

  // ---- Worker thread ----
  void start();  // opens the event server and the SSDP listener
  void step();   // one pass; waits up to 200 ms for events
  // In place of step() while this device has no network. Nobody could be heard
  // in that time, so the silence of a room counts from the next step.
  void no_network() { this->paused_ = true; }
  void stop();   // unsubscribes everything
  // Any thread: the worker waits between two steps until hold(false), so that
  // something else can use the RAM it needs for its messages. Returns once
  // it waits; false (and no hold) if that takes more than `timeout_ms`.
  // Commands and events wait too: keep it to a few seconds.
  bool hold(bool on, int timeout_ms = 10000);
  uint16_t event_port() const { return this->gena_.port(); }
  size_t subscription_count() const { return this->gena_.count(); }
  void log_state();

  // ---- Any thread ----
  // True from a room list that does not fit in the RAM until one does. The
  // state is the last one that did; the worker tries again by itself.
  bool short_of_memory() const { return this->short_of_memory_; }
  State snapshot();  // copies every room and group: too much for a chip with no PSRAM
  RoomView view(const std::string &room_uuid);
  // Runs `use` on the state itself, with no copy. The worker waits for it, so
  // keep it short, and call nothing else of this class in it.
  template<typename F> void read(F use) {
    std::lock_guard<std::mutex> g(this->lock_);
    use(static_cast<const State &>(this->state_));
  }
  uint32_t version();
  // The changes since the last call, oldest first, without duplicates.
  std::vector<ChangeEvent> take_changes();

  // Settings (the settings page stores them and sets them at boot).
  void set_room_hidden(const std::string &room_uuid, bool hidden);
  void set_hidden_rooms(const std::set<std::string> &room_uuids);  // these, and no others
  void set_default_room(const std::string &room_uuid);

  // Commands. Each one is queued and sent by the worker; a failure gives a
  // COMMAND_FAILED change. Group commands take the coordinator uuid.
  void play(const std::string &coordinator);
  void pause(const std::string &coordinator);
  void stop_playback(const std::string &coordinator);
  void next(const std::string &coordinator);
  void previous(const std::string &coordinator);
  // Call when a group volume drag starts, then set_group_volume() while it
  // moves. Volume calls coalesce: only the newest value is sent.
  void begin_group_volume(const std::string &coordinator);
  void set_group_volume(const std::string &coordinator, int volume);
  void set_room_volume(const std::string &room_uuid, int volume);
  void set_play_mode(const std::string &coordinator, bool shuffle, Repeat repeat);
  void set_crossfade(const std::string &coordinator, bool on);
  void join(const std::string &room_uuid, const std::string &coordinator);
  void leave(const std::string &room_uuid);  // never the coordinator of a group with members
  void group_all(const std::string &coordinator);
  void play_favorite(const std::string &coordinator, const std::string &favorite_id);
  void snooze_alarm(const std::string &coordinator, int minutes = 10);
  void stop_alarm(const std::string &coordinator);

 private:
#ifdef SONOS_TEST_HOOKS
  friend struct ControllerTest;  // tests/test_controller.cpp
  std::function<std::vector<DiscoveredPlayer>()> discover_for_test_;
  std::string refuse_group_all_;
#endif
  struct Command {
    std::string label;
    std::string target;
    std::function<bool(std::string &error)> run;
  };
  // Worker-only extras per group, not shown to the UI.
  struct GroupRaw {
    std::string enqueued_uri;
    std::string valid_play_modes;
    bool valid_play_modes_known = false;
    bool group_subscribed = false;
    bool av_subscribed = false;
  };

  void log_(LogLevel level, const char *fmt, ...);
  void note_(Change kind, const std::string &id, const std::string &text = "");  // lock held
  void enqueue_(Command cmd);
  void run_commands_();

  void discover_();
  void read_household_(const std::string &household, const std::string &ip);
  // Whether the layout changed. `refused`: the list is of another household.
  // Takes `parsed`.
  bool refresh_topology_(const std::string &household, const std::string &ip, Topology *parsed = nullptr,
                         bool *refused = nullptr);
  // Whether the RAM has room for the rooms and groups of this list.
  bool layout_fits_(const std::string &household, const Topology &list) const;
  void wait_for_layout_(const std::string &household, const char *why);
  bool retry_layout_();  // false when none was due
  // After a new list: subscribes, and reads the groups that are new.
  void read_new_groups_(const std::string &household);
  void rebuild_layout_();  // worker only, lock held
  void apply_hidden_();    // hidden_ to the rooms and groups of state_; lock held
  bool read_room_(const std::string &uuid, const std::string &ip, bool first);  // false: no volume
  bool read_group_(const std::string &coordinator, const std::string &ip);
  void read_favorites_(const std::string &household, const std::string &ip);
  void read_alarms_(const std::string &household, const std::string &ip);
  // With `only_ip`: that speaker only, up to its first failure. Returns
  // false if a subscription failed.
  bool sync_subscriptions_(const std::string &only_ip = "");
  // A speaker that restarted forgot its subscriptions: subscribe and read
  // again. One room per call, so that commands run in between.
  // Returns false when no room was due.
  bool run_recovery_();
  void handle_event_(GenaEvent &ev);
  void handle_ssdp_(const SsdpNotify &n);
  void poll_unsubscribed_();
  // Reads the volume of the one room that is due most: a quiet one, one that
  // did not answer, or an offline one.
  void probe_();
  void check_silence_();  // offline_after_ms, the last limit
  // These three only change maps and state_: no network call, so no loop.
  void seen_(const std::string &ip);  // activity from a speaker
  void on_http(const std::string &host, HttpOutcome outcome) override;
  void set_offline_(const std::string &uuid, const char *why, bool keep_volume = false);
  // The speakers of offline rooms. Only probe_() and commands call them: the
  // return of a room subscribes and reads again.
  std::set<std::string> offline_ips_();
  AlarmInfo alarm_info_(const GroupState &g, const std::string &id) const;  // lock held
  void set_alarm_running_(const std::string &coordinator, const std::string &ip, bool running, bool snooze);
  void derive_group_(GroupState &g, const GroupRaw &raw);  // lock held

  std::string household_of_ip_(const std::string &ip) const;
  std::string coordinator_of_ip_(const std::string &ip) const;
  std::string ip_of_(const std::string &uuid) const;
  std::string household_of_(const std::string &uuid) const;

  ControllerConfig cfg_;
  LogFn log_fn_;

  std::mutex lock_;  // guards everything below up to the worker-only part
  State state_;
  std::vector<ChangeEvent> changes_;
  std::deque<Command> queue_;
  std::map<std::string, int> pending_group_volume_;  // coordinator -> newest value
  std::map<std::string, int> pending_room_volume_;   // room -> newest value
  std::set<std::string> hidden_;
  std::map<std::string, GroupRaw> raw_;                         // by coordinator
  std::map<std::string, Alarms> alarms_;                        // by household

  std::atomic<bool> hold_{false}, held_{false};
  std::atomic<bool> short_of_memory_{false};

  // Worker only.
  uint32_t failed_events_ = 0;
  std::map<Service, size_t> largest_event_;  // since the start, for the log
  GenaClient gena_;
  SsdpListener ssdp_;
  std::map<std::string, std::string> household_ip_;  // household -> a speaker IP in it
  std::map<std::string, std::string> household_of_uuid_;
  std::map<std::string, Topology> topology_;            // by household
  struct LayoutRetry {
    int64_t due = 0;
    int64_t wait_ms = 0;
  };
  std::map<std::string, LayoutRetry> layout_retry_;  // household whose room list did not fit in the RAM
  std::map<std::string, int64_t> last_seen_;            // room uuid -> ms
  std::map<std::string, int64_t> last_probe_;           // room uuid -> ms of its last volume read, or when it went offline
  std::map<std::string, int64_t> confirm_at_;           // room uuid that did not answer -> ms; an answer takes it away
  int64_t last_offline_probe_ = 0;
  bool answered_ = true;  // the last request got a reply
  std::set<std::string> silent_ips_;  // speakers that did not answer their last request
  std::set<std::string> fixed_open_;  // room uuids whose GetOutputFixed got no answer yet
  std::string recovering_;            // room uuid in run_recovery_()
  std::map<std::string, std::string> favorites_update_;  // household -> last FavoritesUpdateID event value
  std::set<std::string> room_subscribed_;               // room uuids with RenderingControl events
  struct Recovery {
    size_t attempt = 0;
    int64_t due = 0;  // ms; 0: at once
    bool volume_failed = false;  // an earlier try could not read the volume
  };
  std::map<std::string, Recovery> recover_;  // room uuid -> its next try
  int64_t last_discovery_ = 0;
  int64_t last_poll_ = 0;
  int64_t last_resubscribe_ = 0;
  int64_t last_liveness_ = 0;
  bool paused_ = false;       // no_network() since the last step
  int64_t silence_from_ = 0;  // offline_after_ms counts from here at the earliest
  bool started_ = false;
  bool discovered_ = false;
};

}  // namespace sonos_core
