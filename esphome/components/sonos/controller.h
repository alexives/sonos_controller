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
  // Worker thread: a search or a part of a full read is left.
  bool parts_left_for_test() const { return this->reading_ || this->parts_left_(); }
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
  // Any thread: a full read is not at its end, or something else is still to
  // read. Each hold() in that time makes it longer.
  bool busy() const { return this->busy_; }
  uint16_t event_port() const { return this->gena_.port(); }
  size_t subscription_count() const { return this->gena_.count(); }
  void log_state();

  // ---- Any thread ----
  // True from a room list that does not fit in the RAM until one does. The
  // state is the last one that did; the worker tries again by itself.
  bool short_of_memory() const { return this->short_of_memory_; }
  size_t subscriptions() const { return this->subscriptions_; }  // at the start of the last step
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
    bool due = false;  // read_part_() reads it
  };
  enum class Read : uint8_t { OK, FAILED, NO_RAM };
  // What read_part_() still has to read of a household.
  struct Household {
    bool rooms_due = false, alarms_due = false, favorites_due = false;
    bool has_rooms = false, has_alarms = false, has_favorites = false;  // read once
    int speakers = 0;   // that took over in this full read
    int retries = 0;    // of what was never read, since the last full read
    int64_t retry_at = 0;  // 0: none
  };

  void log_(LogLevel level, const char *fmt, ...);
  void note_(Change kind, const std::string &id, const std::string &text = "");  // lock held
  void enqueue_(Command cmd);
  void run_commands_();

  // The full read, the first subscriptions and the poll are done in parts, one
  // for each step, so that commands and events run in between. What is still to
  // read has a mark: Household, GroupRaw::due, new_rooms_, lookups_, sync_. A
  // part takes its mark away, asks, and stores the reply in the same step: an
  // old reply cannot replace a newer event.
  void start_read_();   // the search for players, then everything
  void search_part_();  // while the search runs
  void start_search_(PlayerSearch::How how);
  void use_players_(std::vector<DiscoveredPlayer> players, const char *how);
  void found_household_(const std::string &household, const std::string &ip);
  void drop_lost_households_();
  bool parts_left_() const;
  bool read_part_();  // false: none was left
  bool read_household_part_(bool Household::*due);
  bool read_new_part_();    // a new room, or a group with no state yet
  bool read_known_part_();  // a group again
  bool look_up_part_();     // asks a player for its household
  void end_read_();
  // Another speaker of the household gives its lists and events from now on.
  bool other_speaker_(const std::string &household);
  void mark_groups_(const std::string &household, bool only_new);
  bool read_marked_group_(const std::string &coordinator, const std::string &ip);  // false: no call
  // Whether the layout changed. `refused`: the list is of another household.
  // Takes `parsed`.
  bool refresh_topology_(const std::string &household, const std::string &ip, Topology *parsed = nullptr,
                         bool *refused = nullptr);
  // Whether the RAM has room for the rooms and groups of this list.
  bool layout_fits_(const std::string &household, const Topology &list) const;
  void wait_for_layout_(const std::string &household, const char *why);
  bool retry_layout_();  // false when none was due
  void layout_changed_(const std::string &household);  // new groups are read, and all subscribed
  void rebuild_layout_();  // worker only, lock held
  void apply_hidden_();    // hidden_ to the rooms and groups of state_; lock held
  bool read_room_(const std::string &uuid, const std::string &ip, bool first);  // false: no volume
  bool read_group_(const std::string &coordinator, const std::string &ip);
  Read read_favorites_(const std::string &household, const std::string &ip);
  Read read_alarms_(const std::string &household, const std::string &ip);
  std::deque<std::pair<std::string, Service>> wanted_subscriptions_() const;
  // Makes the subscriptions what they must be, a few calls at a time, until
  // sync_ is false. Each one that fails is asked once. With `lists`: only the
  // events about the lists of the households. They come before the lists are
  // read, so that no change falls in between. Returns false when it did nothing.
  bool subscribe_part_(bool lists);
  // All of one speaker, up to its first failure. Returns false for a failure.
  bool subscribe_speaker_(const std::string &ip);
  void update_subscribed_();  // room_subscribed_ and GroupState::subscribed
  // A speaker that restarted forgot its subscriptions: subscribe and read
  // again. One room per call, so that commands run in between.
  // Returns false when no room was due.
  bool run_recovery_();
  void handle_event_(GenaEvent &ev);
  void handle_ssdp_(const SsdpNotify &n);
  void poll_unsubscribed_();  // sets marks only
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
  std::set<std::string> offline_ips_() { return this->ips_(false); }
  std::set<std::string> online_ips_() { return this->ips_(true); }
  std::set<std::string> ips_(bool online);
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

  std::atomic<bool> hold_{false}, held_{false}, busy_{false};
  std::atomic<bool> short_of_memory_{false};
  std::atomic<size_t> subscriptions_{0};

  // Worker only.
  uint32_t failed_events_ = 0;
  std::map<Service, size_t> largest_event_;  // since the start, for the log
  GenaClient gena_;
  SsdpListener ssdp_;
  std::map<std::string, std::string> household_ip_;  // household -> a speaker IP in it
  std::map<std::string, Household> households_;      // the same ones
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
  // The full read.
  bool reading_ = false;      // from the search to its last part
  int64_t last_read_ = 0;     // its end
  int64_t read_soon_ = 0;     // the next one is due then, or after discovery_interval_ms; NEVER: only the latter
  int64_t search_again_ = 0;  // after a search that could not start: no read before this
  PlayerSearch search_;
  int64_t search_from_ = 0;
  std::set<std::string> found_;           // households, in this read
  std::deque<DiscoveredPlayer> lookups_;  // players whose household is not known yet
  bool silent_lookup_ = false;            // one got no answer: the others wait until new groups are read
  std::set<std::string> new_rooms_;       // volume and fixed volume not read yet
  // The subscriptions.
  static constexpr int SUBSCRIBE_CALLS = 4;  // in one part
  static constexpr int SUBSCRIBE_MS = 200;   // no new one after this time
  bool sync_ = false;
  std::set<std::pair<std::string, Service>> sync_failed_;  // in this pass
  std::set<std::string> sync_silent_;                      // speakers that did not answer in this pass
  std::string sync_error_;                                 // the first one
  uint32_t requests_ = 0;  // since the start

  bool polling_ = false;  // the groups without events are read
  int64_t last_poll_ = 0;
  int64_t last_resubscribe_ = 0;
  int64_t last_liveness_ = 0;
  bool paused_ = false;       // no_network() since the last step
  int64_t silence_from_ = 0;  // offline_after_ms counts from here at the earliest
  bool started_ = false;
};

}  // namespace sonos_core
