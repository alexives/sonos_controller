#include "panel_settings.h"

#include <cstring>

#include "esphome/components/sonos/sonos_component.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::panel_settings {

static const char *const TAG = "panel_settings";
static const uint32_t MAGIC = 0x53504E31;  // "SPN1"
static const size_t MAX_HIDDEN_ROOMS = 24;
static const size_t MAX_HIDDEN_FAVORITES = 64;

// What NVS holds. Fixed size: ESPHome preferences store one blob per key.
struct Stored {
  uint32_t magic;
  char password[16];
  char token[24];
  char default_room[32];
  uint32_t return_timeout_s;
  uint32_t dim_after_s;
  char time_zone[48];
  uint8_t auto_update;
  uint8_t update_hour;
  uint8_t hidden_room_count;
  uint8_t hidden_favorite_count;
  char hidden_rooms[MAX_HIDDEN_ROOMS][32];
  uint32_t hidden_favorites[MAX_HIDDEN_FAVORITES];
};

static void copy_to(char *dst, size_t n, const std::string &s) {
  memset(dst, 0, n);
  strncpy(dst, s.c_str(), n - 1);
}

static std::string copy_from(const char *src, size_t n) { return std::string(src, strnlen(src, n)); }

std::string random_text(size_t n) {
  // No look-alikes (0/o, 1/l/i): people type the password from a label.
  static const char ALPHABET[] = "abcdefghjkmnpqrstuvwxyz23456789";
  std::string out;
  for (size_t i = 0; i < n; i++)
    out += ALPHABET[random_uint32() % (sizeof(ALPHABET) - 1)];
  return out;
}

void PanelSettings::setup() {
  this->pref_ = global_preferences->make_preference<Stored>(fnv1_hash("panel_settings"), true);
  Stored st{};
  if (this->pref_.load(&st) && st.magic == MAGIC) {
    this->password_ = copy_from(st.password, sizeof(st.password));
    this->token_ = copy_from(st.token, sizeof(st.token));
    this->default_room_ = copy_from(st.default_room, sizeof(st.default_room));
    this->return_timeout_s_ = st.return_timeout_s;
    this->dim_after_s_ = st.dim_after_s;
    this->time_zone_ = copy_from(st.time_zone, sizeof(st.time_zone));
    this->auto_update_ = st.auto_update != 0;
    this->update_hour_ = st.update_hour;
    for (size_t i = 0; i < st.hidden_room_count && i < MAX_HIDDEN_ROOMS; i++)
      this->hidden_rooms_.insert(copy_from(st.hidden_rooms[i], sizeof(st.hidden_rooms[i])));
    for (size_t i = 0; i < st.hidden_favorite_count && i < MAX_HIDDEN_FAVORITES; i++)
      this->hidden_favorites_.insert(st.hidden_favorites[i]);
  }
  if (this->password_.size() < 8) {
    // First boot (or erased NVS): a new password and token.
    this->password_ = random_text(12);
    this->token_ = random_text(20);
    ESP_LOGI(TAG, "First boot: new password made");
    this->save_();
  }
  if (this->token_.empty()) {
    this->token_ = random_text(20);
    this->save_();
  }
  this->push_to_sonos_();
}

void PanelSettings::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Panel settings:\n"
                "  Default room: %s\n"
                "  Return timeout: %" PRIu32 " s\n"
                "  Hidden rooms: %u, hidden favorites: %u",
                this->default_room_.empty() ? "(none)" : this->default_room_.c_str(), this->return_timeout_s_,
                (unsigned) this->hidden_rooms_.size(), (unsigned) this->hidden_favorites_.size());
}

std::string PanelSettings::password_grouped() const {
  std::string out;
  for (size_t i = 0; i < this->password_.size(); i++) {
    if (i > 0 && i % 4 == 0)
      out += ' ';
    out += this->password_[i];
  }
  return out;
}

bool PanelSettings::set_password(const std::string &current, const std::string &next, std::string &error) {
  if (!this->check_password(current)) {
    error = "The current password is wrong.";
    return false;
  }
  if (next.size() < 8 || next.size() > 15) {
    error = "Use 8 to 15 characters.";
    return false;
  }
  this->password_ = next;
  this->token_ = random_text(20);  // old QR codes stop working
  this->save_();
  return true;
}

