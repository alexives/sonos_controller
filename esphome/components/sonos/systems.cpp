// The part of the Controller that decides which Sonos systems it reads.
#include "systems.h"

#include <algorithm>

#include "clock.h"
#include "controller.h"

namespace sonos_core {

namespace {

constexpr size_t MAX_HIDDEN = 64;     // players of one system that are no room

// A speaker that does not say a type has firmware from before S2.
int type_of(int sw_gen) { return sw_gen == 0 || sw_gen == 1 ? 1 : 2; }

}  // namespace

uint32_t system_hash(const std::string &household) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (unsigned char c : household)
    h = (h ^ c) * 16777619u;
  return h != 0 ? h : 1;
}

// ---- Any thread ----

void Controller::set_systems(const SonosSystems &saved) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->systems_ = saved;
  for (auto &s : this->systems_) {
    s.here = s.other_seen = s.too_many = false;
    if (!s.household.empty())
      this->settled_ = true;
  }
}

SonosSystems Controller::systems() {
  std::lock_guard<std::mutex> g(this->lock_);
  SonosSystems out = this->systems_;
  for (const auto &op : this->system_ops_)
    this->apply_op_(out, op);
  size_t rooms = 0;
  for (const auto &s : out)
    rooms += s.rooms;
  for (auto &s : out)
    s.too_many = !this->following_ && !s.household.empty() && !s.on && this->cfg_.max_rooms != 0 &&
                 rooms > this->cfg_.max_rooms;
  return out;
}

void Controller::queue_op_(SystemOp::Kind kind, size_t place) {
  std::lock_guard<std::mutex> g(this->lock_);
  if (place >= this->systems_.size())
    return;
  const std::string &household = this->systems_[place].household;
  this->system_ops_.push_back({kind, place, household.empty() ? 0 : system_hash(household)});
  this->choices_ = RoomChoices{};  // of the system that was on
  this->note_(Change::SYSTEMS, "");
}

void Controller::set_system_on(size_t place, bool on) { this->queue_op_(on ? SystemOp::ON : SystemOp::OFF, place); }

void Controller::forget_system(size_t place) { this->queue_op_(SystemOp::FORGET, place); }

void Controller::use_system_again(size_t place) { this->queue_op_(SystemOp::USE_AGAIN, place); }

bool Controller::apply_op_(SonosSystems &all, const SystemOp &op) const {
  SonosSystem &s = all[op.place];
  SonosSystem &other = all[1 - op.place];
  if (op.hash != (s.household.empty() ? 0 : system_hash(s.household)))
    return false;  // another system took the place in the meantime
  const bool other_on = !other.household.empty() && other.on;
  switch (op.kind) {
    case SystemOp::ON:
      if (s.household.empty() || s.on ||
          (!this->following_ && other_on && this->cfg_.max_rooms != 0 &&
           static_cast<size_t>(s.rooms + other.rooms) > this->cfg_.max_rooms))
        return false;
      if (this->following_)
        other.on = false;
      s.on = true;
      return true;
    case SystemOp::OFF:
      if (s.household.empty() || !s.on || !other_on)
        return false;
      s.on = false;
      return true;
    case SystemOp::FORGET:
      if (s.household.empty())
        return false;
      s = SonosSystem{};
      s.forgotten = op.hash;
      if (!other.household.empty())
        other.on = true;  // one that is left must be on
      return true;
    case SystemOp::USE_AGAIN:
      if (s.forgotten == 0)
        return false;
      s.forgotten = 0;
      return true;
  }
  return false;
}

// ---- Worker thread ----

int Controller::place_of_(const std::string &household) const {
  for (size_t i = 0; i < this->systems_.size(); i++)
    if (!household.empty() && this->systems_[i].household == household)
      return static_cast<int>(i);
  return -1;
}

bool Controller::is_on_(const std::string &household) const {
  const int place = this->place_of_(household);
  return place >= 0 && this->systems_[place].on;
}

bool Controller::all_places_here_() const {
  return std::all_of(this->systems_.begin(), this->systems_.end(), [this](const SonosSystem &s) {
    return !s.household.empty() && this->household_ip_.count(s.household) != 0;
  });
}

std::string Controller::chosen_room_() {
  if (this->following_)
    return this->room_;
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_.default_room;
}

