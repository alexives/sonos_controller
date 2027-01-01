// The part of the Controller that follows one room, for a device with little RAM.
#include <algorithm>

#include "clock.h"
#include "controller.h"
#include "memory.h"

namespace sonos_core {

namespace {

constexpr int CHOICES_MS = 20000;        // the choice is kept so long after room_choices()
constexpr int CHOICES_AGAIN_MS = 60000;  // and read again, while the settings page is open
constexpr int NOT_FOUND_MS = 30000;
constexpr int SPARES = 3;
constexpr int FAVORITES_MS = 3600000;  // read in full after this time, also with no change
constexpr int FAVORITES_AGAIN_MS = 5000;
constexpr int COMMANDS_WAIT_MS = 5000;  // after a change of room

}  // namespace

// ---- Any thread ----

void Controller::follow_room(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  if (this->following_ && this->follow_next_ == uuid)
    return;
  this->following_ = true;
  this->follow_next_ = uuid;
  this->state_.followed = uuid;
  this->state_.shown_as.clear();
  this->state_.room_not_found = false;
  this->follow_changed_ = true;
  this->note_(Change::TOPOLOGY, "");
}

RoomChoices Controller::room_choices() {
  this->choices_until_ = now_ms() + CHOICES_MS;
  std::lock_guard<std::mutex> g(this->lock_);
  return this->choices_;
}

// ---- Worker thread ----

void Controller::apply_follow_() {
  if (!this->follow_changed_.exchange(false))
    return;
  this->gena_.set_room_list_filter([this] {
    this->event_reader_ = this->new_reader_();
    return RoomListReader::filter(this->event_reader_);
  });
  {
    std::lock_guard<std::mutex> g(this->lock_);
    this->room_ = this->follow_next_;
  }
  this->missing_since_ = 0;
  this->commands_wait_ = now_ms() + COMMANDS_WAIT_MS;
  this->room_absent_ = false;
  this->host_.clear();
  this->spares_.clear();
  std::vector<std::string> known;
  for (const auto &hk : this->topology_)
    known.push_back(hk.first);
  for (const auto &h : known)
    this->drop_state_(h);
  bool marked = false;
  for (const auto &s : this->systems_) {
    if (s.household.empty() || !this->household_ip_.count(s.household))
      continue;
    this->mark_household_(s.household, this->households_[s.household]);
    marked |= s.on;
  }
  if (!marked)
    this->read_soon_ = 0;
}

// The screen shows a room of the same group at once, and the user can turn the
// ring before the new list is there. No command waits long: one that comes much
// later is a surprise.
bool Controller::wait_for_room_() const {
  if (!this->following_ || this->room_.empty() || now_ms() >= this->commands_wait_)
    return false;
  for (const auto &hk : this->topology_)
    if (hk.second.room(this->host_) != nullptr)
      return false;
  return true;
}

bool Controller::room_online_(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  const RoomState *r = this->state_.room(uuid);
  return r == nullptr || r->online;
}

bool Controller::room_here_() const {
  if (this->room_.empty())
    return false;
  for (const auto &hk : this->topology_) {
    const Room *r = hk.second.room(this->host_);
    const RoomState *state = this->state_.room(this->host_);
    if (r != nullptr && state != nullptr && state->online && this->household_ip_.count(hk.first))
      return true;
  }
  return false;
}

std::shared_ptr<RoomListReader> Controller::new_reader_(bool with_room) {
  this->seen_list_ = ListSeen{};
  RoomListReader::Options o;
  o.room = with_room && this->following_ ? this->room_ : "";
  o.few = this->given_up_ >= GiveUp::GROUP_ROOMS;
  o.hidden = [this](const std::string &uuid) {
    std::lock_guard<std::mutex> g(this->lock_);
    return this->hidden_.count(uuid) != 0;
  };
  o.each = [this](const Room &r, bool visible) {
    ListSeen &seen = this->seen_list_;
    this->list_input_player_(r, visible);
    // The list says its household, so nobody has to ask it.
    for (auto it = this->lookups_.begin(); it != this->lookups_.end(); ++it)
      if (it->uuid == r.uuid) {
        this->lookups_.erase(it);
        break;
      }
    if (!visible) {
      seen.room_hidden |= r.uuid == this->room_;
      return;
    }
    seen.rooms++;
    auto said = this->looked_up_.find(r.uuid);
    seen.proven |= said != this->looked_up_.end() && said->second.ip == r.ip;
    if (seen.speakers.size() < SYSTEM_SPEAKERS)
      seen.speakers.push_back(r.uuid);
    for (const auto &s : this->systems_)
      if (std::count(s.speakers.begin(), s.speakers.end(), r.uuid))
        seen.saved.insert(r.uuid);
    if (seen.spares.size() < static_cast<size_t>(SPARES) && !r.ip.empty() && r.uuid != this->room_)
      seen.spares.push_back(r.ip);
    // The first two by name.
    seen.names.push_back(strip_emoji(r.name));
    std::sort(seen.names.begin(), seen.names.end());
    if (seen.names.size() > 2)
      seen.names.pop_back();
    if (this->choices_wanted_)
      this->add_choice_(r);
  };
  return std::make_shared<RoomListReader>(std::move(o));
}

// Only what fits. The chosen room always has its place.
void Controller::add_choice_(const Room &r) {
  ListSeen &seen = this->seen_list_;
  auto &all = seen.choices;
  const size_t block = all.size() < all.capacity() ? 0 : std::max<size_t>(8, 2 * all.size()) * sizeof(RoomChoice);
  if (r.uuid != this->room_ && !memory_free(block + 256, block + 1024)) {
    seen.more++;
    return;
  }
  if (block != 0)
    all.reserve(block / sizeof(RoomChoice));
  all.push_back({r.uuid, strip_emoji(r.name)});
}

void Controller::take_choices_() {
  auto &rooms = this->seen_list_.choices;
  std::sort(rooms.begin(), rooms.end(), [](const RoomChoice &a, const RoomChoice &b) {
    return a.label != b.label ? a.label < b.label : a.uuid < b.uuid;
  });
  std::lock_guard<std::mutex> g(this->lock_);
  if (!this->system_ops_.empty())
    return;  // another system is on in a moment
  this->choices_.rooms = std::move(rooms);
  this->choices_.more = this->seen_list_.more;
  this->choices_.known = true;
  this->note_(Change::SYSTEMS, "");
}

// The group of the followed room is in `list`, or nothing. Whether it goes
// into the state.
bool Controller::follow_list_(const std::string &household, const std::string &ip, const Topology &list,
                              const RoomListReader &reader) {
  if (this->choices_wanted_ && this->is_on_(household))
    this->take_choices_();
  if (this->room_.empty())
    return false;
  auto topo = this->topology_.find(household);
  if (reader.host.empty()) {
    // A speaker without power leaves the list too, so the room stays as it is.
    if (topo == this->topology_.end()) {
      this->room_absent_ |= this->is_on_(household);
      return false;
    }
    if (this->seen_list_.room_hidden) {
      this->drop_state_(household);
      this->room_absent_ = true;
      return false;
    }
    const Room *own = topo->second.room(this->host_);
    if (own != nullptr && own->ip == ip)
      this->lost_address_(household, own->uuid);
    return false;
  }
  if (!this->is_on_(household))
    return false;
  this->room_absent_ = false;
  this->spares_ = this->seen_list_.spares;
  const Room *host = list.room(reader.host);
  this->host_ = reader.host;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    if (this->follow_next_ == this->room_) {
      this->state_.shown_as = reader.host;
      this->state_.room_not_found = false;
    }
  }
  // The room's own speaker gives the lists, so that no other one gets a request.
  std::string &speaker = this->household_ip_[household];
  if (host != nullptr && !host->ip.empty() && host->ip != speaker && this->room_online_(host->uuid) &&
      !this->silent_ips_.count(host->ip)) {
    speaker = host->ip;
    this->sync_ = true;
  }
  return true;
}

