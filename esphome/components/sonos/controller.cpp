#include "controller.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include <unistd.h>

#include "clock.h"
#include "memory.h"

namespace sonos_core {

namespace {

constexpr int64_t NEVER = INT64_MAX;
constexpr int SEARCH_MS = 2000;       // mDNS, and SSDP again
constexpr int SEARCH_PART_MS = 100;   // of that, in one step
constexpr int SEARCH_AGAIN_MS = 2000;  // after a search that could not start: no socket is free
constexpr int READ_AGAIN_MS = 5000;   // after an event that could not be read
constexpr int OTHER_SPEAKERS = 2;     // that take over in one full read, 4 s each
constexpr int LIST_RETRY_MS = 60000;  // for a list that was never read
constexpr int LIST_RETRIES = 3;
constexpr int NOT_HERE_MS = 30000;      // the next search, while the chosen room does not answer
constexpr int UNSETTLED_READS = 3;      // full reads without the default room, then what is there counts
constexpr int SURE_MS = 2000;           // two speakers cannot swap their addresses in this time
constexpr int UNTOLD_MS = 20000;         // a speaker sends an event again after 19 s
constexpr int REPLACE_MS = 1200000;      // the same subscription is replaced again after this time
constexpr int MAX_UNTOLD = 2;           // speakers that did not answer an UNSUBSCRIBE: the rest get none

DidlItem first_didl(const std::string &didl) {
  if (didl.empty() || didl == "NOT_IMPLEMENTED")
    return {};
  auto items = parse_didl(didl);
  return items.empty() ? DidlItem{} : items.front();
}

// Now-playing fields from the track and the source (radio station or
// queue) metadata.
void apply_track(GroupState &g, const DidlItem &track, const DidlItem &source, const std::string &ip) {
  bool stream = classify_source(g.av_transport_uri) == Source::STREAM;
  g.title = track.title;
  g.artist = track.creator;
  g.album = track.album;
  g.art_url = absolute_art_url(!track.album_art.empty() ? track.album_art : source.album_art, ip);
  g.station = source.title;
  // Radio: the track title is often the stream file name, and the song is
  // in streamContent ("Artist - Title").
  if (!track.stream_content.empty()) {
    g.title = track.stream_content;
    g.artist.clear();
  } else if (g.title.empty() || (track.creator.empty() && !source.title.empty() && (track.uri.empty() || stream))) {
    // A stream with no song info: the track title is the stream file name
    // (it can hold the household location), so show the station.
    g.title = source.title;
  }
}

// The entry for `id` in this household, or a new one at the end. A speaker can
// be in the lists of two households: then the new one starts as a copy.
template<typename T>
T &entry(std::vector<T> &list, std::string T::*key, const std::string &id, const std::string &household) {
  const T *other = nullptr;
  for (auto &x : list) {
    if (x.*key != id)
      continue;
    if (x.household_id == household)
      return x;
    other = &x;
  }
  T added = other != nullptr ? *other : T{};
  list.push_back(std::move(added));
  return list.back();
}

// Whether two lists have the same groups, with the same rooms, names and addresses.
bool same_layout(const Topology &a, const Topology &b) {
  auto same_room = [&](const std::string &x, const std::string &y) {
    const Room *r = a.room(x), *s = b.room(y);
    return x == y && (r == nullptr || s == nullptr ? r == s : r->name == s->name && r->ip == s->ip);
  };
  return std::equal(a.groups.begin(), a.groups.end(), b.groups.begin(), b.groups.end(),
                    [&](const Group &x, const Group &y) {
                      return x.coordinator == y.coordinator && x.more == y.more &&
                             std::equal(x.members.begin(), x.members.end(), y.members.begin(), y.members.end(), same_room);
                    });
}

}  // namespace

const char *change_name(Change c) {
  switch (c) {
    case Change::TOPOLOGY:
      return "topology";
    case Change::GROUP:
      return "group";
    case Change::ROOM_VOLUME:
      return "room_volume";
    case Change::FAVORITES:
      return "favorites";
    case Change::ALARM_STARTED:
      return "alarm_started";
    case Change::ALARM_ENDED:
      return "alarm_ended";
    case Change::COMMAND_FAILED:
      return "command_failed";
    case Change::SYSTEMS:
      return "systems";
  }
  return "?";
}

void Controller::log_(LogLevel level, const char *fmt, ...) {
  char buf[320];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (this->log_fn_)
    this->log_fn_(level, buf);
  else
    fprintf(stderr, "[sonos] %s\n", buf);
}

void Controller::note_(Change kind, const std::string &id, const std::string &text) {
  this->state_.version++;
  if (kind != Change::COMMAND_FAILED) {
    for (const auto &c : this->changes_)
      if (c.kind == kind && c.id == id)
        return;
  }
  this->changes_.push_back({kind, id, text});
}

// ---- Any thread ----

State Controller::snapshot() {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_;
}

RoomView Controller::view(const std::string &room_uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_.view(room_uuid);
}

uint32_t Controller::version() {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_.version;
}

std::vector<ChangeEvent> Controller::take_changes() {
  std::lock_guard<std::mutex> g(this->lock_);
  std::vector<ChangeEvent> out;
  out.swap(this->changes_);
  return out;
}

void Controller::set_room_hidden(const std::string &uuid, bool hidden) {
  std::lock_guard<std::mutex> g(this->lock_);
  if (hidden ? !this->hidden_.insert(uuid).second : this->hidden_.erase(uuid) == 0)
    return;
  // Not rebuild_layout_(): this is not the worker, and that reads topology_.
  this->apply_hidden_();
  this->note_(Change::TOPOLOGY, "");
}

void Controller::set_hidden_rooms(const std::set<std::string> &uuids) {
  std::lock_guard<std::mutex> g(this->lock_);
  if (this->hidden_ == uuids)
    return;
  this->hidden_ = uuids;
  this->apply_hidden_();
  this->note_(Change::TOPOLOGY, "");
}

void Controller::set_default_room(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  if (this->state_.default_room == uuid)
    return;
  this->state_.default_room = uuid;
  this->note_(Change::TOPOLOGY, "");
}

void Controller::enqueue_(Command cmd) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->queue_.push_back(std::move(cmd));
}

void Controller::play(const std::string &c) {
  this->enqueue_({"Play", c, [this, c](std::string &e) { return sonos_core::play(this->ip_of_(c), &e); }});
}

void Controller::pause(const std::string &c) {
  this->enqueue_({"Pause", c, [this, c](std::string &e) { return sonos_core::pause(this->ip_of_(c), &e); }});
}

void Controller::stop_playback(const std::string &c) {
  this->enqueue_({"Stop", c, [this, c](std::string &e) { return sonos_core::stop(this->ip_of_(c), &e); }});
}

void Controller::next(const std::string &c) {
  this->enqueue_({"Next", c, [this, c](std::string &e) { return next_track(this->ip_of_(c), &e); }});
}

void Controller::previous(const std::string &c) {
  this->enqueue_({"Previous", c, [this, c](std::string &e) { return previous_track(this->ip_of_(c), &e); }});
}

void Controller::begin_group_volume(const std::string &c) {
  this->enqueue_({"SnapshotGroupVolume", c,
                  [this, c](std::string &e) { return snapshot_group_volume(this->ip_of_(c), &e); }});
}

void Controller::set_group_volume(const std::string &c, int volume) {
  {
    std::lock_guard<std::mutex> g(this->lock_);
    bool queued = this->pending_group_volume_.count(c) != 0;
    this->pending_group_volume_[c] = volume;
    if (queued)
      return;  // the queued command sends the newest value
  }
  this->enqueue_({"SetGroupVolume", c, [this, c](std::string &e) {
                    int v;
                    {
                      std::lock_guard<std::mutex> g(this->lock_);
                      auto it = this->pending_group_volume_.find(c);
                      if (it == this->pending_group_volume_.end())
                        return true;
                      v = it->second;
                      this->pending_group_volume_.erase(it);
                    }
                    return sonos_core::set_group_volume(this->ip_of_(c), v, &e);
                  }});
}

void Controller::set_room_volume(const std::string &r, int volume) {
  {
    std::lock_guard<std::mutex> g(this->lock_);
    const RoomState *room = this->state_.room(r);
    if (room != nullptr && room->fixed_volume) {
      this->note_(Change::COMMAND_FAILED, r, "SetVolume: " + room->label + " has fixed volume");
      return;
    }
    bool queued = this->pending_room_volume_.count(r) != 0;
    this->pending_room_volume_[r] = volume;
    if (queued)
      return;
  }
  this->enqueue_({"SetVolume", r, [this, r](std::string &e) {
                    int v;
                    {
                      std::lock_guard<std::mutex> g(this->lock_);
                      auto it = this->pending_room_volume_.find(r);
                      if (it == this->pending_room_volume_.end())
                        return true;
                      v = it->second;
                      this->pending_room_volume_.erase(it);
                    }
                    return sonos_core::set_volume(this->ip_of_(r), v, &e);
                  }});
}

void Controller::set_play_mode(const std::string &c, bool shuffle, Repeat repeat) {
  std::string mode = make_play_mode(shuffle, repeat);
  this->enqueue_({"SetPlayMode " + mode, c,
                  [this, c, mode](std::string &e) { return sonos_core::set_play_mode(this->ip_of_(c), mode, &e); }});
}

void Controller::set_crossfade(const std::string &c, bool on) {
  this->enqueue_({"SetCrossfadeMode", c,
                  [this, c, on](std::string &e) { return set_crossfade_mode(this->ip_of_(c), on, &e); }});
}

void Controller::join(const std::string &room, const std::string &c) {
  this->enqueue_({"Join", room, [this, room, c](std::string &e) { return join_group(this->ip_of_(room), c, &e); }});
}

void Controller::leave(const std::string &room) {
  {
    std::lock_guard<std::mutex> g(this->lock_);
    const GroupState *gs = this->state_.group(room);
    if (gs != nullptr && gs->members.size() > 1) {
      this->note_(Change::COMMAND_FAILED, room, "Leave: the coordinator cannot leave its own group");
      return;
    }
  }
  this->enqueue_({"Leave", room, [this, room](std::string &e) { return leave_group(this->ip_of_(room), &e); }});
}

void Controller::group_all(const std::string &c) {
#ifdef SONOS_TEST_HOOKS
  if (!this->refuse_group_all_.empty()) {
    this->log_(LogLevel::WARN, "GroupAll on %s failed: %s", c.c_str(), this->refuse_group_all_.c_str());
    std::lock_guard<std::mutex> g(this->lock_);
    this->note_(Change::COMMAND_FAILED, c, "GroupAll: " + this->refuse_group_all_);
    return;
  }
#endif
  std::vector<std::string> rooms;
  this->read([&](const State &s) {
    for (const auto &r : s.rooms)
      if (s.eligibility(r.uuid, c).can_join)
        rooms.push_back(r.uuid);
  });
  for (const auto &r : rooms)
    this->join(r, c);
}

void Controller::play_favorite(const std::string &c, const std::string &fav_id) {
  const Source source = classify_source(fav_id);
  if (source == Source::LINE_IN || source == Source::TV)
    return this->play_input_(c, fav_id);
  this->enqueue_({"PlayFavorite " + fav_id, c, [this, c, fav_id](std::string &e) {
                    DidlItem item;
                    {
                      std::lock_guard<std::mutex> g(this->lock_);
                      const std::string hh = this->household_of_(c);
                      for (const auto &f : this->state_.favorites) {
                        if (f.id != fav_id || f.household_id != hh)
                          continue;
                        item.id = f.id;
                        item.title = f.title;
                        item.uri = f.uri;
                        item.res_md = f.res_md;
                      }
                    }
                    if (item.id.empty()) {
                      e = "no favorite " + fav_id + " in this household";
                      return false;
                    }
                    return sonos_core::play_favorite(this->ip_of_(c), c, item, &e);
                  }});
}