void Controller::apply_systems_() {
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &op : this->system_ops_)
      this->systems_changed_ |= this->apply_op_(this->systems_, op);
    this->system_ops_.clear();
  }
  if (!this->systems_changed_)
    return;
  this->systems_changed_ = false;
  this->ignored_.clear();
  this->ignored_players_.clear();
  this->waiting_.clear();
  std::vector<std::string> gone, off;
  for (const auto &hk : this->household_ip_)
    if (this->place_of_(hk.first) < 0)
      gone.push_back(hk.first);
  for (const auto &hk : this->topology_) {
    if (this->place_of_(hk.first) < 0)
      gone.push_back(hk.first);
    else if (!this->is_on_(hk.first))
      off.push_back(hk.first);
  }
  for (const auto &h : gone)
    this->drop_household_(h);
  for (const auto &h : off) {
    this->drop_state_(h);
    auto marks = this->households_.find(h);
    if (marks != this->households_.end())
      marks->second = Household{};
  }
  for (const auto &s : this->systems_) {
    if (!s.household.empty() && s.on && this->household_ip_.count(s.household)) {
      if (!this->topology_.count(s.household))
        this->mark_household_(s.household, this->households_[s.household]);
    } else if (s.household.empty() || s.on) {
      this->read_soon_ = 0;  // look for it
    }
  }
}

void Controller::mark_household_(const std::string &household, Household &h) {
  const int place = this->place_of_(household);
  const bool on = place >= 0 && this->systems_[place].on;
  // The other system of a device with one room: only for the settings page, or
  // to find the room.
  h.rooms_due |= !this->following_ || place < 0 || on || this->page_open_ || this->topology_.empty();
  if (this->look_only_ && h.has_rooms)
    return;
  // A new one gets its place with its room list, before these are read.
  h.alarms_due = h.favorites_due = (on || place < 0) && (!this->following_ || !this->room_.empty());
}

bool Controller::speaks_for_(const DiscoveredPlayer &p) const {
  auto topo = this->topology_.find(p.household);
  return topo != this->topology_.end() &&
         std::any_of(topo->second.rooms.begin(), topo->second.rooms.end(), [&](const Room &r) { return r.ip == p.ip; });
}

bool Controller::special_(const std::string &uuid) const {
  if (uuid.empty())
    return false;
  // The default room is asked for its system until that one has its place.
  if (this->following_ ? uuid == this->room_ : !this->settled_ && uuid == this->state_.default_room)
    return true;
  return std::any_of(this->systems_.begin(), this->systems_.end(), [&](const SonosSystem &s) {
    return !s.household.empty() && !this->household_ip_.count(s.household) &&
           std::count(s.speakers.begin(), s.speakers.end(), uuid) != 0;
  });
}

// Which players are asked for their household, and in which order: the chosen
// room, the saved speakers, and the one that waited longest since it was silent.
void Controller::add_lookups_(std::vector<DiscoveredPlayer> players) {
  std::lock_guard<std::mutex> g(this->lock_);  // special_() reads the default room
  const bool enough = this->all_places_here_();
  std::vector<std::pair<int64_t, size_t>> order;
  std::set<std::string> ips;
  for (size_t i = 0; i < players.size(); i++) {
    const DiscoveredPlayer &p = players[i];
    ips.insert(p.ip);
    const bool special = this->special_(p.uuid);
    const uint32_t hash = system_hash(p.uuid);
    if (!special && (enough || (!p.uuid.empty() && std::count(this->ignored_players_.begin(), this->ignored_players_.end(), hash))))
      continue;
    auto silent = this->silent_lookups_.find(p.ip);
    const bool room = special && p.uuid == (this->following_ ? this->room_ : this->state_.default_room);
    order.emplace_back(room ? -2 : special ? -1 : silent == this->silent_lookups_.end() ? 0 : silent->second, i);
  }
  std::sort(order.begin(), order.end());
  for (const auto &x : order)
    this->lookups_.push_back(std::move(players[x.second]));
  for (auto it = this->silent_lookups_.begin(); it != this->silent_lookups_.end();)
    it = ips.count(it->first) ? std::next(it) : this->silent_lookups_.erase(it);
}