// Another speaker answers at the address of the room.
void Controller::lost_address_(const std::string &household, const std::string &uuid) {
  this->set_offline_(uuid, "is not at its address any more");
  std::string old;
  for (auto &r : this->topology_[household].rooms)
    if (r.uuid == uuid)
      old.swap(r.ip);
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (auto &r : this->state_.rooms)
      if (r.uuid == uuid)
        r.ip.clear();
  }
  this->sync_ = true;
  if (this->household_ip_[household] == old && !this->other_speaker_(household)) {
    this->household_ip_.erase(household);
    this->households_.erase(household);
  }
  this->read_soon_ = 0;
}

void Controller::tend_lists_() {
  const int64_t now = now_ms();
  const bool page = now < this->choices_until_;
  const bool opened = page && !this->page_open_;
  this->page_open_ = page;
  const bool wanted = page || this->room_.empty();
  if (this->choices_wanted_ && !wanted) {
    std::lock_guard<std::mutex> g(this->lock_);
    this->choices_ = RoomChoices{};
  }
  const bool again = page && now - this->last_choices_ >= CHOICES_AGAIN_MS;
  if (wanted && (!this->choices_wanted_ || opened || again)) {
    this->last_choices_ = now;
    for (const auto &s : this->systems_) {
      auto h = this->households_.find(s.household);
      if (h != this->households_.end())
        h->second.rooms_due = true;
    }
    // When the page opens, for any. Later only for one that was there.
    const bool lost = std::any_of(this->systems_.begin(), this->systems_.end(), [this](const SonosSystem &s) {
      return !s.household.empty() && !this->household_ip_.count(s.household);
    });
    if ((opened ? !this->all_places_here_() : again && lost) && !this->reading_ && this->last_read_ != 0) {
      this->look_only_ = true;
      this->read_soon_ = 0;
    }
  }
  this->choices_wanted_ = wanted;
}

