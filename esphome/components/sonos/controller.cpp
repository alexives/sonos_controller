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
                      return x.coordinator == y.coordinator &&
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
  if (!this->gena_.start(this->cfg_.event_port))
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
  if (this->hold_) {
    this->held_ = true;
    while (this->hold_)
      usleep(20000);
    this->held_ = false;
  }
  if (!this->started_)
    this->start();
  int64_t now = now_ms();
  if (this->paused_) {
    this->paused_ = false;
    this->silence_from_ = now;
    this->confirm_at_.clear();
    this->silent_ips_.clear();
  }
  // The full read can take most of the minute that the renewals have: they come first.
  if (!this->discovered_ || this->household_ip_.empty() ||
      (now - this->last_discovery_ >= static_cast<int64_t>(this->cfg_.discovery_interval_ms) &&
       !this->gena_.renewal_due())) {
    this->discover_();
    this->sync_subscriptions_();
    this->log_state();
    this->last_discovery_ = now_ms();
    this->discovered_ = !this->household_ip_.empty();
    if (!this->discovered_)
      this->last_discovery_ = now_ms() - this->cfg_.discovery_interval_ms + 10000;  // retry in 10 s
  }

  this->run_commands_();

  const bool renewed = this->gena_.poll(
      200, [this](GenaEvent &ev) { this->handle_event_(ev); },
      [this](const std::string &ip, Service svc) {
        this->log_(LogLevel::WARN, "Lost the %s subscription on %s; polling", service_info(svc).name, ip.c_str());
        std::string coord = this->coordinator_of_ip_(ip);
        std::lock_guard<std::mutex> g(this->lock_);
        for (auto &gs : this->state_.groups)
          if (gs.coordinator == coord)
            gs.subscribed = false;
        if (svc == Service::RENDERING_CONTROL)
          for (const auto &hk : this->topology_)
            for (const auto &r : hk.second.rooms)
              if (r.ip == ip)
                this->room_subscribed_.erase(r.uuid);
        // One lost request takes all of them away, and some have no poll.
        if (this->silent_ips_.count(ip))
          this->last_resubscribe_ = now_ms() - 60000 + 5000;
      },
      this->offline_ips_());
  this->ssdp_.poll([this](const SsdpNotify &n) { this->handle_ssdp_(n); });
  // One of the four: each can wait for a speaker, and commands run in between.
  // The renewals come first, also before the poll and the 60 s check below: a
  // late one loses its subscription.
  if (renewed && !this->retry_layout_() && !this->run_recovery_())
    this->probe_();

  now = now_ms();
  if (this->gena_.failed_events() != this->failed_events_) {
    this->failed_events_ = this->gena_.failed_events();
    this->log_(LogLevel::WARN, "Could not read an event; reading the state again in 5 s");
    this->last_discovery_ = now - this->cfg_.discovery_interval_ms + 5000;
  }
  if (renewed && now - this->last_poll_ >= static_cast<int64_t>(this->cfg_.poll_interval_ms)) {
    this->poll_unsubscribed_();
    this->last_poll_ = now_ms();
  }
  if (renewed && now - this->last_resubscribe_ >= 60000) {
    this->sync_subscriptions_();
    this->last_resubscribe_ = now_ms();
  }
  if (now - this->last_liveness_ >= 30000) {
    this->check_silence_();
    this->last_liveness_ = now_ms();
  }
}