void Controller::looked_up_household_(const DiscoveredPlayer &p, const std::string &household) {
  bool special;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    special = this->special_(p.uuid);
  }
  if (special)
    this->looked_up_[p.uuid] = {household, p.ip};
  if (this->place_of_(household) >= 0) {
    if (!p.uuid.empty())
      this->household_of_uuid_[p.uuid] = household;
    this->found_household_(household, p.ip);
    return;
  }
  auto remember = [&] {
    const uint32_t hash = system_hash(p.uuid);
    if (!p.uuid.empty() && !special && this->ignored_players_.size() < MAX_IGNORED_PLAYERS)
      this->ignored_players_.push_back(hash);
  };
  const uint32_t hash = system_hash(household);
  const bool forgotten = std::any_of(this->systems_.begin(), this->systems_.end(),
                                     [&](const SonosSystem &s) { return s.forgotten == hash; });
  const bool ignored = std::any_of(this->ignored_.begin(), this->ignored_.end(),
                                   [&](const auto &x) { return x.first == hash; });
  if (forgotten || (ignored && !special)) {
    remember();
    return;
  }
  const bool first = std::all_of(this->systems_.begin(), this->systems_.end(),
                                 [](const SonosSystem &s) { return s.household.empty(); });
  if (!first) {
    // Its type decides before its rooms are read.
    DeviceInfo info;
    std::string err;
    if (!read_device_info(p.ip, info, &err)) {
      this->log_(LogLevel::WARN, "%s: %s", p.ip.c_str(), err.c_str());
      return;  // the next read asks again
    }
    const int type = type_of(info.sw_gen);
    int rival = -1;
    bool free = false;
    for (size_t i = 0; i < this->systems_.size(); i++) {
      free |= this->systems_[i].household.empty();
      if (!this->systems_[i].household.empty() && this->systems_[i].type == type)
        rival = static_cast<int>(i);
    }
    if (rival >= 0 && special) {
      this->waiting_[household] = {p.ip, static_cast<size_t>(rival)};
      return;
    }
    if (rival >= 0 || !free) {
      this->ignore_(household, rival);
      remember();
      return;
    }
  }
  if (!p.uuid.empty())
    this->household_of_uuid_[p.uuid] = household;
  this->found_household_(household, p.ip);
}

// A system that can take the place of another one, because its room or its
// speakers say so. Once all of them were asked.
bool Controller::decide_waiting_() {
  if (this->waiting_.empty())
    return false;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &p : this->lookups_)
      if (this->special_(p.uuid))
        return false;
  }
  const std::string household = this->waiting_.begin()->first;
  const Waiting w = this->waiting_.begin()->second;
  this->waiting_.erase(this->waiting_.begin());
  // `proven` as if its list had it: that list is read only if it can matter.
  if (this->may_replace_(w.place, household, true)) {
    this->found_household_(household, w.ip);
    return true;
  }
  this->ignore_(household, static_cast<int>(w.place));
  return false;
}

bool Controller::may_replace_(size_t place, const std::string &household, bool proven) {
  if (!proven)
    return false;
  const SonosSystem &old = this->systems_[place];
  const std::string room = this->chosen_room_();
  auto says = this->looked_up_.find(room);
  if (says != this->looked_up_.end() && says->second.household == household && (this->following_ || !this->settled_))
    return true;
  if (this->household_ip_.count(old.household))
    return false;
  bool named = false;
  for (const auto &x : this->looked_up_) {
    if (x.second.household == old.household)
      return false;
    named |= x.second.household == household;
  }
  return named;
}

void Controller::ignore_(const std::string &household, int place) {
  const uint32_t hash = system_hash(household);
  this->log_(LogLevel::INFO, "Another Sonos system is there and is not used%s",
             place >= 0 ? ": there is one of its type" : "");
  if (std::none_of(this->ignored_.begin(), this->ignored_.end(), [&](const auto &x) { return x.first == hash; })) {
    if (this->ignored_.size() >= MAX_IGNORED)
      this->ignored_.erase(this->ignored_.begin());
    this->ignored_.emplace_back(hash, place);
  }
  std::lock_guard<std::mutex> g(this->lock_);
  if (place >= 0 && !this->systems_[place].other_seen) {
    this->systems_[place].other_seen = true;
    this->note_(Change::SYSTEMS, "");
  }
}