void Controller::check_missing_() {
  bool missing = !this->room_.empty() && this->topology_.empty();
  if (missing && !this->room_absent_) {
    // Its system is not there, but another one of the same type is.
    missing = false;
    for (const auto &s : this->systems_)
      missing |= !s.household.empty() && s.on && s.other_seen && !this->household_ip_.count(s.household);
  }
  const int64_t now = now_ms();
  if (!missing)
    this->missing_since_ = 0;
  else if (this->missing_since_ == 0)
    this->missing_since_ = now;
  const bool say = missing && now - this->missing_since_ >= NOT_FOUND_MS;
  std::lock_guard<std::mutex> g(this->lock_);
  if (say == this->state_.room_not_found || this->follow_next_ != this->room_)
    return;
  this->state_.room_not_found = say;
  this->note_(Change::TOPOLOGY, "");
}

// Only if they changed, and no second list beside the old one when that does
// not fit. What does not fit is counted.
Controller::Read Controller::read_followed_favorites_(const std::string &household, const std::string &ip) {
  auto &last = this->favorites_read_;
  const int64_t now = now_ms();
  std::vector<Favorite> found;
  std::string err, id;
  int total = -1, more = 0, seen = 0;
  bool same = false, dropped = false;
  auto fits = [&] {
    const size_t block =
        found.size() < found.capacity() ? 0 : std::max<size_t>(8, found.size() + found.size() / 2) * sizeof(Favorite);
    // One is about 1 KB with its texts.
    const size_t spare = this->given_up_ >= GiveUp::FAVORITES ? RamLimits::FREE : 0;
    if (!memory_free(block, block + 2048 + spare))
      return false;
    if (block != 0)
      found.reserve(block / sizeof(Favorite));
    return true;
  };
  const bool ok = browse_favorites(
      ip,
      [&](int index, DidlItem &&item) {
        if (index == 0) {  // also when the read starts over
          found.clear();
          more = 0;
        }
        seen = index + 1;
        if (!favorite_is_playable(item))
          return;
        if (more == 0 && !fits() && !dropped) {
          dropped = true;
          std::lock_guard<std::mutex> g(this->lock_);
          this->state_.favorites_gone |= !this->state_.favorites.empty();
          this->state_.favorites = FavoriteList{};
          this->note_(Change::FAVORITES, household);
        }
        if (more != 0 || !fits()) {
          more++;
          return;
        }
        found.push_back(make_favorite(std::move(item), household));
      },
      &err, nullptr, nullptr, [&](int all, const std::string &update_id) {
        total = all;
        id = update_id;
        same = !last.changed && !id.empty() && id == last.id && total == last.total && ip == last.ip &&
               now - last.at < FAVORITES_MS;
        return !same;
      });
  if (ok && same)
    return Read::OK;
  // A read that took too long has the first ones: better than none, and no
  // reason to lose a whole list. The next read waits as long as after a full one.
  const bool part = !ok && err == FAVORITES_TOO_LONG && (dropped || last.part || this->state_.favorites.empty());
  if (!ok && !part) {
    this->log_(LogLevel::WARN, "Favorites from %s: %s", ip.c_str(), err.c_str());
    last.changed = true;
    const bool no_ram = err.find(HTTP_NO_MEMORY) != std::string::npos;
    if (no_ram)
      this->give_up_("the favorites");
    if (no_ram || dropped)
      this->favorites_again_ = now_ms() + FAVORITES_AGAIN_MS;
    return no_ram ? Read::NO_RAM : Read::FAILED;
  }
  last.ip = ip;
  last.id = id;
  last.total = total;
  last.at = now;
  last.changed = false;
  last.part = part;
  const int unread = part ? std::max(0, std::min(total, 1000) - seen) : 0;
  if (part)
    this->log_(LogLevel::WARN, "Reading the favorites takes too long: %d are left out", unread);
  if (more != 0)
    this->log_(LogLevel::WARN, "Not enough RAM for %d of the favorites", more);
  {
    std::lock_guard<std::mutex> g(this->lock_);
    this->state_.favorites_more = more + unread;
    this->state_.favorites_gone = false;
    this->take_favorites_(household, std::move(found));
  }
  // Before some of them are left out for longer, the pictures go. A picture
  // that loads gives its RAM back by itself.
  if (more != 0 && this->given_up_ < GiveUp::FAVORITES &&
      (this->picture_loads_ || (this->give_up_("all favorites") && this->given_up_ < GiveUp::FAVORITES)))
    this->favorites_again_ = now_ms() + FAVORITES_AGAIN_MS;
  return Read::OK;
}