void Controller::snooze_alarm(const std::string &c, int minutes) {
  char dur[16];
  snprintf(dur, sizeof(dur), "%02d:%02d:00", minutes / 60, minutes % 60);
  std::string d = dur;
  this->enqueue_({"SnoozeAlarm", c, [this, c, d](std::string &e) { return sonos_core::snooze_alarm(this->ip_of_(c), d, &e); }});
}

void Controller::stop_alarm(const std::string &c) {
  this->enqueue_({"StopAlarm", c, [this, c](std::string &e) { return sonos_core::stop(this->ip_of_(c), &e); }});
}

// ---- Worker thread ----

void Controller::start() {
  if (this->started_)
    return;
  if (!this->gena_.start(this->cfg_.event_port, this->cfg_.renew_often_ms))
    this->log_(LogLevel::ERROR, "Could not open the event server on port %u; state is polled", this->cfg_.event_port);
  else
    this->log_(LogLevel::INFO, "Event server on port %u", this->gena_.port());
  if (this->cfg_.listen_ssdp) {
    std::string err;
    if (!this->ssdp_.start(&err))
      this->log_(LogLevel::WARN, "%s; offline rooms are found by timeout only", err.c_str());
  }
  int64_t now = now_ms();
  this->last_poll_ = this->last_resubscribe_ = this->last_liveness_ = now;
  this->started_ = true;
}

void Controller::stop() {
  this->gena_.stop();
  this->ssdp_.stop();
  this->started_ = false;
  // The next start() reads everything.
  this->search_.stop();
  this->lookups_.clear();
  this->late_lookups_.clear();
  this->waiting_.clear();
  this->look_only_ = false;
  this->volume_again_.clear();
  this->untold_.clear();
  this->sync_ = this->reading_ = this->polling_ = false;
  this->read_soon_ = this->search_again_ = 0;
  this->busy_ = false;
  for (auto &h : this->households_)
    h.second = Household{};
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &r : this->raw_)
    r.second.due = false;
}

bool Controller::hold(bool on, int timeout_ms) {
  this->hold_ = on;
  if (!on)
    return true;
  const int64_t until = now_ms() + timeout_ms;
  while (!this->held_) {
    if (now_ms() >= until) {
      this->hold_ = false;
      return false;
    }
    usleep(20000);
  }
  return true;
}

void Controller::step() {
  struct Observe {
    explicit Observe(HttpObserver *o) { set_http_observer(o); }
    ~Observe() { set_http_observer(nullptr); }
  } observe(this);
  bool cut_off = this->paused_;
  if (this->hold_) {
    const int64_t from = now_ms();
    this->held_ = true;
    while (this->hold_)
      usleep(20000);
    this->held_ = false;
    cut_off = true;
    // Nobody could be heard in that time. It only leaves the silence of a room
    // out for that long: holds that come often must not hide that it is gone.
    const int64_t held = now_ms() - from;
    this->silence_from_ += held;
    for (auto &seen : this->last_seen_)
      if (seen.second != 0)  // 0 is one that said byebye: replace_speakers_() looks for it
        seen.second += held;
  }
  if (!this->started_)
    this->start();
  this->subscriptions_ = this->gena_.count();
  int64_t now = now_ms();
  if (this->paused_) {
    this->paused_ = false;
    this->silence_from_ = now;
    this->confirm_at_.clear();
    this->silent_ips_.clear();
    this->gena_.doubt("");  // a router that starts again can give new addresses
  }
  // Nobody took the answers in that time.
  if (cut_off && this->search_.running())
    this->start_search_(PlayerSearch::How::MDNS);
  this->apply_systems_();
  if (this->following_) {
    this->apply_follow_();
    this->tend_lists_();
  }
  this->replace_speakers_();
  int64_t interval = this->cfg_.discovery_interval_ms;
  if (this->following_ && !this->room_.empty() && !this->room_here_())
    interval = std::min<int64_t>(interval, NOT_HERE_MS);
  if (this->household_ip_.empty())
    interval = std::min<int64_t>(interval, this->nobody_ ? 0 : READ_AGAIN_MS);
  // A full read takes long in a large home: the renewals come first.
  if (!this->reading_ && now >= this->search_again_ &&
      ((this->household_ip_.empty() && this->nobody_) ||
       (now >= std::min(this->read_soon_, this->last_read_ + interval) && !this->gena_.renewal_due())) &&
      !(this->following_ && (now < this->ram_wait_ || this->wait_for_ram_())))
    this->start_read_();
  if (this->search_.running())
    this->search_part_();

  this->run_commands_();

  const bool renewed = this->gena_.poll(
      this->search_.running() || this->parts_left_() ? 0 : 200, [this](GenaEvent &ev) { this->handle_event_(ev); },
      [this](const std::string &ip, Service svc) {
        this->log_(LogLevel::WARN, "Lost the %s subscription on %s; polling", service_info(svc).name, ip.c_str());
        std::string coord = this->coordinator_of_ip_(ip);
        std::lock_guard<std::mutex> g(this->lock_);
        for (auto &gs : this->state_.groups)
          if (gs.coordinator == coord && svc != Service::AUDIO_IN)
            gs.subscribed = false;
        if (svc == Service::RENDERING_CONTROL)
          for (const auto &hk : this->topology_)
            for (const auto &r : hk.second.rooms)
              if (r.ip == ip)
                this->room_subscribed_.erase(r.uuid);
        // Some have no poll, so new ones come soon: after a moment for one that
        // did not answer.
        this->last_resubscribe_ = now_ms() - 60000 + (this->silent_ips_.count(ip) ? 5000 : 0);
      },
      this->offline_ips_());
  this->ssdp_.poll([this](const SsdpNotify &n) { this->handle_ssdp_(n); });
  if (renewed)
    this->renew_untold_();
  // One of the five: each can wait for a speaker, and commands run in between.
  // The renewals come first: a late one loses its subscription.
  if (renewed && !this->retry_layout_() && !this->run_recovery_() && !this->read_part_() && !this->late_lookup_()) {
    const uint32_t before = this->requests_;
    this->probe_();
    if (this->requests_ == before)
      this->read_input_part_();
  }
  this->tend_inputs_();
  if (this->reading_ && !this->search_.running() && !this->parts_left_())
    this->end_read_();

  now = now_ms();
  if (this->gena_.failed_events() != this->failed_events_) {
    this->failed_events_ = this->gena_.failed_events();
    this->log_(LogLevel::WARN, "Could not read an event; reading the state again in 5 s");
    // Not later than it was: with one bad event after the other it would never come.
    this->read_soon_ = std::min(this->read_soon_, now + READ_AGAIN_MS);
  }
  // The two below only set marks for read_part_(). The time of the poll counts
  // from its end: the probes have their turn then.
  if (!this->parts_left_()) {
    if (this->polling_) {
      this->polling_ = false;
      this->last_poll_ = now;
    } else if (now - this->last_poll_ >= static_cast<int64_t>(this->cfg_.poll_interval_ms)) {
      this->poll_unsubscribed_();
    }
  }
  if (!this->sync_ && now - this->last_resubscribe_ >= 60000) {
    this->sync_ = true;
    this->last_resubscribe_ = now;
  }
  for (auto &h : this->households_) {
    if (h.second.retry_at == 0 || now < h.second.retry_at)
      continue;
    h.second.retry_at = 0;
    h.second.rooms_due |= !h.second.has_rooms;
    h.second.alarms_due |= !h.second.has_alarms;
    h.second.favorites_due |= !h.second.has_favorites;
  }
  if (this->following_) {
    this->check_missing_();
    this->take_back_();
    if (this->favorites_again_ != 0 && now >= this->favorites_again_) {
      this->favorites_again_ = 0;
      this->favorites_read_.changed = true;
      for (auto &h : this->households_)
        h.second.favorites_due |= this->is_on_(h.first) && !this->room_.empty();
    }
    if (this->group_again_ != 0 && now >= this->group_again_) {
      this->group_again_ = 0;
      for (const auto &hk : this->topology_)
        this->mark_groups_(hk.first, false);
    }
  }
  if (now - this->last_liveness_ >= 30000) {
    this->check_silence_();
    this->last_liveness_ = now_ms();
  }
  this->busy_ = this->reading_ || this->parts_left_();
}

void Controller::run_commands_() {
  while (true) {
    Command cmd;
    {
      std::lock_guard<std::mutex> g(this->lock_);
      if (this->queue_.empty() || this->wait_for_room_())
        return;
      cmd = std::move(this->queue_.front());
      this->queue_.pop_front();
    }
    std::string err;
    bool ok = !this->ip_of_(cmd.target).empty();
    if (!ok) {
      err = "unknown speaker";
      // The command does not take its volume, and one that waits stops every later one.
      std::lock_guard<std::mutex> g(this->lock_);
      this->pending_group_volume_.erase(cmd.target);
      this->pending_room_volume_.erase(cmd.target);
    } else {
      ok = this->find_target_(cmd.target, err);
      if (ok) {
        ok = cmd.run(err);
      } else {
        // The next volume is a new command, and does not wait for this one.
        std::lock_guard<std::mutex> g(this->lock_);
        if (cmd.label == "SetGroupVolume")
          this->pending_group_volume_.erase(cmd.target);
        else if (cmd.label == "SetVolume")
          this->pending_room_volume_.erase(cmd.target);
      }
    }
    if (ok) {
      this->log_(LogLevel::DEBUG, "%s on %s: OK", cmd.label.c_str(), cmd.target.c_str());
      // A group without events shows the result at once.
      std::string ip = this->ip_of_(cmd.target);
      bool polled = false;
      {
        std::lock_guard<std::mutex> g(this->lock_);
        const GroupState *gs = this->state_.group(cmd.target);
        polled = gs != nullptr && !gs->subscribed;
      }
      if (polled)
        this->read_group_(cmd.target, ip);
    } else {
      this->log_(LogLevel::WARN, "%s on %s failed: %s", cmd.label.c_str(), cmd.target.c_str(), err.c_str());
      std::lock_guard<std::mutex> g(this->lock_);
      this->note_(Change::COMMAND_FAILED, cmd.target, cmd.label + ": " + err);
    }
  }
}

bool Controller::find_target_(const std::string &uuid, std::string &error) {
  const std::string ip = this->ip_of_(uuid);
  const size_t subscriptions = this->gena_.count();
  const auto who = this->gena_.who_is_at(ip, uuid, SURE_MS, &error);
  if (this->gena_.count() != subscriptions) {
    this->update_subscribed_();
    this->last_resubscribe_ = now_ms() - 60000;  // a new one, soon
  }
  if (who != GenaClient::Who::NOT_SURE)
    return who == GenaClient::Who::SAME;
  std::string there;
  if (read_speaker_uuid(ip, there, &error) && there == uuid)
    return true;
  if (!this->answered_)
    return false;
  this->log_(LogLevel::WARN, "%s is not at %s any more", uuid.c_str(), ip.c_str());
  this->gena_.doubt("");
  // The speaker of the household can be another one too: then the first read only finds that.
  const std::string household = this->household_of_(uuid);
  for (int i = 0; i < 2; i++) {
    auto speaker = this->household_ip_.find(household);
    if (speaker == this->household_ip_.end())
      break;
    if (this->refresh_topology_(household, std::string(speaker->second)))
      this->layout_changed_(household);
    const std::string now = this->ip_of_(uuid);
    if (now.empty() || now == ip)
      continue;
    if (read_speaker_uuid(now, there, &error) && there == uuid)
      return true;
    break;
  }
  this->read_soon_ = 0;
  error = "another device has its address";
  return false;
}