Controller::ListSeen Controller::look_at_(const Topology &list) const {
  ListSeen seen;
  std::vector<std::string> labels;
  for (const auto &r : list.rooms) {
    labels.push_back(strip_emoji(r.name));
    if (seen.speakers.size() < SYSTEM_SPEAKERS)
      seen.speakers.push_back(r.uuid);
    for (const auto &s : this->systems_)
      if (std::count(s.speakers.begin(), s.speakers.end(), r.uuid))
        seen.saved.insert(r.uuid);
    auto said = this->looked_up_.find(r.uuid);
    seen.proven |= said != this->looked_up_.end() && said->second.ip == r.ip;
  }
  seen.rooms = static_cast<int>(list.rooms.size());
  std::sort(labels.begin(), labels.end());
  labels.resize(std::min<size_t>(labels.size(), 2));
  seen.names = std::move(labels);
  return seen;
}

// A household with no place that gave its room list: gets one, or is ignored.
bool Controller::accept_(const std::string &household, const std::string &ip, Topology &list,
                         const RoomListReader *reader) {
  if (this->seen_list_.rooms == 0)
    return false;  // no system without a room
  if (list.type == 0) {
    DeviceInfo info;
    std::string err;
    if (!read_device_info(ip, info, &err)) {
      this->log_(LogLevel::WARN, "%s: %s", ip.c_str(), err.c_str());
      return false;  // the next read asks again
    }
    list.type = type_of(info.sw_gen);
  }
  list.type = type_of(list.type);
  int place = -1, rival = -1;
  for (size_t i = 0; i < this->systems_.size(); i++) {
    const SonosSystem &s = this->systems_[i];
    if (!s.household.empty() && s.type == list.type)
      rival = static_cast<int>(i);
    // One with no mark first, so that the user can take the forgotten one back.
    if (s.household.empty() && (place < 0 || (this->systems_[place].forgotten != 0 && s.forgotten == 0)))
      place = static_cast<int>(i);
  }
  if (rival >= 0) {
    if (!this->may_replace_(static_cast<size_t>(rival), household, this->seen_list_.proven)) {
      this->ignore_(household, rival);
      return false;
    }
    const std::string old = this->systems_[rival].household;
    this->log_(LogLevel::INFO, "The Sonos system in place %d has a new ID", rival + 1);
    this->drop_household_(old);
    place = rival;
  }
  if (place < 0) {
    this->ignore_(household, -1);
    return false;
  }
  const std::string room = this->chosen_room_();
  const bool has_room = !room.empty() && (reader != nullptr ? !reader->host.empty() : list.room(room) != nullptr);
  std::lock_guard<std::mutex> g(this->lock_);
  size_t rooms = static_cast<size_t>(this->seen_list_.rooms);
  if (this->cfg_.max_rooms != 0)
    rooms = std::min(rooms, this->cfg_.max_rooms);
  bool other_on = false;
  for (size_t i = 0; i < this->systems_.size(); i++) {
    if (static_cast<int>(i) == place || this->systems_[i].household.empty() || !this->systems_[i].on)
      continue;
    other_on = true;
    rooms += this->systems_[i].rooms;
  }
  const bool too_many = this->cfg_.max_rooms != 0 && rooms > this->cfg_.max_rooms;
  SonosSystem &s = this->systems_[place];
  const bool was_on = rival < 0 || s.on;
  s = SonosSystem{};
  s.household = household;
  s.type = list.type;
  s.on = was_on;
  if (other_on && (this->following_ || too_many)) {
    s.on = has_room;
    if (has_room)
      for (size_t i = 0; i < this->systems_.size(); i++)
        this->systems_[i].on = static_cast<int>(i) == place;
    this->systems_changed_ = true;
  }
  this->log_(LogLevel::INFO, "Sonos system S%d in place %d%s", s.type, place + 1, s.on ? "" : ", off");
  this->note_(Change::SYSTEMS, "");
  return true;
}

void Controller::turn_on_(size_t place) {
  std::lock_guard<std::mutex> g(this->lock_);
  for (size_t i = 0; i < this->systems_.size(); i++)
    this->systems_[i].on = i == place;
  this->systems_changed_ = true;
  this->note_(Change::SYSTEMS, "");
}