// ---- RAM ----

bool Controller::wait_for_ram_() {
  if (memory_free(RamLimits::BLOCK, RamLimits::FREE)) {
    this->picture_since_ = 0;
    return false;
  }
  const int64_t now = now_ms();
  if (this->picture_loads_) {
    if (this->picture_since_ == 0)
      this->picture_since_ = now;
    if (now - this->picture_since_ < RamLimits::PICTURE_MS) {
      this->ram_wait_ = now + RamLimits::RETRY_MS;
      return true;
    }
  }
  if (!this->give_up_("a full read"))
    return false;
  this->ram_wait_ = now + RamLimits::RETRY_MS;
  return true;
}

bool Controller::give_up_(const char *why) {
  static const char *const WHAT[] = {"nothing",           "the album art",          "the pictures of the favorites",
                                     "a part of the favorites", "the rooms of the other system",
                                     "a part of the rooms for the choice", "the other rooms of the group"};
  if (!this->following_ || this->given_up_ == GiveUp::GROUP_ROOMS)
    return false;
  const int64_t now = now_ms();
  if (this->came_back_ != 0) {  // did it last?
    this->back_wait_ = now - this->came_back_ < this->back_wait_
                           ? std::min<int64_t>(2 * this->back_wait_, RamLimits::BACK_MAX_MS)
                           : RamLimits::BACK_MS;
    this->came_back_ = 0;
  }
  bool freed = false;
  while (!freed && this->given_up_ != GiveUp::GROUP_ROOMS) {
    this->given_up_ = static_cast<GiveUp>(static_cast<int>(this->given_up_.load()) + 1);
    switch (this->given_up_) {
      case GiveUp::FAVORITES: {
        std::lock_guard<std::mutex> g(this->lock_);
        freed = !this->state_.favorites.empty();
        this->state_.favorites_gone |= freed;
        const bool inputs = this->give_up_inputs_();
        this->state_.favorites = FavoriteList{};
        this->favorites_read_ = {};
        this->state_.favorites_more = 0;
        for (auto &h : this->households_)
          h.second.favorites_due |= freed && this->is_on_(h.first) && !this->room_.empty();
        freed |= inputs;
        this->note_(Change::FAVORITES, "");
        break;
      }
      case GiveUp::OTHER_SYSTEM: {
        std::lock_guard<std::mutex> g(this->lock_);
        for (auto &s : this->systems_) {
          if (s.on || s.names.empty())
            continue;
          std::vector<std::string>().swap(s.names);
          freed = true;
        }
        break;
      }
      case GiveUp::ROOM_CHOICE: {
        std::lock_guard<std::mutex> g(this->lock_);
        freed = !this->choices_.rooms.empty();
        // With no room chosen it is all that the device does: it is read again with what fits.
        this->choices_ = RoomChoices{};
        for (auto &h : this->households_)
          h.second.rooms_due |= freed && this->is_on_(h.first);
        break;
      }
      case GiveUp::GROUP_ROOMS:
        for (auto &h : this->households_)
          h.second.rooms_due |= this->is_on_(h.first);
        freed = true;
        break;
      default:  // the pictures: the screen gives them up
        freed = true;
    }
  }
  this->back_at_ = now + this->back_wait_;
  this->log_(LogLevel::WARN, "Not enough RAM for %s: gave up %s", why, WHAT[static_cast<int>(this->given_up_.load())]);
  return true;
}