void Controller::start_read_() {
  this->reading_ = true;
  this->read_soon_ = NEVER;
  this->search_from_ = now_ms();
  if (this->following_ && !this->look_only_ && this->room_here_()) {
    // Its own speaker says all that is needed: no search.
    for (auto &h : this->households_) {
      this->mark_household_(h.first, h.second);
      h.second.speakers = h.second.retries = 0;
      h.second.retry_at = 0;
    }
    this->sync_ = true;
    return;
  }
#ifdef SONOS_TEST_HOOKS
  if (this->discover_for_test_) {
    this->use_players_(this->discover_for_test_(), "test");
    return;
  }
#endif
  this->start_search_(PlayerSearch::How::MDNS);
}

// If it cannot start, this read ends and the next one comes soon. Not at once:
// the steps would follow each other with no wait.
void Controller::start_search_(PlayerSearch::How how) {
  std::string err;
  if (this->search_.start(how, SEARCH_MS, &err))
    return;
  this->log_(LogLevel::WARN, "Discovery: %s; trying again in %d s", err.c_str(), SEARCH_AGAIN_MS / 1000);
  this->reading_ = false;
  this->read_soon_ = this->search_again_ = now_ms() + SEARCH_AGAIN_MS;
}

void Controller::search_part_() {
  if (!this->search_.receive(SEARCH_PART_MS))
    return;
  const bool mdns = this->search_.how() == PlayerSearch::How::MDNS;
  auto players = this->search_.take();
  if (players.empty() && mdns)
    this->start_search_(PlayerSearch::How::SSDP);
  else
    this->use_players_(std::move(players), mdns ? "mDNS" : "SSDP");
}

void Controller::use_players_(std::vector<DiscoveredPlayer> players, const char *how) {
  this->log_(LogLevel::INFO, "Discovery: %u players by %s in %d ms", (unsigned) players.size(), how,
             (int) (now_ms() - this->search_from_));
  this->sync_ = true;
  this->nobody_ = players.empty();
  this->found_.clear();
  this->lookups_.clear();
  this->late_lookups_.clear();
  this->looked_up_.clear();
  this->waiting_.clear();
  this->silent_lookup_ = false;
  this->lookup_silence_ms_ = 0;
  if (players.empty())
    return;
  std::set<std::string> special;  // these are asked, whatever is known about them
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &p : players)
      if (this->special_(p.uuid))
        special.insert(p.uuid);
  }
  std::set<std::string> current, ips;
  for (auto &p : players) {
    this->seen_(p.ip);
    current.insert(p.uuid);
    ips.insert(p.ip);
    // An SSDP message can name any household: only a player in the room list of
    // that household needs no question.
    if (!p.household.empty() && (special.count(p.uuid) || !this->speaks_for_(p)))
      p.household.clear();
    auto known = this->household_of_uuid_.find(p.uuid);
    if (p.household.empty() && !p.uuid.empty() && !special.count(p.uuid) && known != this->household_of_uuid_.end())
      p.household = known->second;
  }
  // One that was found stays the speaker of its household, unless its address
  // belongs to a speaker of another one now.
  for (auto &hk : this->household_ip_) {
    auto p = std::find_if(players.begin(), players.end(), [&](const auto &x) { return x.ip == hk.second; });
    if (p != players.end() && !p->household.empty() && p->household != hk.first)
      hk.second.clear();
    else if (p != players.end())
      this->found_household_(hk.first, hk.second);
  }
  std::vector<DiscoveredPlayer> unknown;
  for (auto &p : players) {
    if (p.household.empty()) {
      unknown.push_back(std::move(p));
      continue;
    }
    if (!p.uuid.empty())
      this->household_of_uuid_[p.uuid] = p.household;
    this->found_household_(p.household, p.ip);
  }
  // Forget the players that are gone, or this map grows with each discovery.
  // The same for what is known about the silence of a speaker.
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms) {
      current.insert(r.uuid);
      ips.insert(r.ip);
    }
  for (auto it = this->household_of_uuid_.begin(); it != this->household_of_uuid_.end();)
    it = current.count(it->first) ? std::next(it) : this->household_of_uuid_.erase(it);
  for (auto *m : {&this->last_probe_, &this->confirm_at_})
    for (auto it = m->begin(); it != m->end();)
      it = current.count(it->first) ? std::next(it) : m->erase(it);
  auto keep = [](std::set<std::string> &from, const std::set<std::string> &in) {
    for (auto it = from.begin(); it != from.end();)
      it = in.count(*it) ? std::next(it) : from.erase(it);
  };
  for (const auto &hk : this->household_ip_)
    ips.insert(hk.second);
  keep(this->fixed_open_, current);
  keep(this->silent_ips_, ips);
  // The answer of a speaker can get lost: a household with a room that is
  // online is still there.
  const std::set<std::string> online = this->online_ips_();
  for (const auto &hk : this->household_ip_) {
    auto topo = this->topology_.find(hk.first);
    if (topo != this->topology_.end() && (!hk.second.empty() || this->other_speaker_(hk.first)) &&
        std::any_of(topo->second.rooms.begin(), topo->second.rooms.end(), [&](const Room &r) { return online.count(r.ip); }))
      this->found_household_(hk.first, hk.second);
    else if (topo == this->topology_.end() && this->following_ && !hk.second.empty() && !this->silent_ips_.count(hk.second))
      this->found_household_(hk.first, hk.second);  // no room is known: the read of its list tells
  }
  // One with no rooms and a speaker that is not there: with its place open, the
  // others are asked in this search and not in the next one.
  for (auto it = this->household_ip_.begin(); it != this->household_ip_.end();) {
    const std::string household = (it++)->first;
    if (this->found_.count(household) == 0 && this->topology_.count(household) == 0)
      this->lose_household_(household);
  }
  this->add_lookups_(std::move(unknown));
  this->drop_lost_households_();
}

// No speaker of it is known. It keeps its place.
void Controller::lose_household_(const std::string &household) {
  const int place = this->place_of_(household);
  if (place >= 0) {
    std::lock_guard<std::mutex> g(this->lock_);
    this->systems_[place].here = false;
    this->note_(Change::SYSTEMS, "");
  }
  this->households_.erase(household);
  this->household_ip_.erase(household);
}

void Controller::found_household_(const std::string &household, const std::string &ip) {
  std::string &speaker = this->household_ip_[household];
  // Again only when the first one did not give the room list, and there is no
  // other room to ask.
  if (!this->found_.insert(household).second &&
      (this->topology_.count(household) != 0 || !this->silent_ips_.count(speaker) || this->silent_ips_.count(ip)))
    return;
  // Not a new one while the old one works: its events would move with it.
  if (speaker.empty() || !this->online_ips_().count(speaker))
    speaker = ip;
  Household &h = this->households_[household];
  this->mark_household_(household, h);
  h.speakers = h.retries = 0;
  h.retry_at = 0;
}

void Controller::drop_lost_households_() {
  if (!this->lookups_.empty() || !this->late_lookups_.empty())
    return;  // one of these can be in it
  for (auto it = this->household_ip_.begin(); it != this->household_ip_.end();) {
    const std::string household = (it++)->first;
    if (this->found_.count(household) == 0)
      this->lose_household_(household);
  }
}

bool Controller::parts_left_() const {
  return this->sync_ || !this->lookups_.empty() || !this->waiting_.empty() || !this->new_rooms_.empty() ||
         !this->volume_again_.empty() ||
         std::any_of(this->households_.begin(), this->households_.end(),
                     [](const auto &h) {
                       return h.second.rooms_due || h.second.alarms_due || h.second.favorites_due;
                     }) ||
         std::any_of(this->raw_.begin(), this->raw_.end(), [](const auto &r) { return r.second.due; });
}

bool Controller::read_part_() {
  if (this->following_) {
    // The room and its group before all else.
    if (this->read_household_part_(&Household::rooms_due))
      return true;
    bool special = false;
    if (!this->lookups_.empty()) {
      std::lock_guard<std::mutex> g(this->lock_);
      special = this->special_(this->lookups_.front().uuid);
    }
    if ((special && this->look_up_part_()) || this->decide_waiting_() || this->read_new_part_())
      return true;
    if (this->sync_ && this->subscribe_part_(false))
      return true;
    return this->read_known_part_() || this->read_household_part_(&Household::alarms_due) ||
           this->read_household_part_(&Household::favorites_due) || this->look_up_part_();
  }
  // The room lists first: one says the household of most other players.
  if (this->read_household_part_(&Household::rooms_due) || (!this->silent_lookup_ && this->look_up_part_()) ||
      this->decide_waiting_() || (this->sync_ && this->subscribe_part_(true)) ||
      this->read_household_part_(&Household::alarms_due) || this->read_household_part_(&Household::favorites_due))
    return true;
  if (this->read_new_part_() || this->look_up_part_())
    return true;
  return (this->sync_ && this->subscribe_part_(false)) || this->read_known_part_();
}

bool Controller::read_household_part_(bool Household::*due) {
  auto hk = std::find_if(this->households_.begin(), this->households_.end(), [&](const auto &x) { return x.second.*due; });
  if (hk == this->households_.end())
    return false;
  const std::string household = hk->first;
  Household &h = hk->second;
  h.*due = false;
  if (due != &Household::rooms_due && !this->is_on_(household))
    return this->read_household_part_(due);
  if (this->offline_ips_().count(this->household_ip_[household]))
    this->other_speaker_(household);
  const std::string ip = this->household_ip_[household];
  Read result;
  bool has;
  if (due == &Household::rooms_due) {
    this->list_read_ = false;
    bool refused = false;
    if (this->place_of_(household) >= 0 && !this->is_on_(household))
      this->list_read_ = this->read_line_(household, ip) == Read::OK;
    else if (this->refresh_topology_(household, ip, nullptr, &refused))
      this->layout_changed_(household);
    if (!this->households_.count(household))
      return true;  // it is not used, or has no speaker any more
    if (refused) {  // the alarms and favorites there are of the other household too
      h.speakers++;
      h.rooms_due = h.speakers <= OTHER_SPEAKERS;
      h.alarms_due = h.favorites_due = false;
      return true;
    }
    has = h.has_rooms = this->list_read_ || this->topology_.count(household) != 0;
    // A list that does not fit has its own tries: retry_layout_().
    result = this->layout_retry_.count(household) ? Read::NO_RAM : has ? Read::OK : Read::FAILED;
  } else if (due == &Household::alarms_due) {
    result = this->read_alarms_(household, ip);
    has = h.has_alarms |= result == Read::OK;
  } else {
    result = this->read_favorites_(household, ip);
    has = h.has_favorites |= result == Read::OK;
  }
  if (this->silent_ips_.count(ip) && h.speakers < OTHER_SPEAKERS && this->other_speaker_(household)) {
    h.speakers++;
    h.*due = true;
    return true;
  }
  if (due == &Household::rooms_due && this->following_ && this->is_on_(household) && this->silent_ips_.count(ip) &&
      this->topology_.count(household) == 0) {
    // A Dial shows no rooms until another speaker of it is found.
    this->lose_household_(household);
    const int64_t now = now_ms();
    this->read_soon_ = std::min(this->read_soon_, now - this->search_from_ < NOT_HERE_MS ? now + NOT_HERE_MS : 0);
    return true;
  }
  if (due == &Household::rooms_due)
    this->mark_groups_(household, false);
  if (result == Read::FAILED && !has && h.retry_at == 0 && h.retries < LIST_RETRIES) {
    h.retries++;
    h.retry_at = now_ms() + LIST_RETRY_MS;
  }
  return true;
}