void Controller::run_commands_() {
  while (true) {
    Command cmd;
    {
      std::lock_guard<std::mutex> g(this->lock_);
      if (this->queue_.empty())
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
      ok = cmd.run(err);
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

void Controller::discover_() {
  std::string err;
  int64_t t0 = now_ms();
  std::vector<DiscoveredPlayer> players;
  const char *how = "mDNS";
#ifdef SONOS_TEST_HOOKS
  if (this->discover_for_test_) {
    players = this->discover_for_test_();
    how = "test";
  } else
#endif
    players = mdns_discover(2000, &err);
  if (players.empty() && how[0] == 'm') {
    players = ssdp_discover(2000, &err);
    how = "SSDP";
  }
  this->log_(LogLevel::INFO, "Discovery: %u players by %s in %d ms%s%s", (unsigned) players.size(), how,
             (int) (now_ms() - t0), err.empty() ? "" : ", ", err.c_str());
  if (players.empty())
    return;

  std::map<std::string, std::string> found;  // household -> ip
  for (const auto &p : players) {
    this->seen_(p.ip);
    std::string hh = p.household;
    if (hh.empty() && !p.uuid.empty()) {
      auto it = this->household_of_uuid_.find(p.uuid);
      if (it != this->household_of_uuid_.end())
        hh = it->second;
    }
    if (hh.empty() && !get_household_id(p.ip, hh, &err)) {
      this->log_(LogLevel::WARN, "%s: %s", p.ip.c_str(), err.c_str());
      continue;
    }
    if (!p.uuid.empty())
      this->household_of_uuid_[p.uuid] = hh;
    auto prev = this->household_ip_.find(hh);
    if (prev != this->household_ip_.end() && prev->second == p.ip)
      found[hh] = p.ip;
    else if (!found.count(hh))
      found[hh] = p.ip;
  }
  this->household_ip_ = found;
  // Forget the players that are gone, or this map grows with each discovery.
  // The same for what is known about the silence of a speaker.
  std::set<std::string> current, ips;
  for (const auto &p : players) {
    current.insert(p.uuid);
    ips.insert(p.ip);
  }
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
  keep(this->fixed_open_, current);
  keep(this->silent_ips_, ips);
  for (const auto &kv : this->household_ip_)
    this->read_household_(kv.first, kv.second);
}

void Controller::read_household_(const std::string &household, const std::string &ip) {
  bool refused = false;
  this->refresh_topology_(household, ip, nullptr, &refused);
  if (refused)
    return;  // the alarms and favorites there are of the other household too
  this->read_alarms_(household, ip);
  this->read_favorites_(household, ip);
  const std::set<std::string> offline = this->offline_ips_();
  auto topo = this->topology_.find(household);
  if (topo == this->topology_.end())
    return;
  for (const auto &g : topo->second.groups) {
    const Room *c = topo->second.room(g.coordinator);
    if (c != nullptr && !offline.count(c->ip))
      this->read_group_(c->uuid, c->ip);
  }
}

bool Controller::refresh_topology_(const std::string &household, const std::string &ip, Topology *parsed,
                                   bool *refused) {
  Topology list;
  if (parsed != nullptr) {
    list = std::move(*parsed);
  } else {
    std::string err;
    if (!get_zone_group_state(ip, list, &err)) {
      this->log_(LogLevel::WARN, "Topology from %s: %s", ip.c_str(), err.c_str());
      if (err.find(HTTP_NO_MEMORY) != std::string::npos)
        this->wait_for_layout_(household, "the message");
      return false;
    }
  }
  // After a change of addresses, a speaker of another household can answer at
  // the one that is known for this household.
  bool own = false, other = false;
  for (const auto &r : list.rooms) {
    const std::string hh = this->household_of_(r.uuid);
    own |= hh == household;
    other |= !hh.empty() && hh != household;
  }
  if (other && !own) {
    this->log_(LogLevel::WARN, "Topology from %s is of another household", ip.c_str());
    if (refused != nullptr)
      *refused = true;
    return false;
  }
  const bool same = this->topology_.count(household) != 0 && same_layout(this->topology_[household], list);
  // All or nothing: the old list stays with the old state.
  if (!same && !this->layout_fits_(household, list)) {
    this->wait_for_layout_(household, "the rooms and groups");
    return false;
  }
  if (this->layout_retry_.erase(household) != 0) {
    this->log_(LogLevel::INFO, "Enough RAM for the room list again");
    this->short_of_memory_ = !this->layout_retry_.empty();
  }
  // No copies: with 32 rooms each one takes 10 KB.
  Topology &topo = this->topology_[household];
  const Topology old = std::move(topo);
  topo = std::move(list);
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
    std::lock_guard<std::mutex> g(this->lock_);
    this->rebuild_layout_();
  }
  // Volume and fixed volume of rooms seen for the first time.
  for (const auto &r : topo.rooms) {
    if (old.room(r.uuid) == nullptr) {
      this->confirm_at_.erase(r.uuid);  // from before it left the list
      this->read_room_(r.uuid, r.ip, true);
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
  this->log_(LogLevel::WARN, "Not enough RAM for %s of a new room list; the old one stays, next try in %d s", why,
             (int) (r.wait_ms / 1000));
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
      this->read_new_groups_(household);
    return true;
  }
  return false;
}

void Controller::read_new_groups_(const std::string &household) {
  const Topology &topo = this->topology_[household];
  this->log_(LogLevel::INFO, "Group layout changed: %u groups", (unsigned) topo.groups.size());
  this->sync_subscriptions_();
  for (const auto &g : topo.groups) {
    const Room *c = topo.room(g.coordinator);
    if (c == nullptr)
      continue;
    bool known;
    {
      std::lock_guard<std::mutex> l(this->lock_);
      const GroupState *gs = this->state_.group(c->uuid);
      known = gs != nullptr && !gs->transport_state.empty();
    }
    if (!known)
      this->read_group_(c->uuid, c->ip);
  }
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
  std::sort(rooms.begin(), rooms.end(), [](const RoomState &a, const RoomState &b) {
    return a.label != b.label ? a.label < b.label : a.uuid < b.uuid;
  });
  for (const auto &hk : this->topology_) {
    for (const auto &gr : hk.second.groups) {
      GroupState &gs = entry<GroupState>(groups, &GroupState::coordinator, gr.coordinator, hk.first);
      gs.coordinator = gr.coordinator;
      gs.id = gr.id;
      gs.household_id = hk.first;
      gs.members = gr.members;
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
  if (this->answered_)
    ok &= get_position_info(ip, pi, &err);
  if (this->answered_)
    ok &= get_media_info(ip, mi, &err);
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
  if (!ok)
    return false;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (auto &gs : this->state_.groups) {
      if (gs.coordinator != coord)
        continue;
      gs.transport_state = ti.state;
      gs.av_transport_uri = mi.uri;
      apply_track(gs, pi.meta, mi.meta, ip);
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
  g.playing_favorite = match_favorite(this->state_.favorites, g.av_transport_uri, raw.enqueued_uri,
                                      [&g](const Favorite &f) { return f.household_id == g.household_id; });
}

void Controller::read_favorites_(const std::string &household, const std::string &ip) {
  // Only what can play is kept, as it arrives.
  std::vector<Favorite> found;
  bool fits = true;
  std::string err;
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
      &err);
  // The new list, with a copy of what the other households have. No lock:
  // only this thread changes it.
  size_t others = 0;
  for (const auto &f : this->state_.favorites)
    others += f.household_id != household;
  const size_t size = (found.size() + others) * sizeof(Favorite);
  if (ok && !(fits && memory_free(size, size + others * 512))) {
    ok = false;
    err = "not enough RAM; the old ones stay until the next full read";
  }
  if (!ok) {
    this->log_(LogLevel::WARN, "Favorites from %s: %s", ip.c_str(), err.c_str());
    return;
  }
  std::lock_guard<std::mutex> g(this->lock_);
  std::vector<Favorite> all;
  all.reserve(found.size() + others);
  for (const auto &f : this->state_.favorites)
    if (f.household_id != household)
      all.push_back(f);
  for (auto &f : found)
    all.push_back(std::move(f));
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

void Controller::read_alarms_(const std::string &household, const std::string &ip) {
  Alarms alarms;
  std::string err;
  if (!list_alarms(ip, alarms, &err)) {
    this->log_(LogLevel::WARN, "Alarms from %s: %s", ip.c_str(), err.c_str());
    return;
  }
  std::lock_guard<std::mutex> g(this->lock_);
  this->alarms_[household] = std::move(alarms);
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

bool Controller::sync_subscriptions_(const std::string &only_ip) {
  if (this->gena_.port() == 0)
    return true;  // no events at all; state is polled
  std::deque<std::pair<std::string, Service>> want;  // no large block
  for (const auto &hk : this->topology_) {
    for (const auto &g : hk.second.groups) {
      const Room *c = hk.second.room(g.coordinator);
      if (c == nullptr)
        continue;
      want.emplace_back(c->ip, Service::AV_TRANSPORT);
      want.emplace_back(c->ip, Service::GROUP_RENDERING_CONTROL);
    }
    for (const auto &r : hk.second.rooms)
      want.emplace_back(r.ip, Service::RENDERING_CONTROL);
    auto ip = this->household_ip_.find(hk.first);
    if (ip != this->household_ip_.end()) {
      want.emplace_back(ip->second, Service::ZONE_GROUP_TOPOLOGY);
      want.emplace_back(ip->second, Service::ALARM_CLOCK);
      want.emplace_back(ip->second, Service::CONTENT_DIRECTORY);
    }
  }
  // The speakers that get no call: offline, or no answer in this pass.
  std::set<std::string> skip = this->offline_ips_();
  for (const auto &have : this->gena_.subscriptions()) {
    if (std::find(want.begin(), want.end(), have) != want.end())
      continue;
    this->gena_.unsubscribe(have.first, have.second, !skip.count(have.first));
    if (this->silent_ips_.count(have.first))
      skip.insert(have.first);
  }
  int failed = 0;
  std::string first_err;
  for (const auto &w : want) {
    if ((!only_ip.empty() && w.first != only_ip) || skip.count(w.first) ||
        this->gena_.is_subscribed(w.first, w.second))
      continue;
    std::string err;
    if (!this->gena_.subscribe(w.first, w.second, &err)) {
      if (failed++ == 0)
        first_err = std::string(service_info(w.second).name) + " on " + w.first + ": " + err;
      if (!only_ip.empty())
        break;  // each one can wait 4 s for a speaker that does not answer
      if (this->silent_ips_.count(w.first))
        skip.insert(w.first);
    }
  }
  if (failed > 0)
    this->log_(LogLevel::WARN, "%d subscriptions failed; first: %s", failed, first_err.c_str());

  std::set<std::string> rooms_sub;
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &hk : this->topology_) {
    for (const auto &r : hk.second.rooms)
      if (this->gena_.is_subscribed(r.ip, Service::RENDERING_CONTROL))
        rooms_sub.insert(r.uuid);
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
  this->room_subscribed_ = rooms_sub;
  return failed == 0;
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
  bool ok = this->sync_subscriptions_(ip);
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
  size_t &largest = this->largest_event_[ev.service];
  if (ev.size > largest) {
    largest = ev.size;
    this->log_(LogLevel::DEBUG, "Largest %s event so far: %u bytes, %u kept, from %s", service_info(ev.service).name,
               (unsigned) ev.size, (unsigned) ev.kept, ev.ip.c_str());
  }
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
            else if (c.name == "EnqueuedTransportURI")
              raw.enqueued_uri = c.val;
            else if (c.name == "CurrentTransportActions")
              gs.actions = parse_transport_actions(c.val);
            else if (c.name == "CurrentValidPlayModes") {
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
        if (!(v = ev.property("GroupVolumeChangeable")).empty())
          gs.group_volume_changeable = v == "1";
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
      {
        const std::string zgs = ev.take_property("ZoneGroupState");
        if (zgs.empty() || hh.empty() || !parse_zone_group_state(zgs, list))
          return;
      }
      if (this->refresh_topology_(hh, ev.ip, &list))
        this->read_new_groups_(hh);
      break;
    }
    case Service::ALARM_CLOCK: {
      std::string ver = ev.property("AlarmListVersion");
      std::string hh = this->household_of_ip_(ev.ip);
      if (ver.empty() || hh.empty())
        return;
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
        this->read_favorites_(hh, ev.ip);
      }
      this->favorites_update_[hh] = ver;
      break;
    }
    default:
      break;
  }
}

void Controller::handle_ssdp_(const SsdpNotify &n) {
  if (n.alive) {
    if (!n.ip.empty())
      this->seen_(n.ip);
    return;
  }
  this->set_offline_(n.uuid, "said byebye", true);
}

void Controller::set_offline_(const std::string &uuid, const char *why, bool keep_volume) {
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &r : this->state_.rooms) {
    if (r.uuid != uuid)
      continue;  // any device can send a byebye: keep nothing for an unknown room
    this->last_seen_[uuid] = 0;
    if (r.online) {
      r.online = false;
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

std::set<std::string> Controller::offline_ips_() {
  std::set<std::string> out;
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &r : this->state_.rooms)
    if (!r.online)
      out.insert(r.ip);
  return out;
}

void Controller::on_http(const std::string &host, HttpOutcome outcome) {
  this->answered_ = outcome == HttpOutcome::ANSWER;
  if (outcome == HttpOutcome::ANSWER) {
    this->silent_ips_.erase(host);
    this->seen_(host);
  }
  if (outcome != HttpOutcome::NO_ANSWER)
    return;
  this->silent_ips_.insert(host);
  std::vector<std::string> uuids;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == host)
        uuids.push_back(r.uuid);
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

void Controller::poll_unsubscribed_() {
  std::vector<std::string> coords;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &gs : this->state_.groups)
      if (!gs.subscribed)
        coords.push_back(gs.coordinator);
  }
  const std::set<std::string> offline = this->offline_ips_();
  for (const auto &uuid : coords) {
    std::string ip = this->ip_of_(uuid);
    if (!ip.empty() && !offline.count(ip))
      this->read_group_(uuid, ip);
  }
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