void Controller::take_back_() {
  const int64_t now = now_ms();
  if (this->given_up_ == GiveUp::NOTHING || now < this->back_at_ || this->picture_loads_)
    return;
  // What each step needs, by GiveUp. Those above are needed too.
  static const struct {
    size_t block, total;
  } NEEDS[] = {{0, 0}, {18432, 48 * 1024}, {0, 4 * 1024}, {8192, 20 * 1024}, {0, 512}, {2048, 4 * 1024}, {8192, 22 * 1024}};
  const GiveUp before = this->given_up_;
  size_t total = RamLimits::FREE;
  while (this->given_up_ != GiveUp::NOTHING) {
    const auto &need = NEEDS[static_cast<int>(this->given_up_.load())];
    total += need.total;
    if (!memory_free(std::max(need.block, RamLimits::BLOCK), total))
      break;
    this->given_up_ = static_cast<GiveUp>(static_cast<int>(this->given_up_.load()) - 1);
  }
  this->back_at_ = now + this->back_wait_;
  if (this->given_up_ == before)
    return;
  this->came_back_ = now;
  this->log_(LogLevel::INFO, "Enough RAM again: %d of 6 steps are given up", static_cast<int>(this->given_up_.load()));
  for (auto &h : this->households_) {
    if (!this->is_on_(h.first))
      continue;
    h.second.rooms_due |= before >= GiveUp::ROOM_CHOICE;
    h.second.favorites_due |= before >= GiveUp::FAVORITES && this->given_up_ < GiveUp::FAVORITES && !this->room_.empty();
  }
  this->favorites_read_.changed = true;
  if (this->given_up_ < GiveUp::FAVORITES)
    this->ask_inputs_again_(true);
  std::lock_guard<std::mutex> g(this->lock_);
  this->note_(Change::TOPOLOGY, "");  // the screen reads given_up()
}

}  // namespace sonos_core