bool Controller::other_speaker_(const std::string &household) {
  auto topo = this->topology_.find(household);
  if (topo == this->topology_.end())
    return false;
  std::string &speaker = this->household_ip_[household];
  const std::set<std::string> online = this->online_ips_();
  std::set<std::string> moved;  // to another household, see moved_()
  for (const auto &r : topo->second.rooms) {
    auto of = this->household_of_uuid_.find(r.uuid);
    if (of == this->household_of_uuid_.end() || of->second != household)
      moved.insert(r.ip);
  }
  auto take = [&](const std::string &ip) {
    if (ip.empty() || ip == speaker || moved.count(ip) || this->silent_ips_.count(ip))
      return false;
    this->log_(LogLevel::INFO, "The lists of the household come from %s now, not from %s", ip.c_str(), speaker.c_str());
    speaker = ip;
    this->sync_ = true;
    return true;
  };
  for (const auto &r : topo->second.rooms)
    if (online.count(r.ip) && take(r.ip))
      return true;
  return std::any_of(this->spares_.begin(), this->spares_.end(), take);
}

bool Controller::look_up_part_() {
  while (!this->lookups_.empty()) {
    const DiscoveredPlayer p = std::move(this->lookups_.front());
    this->lookups_.pop_front();
    // A room list can say it in the meantime.
    auto known = this->household_of_uuid_.find(p.uuid);
    std::string hh, err;
    bool ask = p.uuid.empty() || known == this->household_of_uuid_.end();
    if (!ask) {
      std::lock_guard<std::mutex> g(this->lock_);
      ask = this->special_(p.uuid);
    }
    const int64_t start = now_ms();
    if (!ask) {
      hh = known->second;
    } else if (!get_household_id(p.ip, hh, &err)) {
      this->log_(LogLevel::WARN, "%s: %s", p.ip.c_str(), err.c_str());
      if (this->silent_ips_.count(p.ip)) {
        this->silent_lookup_ = true;
        this->silent_lookups_[p.ip] = now_ms();
        this->lookup_silence_ms_ += now_ms() - start;
      }
    } else {
      this->silent_lookups_.erase(p.ip);
    }
    if (!hh.empty())
      this->looked_up_household_(p, hh);
    if (this->lookup_silence_ms_ >= LOOKUP_MS && !this->lookups_.empty()) {
      std::lock_guard<std::mutex> g(this->lock_);
      auto rest = std::find_if(this->lookups_.begin(), this->lookups_.end(),
                               [this](const DiscoveredPlayer &x) { return !this->special_(x.uuid); });
      std::move(rest, this->lookups_.end(), std::back_inserter(this->late_lookups_));
      this->lookups_.erase(rest, this->lookups_.end());
      this->next_late_lookup_ = now_ms() + LATE_LOOKUP_MS;
    }
    this->drop_lost_households_();
    if (ask)
      return true;
  }
  return false;
}

void Controller::mark_groups_(const std::string &household, bool only_new) {
  std::lock_guard<std::mutex> l(this->lock_);
  for (const auto &g : this->state_.groups)
    if (g.household_id == household && (!only_new || g.transport_state.empty()))
      this->raw_[g.coordinator].due = true;
}

bool Controller::read_marked_group_(const std::string &coordinator, const std::string &ip) {
  // The mark goes away with the try: one that never answers must not be the
  // next one again. The return of an offline room reads it.
  {
    std::lock_guard<std::mutex> l(this->lock_);
    this->raw_[coordinator].due = false;
  }
  return this->online_ips_().count(ip) != 0 && (this->read_group_(coordinator, ip), true);
}

bool Controller::read_new_part_() {
  // Each group after its new rooms, so that the first ones are complete soon.
  for (const auto &hk : this->topology_) {
    for (const auto &g : hk.second.groups) {
      for (const auto &m : g.members) {
        const Room *r = hk.second.room(m);
        if (r == nullptr || this->new_rooms_.erase(m) == 0)
          continue;
        if (this->offline_ips_().count(r->ip)) {
          this->fixed_open_.insert(m);  // its return reads it
          continue;
        }
        this->read_room_(r->uuid, r->ip, true);
        return true;
      }
      auto raw = this->raw_.find(g.coordinator);
      if (raw == this->raw_.end() || !raw->second.due)
        continue;
      bool known;
      {
        std::lock_guard<std::mutex> l(this->lock_);
        const GroupState *gs = this->state_.group(g.coordinator);
        known = gs == nullptr || !gs->transport_state.empty();
      }
      if (!known && this->read_marked_group_(g.coordinator, this->ip_of_(g.coordinator)))
        return true;
    }
  }
  this->new_rooms_.clear();  // rooms that are gone
  return false;
}

bool Controller::read_known_part_() {
  while (!this->volume_again_.empty()) {
    const std::string uuid = *this->volume_again_.begin();
    this->volume_again_.erase(this->volume_again_.begin());
    const std::string ip = this->ip_of_(uuid);
    if (this->online_ips_().count(ip) == 0)
      continue;  // its return reads it
    this->read_room_(uuid, ip, false);
    return true;
  }
  for (const auto &hk : this->topology_)
    for (const auto &g : hk.second.groups) {
      auto raw = this->raw_.find(g.coordinator);
      if (raw != this->raw_.end() && raw->second.due &&
          this->read_marked_group_(g.coordinator, this->ip_of_(g.coordinator)))
        return true;
    }
  return false;
}

void Controller::end_read_() {
  this->reading_ = false;
  this->last_read_ = now_ms();
  if (this->read_soon_ != NEVER)
    this->read_soon_ = std::max(this->read_soon_, this->last_read_ + READ_AGAIN_MS);
  this->look_only_ = false;
  if (!this->settled_ && !this->household_ip_.empty()) {
    if (++this->unsettled_reads_ >= UNSETTLED_READS)
      this->settle_();
    else
      this->read_soon_ = std::min(this->read_soon_, this->last_read_ + NOT_HERE_MS);
  }
  this->log_state();
}

bool Controller::refresh_topology_(const std::string &household, const std::string &ip, Topology *parsed,
                                   bool *refused, RoomListReader *reader) {
  Topology list;
  std::shared_ptr<RoomListReader> own;
  if (parsed != nullptr) {
    list = std::move(*parsed);
  } else {
    std::string err;
    if (this->following_) {
      own = this->new_reader_();
      reader = own.get();
    }
    const bool ok = own ? get_zone_group_state(ip, own, &err) : get_zone_group_state(ip, list, &err);
    if (own)
      list = std::move(own->list);
    if (!ok) {
      this->log_(LogLevel::WARN, "Topology from %s: %s", ip.c_str(), err.c_str());
      if (err.find(HTTP_NO_MEMORY) != std::string::npos)
        this->wait_for_layout_(household, "the message");
      return false;
    }
  }
  if (!this->use_list_(household, ip, list, reader, refused))
    return false;
  const bool same = this->topology_.count(household) != 0 && same_layout(this->topology_[household], list);
  // All or nothing: the old list stays with the old state.
  // With only the room and its coordinator left there is nothing to wait for.
  if (!same && this->given_up_ < GiveUp::GROUP_ROOMS && !this->layout_fits_(household, list)) {
    this->wait_for_layout_(household, "the rooms and groups");
    return false;
  }
  if (this->layout_retry_.erase(household) != 0) {
    this->log_(LogLevel::INFO, "Enough RAM for the room list again");
    this->short_of_memory_ = !this->layout_retry_.empty();
  }
  this->list_inputs_(household, list);
  // No copies: with 32 rooms each one takes 10 KB.
  Topology &topo = this->topology_[household];
  const Topology old = std::move(topo);
  topo = std::move(list);
  // A player that left can be in another system now. A list of one group does not tell.
  if (!this->following_)
    for (auto it = this->household_of_uuid_.begin(); it != this->household_of_uuid_.end();)
      it = it->second == household && topo.room(it->first) == nullptr ? this->household_of_uuid_.erase(it) : std::next(it);
  for (const auto &u : topo.hidden)
    this->household_of_uuid_[u] = household;
  for (const auto &r : topo.rooms) {
    this->household_of_uuid_[r.uuid] = household;
    if (!this->last_seen_.count(r.uuid))
      this->last_seen_[r.uuid] = now_ms();
    // A restart without a byebye: the room never went offline.
    const Room *was = old.room(r.uuid);
    if (was == nullptr)
      continue;
    const bool restarted =
        !was->boot_seq.empty() && !r.boot_seq.empty() && was->boot_seq != r.boot_seq;
    if (restarted) {
      this->log_(LogLevel::INFO, "%s restarted", r.name.c_str());
      this->recover_[r.uuid] = Recovery{};
    }
    // The subscriptions are known by address: the ones on both addresses can
    // belong to another speaker now. They go away at once and with no message:
    // the old address may not answer, and an event that comes before the
    // recovery would change the wrong room. A speaker drops them when its next
    // event is refused. The recovery is for a speaker that does not take new
    // ones yet: it tries again after seconds, not after a minute.
    if (was->ip != r.ip) {
      this->log_(LogLevel::INFO, "%s moved from %s to %s", r.name.c_str(), was->ip.c_str(), r.ip.c_str());
      for (const auto &sub : this->gena_.subscriptions())
        if (sub.first == was->ip || sub.first == r.ip)
          this->gena_.unsubscribe(sub.first, sub.second, false);
      auto from = this->household_ip_.find(household);
      if (from != this->household_ip_.end() && from->second == was->ip)
        from->second = r.ip;  // the events of the household come from there
      this->recover_[r.uuid] = Recovery{};
    }
    // An offline room gets no recovery until it answers: ask it at once.
    if ((restarted || was->ip != r.ip) && this->offline_ips_().count(was->ip)) {
      this->last_probe_[r.uuid] = now_ms() - this->cfg_.offline_probe_ms;
      this->last_offline_probe_ = now_ms() - this->cfg_.offline_gap_ms;
    }
  }
  if (!same) {
    if (parsed == nullptr && !old.rooms.empty())
      this->untold_change_(ip, Service::ZONE_GROUP_TOPOLOGY);
    std::lock_guard<std::mutex> g(this->lock_);
    this->rebuild_layout_();
  }
  // Volume and fixed volume of rooms seen for the first time: read_part_().
  for (const auto &r : topo.rooms) {
    if (old.room(r.uuid) == nullptr) {
      this->confirm_at_.erase(r.uuid);  // from before it left the list
      this->new_rooms_.insert(r.uuid);
    }
  }
  return !same;
}

bool Controller::layout_fits_(const std::string &household, const Topology &list) const {
  static const size_t TEXTS = 256;  // names and ids of one room or group
  size_t rooms = list.rooms.size(), groups = list.groups.size();
  for (const auto &hk : this->topology_) {
    if (hk.first == household)
      continue;
    rooms += hk.second.rooms.size();
    groups += hk.second.groups.size();
  }
  // As rebuild_layout_() does it: a list that grows moves to a new block. No
  // lock, because only this thread changes the size of the two.
  size_t block = 0, total = 0;
  auto add = [&](const auto &have, size_t count) {
    const size_t size = count * sizeof(have[0]);
    if (count > have.capacity()) {
      block = std::max(block, size);
      total += size;
    }
    if (count > have.size())
      total += (count - have.size()) * TEXTS;
  };
  add(this->state_.rooms, rooms);
  add(this->state_.groups, groups);
  return memory_free(block, total);
}