void Controller::see_list_(const std::string &household, const Topology &list, const RoomListReader *reader) {
  const int place = this->place_of_(household);
  if (place < 0)
    return;
  const ListSeen &seen = this->seen_list_;
  const std::string room = this->chosen_room_();
  {
    std::lock_guard<std::mutex> g(this->lock_);
    SonosSystem &s = this->systems_[place];
    const SonosSystem before = s;
    if (list.type != 0)
      s.type = type_of(list.type);
    s.here = true;
    s.rooms = this->cfg_.max_rooms != 0 ? std::min(seen.rooms, static_cast<int>(this->cfg_.max_rooms)) : seen.rooms;
    // Short of RAM: a line without names.
    s.names = this->given_up_ >= GiveUp::OTHER_SYSTEM && !s.on ? std::vector<std::string>{} : seen.names;
    // A speaker without power leaves the list: the saved ones stay while one is in it.
    if (!seen.speakers.empty() &&
        std::none_of(s.speakers.begin(), s.speakers.end(), [&](const std::string &u) { return seen.saved.count(u) != 0; }))
      s.speakers = seen.speakers;
    for (const auto &u : seen.speakers)
      if (s.speakers.size() < SYSTEM_SPEAKERS && !std::count(s.speakers.begin(), s.speakers.end(), u))
        s.speakers.push_back(u);
    if (s.must_save(before) || s.here != before.here || s.rooms != before.rooms || s.names != before.names)
      this->note_(Change::SYSTEMS, "");
  }
  if (room.empty() || (reader != nullptr ? !reader->host.empty() : list.room(room) != nullptr))
    this->settle_();
}

void Controller::settle_() {
  if (this->settled_)
    return;
  this->settled_ = true;
  std::lock_guard<std::mutex> g(this->lock_);
  this->note_(Change::SYSTEMS, "");
}

// Whether the rooms of this list go into the state.
bool Controller::use_list_(const std::string &household, const std::string &ip, Topology &list,
                           const RoomListReader *reader, bool *refused) {
  if (reader == nullptr)
    this->seen_list_ = this->look_at_(list);
  const bool known = this->place_of_(household) >= 0;
  if (known && this->moved_(household, ip, list, refused))
    return false;
  // After a change of addresses, a speaker of another household can answer at
  // the one that is known for this household.
  if (this->is_of_another_(household, list)) {
    this->log_(LogLevel::WARN, "Topology from %s is of another household", ip.c_str());
    if (refused != nullptr)
      *refused = true;
    if (known)
      this->wrong_speaker_(household, ip, list);
    return false;
  }
  if (!known && !this->accept_(household, ip, list, reader)) {
    this->drop_household_(household);
    return false;
  }
  this->list_read_ = true;
  this->see_list_(household, list, reader);
  if (reader != nullptr && !this->follow_list_(household, ip, list, *reader))
    return false;
  if (!this->is_on_(household))
    return false;
  this->limit_list_(list, this->chosen_room_());
  return true;
}

bool Controller::is_of_another_(const std::string &household, const Topology &list) const {
  bool own = false, other = false;
  for (const auto &r : list.rooms) {
    auto it = this->household_of_uuid_.find(r.uuid);
    own |= it != this->household_of_uuid_.end() && it->second == household;
    other |= it != this->household_of_uuid_.end() && it->second != household;
  }
  return other && !own;
}

// The speaker that gives the lists of this household is not in it any more.
void Controller::wrong_speaker_(const std::string &household, const std::string &ip, const Topology &list) {
  auto speaker = this->household_ip_.find(household);
  auto topo = this->topology_.find(household);
  // Rooms that are all in the list of the other system must not show twice, and
  // none of them can give the lists of this one.
  const bool all_moved = topo != this->topology_.end() &&
                         std::all_of(topo->second.rooms.begin(), topo->second.rooms.end(),
                                     [&](const Room &r) { return list.room(r.uuid) != nullptr; });
  if (speaker != this->household_ip_.end() && speaker->second == ip && (all_moved || !this->other_speaker_(household))) {
    this->household_ip_.erase(speaker);
    this->households_.erase(household);
    this->sync_ = true;  // no events from there either
    if (all_moved) {
      this->drop_state_(household);
      std::lock_guard<std::mutex> g(this->lock_);
      this->systems_[this->place_of_(household)].here = false;
      this->note_(Change::SYSTEMS, "");
    }
  }
  this->read_soon_ = 0;
}