void PanelSettings::set_default_room(const std::string &uuid) {
  if (uuid == this->default_room_)
    return;
  this->default_room_ = uuid;
  this->save_();
}

void PanelSettings::set_return_timeout_s(uint32_t s) {
  s = std::max<uint32_t>(10, std::min<uint32_t>(s, 3600));
  if (s == this->return_timeout_s_)
    return;
  this->return_timeout_s_ = s;
  this->save_();
}

void PanelSettings::set_dim_after_s(uint32_t s) {
  if (s == this->dim_after_s_)
    return;
  this->dim_after_s_ = s;
  this->save_();
}

void PanelSettings::set_time_zone(const std::string &tz) {
  if (tz == this->time_zone_ || tz.size() >= 48)
    return;
  this->time_zone_ = tz;
  this->save_();
}

void PanelSettings::set_auto_update(bool on, uint8_t hour) {
  hour = hour % 24;
  if (on == this->auto_update_ && hour == this->update_hour_)
    return;
  this->auto_update_ = on;
  this->update_hour_ = hour;
  this->save_();
}

void PanelSettings::set_room_hidden(const std::string &uuid, bool hidden) {
  if (hidden ? this->hidden_rooms_.count(uuid) : !this->hidden_rooms_.count(uuid))
    return;
  if (hidden) {
    if (this->hidden_rooms_.size() >= MAX_HIDDEN_ROOMS)
      return;
    this->hidden_rooms_.insert(uuid);
  } else {
    this->hidden_rooms_.erase(uuid);
  }
  this->save_();
}

uint32_t PanelSettings::uri_hash_(const std::string &uri) { return fnv1_hash(uri); }

bool PanelSettings::favorite_hidden(const std::string &uri) const {
  return this->hidden_favorites_.count(uri_hash_(uri)) != 0;
}

void PanelSettings::set_favorite_hidden(const std::string &uri, bool hidden) {
  uint32_t h = uri_hash_(uri);
  if (hidden ? this->hidden_favorites_.count(h) : !this->hidden_favorites_.count(h))
    return;
  if (hidden) {
    if (this->hidden_favorites_.size() >= MAX_HIDDEN_FAVORITES)
      return;
    this->hidden_favorites_.insert(h);
  } else {
    this->hidden_favorites_.erase(h);
  }
  this->save_();
}

void PanelSettings::save_() {
  Stored st{};
  st.magic = MAGIC;
  copy_to(st.password, sizeof(st.password), this->password_);
  copy_to(st.token, sizeof(st.token), this->token_);
  copy_to(st.default_room, sizeof(st.default_room), this->default_room_);
  st.return_timeout_s = this->return_timeout_s_;
  st.dim_after_s = this->dim_after_s_;
  copy_to(st.time_zone, sizeof(st.time_zone), this->time_zone_);
  st.auto_update = this->auto_update_;
  st.update_hour = this->update_hour_;
  size_t i = 0;
  for (const auto &u : this->hidden_rooms_)
    if (i < MAX_HIDDEN_ROOMS)
      copy_to(st.hidden_rooms[i++], sizeof(st.hidden_rooms[0]), u);
  st.hidden_room_count = i;
  i = 0;
  for (uint32_t h : this->hidden_favorites_)
    if (i < MAX_HIDDEN_FAVORITES)
      st.hidden_favorites[i++] = h;
  st.hidden_favorite_count = i;
  if (!this->pref_.save(&st) || !global_preferences->sync())
    ESP_LOGW(TAG, "Could not save the settings");
  this->push_to_sonos_();
  for (auto &cb : this->callbacks_)
    cb();
}

void PanelSettings::push_to_sonos_() {
  if (this->sonos_ == nullptr)
    return;
  auto &ctl = this->sonos_->controller();
  ctl.set_default_room(this->default_room_);
  // The controller keeps its own set; make it match.
  auto state = ctl.snapshot();
  for (const auto &r : state.rooms)
    if (r.hidden != this->room_hidden(r.uuid))
      ctl.set_room_hidden(r.uuid, this->room_hidden(r.uuid));
  for (const auto &u : this->hidden_rooms_)
    ctl.set_room_hidden(u, true);
}

}  // namespace esphome::panel_settings