void Controller::wait_for_layout_(const std::string &household, const char *why) {
  LayoutRetry &r = this->layout_retry_[household];
  // Each try reads the list again, so fewer of them in a home that never fits.
  r.wait_ms = r.wait_ms == 0 ? 5000 : std::min<int64_t>(2 * r.wait_ms, 60000);
  r.due = now_ms() + r.wait_ms;
  this->short_of_memory_ = true;
  if (this->give_up_(why))
    r.due = now_ms() + RamLimits::RETRY_MS;
  this->log_(LogLevel::WARN, "Not enough RAM for %s of a new room list; the old one stays, next try in %d s", why,
             (int) ((r.due - now_ms() + 999) / 1000));
}

bool Controller::retry_layout_() {
  for (auto it = this->layout_retry_.begin(); it != this->layout_retry_.end(); ++it) {
    if (now_ms() < it->second.due)
      continue;
    const std::string household = it->first;
    auto ip = this->household_ip_.find(household);
    if (ip == this->household_ip_.end()) {  // it is gone
      this->layout_retry_.erase(it);
      this->short_of_memory_ = !this->layout_retry_.empty();
      return false;
    }
    it->second.due = now_ms() + 60000;  // for a speaker that does not answer
    if (this->refresh_topology_(household, ip->second))
      this->layout_changed_(household);
    return true;
  }
  return false;
}

void Controller::layout_changed_(const std::string &household) {
  this->log_(LogLevel::INFO, "Group layout changed: %u groups", (unsigned) this->topology_[household].groups.size());
  this->mark_groups_(household, true);
  this->sync_ = true;
}

void Controller::rebuild_layout_() {
  // In the lists that are there: a second one of either does not fit in the RAM
  // of a chip with no PSRAM, and a list that grows needs the old and the new
  // block together.
  auto &rooms = this->state_.rooms;
  auto &groups = this->state_.groups;
  auto list_of = [this](const std::string &household) {
    auto it = this->topology_.find(household);
    return it == this->topology_.end() ? nullptr : &it->second;
  };
  rooms.erase(std::remove_if(rooms.begin(), rooms.end(),
                             [&](const RoomState &r) {
                               const Topology *t = list_of(r.household_id);
                               return t == nullptr || t->room(r.uuid) == nullptr;
                             }),
              rooms.end());
  groups.erase(std::remove_if(groups.begin(), groups.end(),
                              [&](const GroupState &g) {
                                const Topology *t = list_of(g.household_id);
                                return t == nullptr || std::none_of(t->groups.begin(), t->groups.end(), [&](const Group &x) {
                                         return x.coordinator == g.coordinator;
                                       });
                              }),
               groups.end());
  size_t room_count = 0, group_count = 0;
  for (const auto &hk : this->topology_) {
    room_count += hk.second.rooms.size();
    group_count += hk.second.groups.size();
  }
  rooms.reserve(room_count);
  groups.reserve(group_count);
  for (const auto &hk : this->topology_) {
    for (const auto &r : hk.second.rooms) {
      RoomState &rs = entry(rooms, &RoomState::uuid, r.uuid, hk.first);
      rs.uuid = r.uuid;
      rs.name = r.name;
      rs.label = strip_emoji(r.name);
      rs.ip = r.ip;
      rs.household_id = hk.first;
      rs.group_id = r.group_id;
      rs.coordinator = r.coordinator;
      rs.is_coordinator = r.is_coordinator();
    }
  }
  // The same name in both systems: the label says in which one it is.
  auto type = [this](const RoomState &r) {
    const int place = this->place_of_(r.household_id);
    return place < 0 ? 0 : this->systems_[place].type;
  };
  std::vector<RoomState *> both;
  if (this->topology_.size() > 1)
    for (auto &a : rooms)
      if (std::any_of(rooms.begin(), rooms.end(), [&](const RoomState &b) {
            return a.label == b.label && a.uuid != b.uuid && type(a) != type(b);
          }))
        both.push_back(&a);
  for (auto *r : both)
    r->label += type(*r) == 1 ? " S1" : " S2";
  std::sort(rooms.begin(), rooms.end(), [](const RoomState &a, const RoomState &b) {
    return a.label != b.label ? a.label < b.label : a.uuid < b.uuid;
  });
  for (const auto &hk : this->topology_) {
    for (const auto &gr : hk.second.groups) {
      GroupState &gs = entry<GroupState>(groups, &GroupState::coordinator, gr.coordinator, hk.first);
      gs.coordinator = gr.coordinator;
      gs.id = gr.id;
      gs.household_id = hk.first;
      // The ring of the Dial must not start from the volume of other rooms.
      if (this->following_ && !std::is_permutation(gs.members.begin(), gs.members.end(), gr.members.begin(), gr.members.end())) {
        gs.group_volume = -1;
        this->raw_[gr.coordinator].due = true;  // the event with the new one can be lost, or be here already
      }
      gs.members = gr.members;
      gs.more = gr.more;
      order_members(gs, rooms);
    }
  }
  std::sort(groups.begin(), groups.end(), [](const GroupState &a, const GroupState &b) {
    return a.display_name != b.display_name ? a.display_name < b.display_name : a.coordinator < b.coordinator;
  });
  for (auto it = this->raw_.begin(); it != this->raw_.end();) {
    bool exists = false;
    for (const auto &g : groups)
      exists |= g.coordinator == it->first;
    it = exists ? std::next(it) : this->raw_.erase(it);
  }
  this->apply_hidden_();
  this->note_(Change::TOPOLOGY, "");
}

void Controller::apply_hidden_() {
  for (auto &r : this->state_.rooms)
    r.hidden = this->hidden_.count(r.uuid) != 0;
  for (auto &g : this->state_.groups) {
    g.hidden = true;
    for (const auto &m : g.members)
      g.hidden &= this->hidden_.count(m) != 0;
  }
}

bool Controller::read_room_(const std::string &uuid, const std::string &ip, bool first) {
  int vol = -1;
  bool mute = false, fixed = false;
  std::string err;
  this->last_probe_[uuid] = now_ms();
  bool vol_ok = get_volume(ip, vol, &err);
  // Each call can wait 4 s, so the first one with no answer is the last. A
  // UPnP error is an answer.
  const bool vol_answered = this->answered_;
  if (this->answered_)
    get_mute(ip, mute, nullptr);
  const bool mute_answered = this->answered_;
  const bool ask_fixed = first || this->fixed_open_.count(uuid) != 0;
  const bool fixed_ok = ask_fixed && this->answered_ && get_output_fixed(ip, fixed, nullptr);
  const bool fixed_answered = ask_fixed && this->answered_;
  if (fixed_answered)
    this->fixed_open_.erase(uuid);
  else if (ask_fixed)
    this->fixed_open_.insert(uuid);
  // One lost request changes nothing on the screen: the volume goes away when
  // the room goes offline.
  if (!vol_answered && !first)
    return false;
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &r : this->state_.rooms) {
    if (r.uuid != uuid)
      continue;
    if (!mute_answered && !first)
      mute = r.mute;
    bool changed = r.volume != vol || r.mute != mute || r.volume_available != vol_ok;
    if (changed && !first && vol_ok && r.volume_available)
      this->untold_change_(ip, Service::RENDERING_CONTROL);
    r.volume = vol;
    r.mute = mute;
    r.volume_available = vol_ok;
    if (first || fixed_answered) {
      changed |= r.fixed_volume != (fixed_ok && fixed);
      r.fixed_volume = fixed_ok && fixed;  // probe rule: an error means "no fixed output"
    }
    if (changed)
      this->note_(Change::ROOM_VOLUME, uuid);
  }
  return vol_ok;
}

bool Controller::read_group_(const std::string &coord, const std::string &ip) {
  std::string err;
  TransportInfo ti;
  PositionInfo pi;
  MediaInfo mi;
  int vol = -1;
  bool mute = false, xfade = false;
  std::string mode, actions;
  RunningAlarm ra;
  // Some calls may fail on a healthy speaker, and the rest go on. The first
  // one with no answer ends the read: each can wait 4 s. The first four are
  // enough to show; what the others did not say stays as it was.
  bool ok = get_transport_info(ip, ti, &err);
  // Short of RAM: the title stays as it was, and the controls work.
  bool no_ram = false;
  auto fits = [&](bool read) {
    if (read || !this->following_ || err.find(HTTP_NO_MEMORY) == std::string::npos)
      return read;
    err.clear();
    return no_ram = true;
  };
  if (this->answered_)
    ok &= fits(get_position_info(ip, pi, &err));
  if (this->answered_)
    ok &= fits(get_media_info(ip, mi, &err));
  if (this->answered_)
    ok &= get_group_volume(ip, vol, &err);
  ok = ok && this->answered_;
  std::string *why = ok ? &err : nullptr;  // the first four say more
  if (this->answered_)
    get_group_mute(ip, mute, why);
  const bool has_mute = this->answered_;
  if (this->answered_)
    get_play_mode(ip, mode, why);
  const bool has_mode = this->answered_;
  if (this->answered_)
    get_crossfade_mode(ip, xfade, why);
  const bool has_xfade = this->answered_;
  if (this->answered_)
    get_transport_actions(ip, actions, why);
  const bool has_actions = this->answered_;
  bool ra_ok = this->answered_ && get_running_alarm(ip, ra, why);
  const bool complete = this->answered_;
  if (!ok || !complete)
    this->log_(LogLevel::WARN, "Group %s (%s): %s", coord.c_str(), ip.c_str(), err.c_str());
  if (no_ram || (!ok && this->following_ && err.find(HTTP_NO_MEMORY) != std::string::npos))
    this->group_again_ = now_ms() + (this->give_up_("the state of the group") ? RamLimits::RETRY_MS : READ_AGAIN_MS);
  if (!ok)
    return false;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (auto &gs : this->state_.groups) {
      if (gs.coordinator != coord)
        continue;
      const bool known = !gs.transport_state.empty() && gs.subscribed;
      bool other = gs.transport_state != ti.state;
      gs.transport_state = ti.state;
      if (!no_ram) {
        const std::string title = gs.title;
        gs.av_transport_uri = mi.uri;
        apply_track(gs, pi.meta, mi.meta, ip);
        other |= gs.title != title;
      }
      if (known && other)
        this->untold_change_(ip, Service::AV_TRANSPORT);
      if (known && gs.group_volume >= 0 && gs.group_volume != vol)
        this->untold_change_(ip, Service::GROUP_RENDERING_CONTROL);
      if (has_actions)
        gs.actions = parse_transport_actions(actions);
      if (has_mode)
        parse_play_mode(mode, gs.shuffle, gs.repeat);
      if (has_xfade)
        gs.crossfade = xfade;
      gs.group_volume = vol;
      if (has_mute)
        gs.group_mute = mute;
      this->derive_group_(gs, this->raw_[coord]);
      this->note_(Change::GROUP, coord);
    }
  }
  if (ra_ok) {
    // A poll does not tell a snooze apart: keep what events said.
    bool snooze = false, other = false;
    {
      std::lock_guard<std::mutex> g(this->lock_);
      for (auto &gs : this->state_.groups) {
        if (gs.coordinator != coord || !ra.running || !gs.alarm_running)
          continue;
        if (gs.alarm.id.empty() && !ra.alarm_id.empty()) {
          // The same alarm: the speaker did not say which one when it started.
          gs.alarm = this->alarm_info_(gs, ra.alarm_id);
        } else {
          // The events between two alarms can get lost. No ID says nothing.
          other = !ra.alarm_id.empty() && gs.alarm.id != ra.alarm_id;
        }
        snooze = !other && gs.snooze_running;
      }
    }
    if (other)
      this->set_alarm_running_(coord, ip, false, false);
    this->set_alarm_running_(coord, ip, ra.running, snooze);
  }
  return complete;
}

