// The Sonos systems on the settings page, and in NVS.
#include <algorithm>
#include <cstring>

#include "esphome/components/sonos/sonos_component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "panel_settings.h"

namespace esphome::panel_settings {

static const char *const TAG = "panel_settings";

using ::sonos_core::SonosSystem;
using ::sonos_core::SonosSystems;

static const uint32_t SAVE_AGAIN_MS = 30000;  // after a save that failed

// In a blob of its own: a version without it knows only the default room.
static const uint32_t SYSTEMS_MAGIC = 0x53505931;  // "SPY1"
struct StoredSystem {
  char household[254];
  uint8_t type;
  uint8_t on;
  uint32_t forgotten;
  uint16_t rooms;
  char speakers[::sonos_core::SYSTEM_SPEAKERS][32];
  char names[2][40];
};
struct StoredSystems {
  uint32_t magic;
  StoredSystem systems[2];
};

// Not in the middle of a letter: the page gets the names as they are.
static void copy_name(char *dst, size_t n, const std::string &s) {
  size_t size = std::min(s.size(), n - 1);
  while (size < s.size() && size > 0 && (static_cast<unsigned char>(s[size]) & 0xC0) == 0x80)
    size--;
  memcpy(dst, s.data(), size);
}

template<size_t N> static std::string text_of(const char (&src)[N]) { return std::string(src, strnlen(src, N)); }

void PanelSettings::setup_systems_() {
  if (this->sonos_ == nullptr)
    return;
  this->systems_pref_ = global_preferences->make_preference<StoredSystems>(fnv1_hash("panel_settings_systems"), true);
  auto st = std::make_unique<StoredSystems>();
  if (this->systems_pref_.load(st.get()) && st->magic == SYSTEMS_MAGIC) {
    for (size_t i = 0; i < this->saved_systems_.size(); i++) {
      const StoredSystem &from = st->systems[i];
      SonosSystem &s = this->saved_systems_[i];
      s.household = text_of(from.household);
      s.type = from.type;
      s.on = from.on != 0;
      s.forgotten = from.forgotten;
      s.rooms = from.rooms;
      for (const auto &u : from.speakers)
        if (u[0] != 0)
          s.speakers.push_back(text_of(u));
      for (const auto &n : from.names)
        if (n[0] != 0)
          s.names.push_back(text_of(n));
    }
    this->sonos_->controller().set_systems(this->saved_systems_);
  }
  this->sonos_->add_on_change_callback(::sonos_core::Change::SYSTEMS,
                                       [this](const std::string &, const std::string &) { this->save_systems_(); });
  this->sonos_->add_on_change_callback(::sonos_core::Change::TOPOLOGY,
                                       [this](const std::string &, const std::string &) { this->see_default_room_(); });
  this->save_systems_();  // if the controller was first
}

void PanelSettings::save_systems_() {
  auto &ctl = this->sonos_->controller();
  if (!ctl.systems_settled())
    return;
  SonosSystems now = ctl.systems();
  if (!now[0].must_save(this->saved_systems_[0]) && !now[1].must_save(this->saved_systems_[1]))
    return;
  auto st = std::make_unique<StoredSystems>();
  st->magic = SYSTEMS_MAGIC;
  for (size_t i = 0; i < now.size(); i++) {
    const SonosSystem &s = now[i];
    StoredSystem &to = st->systems[i];
    memcpy(to.household, s.household.data(), std::min(s.household.size(), sizeof(to.household) - 1));
    to.type = s.type;
    to.on = s.on;
    to.forgotten = s.forgotten;
    to.rooms = s.rooms;
    for (size_t n = 0; n < s.speakers.size() && n < ::sonos_core::SYSTEM_SPEAKERS; n++)
      if (s.speakers[n].size() < sizeof(to.speakers[n]))
        memcpy(to.speakers[n], s.speakers[n].data(), s.speakers[n].size());
    for (size_t n = 0; n < s.names.size() && n < 2; n++)
      copy_name(to.names[n], sizeof(to.names[n]), s.names[n]);
  }
  if (!this->systems_pref_.save(st.get()) || !global_preferences->sync()) {
    // sync() also fails when it cannot write a setting of another component.
    auto there = std::make_unique<StoredSystems>();
    if (!this->systems_pref_.load(there.get()) || memcmp(there.get(), st.get(), sizeof(StoredSystems)) != 0) {
      ESP_LOGW(TAG, "Could not save the Sonos systems; trying again in %u s", (unsigned) (SAVE_AGAIN_MS / 1000));
      this->set_timeout("systems", SAVE_AGAIN_MS, [this]() { this->save_systems_(); });
      return;
    }
  }
  this->saved_systems_ = std::move(now);
}

// The system of the default room, also later when the room has no power and is
// in no list.
void PanelSettings::see_default_room_() {
  this->sonos_->controller().read([this](const ::sonos_core::State &s) {
    const auto *room = s.room(this->default_room_);
    if (room != nullptr)
      this->default_room_system_ = {room->uuid, room->household_id};
  });
}

// "system:0" = 1 or 0, "forget:0", "use_again:0". The number is the place.
bool PanelSettings::apply_system_(const std::string &key, const std::string &value) {
  const size_t colon = key.find(':');
  const std::string what = key.substr(0, colon);
  if (what != "system" && what != "forget" && what != "use_again")
    return false;
  if (this->sonos_ == nullptr || colon + 2 != key.size() || (key[colon + 1] != '0' && key[colon + 1] != '1'))
    return true;
  auto &ctl = this->sonos_->controller();
  const size_t place = key[colon + 1] - '0';
  const SonosSystems before = ctl.systems();
  this->see_default_room_();
  if (what == "system")
    ctl.set_system_on(place, value == "1");
  else if (what == "forget")
    ctl.forget_system(place);
  else
    ctl.use_system_again(place);
  // The default room cannot be in a system that is off or forgotten. One whose
  // system is not known stays: it can be in the other one.
  const auto &seen = this->default_room_system_;
  const SonosSystems now = ctl.systems();
  bool lost = false;
  for (size_t i = 0; i < now.size(); i++) {
    if (before[i].household.empty() || !before[i].on || (now[i].household == before[i].household && now[i].on))
      continue;
    lost |= this->dial_;  // its room is in the one that was on
    const auto &speakers = before[i].speakers;
    lost |= seen.first == this->default_room_ ? seen.second == before[i].household
                                              : std::count(speakers.begin(), speakers.end(), this->default_room_) != 0;
  }
  if (lost)
    this->set_default_room("");
  return true;
}

static std::string type_name(const SonosSystem &s) { return s.type == 1 ? "S1" : "S2"; }

std::map<std::string, std::string> PanelSettings::system_types_() {
  const SonosSystems all = this->sonos_->controller().systems();
  std::map<std::string, std::string> out;
  if (!all[0].household.empty() && !all[1].household.empty())
    for (const auto &s : all)
      out[s.household] = type_name(s);
  return out;
}

// "S2: Kitchen, Living Room and 6 more"
static std::string line_of(const SonosSystem &s) {
  std::string out = type_name(s);
  if (s.names.empty() && s.rooms > 0)
    return out + ": " + std::to_string(s.rooms) + (s.rooms == 1 ? " room" : " rooms");
  for (size_t i = 0; i < s.names.size(); i++)
    out += (i == 0 ? ": " : ", ") + s.names[i];
  const int more = s.rooms - static_cast<int>(s.names.size());
  if (more > 0)
    out += " and " + std::to_string(more) + " more";
  return out;
}

// With one system on the Panel there is nothing to choose, and nothing new on
// the page.
std::string PanelSettings::systems_json_() {
  if (this->sonos_ == nullptr)
    return "";
  auto &ctl = this->sonos_->controller();
  const SonosSystems all = ctl.systems();
  int known = 0, on = 0;
  bool say = false;
  for (const auto &s : all) {
    known += !s.household.empty();
    on += !s.household.empty() && s.on;
    say |= s.other_seen || s.forgotten != 0;
  }
  if (known == 0 && !say)
    return "";
  if (known < 2 && !say && !this->dial_)
    return "";
  std::string j = "[";
  for (size_t i = 0; i < all.size(); i++) {
    const SonosSystem &s = all[i];
    if (s.household.empty() && s.forgotten == 0)
      continue;
    std::string note;
    if (s.household.empty())
      note = "You removed a Sonos system here. This device does not use it.";
    else if (!s.here && s.other_seen)
      note = "It does not answer. Another " + type_name(s) + " system is on this network. To use that one, forget this one.";
    else if (!s.here)
      note = "It does not answer.";
    else if (s.other_seen)
      note = "Another " + type_name(s) + " system is on this network. To use that one, forget this one.";
    if (s.too_many) {
      if (!note.empty())
        note += ' ';
      note += "Together they have " + std::to_string(all[0].rooms + all[1].rooms) + " rooms. This " +
              (this->dial_ ? "Dial" : "panel") + " can show " + std::to_string(ctl.max_rooms()) + ".";
    }
    j += j.size() > 1 ? ",{" : "{";
    j += "\"place\":" + std::to_string(i) + ",\"name\":";
    json_str(j, s.household.empty() ? "Removed" : line_of(s));
    j += ",\"note\":";
    json_str(j, note);
    j += std::string(",\"used\":") + (s.household.empty() ? "false" : "true");
    j += std::string(",\"on\":") + (!s.household.empty() && s.on ? "true" : "false");
    // The last one that is on stays on, and one that is too much stays off.
    const bool can = !s.household.empty() && known == 2 && (s.on ? on > 1 || this->dial_ : !s.too_many);
    j += std::string(",\"can\":") + (can ? "true}" : "false}");
  }
  return j + "]";
}

}  // namespace esphome::panel_settings
