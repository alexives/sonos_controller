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
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "discovery.h"
#include "gena.h"
#include "inputs.h"
#include "model.h"
#include "services.h"
#include "systems.h"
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
  SYSTEMS,         // a Sonos system was found, changed or is gone; id ""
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
  // So long after a start, each subscription is renewed every 5 minutes: when
  // the ones from before a restart end (after 20 minutes at most), a speaker can
  // drop the new ones too, and only a renewal shows that. Later the time that
  // the speaker grants counts.
  uint32_t renew_often_ms = 25 * 60000;
  bool listen_ssdp = true;           // ssdp:byebye marks a room offline at once
  // The visible rooms of all systems that are on. 0: no limit. A system that
  // is known stays on, also when it grows.
  size_t max_rooms = 0;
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

  // Sonos systems. set_systems() gives back what systems() said before a
  // restart, before start(). Save them when Change::SYSTEMS comes and
  // systems_settled() is true.
  void set_systems(const SonosSystems &saved);
  SonosSystems systems();
  // False until it is sure that the system of the default room has its place:
  // a device with an older version saved only the room.
  bool systems_settled() const { return this->settled_; }
  size_t max_rooms() const { return this->cfg_.max_rooms; }  // 0: no limit
  // The last one that is on stays on, and one over max_rooms stays off. With
  // follow_room(), one is on: the other goes off.
  void set_system_on(size_t place, bool on);
  void forget_system(size_t place);     // the next one of its type can take the place
  void use_system_again(size_t place);  // the one that was forgotten can take it

  // For a device with one room on its screen and little RAM: from the first
  // call on, only this room and its group are read and followed, and the state
  // has no other room. Empty: no room is chosen yet. view() of this room gives the
  // visible room that it belongs to while it is bonded to another one.
  void follow_room(const std::string &room_uuid);
  // The rooms of the system that is on, for the choice. They are kept for 20 s
  // after a call, and while no room is chosen.
  RoomChoices room_choices();
  // A picture loads: the RAM is short for a moment, and that is no reason to give something up.
  void set_picture_loads(bool on) { this->picture_loads_ = on; }
  GiveUp given_up() const { return this->given_up_; }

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
  void play_favorite(const std::string &coordinator, const std::string &favorite_id);  // FavoriteRow::id()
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
  // The newest event that had some value.
  struct Told {
    size_t sid = 0;  // a hash; 0: none
    uint32_t seq = 0;
    void by(const GenaEvent &ev);
    bool before(const GenaEvent &ev) const;  // also when that was another subscription
  };
  // Worker-only extras per group, not shown to the UI.
  struct GroupRaw {
    std::string enqueued_uri;
    std::string valid_play_modes;
    bool valid_play_modes_known = false;
    bool group_subscribed = false;
    bool av_subscribed = false;
    bool due = false;  // read_part_() reads it
    // The newest events with the values that no read gives.
    Told snooze, enqueued, play_modes, volume_changeable;
  };
  enum class Read : uint8_t { OK, FAILED, NO_RAM };
  struct LookedUp {
    std::string household, ip;
  };
  struct Waiting {
    std::string ip;
    size_t place;
  };
  // What a room list says besides the group of the followed room.
  struct ListSeen {
    int rooms = 0, more = 0;
    std::vector<std::string> names, speakers, spares;
    std::vector<RoomChoice> choices;
    std::set<std::string> saved;  // speakers that are saved for a system
    bool proven = false;       // it has a room of looked_up_ at its address
    bool room_hidden = false;  // the followed room is in it, but is no visible room
    std::vector<ListedPlayer> players;
    std::vector<std::pair<uint32_t, std::string>> renamed;  // rooms with an Input
  };
  // What the settings page asked for, until the worker does it.
  struct SystemOp {
    enum Kind : uint8_t { ON, OFF, FORGET, USE_AGAIN } kind;
    size_t place;
    uint32_t hash;  // of the system that was in the place
  };
  // What read_part_() still has to read of a household.
  struct Household {
    bool rooms_due = false, alarms_due = false, favorites_due = false;
    bool has_rooms = false, has_alarms = false, has_favorites = false;  // read once
    int speakers = 0;   // that took over in this full read
    int retries = 0;    // of what was never read, since the last full read
    int64_t retry_at = 0;  // 0: none
    bool part_of_favorites = false;  // the read took too long: these are the first ones
  };

  void log_(LogLevel level, const char *fmt, ...);
  void note_(Change kind, const std::string &id, const std::string &text = "");  // lock held
  void enqueue_(Command cmd);
  void run_commands_();
  // Before a command: whether its speaker is at the address that it goes to.
  // Finds the new address when it is not. False: no command, `error` says why.
  bool find_target_(const std::string &uuid, std::string &error);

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
  void lose_household_(const std::string &household);
  bool parts_left_() const;
  bool read_part_();  // false: none was left
  bool read_household_part_(bool Household::*due);
  bool read_new_part_();    // a new room, or a group with no state yet
  bool read_known_part_();  // a group again, or the volume of a room
  bool look_up_part_();     // asks a player for its household
  void end_read_();
  // Another speaker of the household gives its lists and events from now on.
  bool other_speaker_(const std::string &household);
  void mark_groups_(const std::string &household, bool only_new);
  bool read_marked_group_(const std::string &coordinator, const std::string &ip);  // false: no call
  // Whether the layout changed. `refused`: the list is of another household.
  // Takes `parsed`; with `reader`, what it kept of an event.
  bool refresh_topology_(const std::string &household, const std::string &ip, Topology *parsed = nullptr,
                         bool *refused = nullptr, RoomListReader *reader = nullptr);

  // The systems (systems.cpp).
  int place_of_(const std::string &household) const;  // -1: none
  bool is_on_(const std::string &household) const;
  bool all_places_here_() const;
  void queue_op_(SystemOp::Kind kind, size_t place);
  bool apply_op_(SonosSystems &all, const SystemOp &op) const;  // false: not permitted, or nothing to do
  void apply_systems_();     // what the settings page changed
  void mark_household_(const std::string &household, Household &h);
  bool speaks_for_(const DiscoveredPlayer &p) const;  // its address is in the room list of that household
  bool special_(const std::string &uuid) const;       // the chosen room, or a saved speaker of a system that is not here
  void add_lookups_(std::vector<DiscoveredPlayer> players);
  void looked_up_household_(const DiscoveredPlayer &p, const std::string &household);
  bool late_lookup_();  // one that waits since an earlier read
  bool decide_waiting_();
  bool may_replace_(size_t place, const std::string &household, bool proven);
  void ignore_(const std::string &household, int place);
  bool accept_(const std::string &household, const std::string &ip, Topology &list, const RoomListReader *reader);
  bool use_list_(const std::string &household, const std::string &ip, Topology &list, const RoomListReader *reader,
                 bool *refused);
  bool is_of_another_(const std::string &household, const Topology &list) const;
  void wrong_speaker_(const std::string &household, const std::string &ip, const Topology &list);
  void see_list_(const std::string &household, const Topology &list, const RoomListReader *reader);
  ListSeen look_at_(const Topology &list) const;
  void limit_list_(Topology &list, const std::string &chosen) const;
  // The speaker that gave this list belongs to another system now.
  bool moved_(const std::string &household, const std::string &ip, const Topology &list, bool *refused);
  Read read_line_(const std::string &household, const std::string &ip);
  void drop_state_(const std::string &household);  // its rooms, favorites, alarms and subscriptions
  void drop_household_(const std::string &household);
  void forget_gone_();  // what is kept for rooms and systems that are gone
  void replace_speakers_();
  void turn_on_(size_t place);  // and the other one off: for one room
  std::string chosen_room_();   // the followed room, or the default room
  void settle_();

  // One room (follow.cpp).
  void apply_follow_();
  bool wait_for_room_() const;
  bool room_here_() const;  // it is online and its speaker gives the lists
  std::shared_ptr<RoomListReader> new_reader_(bool with_room = true);
  bool follow_list_(const std::string &household, const std::string &ip, const Topology &list,
                    const RoomListReader &reader);
  void lost_address_(const std::string &household, const std::string &uuid);
  void add_choice_(const Room &r);
  void take_choices_();
  void tend_lists_();     // the room lists for the settings page
  bool room_online_(const std::string &uuid);  // true for one that is not known
  void check_missing_();  // the room is in no list for a while
  bool wait_for_ram_();  // before a full read; false: go on
  bool give_up_(const char *why);  // false: nothing is left
  void take_back_();

  // The inputs of the speakers (inputs.cpp). A speaker is asked once, and
  // rarely after that: when it restarts, when its address changes, and every 6
  // hours. Its room list says the first two. The questions come after all else,
  // one in a step that made no other request.
  void play_input_(const std::string &coordinator, const std::string &id);
  InputCheck *input_check_(uint32_t uuid);
  std::shared_ptr<const Input> input_(uint32_t uuid) const;
  void put_input_(const Input &input);
  void drop_input_(uint32_t uuid);
  void forget_input_(uint32_t uuid);  // and nobody asks the speaker
  void input_changed_();              // tend_inputs_() tells it, once for a round of questions
  void input_here_(InputCheck &check);
  void list_input_player_(const Room &r, bool visible);
  void list_inputs_(const std::string &household, const Topology &list);
  void input_speaker_answers_(const std::string &ip);
  void input_speaker_left_(const std::string &uuid);
  void read_input_part_();
  void read_input_name_();
  void input_failed_(uint32_t uuid, const std::string &why);
  void input_read_(uint32_t uuid, std::unique_ptr<Input> input);
  void count_inputs_left_out_();
  bool give_up_inputs_();  // lock held; false: there are none
  void ask_inputs_again_(bool only_left_out);
  void input_event_(const GenaEvent &ev);
  bool refused_input_events_(const std::string &ip, Service service);
  std::vector<std::string> input_event_ips_() const;
  void tend_inputs_();
  void check_inputs_cable_();
  void check_inputs_gone_();
  void derive_input_(GroupState &g);  // lock held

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
  Read read_followed_favorites_(const std::string &household, const std::string &ip);
  void take_favorites_(const std::string &household, std::vector<Favorite> &&all);  // lock held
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
  // Reads what an old event was about, in place of using it. False: it can be used.
  bool handle_old_event_(const GenaEvent &ev);
  void handle_ssdp_(const SsdpNotify &n);
  void poll_unsubscribed_();  // sets marks only
  // A read shows a change, and there is a subscription that should have told it.
  // When no event comes soon, the speaker does not send them any more, whatever
  // the cause: renew_untold_() makes a new one.
  void untold_change_(const std::string &ip, Service service);
  void renew_untold_();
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
  SonosSystems systems_;  // only the worker changes them
  std::vector<SystemOp> system_ops_;
  std::string follow_next_;
  RoomChoices choices_;

  std::atomic<bool> settled_{false};
  std::atomic<bool> following_{false}, follow_changed_{false};
  std::atomic<int64_t> choices_until_{0};
  std::atomic<bool> picture_loads_{false};
  std::atomic<GiveUp> given_up_{GiveUp::NOTHING};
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
  // Lookups: one read spends LOOKUP_MS on players that do not answer. The
  // others wait, and are asked one at a time with LATE_LOOKUP_MS in between.
  static constexpr int LOOKUP_MS = 10000;
  static constexpr int LATE_LOOKUP_MS = 20000;
  static constexpr size_t MAX_IGNORED = 8, MAX_IGNORED_PLAYERS = 128;
  std::deque<DiscoveredPlayer> late_lookups_;
  int64_t next_late_lookup_ = 0, lookup_silence_ms_ = 0;
  std::map<std::string, int64_t> silent_lookups_;  // address -> when it did not answer
  std::map<std::string, LookedUp> looked_up_;      // special_() players: what they said in this search
  std::map<std::string, Waiting> waiting_;         // by household: takes a place only if nobody names the old one
  std::vector<std::pair<uint32_t, int>> ignored_;  // system_hash(), type
  std::vector<uint32_t> ignored_players_;          // hashes of their uuids
  int unsettled_reads_ = 0;
  bool systems_changed_ = false;  // apply_systems_() makes the rest fit to them
  bool nobody_ = true;            // the last search found no player at all
  bool list_read_ = false;       // the last room list was good
  bool speaker_offline_ = false;  // a room went offline or came back: replace_speakers_()
  int sync_untold_ = 0;           // speakers that did not answer an UNSUBSCRIBE in this pass

  // The room that is followed.
  std::string room_;   // as chosen
  std::string host_;   // the visible room that it belongs to
  ListSeen seen_list_;
  std::vector<std::string> spares_;  // addresses of other rooms, for the lists while the room is silent
  std::shared_ptr<RoomListReader> event_reader_;
  bool look_only_ = false;         // this read only searches, for the settings page
  bool page_open_ = false, choices_wanted_ = false, room_absent_ = false;
  int64_t last_choices_ = 0, missing_since_ = 0;
  int64_t commands_wait_ = 0;  // for the list with the new room, until this time
  int64_t ram_wait_ = 0, picture_since_ = 0, back_at_ = 0, back_wait_ = RamLimits::BACK_MS;
  int64_t came_back_ = 0, group_again_ = 0, favorites_again_ = 0;  // 0: none
  struct {
    std::string ip, id;
    int total = -1;
    int64_t at = 0;
    bool changed = false;  // an event said so, or more of them can fit now
    bool part = false;     // the read took too long: these are the first ones
  } favorites_read_;

  std::vector<InputCheck> input_checks_;
  std::unique_ptr<Input> input_found_;  // its name is not read yet
  int64_t input_gap_ = 0;       // no silent speaker is asked before
  int64_t inputs_changed_ = 0;  // since then, and not told yet; 0: nothing

  std::set<std::string> new_rooms_;       // volume and fixed volume not read yet
  std::set<std::string> volume_again_;    // room uuids: an old event was about their volume
  // The subscriptions.
  static constexpr int SUBSCRIBE_CALLS = 4;  // in one part
  static constexpr int SUBSCRIBE_MS = 200;   // no new one after this time
  // By address and service: until when an event can still come for a change that
  // a read showed, and when such a subscription got replaced.
  std::map<std::pair<std::string, Service>, int64_t> untold_, replaced_;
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