void Controller::derive_group_(GroupState &g, const GroupRaw &raw) {
  g.play_state = parse_play_state(g.transport_state);
  g.source = classify_source(g.av_transport_uri);
  g.play_modes = raw.valid_play_modes_known ? parse_valid_play_modes(raw.valid_play_modes)
                                            : play_mode_support_for(g.source);
  // Two households can hold the same station under different ids.
  const bool input = g.source == Source::LINE_IN || g.source == Source::TV;  // nothing was enqueued for it
  g.playing_favorite = match_favorite(this->state_.favorites, g.av_transport_uri, input ? "" : raw.enqueued_uri,
                                      [&g](const Favorite &f) { return f.household_id == g.household_id; });
  this->derive_input_(g);
}

Controller::Read Controller::read_favorites_(const std::string &household, const std::string &ip) {
  // Only what can play is kept, as it arrives.
  std::vector<Favorite> found;
  bool fits = true;
  int total = 0;
  std::string err;
  if (this->following_)
    return this->read_followed_favorites_(household, ip);
  bool ok = browse_favorites(
      ip,
      [&](int index, DidlItem &&item) {
        if (index == 0) {  // also when the read starts over
          found.clear();
          fits = true;
        }
        if (!fits || !favorite_is_playable(item))
          return;
        if (found.size() == found.capacity()) {
          const size_t more = std::max<size_t>(8, 2 * found.size());
          fits = memory_free(more * sizeof(Favorite), more * sizeof(Favorite));
          if (!fits)
            return;
          found.reserve(more);
        }
        found.push_back(make_favorite(std::move(item), household));
      },
      &err, &total);
  size_t others = 0;
  for (const auto &f : this->state_.favorites)
    others += f.household_id != household;
  // A read that took too long has the first ones: better than none, and no
  // reason to lose a whole list.
  bool &part = this->households_[household].part_of_favorites;
  const bool first_ones =
      !ok && err == FAVORITES_TOO_LONG && (part || others == this->state_.favorites.size());
  ok |= first_ones;
  // The new list, with a copy of what the other households have. No lock:
  // only this thread changes it.
  const size_t size = (found.size() + others) * sizeof(Favorite);
  bool no_ram = err.find(HTTP_NO_MEMORY) != std::string::npos;
  if (ok && !(fits && memory_free(size, size + others * 512))) {
    ok = false;
    no_ram = true;
    err = "not enough RAM; the old ones stay until the next full read";
  }
  if (!ok) {
    this->log_(LogLevel::WARN, "Favorites from %s: %s", ip.c_str(), err.c_str());
    return no_ram ? Read::NO_RAM : Read::FAILED;
  }
  part = first_ones;
  if (part)
    this->log_(LogLevel::WARN, "Reading the favorites takes too long: the first %u of %d", (unsigned) found.size(), total);
  std::lock_guard<std::mutex> g(this->lock_);
  std::vector<Favorite> all;
  all.reserve(found.size() + others);
  for (const auto &f : this->state_.favorites)
    if (f.household_id != household)
      all.push_back(f);
  for (auto &f : found)
    all.push_back(std::move(f));
  this->take_favorites_(household, std::move(all));
  return Read::OK;
}

void Controller::take_favorites_(const std::string &household, std::vector<Favorite> &&all) {
  this->state_.favorites = FavoriteList(std::move(all));
  for (auto &gs : this->state_.groups) {
    if (gs.household_id != household)
      continue;
    std::string before = gs.playing_favorite;
    this->derive_group_(gs, this->raw_[gs.coordinator]);
    if (gs.playing_favorite != before)
      this->note_(Change::GROUP, gs.coordinator);
  }
  this->note_(Change::FAVORITES, household);
}

Controller::Read Controller::read_alarms_(const std::string &household, const std::string &ip) {
  Alarms alarms;
  std::string err;
  if (!list_alarm_times(ip, alarms, &err)) {
    this->log_(LogLevel::WARN, "Alarms from %s: %s", ip.c_str(), err.c_str());
    return err.find(HTTP_NO_MEMORY) != std::string::npos ? Read::NO_RAM : Read::FAILED;
  }
  auto have = this->alarms_.find(household);
  if (have != this->alarms_.end() && have->second.version != alarms.version)
    this->untold_change_(ip, Service::ALARM_CLOCK);
  std::lock_guard<std::mutex> g(this->lock_);
  // One that rang before this list was here: its time.
  for (auto &gs : this->state_.groups) {
    if (gs.household_id != household || !gs.alarm_running || !gs.alarm.start_time.empty())
      continue;
    for (const auto &a : alarms.items) {
      if (a.id != gs.alarm.id)
        continue;
      gs.alarm.start_time = a.start_time;
      gs.alarm.room_uuid = a.room_uuid;
      if (const RoomState *r = this->state_.room(a.room_uuid))
        gs.alarm.room_label = r->label;
      this->note_(Change::GROUP, gs.coordinator);
    }
  }
  this->alarms_[household] = std::move(alarms);
  return Read::OK;
}

AlarmInfo Controller::alarm_info_(const GroupState &g, const std::string &id) const {
  AlarmInfo info;
  info.id = id;
  auto al = this->alarms_.find(g.household_id);
  if (al != this->alarms_.end()) {
    for (const auto &a : al->second.items) {
      if (a.id == id) {
        info.start_time = a.start_time;
        info.room_uuid = a.room_uuid;
      }
    }
  }
  if (info.room_uuid.empty())
    info.room_uuid = g.coordinator;
  const RoomState *r = this->state_.room(info.room_uuid);
  info.room_label = r != nullptr ? r->label : g.display_name;
  return info;
}

void Controller::set_alarm_running_(const std::string &coord, const std::string &ip, bool running, bool snooze) {
  bool was;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    const GroupState *gs = this->state_.group(coord);
    if (gs == nullptr)
      return;
    was = gs->alarm_running;
  }
  std::string id;
  if (running && !was) {
    // Which alarm: GetRunningAlarmProperties gives its id, the alarm list
    // its time and room.
    RunningAlarm ra;
    std::string err;
    if (get_running_alarm(ip, ra, &err) && ra.running) {
      id = ra.alarm_id;
    } else if (!err.empty()) {
      this->log_(LogLevel::WARN, "Running alarm on %s: %s", ip.c_str(), err.c_str());
    }
  }
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &gs : this->state_.groups) {
    if (gs.coordinator != coord)
      continue;
    // A snooze sends SnoozeRunning 1 and leaves AlarmRunning at 1 until
    // the alarm is stopped (seen 2026-12-20).
    bool snooze_changed = gs.snooze_running != snooze;
    gs.snooze_running = snooze;
    if (running == was) {
      if (snooze_changed) {
        this->note_(Change::GROUP, coord);
        this->log_(LogLevel::INFO, "Alarm on %s %s", coord.c_str(), snooze ? "snoozed" : "rings again");
      }
      return;
    }
    gs.alarm_running = running;
    if (running) {
      gs.alarm = this->alarm_info_(gs, id);
      this->note_(Change::ALARM_STARTED, coord);
    } else {
      gs.alarm = AlarmInfo{};
      this->note_(Change::ALARM_ENDED, coord);
    }
    this->note_(Change::GROUP, coord);
  }
  this->log_(LogLevel::INFO, "Alarm %s on %s (alarm %s)", running ? "started" : "ended", coord.c_str(),
             id.c_str());
}

std::deque<std::pair<std::string, Service>> Controller::wanted_subscriptions_() const {
  std::deque<std::pair<std::string, Service>> want;  // no large block
  // The address of a followed room can be lost.
  for (const auto &hk : this->topology_) {
    for (const auto &g : hk.second.groups) {
      const Room *c = hk.second.room(g.coordinator);
      if (c == nullptr || c->ip.empty())
        continue;
      want.emplace_back(c->ip, Service::AV_TRANSPORT);
      want.emplace_back(c->ip, Service::GROUP_RENDERING_CONTROL);
    }
    for (const auto &r : hk.second.rooms)
      if (!r.ip.empty())
        want.emplace_back(r.ip, Service::RENDERING_CONTROL);
    auto ip = this->household_ip_.find(hk.first);
    if (ip != this->household_ip_.end() && !ip->second.empty()) {
      want.emplace_back(ip->second, Service::ZONE_GROUP_TOPOLOGY);
      want.emplace_back(ip->second, Service::ALARM_CLOCK);
      want.emplace_back(ip->second, Service::CONTENT_DIRECTORY);
    }
  }
  for (const auto &ip : this->input_event_ips_())
    want.emplace_back(ip, Service::AUDIO_IN);
  return want;
}

bool Controller::subscribe_part_(bool lists) {
  const uint32_t before = this->requests_;
  const int64_t end = now_ms() + SUBSCRIBE_MS;
  // The speakers that get no call: offline, or no answer in this pass.
  std::set<std::string> skip = this->offline_ips_();
  skip.insert(this->sync_silent_.begin(), this->sync_silent_.end());
  // Whether the part goes on after a call to this speaker.
  auto more = [&](const std::string &ip) {
    if (this->requests_ != before && this->silent_ips_.count(ip)) {
      this->sync_silent_.insert(ip);
      return false;
    }
    return this->requests_ - before < SUBSCRIBE_CALLS && now_ms() < end;
  };
  bool done = this->gena_.port() != 0;  // else no events at all; state is polled
  if (done) {
    auto want = this->wanted_subscriptions_();
    if (lists)
      want.erase(std::remove_if(want.begin(), want.end(),
                                [](const auto &w) {
                                  return w.second != Service::ZONE_GROUP_TOPOLOGY && w.second != Service::ALARM_CLOCK &&
                                         w.second != Service::CONTENT_DIRECTORY;
                                }),
                 want.end());
    for (const auto &have : this->gena_.subscriptions()) {
      if (lists || std::find(want.begin(), want.end(), have) != want.end())
        continue;
      const bool tell = !skip.count(have.first) && this->sync_untold_ < MAX_UNTOLD;
      this->gena_.unsubscribe(have.first, have.second, tell);
      this->sync_untold_ += tell && this->silent_ips_.count(have.first);
      if (tell && !more(have.first)) {
        done = false;
        break;
      }
    }
    for (auto w = want.begin(); done && w != want.end(); ++w) {
      if (skip.count(w->first) || this->sync_failed_.count(*w) || this->gena_.is_subscribed(w->first, w->second))
        continue;
      std::string err;
      if (!this->gena_.subscribe(w->first, w->second, &err) && !this->refused_input_events_(w->first, w->second)) {
        if (this->sync_failed_.empty())
          this->sync_error_ = std::string(service_info(w->second).name) + " on " + w->first + ": " + err;
        this->sync_failed_.insert(*w);
      }
      done = more(w->first);
    }
    if (lists)
      return this->requests_ != before;
    this->update_subscribed_();
    if (!done)
      return true;
  }
  if (lists)
    return false;
  if (!this->sync_failed_.empty())
    this->log_(LogLevel::WARN, "%u subscriptions failed; first: %s", (unsigned) this->sync_failed_.size(),
               this->sync_error_.c_str());
  this->sync_ = false;
  this->sync_untold_ = 0;
  this->sync_failed_.clear();
  this->sync_silent_.clear();
  this->sync_error_.clear();
  return true;
}