// Only a list that does not look like the one of its system costs the question.
bool Controller::moved_(const std::string &household, const std::string &ip, const Topology &list, bool *refused) {
  const SonosSystem &s = this->systems_[this->place_of_(household)];
  size_t missing = 0;
  for (const auto &u : s.speakers)
    missing += this->seen_list_.saved.count(u) == 0;
  if (missing * 2 < std::max<size_t>(s.speakers.size(), 1) && (list.type == 0 || type_of(list.type) == s.type))
    return false;
  if (s.speakers.empty())
    return false;
  std::string now, err;
  if (!get_household_id(ip, now, &err) || now.empty()) {
    this->log_(LogLevel::WARN, "%s: %s", ip.c_str(), err.c_str());
    return true;  // nothing is sure: the next read asks again
  }
  if (now == household) {
    std::lock_guard<std::mutex> g(this->lock_);
    this->systems_[this->place_of_(household)].speakers = this->seen_list_.speakers;
    this->note_(Change::SYSTEMS, "");
    return false;
  }
  this->log_(LogLevel::WARN, "Topology from %s is of another household", ip.c_str());
  if (refused != nullptr)
    *refused = true;
  for (auto it = this->household_of_uuid_.begin(); it != this->household_of_uuid_.end();)
    it = it->second == household && (this->ip_of_(it->first) == ip || list.room(it->first) != nullptr)
             ? this->household_of_uuid_.erase(it)
             : std::next(it);
  auto topo = this->topology_.find(household);
  const Room *own = topo != this->topology_.end() ? topo->second.room(this->host_) : nullptr;
  if (this->following_ && own != nullptr && own->ip == ip) {
    this->lost_address_(household, own->uuid);  // the search asks the room
    return true;
  }
  this->wrong_speaker_(household, ip, list);
  return true;
}

// One system has no more rooms than the device can show. The chosen room stays.
void Controller::limit_list_(Topology &list, const std::string &room) const {
  list.hidden.resize(std::min(list.hidden.size(), MAX_HIDDEN));
  size_t left = this->cfg_.max_rooms;
  if (left == 0 || list.rooms.size() <= left)
    return;
  auto first = std::find_if(list.groups.begin(), list.groups.end(), [&](const Group &g) {
    return std::count(g.members.begin(), g.members.end(), room) != 0;
  });
  if (first != list.groups.end())
    std::iter_swap(first, list.groups.begin());
  std::set<std::string> kept;
  for (auto &g : list.groups) {
    auto own = std::find(g.members.begin(), g.members.end(), room);
    if (own != g.members.end() && own - g.members.begin() > 1)
      std::iter_swap(own, g.members.begin() + 1);
    g.members.resize(std::min(g.members.size(), left));
    left -= g.members.size();
    kept.insert(g.members.begin(), g.members.end());
  }
  list.groups.erase(std::remove_if(list.groups.begin(), list.groups.end(), [](const Group &g) { return g.members.empty(); }),
                    list.groups.end());
  // Nobody has to ask the others for their system.
  for (const auto &r : list.rooms)
    if (!kept.count(r.uuid) && list.hidden.size() < MAX_HIDDEN)
      list.hidden.push_back(r.uuid);
  list.rooms.erase(std::remove_if(list.rooms.begin(), list.rooms.end(), [&](const Room &r) { return !kept.count(r.uuid); }),
                   list.rooms.end());
}

// The list of a system that is off: only what the settings page says about it.
Controller::Read Controller::read_line_(const std::string &household, const std::string &ip) {
  auto reader = this->new_reader_();
  std::string err;
  if (!get_zone_group_state(ip, reader, &err)) {
    this->log_(LogLevel::WARN, "Topology from %s: %s", ip.c_str(), err.c_str());
    return Read::FAILED;
  }
  // Its address can belong to a speaker of the other system now.
  if (this->moved_(household, ip, reader->list, nullptr) || this->is_of_another_(household, reader->list))
    return Read::FAILED;
  const int place = this->place_of_(household);
  this->see_list_(household, reader->list, reader.get());
  this->seen_list_.players = {};  // nobody can play their inputs
  if (this->following_ && !reader->host.empty() && this->topology_.empty())
    this->turn_on_(static_cast<size_t>(place));  // the room is in this one
  return Read::OK;
}