bool Controller::subscribe_speaker_(const std::string &ip) {
  if (this->gena_.port() == 0)
    return true;
  bool ok = true;
  for (const auto &w : this->wanted_subscriptions_()) {
    if (w.first != ip || this->gena_.is_subscribed(w.first, w.second))
      continue;
    std::string err;
    ok = this->gena_.subscribe(w.first, w.second, &err) || this->refused_input_events_(w.first, w.second);
    if (!ok) {  // each one can wait 4 s for a speaker that does not answer
      this->log_(LogLevel::WARN, "%s on %s: %s", service_info(w.second).name, ip.c_str(), err.c_str());
      break;
    }
  }
  this->update_subscribed_();
  return ok;
}

void Controller::update_subscribed_() {
  std::lock_guard<std::mutex> g(this->lock_);
  this->room_subscribed_.clear();
  for (const auto &hk : this->topology_) {
    for (const auto &r : hk.second.rooms)
      if (this->gena_.is_subscribed(r.ip, Service::RENDERING_CONTROL))
        this->room_subscribed_.insert(r.uuid);
    for (const auto &gr : hk.second.groups) {
      const Room *c = hk.second.room(gr.coordinator);
      if (c == nullptr)
        continue;
      bool ok = this->gena_.is_subscribed(c->ip, Service::AV_TRANSPORT) &&
                this->gena_.is_subscribed(c->ip, Service::GROUP_RENDERING_CONTROL);
      for (auto &gs : this->state_.groups)
        if (gs.coordinator == gr.coordinator)
          gs.subscribed = ok;
    }
  }
}

bool Controller::run_recovery_() {
  static const int64_t RETRY_MS[] = {2000, 4000, 8000, 16000, 30000};
  static const size_t RETRIES = sizeof(RETRY_MS) / sizeof(RETRY_MS[0]);
  auto next = std::min_element(this->recover_.begin(), this->recover_.end(),
                               [](const auto &x, const auto &y) { return x.second.due < y.second.due; });
  if (next == this->recover_.end() || now_ms() < next->second.due)
    return false;
  const std::string uuid = next->first;
  const size_t attempt = next->second.attempt;
  bool volume_failed = next->second.volume_failed;
  this->recover_.erase(next);
  std::string ip = this->ip_of_(uuid);
  std::string label;
  bool online = false, coordinator = false, has_volume = false;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    const RoomState *r = this->state_.room(uuid);
    if (r != nullptr) {
      label = r->label;
      online = r->online;
      coordinator = r->is_coordinator;
      has_volume = r->volume_available;
    }
  }
  if (ip.empty() || !online)
    return false;  // its return starts a new recovery
  this->recovering_ = uuid;
  if (attempt == 0)
    this->gena_.drop(ip);
  // Subscribe first, so that no change falls between the read and the events.
  // The first failure ends the try: each call can wait for seconds.
  bool ok = this->subscribe_speaker_(ip);
  // A volume after a failed read came with an event: another failed read
  // would take it away.
  if (ok && !(volume_failed && has_volume)) {
    ok = this->read_room_(uuid, ip, false);
    volume_failed = !ok && this->answered_;  // no answer: the volume is still the old one
  }
  ok = ok && (!coordinator || this->read_group_(uuid, ip));
  this->recovering_.clear();
  if (ok) {
    this->log_(LogLevel::INFO, "%s: subscribed and read again", label.c_str());
  } else if (attempt < RETRIES) {
    this->recover_[uuid] = Recovery{attempt + 1, now_ms() + RETRY_MS[attempt], volume_failed};
  } else {
    this->log_(LogLevel::WARN, "%s does not answer after its return; next try with the 60 s check", label.c_str());
  }
  return true;
}

void Controller::handle_event_(GenaEvent &ev) {
  this->seen_(ev.ip);
  this->untold_.erase({ev.ip, ev.service});
  size_t &largest = this->largest_event_[ev.service];
  if (ev.size > largest) {
    largest = ev.size;
    this->log_(LogLevel::DEBUG, "Largest %s event so far: %u bytes, %u kept, from %s", service_info(ev.service).name,
               (unsigned) ev.size, (unsigned) ev.kept, ev.ip.c_str());
  }
  if (ev.old && this->handle_old_event_(ev))
    return;
  switch (ev.service) {
    case Service::AV_TRANSPORT: {
      std::string coord = this->coordinator_of_ip_(ev.ip);
      if (coord.empty())
        return;
      DidlItem track = first_didl(ev.change("CurrentTrackMetaData"));
      DidlItem source = first_didl(ev.change("AVTransportURIMetaData"));
      if (source.title.empty())
        source = first_didl(ev.change("EnqueuedTransportURIMetaData"));
      // LastChange holds only what changed: AlarmRunning and SnoozeRunning
      // come in separate events as often as together.
      bool has_alarm = false, alarm = false, has_snooze = false, snooze = false;
      for (const auto &c : ev.last_change) {
        if (c.name == "AlarmRunning") {
          has_alarm = true;
          alarm = c.val == "1";
        } else if (c.name == "SnoozeRunning") {
          has_snooze = true;
          snooze = c.val == "1";
        }
      }
      if (has_alarm || has_snooze)
        this->log_(LogLevel::DEBUG, "Alarm event %s: AlarmRunning %s, SnoozeRunning %s", ev.ip.c_str(),
                   has_alarm ? (alarm ? "1" : "0") : "-", has_snooze ? (snooze ? "1" : "0") : "-");
      {
        std::lock_guard<std::mutex> g(this->lock_);
        GroupRaw &raw = this->raw_[coord];
        if (has_snooze)
          raw.snooze.by(ev);
        for (auto &gs : this->state_.groups) {
          if (gs.coordinator != coord)
            continue;
          for (const auto &c : ev.last_change) {
            if (c.name == "TransportState")
              gs.transport_state = c.val;
            else if (c.name == "CurrentPlayMode")
              parse_play_mode(c.val, gs.shuffle, gs.repeat);
            else if (c.name == "CurrentCrossfadeMode")
              gs.crossfade = c.val == "1";
            else if (c.name == "AVTransportURI")
              gs.av_transport_uri = c.val;
            else if (c.name == "EnqueuedTransportURI") {
              raw.enqueued_uri = c.val;
              raw.enqueued.by(ev);
            }
            else if (c.name == "CurrentTransportActions")
              gs.actions = parse_transport_actions(c.val);
            else if (c.name == "CurrentValidPlayModes") {
              raw.play_modes.by(ev);
              raw.valid_play_modes = c.val;
              raw.valid_play_modes_known = true;
            }
          }
          for (const auto &c : ev.last_change) {
            if (c.name == "CurrentTrackMetaData") {
              apply_track(gs, track, source, ev.ip);
              break;
            }
          }
          this->derive_group_(gs, raw);
          this->note_(Change::GROUP, coord);
          this->log_(LogLevel::DEBUG, "%s: %s %s  %s%s%s", gs.display_name.c_str(), play_state_name(gs.play_state),
                     source_name(gs.source), gs.title.c_str(), gs.artist.empty() ? "" : " - ", gs.artist.c_str());
        }
      }
      if (has_alarm || has_snooze) {
        bool cur_alarm = false, cur_snooze = false;
        {
          std::lock_guard<std::mutex> g(this->lock_);
          if (const GroupState *gs = this->state_.group(coord)) {
            cur_alarm = gs->alarm_running;
            cur_snooze = gs->snooze_running;
          }
        }
        this->set_alarm_running_(coord, ev.ip, has_alarm ? alarm : cur_alarm, has_snooze ? snooze : cur_snooze);
      }
      break;
    }
    case Service::GROUP_RENDERING_CONTROL: {
      std::string coord = this->coordinator_of_ip_(ev.ip);
      if (coord.empty())
        return;
      std::lock_guard<std::mutex> g(this->lock_);
      for (auto &gs : this->state_.groups) {
        if (gs.coordinator != coord)
          continue;
        std::string v;
        if (!(v = ev.property("GroupVolume")).empty())
          gs.group_volume = atoi(v.c_str());
        if (!(v = ev.property("GroupMute")).empty())
          gs.group_mute = v == "1";
        if (!(v = ev.property("GroupVolumeChangeable")).empty()) {
          gs.group_volume_changeable = v == "1";
          this->raw_[coord].volume_changeable.by(ev);
        }
        this->note_(Change::GROUP, coord);
      }
      break;
    }
    case Service::RENDERING_CONTROL: {
      std::lock_guard<std::mutex> g(this->lock_);
      for (auto &r : this->state_.rooms) {
        if (r.ip != ev.ip)
          continue;
        bool changed = false;
        std::string v;
        if (!(v = ev.change("Volume", "Master")).empty()) {
          changed |= r.volume != atoi(v.c_str());
          r.volume = atoi(v.c_str());
          r.volume_available = true;
        }
        if (!(v = ev.change("Mute", "Master")).empty()) {
          changed |= r.mute != (v == "1");
          r.mute = v == "1";
        }
        if (!(v = ev.change("OutputFixed")).empty()) {
          this->fixed_open_.erase(r.uuid);
          changed |= r.fixed_volume != (v == "1");
          r.fixed_volume = v == "1";
        }
        if (changed)
          this->note_(Change::ROOM_VOLUME, r.uuid);
      }
      break;
    }
    case Service::ZONE_GROUP_TOPOLOGY: {
      std::string hh = this->household_of_ip_(ev.ip);
      Topology list;
      if (this->following_) {
        const auto reader = std::move(this->event_reader_);
        if (hh.empty() || !reader || !reader->complete())
          return;
        list = std::move(reader->list);
        if (this->refresh_topology_(hh, ev.ip, &list, nullptr, reader.get()))
          this->layout_changed_(hh);
        break;
      }
      {
        const std::string zgs = ev.take_property("ZoneGroupState");
        if (zgs.empty() || hh.empty() || !parse_zone_group_state(zgs, list))
          return;
      }
      if (this->refresh_topology_(hh, ev.ip, &list))
        this->layout_changed_(hh);
      break;
    }
    case Service::ALARM_CLOCK: {
      std::string ver = ev.property("AlarmListVersion");
      std::string hh = this->household_of_ip_(ev.ip);
      if (ver.empty() || hh.empty())
        return;
      auto h = this->households_.find(hh);
      if (h != this->households_.end() && h->second.alarms_due)
        return;  // read_part_() reads them soon
      std::string have;
      {
        std::lock_guard<std::mutex> g(this->lock_);
        auto it = this->alarms_.find(hh);
        if (it != this->alarms_.end())
          have = it->second.version;
      }
      if (ver != have)
        this->read_alarms_(hh, ev.ip);
      break;
    }
    case Service::CONTENT_DIRECTORY: {
      std::string ver = ev.property("FavoritesUpdateID");
      std::string hh = this->household_of_ip_(ev.ip);
      if (ver.empty() || hh.empty())
        return;
      // FavoritesUpdateID ("RINCON_...,1175") differs in form from the
      // Browse UpdateID, so compare event values only; the first event
      // just records it.
      auto it = this->favorites_update_.find(hh);
      if (it != this->favorites_update_.end() && it->second != ver) {
        this->log_(LogLevel::INFO, "Favorites changed (%s)", ver.c_str());
        auto h = this->households_.find(hh);
        if (h != this->households_.end())
          h->second.favorites_due = this->favorites_read_.changed = true;
      }
      this->favorites_update_[hh] = ver;
      break;
    }
    case Service::AUDIO_IN:
      this->input_event_(ev);
      break;
    default:
      break;
  }
}

void Controller::Told::by(const GenaEvent &ev) {
  this->sid = std::hash<std::string>{}(ev.sid);
  this->seq = ev.seq;
}

bool Controller::Told::before(const GenaEvent &ev) const {
  return this->sid != std::hash<std::string>{}(ev.sid) || static_cast<int32_t>(ev.seq - this->seq) > 0;
}

bool Controller::handle_old_event_(const GenaEvent &ev) {
  this->log_(LogLevel::DEBUG, "An old %s event from %s", service_info(ev.service).name, ev.ip.c_str());
  switch (ev.service) {
    case Service::AV_TRANSPORT:
    case Service::GROUP_RENDERING_CONTROL: {
      const std::string coord = this->coordinator_of_ip_(ev.ip);
      if (coord.empty())
        return true;
      bool alarm = false;
      int snooze = -1;  // -1: a newer event said it, or none
      {
        std::lock_guard<std::mutex> g(this->lock_);
        GroupRaw &raw = this->raw_[coord];
        raw.due = true;
        // No read says these four.
        const std::string changeable = ev.property("GroupVolumeChangeable");
        const bool use = !changeable.empty() && raw.volume_changeable.before(ev);
        if (use)
          raw.volume_changeable.by(ev);
        for (auto &gs : this->state_.groups) {
          if (gs.coordinator != coord)
            continue;
          alarm = gs.alarm_running;
          if (use) {
            gs.group_volume_changeable = changeable == "1";
            this->note_(Change::GROUP, coord);
          }
        }
        for (const auto &c : ev.last_change) {
          if (c.name == "EnqueuedTransportURI" && raw.enqueued.before(ev)) {
            raw.enqueued.by(ev);
            raw.enqueued_uri = c.val;
          } else if (c.name == "CurrentValidPlayModes" && raw.play_modes.before(ev)) {
            raw.play_modes.by(ev);
            raw.valid_play_modes = c.val;
            raw.valid_play_modes_known = true;
          } else if (c.name == "SnoozeRunning" && raw.snooze.before(ev)) {
            raw.snooze.by(ev);
            snooze = c.val == "1";
          }
        }
      }
      if (alarm && snooze >= 0)
        this->set_alarm_running_(coord, ev.ip, true, snooze == 1);
      return true;
    }
    case Service::RENDERING_CONTROL:
      for (const auto &hk : this->topology_)
        for (const auto &r : hk.second.rooms)
          if (r.ip == ev.ip) {
            this->volume_again_.insert(r.uuid);
            if (!ev.change("OutputFixed").empty())
              this->fixed_open_.insert(r.uuid);
          }
      return true;
    case Service::ZONE_GROUP_TOPOLOGY: {
      this->event_reader_.reset();
      const std::string hh = this->household_of_ip_(ev.ip);
      if (!hh.empty() && this->refresh_topology_(hh, ev.ip))
        this->layout_changed_(hh);
      return true;
    }
    case Service::AUDIO_IN:
      return true;  // a newer one said the name and the cable
    default:
      return false;  // it only says that there is something to read
  }
}

void Controller::handle_ssdp_(const SsdpNotify &n) {
  if (n.alive) {
    if (!n.ip.empty())
      this->seen_(n.ip);
    const std::string known = this->ip_of_(n.uuid);
    if (!n.ip.empty() && !known.empty() && known != n.ip) {
      this->gena_.doubt(known);
      this->gena_.doubt(n.ip);
    }
    return;
  }
  this->set_offline_(n.uuid, "said byebye", true);
  this->input_speaker_left_(n.uuid);
}

void Controller::set_offline_(const std::string &uuid, const char *why, bool keep_volume) {
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &r : this->state_.rooms) {
    if (r.uuid != uuid)
      continue;  // any device can send a byebye: keep nothing for an unknown room
    this->last_seen_[uuid] = 0;
    if (r.online) {
      r.online = false;
      this->speaker_offline_ = true;
      if (!keep_volume) {
        r.volume = -1;
        r.volume_available = false;
        this->note_(Change::ROOM_VOLUME, uuid);
      }
      this->last_probe_[uuid] = now_ms();  // a speaker that shuts down can still answer
      this->log_(LogLevel::INFO, "%s %s; offline", r.label.c_str(), why);
      this->note_(Change::TOPOLOGY, "");
    }
  }
}

std::set<std::string> Controller::ips_(bool online) {
  std::set<std::string> out;
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &r : this->state_.rooms)
    if (r.online == online)
      out.insert(r.ip);
  return out;
}

void Controller::on_http(const std::string &host, HttpOutcome outcome) {
  this->requests_++;
  this->answered_ = outcome == HttpOutcome::ANSWER;
  if (outcome == HttpOutcome::ANSWER) {
    this->silent_ips_.erase(host);
    this->seen_(host);
  }
  if (outcome != HttpOutcome::NO_ANSWER)
    return;
  this->silent_ips_.insert(host);
  this->gena_.doubt(host);
  std::vector<std::string> uuids;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == host)
        uuids.push_back(r.uuid);
  this->speaker_offline_ |= !uuids.empty();
  const int64_t now = now_ms();
  for (const auto &u : uuids) {
    auto it = this->confirm_at_.find(u);
    if (it == this->confirm_at_.end())
      this->confirm_at_[u] = now + this->cfg_.confirm_after_ms;
    else if (now >= it->second && u != this->recovering_ && !this->recover_.count(u))
      // Earlier ones are the same silence. A speaker can say alive long before
      // it answers, so the tries of run_recovery_() come first.
      this->set_offline_(u, "does not answer");
  }
}

void Controller::seen_(const std::string &ip) {
  this->input_speaker_answers_(ip);
  int64_t now = now_ms();
  std::vector<std::string> uuids;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == ip)
        uuids.push_back(r.uuid);
  if (uuids.empty())
    return;
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &u : uuids) {
    this->last_seen_[u] = now;
    this->confirm_at_.erase(u);
    for (auto &r : this->state_.rooms) {
      if (r.uuid == u && !r.online) {
        r.online = true;
        this->speaker_offline_ = true;
        this->log_(LogLevel::INFO, "%s is online again", r.label.c_str());
        this->recover_[u] = Recovery{};  // it may have restarted
        this->note_(Change::TOPOLOGY, "");
      }
    }
  }
}

void Controller::probe_() {
  const int64_t now = now_ms();
  std::set<std::string> offline;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &r : this->state_.rooms)
      if (!r.online)
        offline.insert(r.uuid);
  }
  std::string uuid, ip;
  int64_t first = now;
  for (const auto &hk : this->topology_) {
    for (const auto &r : hk.second.rooms) {
      if (r.ip.empty())
        continue;  // its address is lost: the search finds it
      const int64_t probed = this->last_probe_[r.uuid];
      auto confirm = this->confirm_at_.find(r.uuid);
      int64_t due;
      // The gap is no part of `due`: the room that waited longest is next.
      if (offline.count(r.uuid) && now < this->last_offline_probe_ + this->cfg_.offline_gap_ms)
        continue;
      if (confirm != this->confirm_at_.end() && this->recover_.count(r.uuid))
        continue;  // run_recovery_() asks it
      if (offline.count(r.uuid))
        due = probed + this->cfg_.offline_probe_ms;
      else if (confirm != this->confirm_at_.end())
        due = std::max(confirm->second, probed + this->cfg_.confirm_after_ms);
      else if (this->room_subscribed_.count(r.uuid))
        due = std::max(probed, this->last_seen_[r.uuid]) + this->cfg_.probe_after_ms;
      else
        due = probed + this->cfg_.probe_after_ms;  // no volume events: other activity does not help
      if (due <= first) {
        first = due;
        uuid = r.uuid;
        ip = r.ip;
      }
    }
  }
  if (uuid.empty())
    return;
  this->read_room_(uuid, ip, false);
  if (offline.count(uuid) && !this->answered_)
    this->last_offline_probe_ = now;
}

void Controller::check_silence_() {
  const int64_t now = now_ms();
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &r : this->state_.rooms) {
    if (r.online && now - std::max(this->last_seen_[r.uuid], this->silence_from_) >= static_cast<int64_t>(this->cfg_.offline_after_ms)) {
      r.online = false;
      r.volume = -1;
      r.volume_available = false;
      this->note_(Change::ROOM_VOLUME, r.uuid);
      this->log_(LogLevel::INFO, "%s: no activity for %u s; offline", r.label.c_str(),
                 (unsigned) (this->cfg_.offline_after_ms / 1000));
      this->note_(Change::TOPOLOGY, "");
    }
  }
}

void Controller::untold_change_(const std::string &ip, Service service) {
  const int64_t now = now_ms();
  for (auto it = this->replaced_.begin(); it != this->replaced_.end();)
    it = now - it->second >= REPLACE_MS ? this->replaced_.erase(it) : std::next(it);
  // With an event a moment ago, only one got lost: the read has what it said.
  if (this->gena_.is_subscribed(ip, service) && !this->gena_.heard(ip, service, UNTOLD_MS) &&
      this->replaced_.count({ip, service}) == 0)
    this->untold_.emplace(std::make_pair(ip, service), now + UNTOLD_MS);
}

void Controller::renew_untold_() {
  for (auto it = this->untold_.begin(); it != this->untold_.end();) {
    if (now_ms() < it->second) {
      ++it;
      continue;
    }
    const auto key = it->first;
    it = this->untold_.erase(it);
    if (!this->gena_.is_subscribed(key.first, key.second) || this->online_ips_().count(key.first) == 0)
      continue;
    this->log_(LogLevel::WARN, "No %s event from %s for a change; subscribing again", service_info(key.second).name,
               key.first.c_str());
    this->replaced_[key] = now_ms();
    this->gena_.unsubscribe(key.first, key.second);
    this->update_subscribed_();
    this->sync_ = true;
    return;  // it can wait for the speaker
  }
}

void Controller::poll_unsubscribed_() {
  this->polling_ = true;
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &gs : this->state_.groups)
    if (!gs.subscribed)
      this->raw_[gs.coordinator].due = true;
}

void Controller::log_state() {
  size_t rooms, groups, favorites;
  this->read([&](const State &s) {
    rooms = s.rooms.size();
    groups = s.groups.size();
    favorites = s.favorites.size();
  });
  this->log_(LogLevel::INFO, "%u households, %u rooms, %u groups, %u favorites, %u subscriptions",
             (unsigned) this->household_ip_.size(), (unsigned) rooms, (unsigned) groups, (unsigned) favorites,
             (unsigned) this->gena_.count());
  // One line at a time, and not with the lock: a log line can wait for the
  // serial port. Only this thread adds or removes groups.
  for (size_t i = 0; i < groups; i++) {
    char line[320];
    this->read([&](const State &s) {
      const GroupState &g = s.groups[i];
      snprintf(line, sizeof(line), "  [%s] %s %s vol %d%s  %s%s%s", g.display_name.c_str(),
               play_state_name(g.play_state), source_name(g.source), g.group_volume, g.subscribed ? "" : " (polled)",
               g.title.c_str(), g.artist.empty() ? "" : " - ", g.artist.c_str());
    });
    this->log_(LogLevel::INFO, "%s", line);
  }
}

std::string Controller::household_of_ip_(const std::string &ip) const {
  for (const auto &kv : this->household_ip_)
    if (kv.second == ip)
      return kv.first;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == ip)
        return hk.first;
  return "";
}

std::string Controller::coordinator_of_ip_(const std::string &ip) const {
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == ip && r.is_coordinator())
        return r.uuid;
  return "";
}

std::string Controller::ip_of_(const std::string &uuid) const {
  for (const auto &hk : this->topology_) {
    const Room *r = hk.second.room(uuid);
    if (r != nullptr)
      return r->ip;
  }
  return "";
}

std::string Controller::household_of_(const std::string &uuid) const {
  auto it = this->household_of_uuid_.find(uuid);
  return it == this->household_of_uuid_.end() ? "" : it->second;
}

}  // namespace sonos_core