void Controller::drop_state_(const std::string &household) {
  auto topo = this->topology_.find(household);
  if (topo != this->topology_.end()) {
    // Those that are offline are not told that their subscriptions end.
    const std::set<std::string> offline = this->offline_ips_();
    for (const auto &r : topo->second.rooms)
      if (offline.count(r.ip) || this->silent_ips_.count(r.ip))
        this->sync_silent_.insert(r.ip);
    this->topology_.erase(topo);
  }
  if (this->layout_retry_.erase(household) != 0)
    this->short_of_memory_ = !this->layout_retry_.empty();
  for (auto it = this->household_of_uuid_.begin(); it != this->household_of_uuid_.end();)
    it = it->second == household ? this->household_of_uuid_.erase(it) : std::next(it);
  this->favorites_read_ = {};
  this->sync_ = true;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    std::vector<Favorite> left;
    for (const auto &f : this->state_.favorites)
      if (f.household_id != household)
        left.push_back(f);
    if (left.size() != this->state_.favorites.size()) {
      this->state_.favorites = FavoriteList(std::move(left));
      this->note_(Change::FAVORITES, household);
    }
    this->state_.favorites_more = 0;
    this->state_.favorites_gone = false;
    this->rebuild_layout_();
  }
  this->forget_gone_();
}

void Controller::drop_household_(const std::string &household) {
  this->households_.erase(household);
  const int place = this->place_of_(household);
  if (place >= 0) {
    std::lock_guard<std::mutex> g(this->lock_);
    this->systems_[place].here = false;
  }
  auto ip = this->household_ip_.find(household);
  if (ip != this->household_ip_.end()) {
    if (this->silent_ips_.count(ip->second))
      this->sync_silent_.insert(ip->second);
    this->household_ip_.erase(ip);
  }
  const bool known = this->topology_.count(household) != 0;
  if (known) {
    this->drop_state_(household);
    return;
  }
  for (auto it = this->household_of_uuid_.begin(); it != this->household_of_uuid_.end();)
    it = it->second == household ? this->household_of_uuid_.erase(it) : std::next(it);
}

void Controller::forget_gone_() {
  std::set<std::string> rooms;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      rooms.insert(r.uuid);
  auto keep = [](auto &from, const auto &in) {
    for (auto it = from.begin(); it != from.end();)
      it = in.count(it->first) ? std::next(it) : from.erase(it);
  };
  keep(this->last_seen_, rooms);
  keep(this->last_probe_, rooms);
  keep(this->confirm_at_, rooms);
  keep(this->recover_, rooms);
  keep(this->favorites_update_, this->topology_);
  std::lock_guard<std::mutex> g(this->lock_);
  keep(this->alarms_, this->topology_);
}

// A room went offline or came back. The speaker that gives the lists of a
// system must be one that answers.
void Controller::replace_speakers_() {
  if (!this->speaker_offline_)
    return;
  this->speaker_offline_ = false;
  const std::set<std::string> offline = this->offline_ips_();
  std::vector<std::string> lost;
  for (auto &hk : this->household_ip_) {
    if (this->following_ && this->topology_.count(hk.first)) {
      const Room *own = this->topology_[hk.first].room(this->host_);
      if (own != nullptr && !own->ip.empty() && own->ip != hk.second && this->room_online_(own->uuid)) {
        hk.second = own->ip;
        this->households_[hk.first].rooms_due = true;
        this->sync_ = true;
      }
    }
    // One that was only quiet for long can still be there.
    auto topo = this->topology_.find(hk.first);
    if (offline.count(hk.second) && topo != this->topology_.end() &&
        (this->silent_ips_.count(hk.second) ||
         std::any_of(topo->second.rooms.begin(), topo->second.rooms.end(),
                     [&](const Room &r) { return r.ip == hk.second && this->last_seen_[r.uuid] == 0; })))
      lost.push_back(hk.first);
  }
  for (const auto &h : lost)
    this->other_speaker_(h);
}

bool Controller::late_lookup_() {
  if (this->late_lookups_.empty() || now_ms() < this->next_late_lookup_)
    return false;
  this->lookups_.push_back(std::move(this->late_lookups_.front()));
  this->late_lookups_.pop_front();
  this->look_up_part_();
  if (this->silent_lookup_)
    this->next_late_lookup_ = now_ms() + LATE_LOOKUP_MS;
  this->silent_lookup_ = false;
  return true;
}

}  // namespace sonos_core
