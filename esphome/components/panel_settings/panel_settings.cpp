#include "panel_settings.h"

#include <algorithm>
#include <cstring>

#include "esphome/components/sonos/memory.h"
#include "esphome/components/sonos/sonos_component.h"
#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif
#ifdef USE_LOGGER
#include "esphome/components/logger/logger.h"
#endif
#ifdef USE_TIME_TIMEZONE
#include "esphome/components/time/posix_tz.h"
#endif

#include "web_page.h"

namespace esphome::panel_settings {

static const char *const TAG = "panel_settings";
static const uint32_t MAGIC = 0x53504E31;  // "SPN1"
static const size_t MAX_HIDDEN_ROOMS = 24;
static const size_t MAX_HIDDEN_FAVORITES = 64;
static const size_t LOG_LINES = 80, BOOT_LINES = 150, LINE_LENGTH = 240;
// The same on the Dial: 8 KB in place of 40 KB.
static const size_t DIAL_LOG_LINES = 25, DIAL_BOOT_LINES = 30, DIAL_LINE_LENGTH = 130;
static const char *const COOKIE = "sonos_panel";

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

// The screensaver settings, in their own blob so that the main one keeps its
// size (a new size would not load and the panel would make a new password).
static const uint32_t ALBUM_MAGIC = 0x53504131;  // "SPA1"
struct StoredAlbum {
  uint32_t magic;
  char link[200];
  uint32_t photos_after_s;
};

// The screen orientation, in its own blob for the same reason.
static const uint32_t DISPLAY_MAGIC = 0x53504431;  // "SPD1"
struct StoredDisplay {
  uint32_t magic;
  uint8_t upside_down;
};

// The Dial's own settings.
static const uint32_t DIAL_MAGIC_1 = 0x53504F31;  // "SPO1": no max_volume yet
static const uint32_t DIAL_MAGIC = 0x53504F32;    // "SPO2"
struct StoredDial {
  uint32_t magic;
  uint8_t ring_group;
  uint8_t max_volume;  // took a padding byte: the size is the one of SPO1
};

// The order of the favorites, in its own blob too: 1.3 KB.
static const uint32_t ORDER_MAGIC = 0x53504631;  // "SPF1"
struct StoredOrder {
  uint32_t magic;
  uint32_t count;
  uint32_t keys[::sonos_core::FavoriteOrder::MAX];
  uint8_t missed[::sonos_core::FavoriteOrder::MAX];
};
// In a request each key is 8 hex digits, with nothing between them. The word
// takes the order away.
static const size_t MAX_ORDER_BODY = 8 * ::sonos_core::FavoriteOrder::MAX;
static const char *const ORDER_OF_SONOS = "sonos";

// ---------------------------------------------------------------- time zones

const char *const ZONES[] = {
    "America/New_York", "America/Chicago", "America/Denver", "America/Phoenix", "America/Los_Angeles",
    "America/Anchorage", "Pacific/Honolulu", "Europe/London", "Europe/Berlin", "UTC",
};
const size_t ZONE_COUNT = sizeof(ZONES) / sizeof(ZONES[0]);

#ifdef USE_TIME_TIMEZONE
using time::DSTRule;
using time::DSTRuleType;
using time::ParsedTimezone;
static DSTRule mwd(uint8_t month, uint8_t week, int32_t at) {
  return DSTRule{at, 0, DSTRuleType::MONTH_WEEK_DAY, month, week, 0};
}
static const DSTRule NO_DST{0, 0, DSTRuleType::NONE, 0, 0, 0};
// POSIX offsets are positive west of UTC.
static ParsedTimezone us(int hours) {
  return ParsedTimezone{hours * 3600, (hours - 1) * 3600, mwd(3, 2, 7200), mwd(11, 1, 7200)};
}
static ParsedTimezone fixed(int hours) { return ParsedTimezone{hours * 3600, hours * 3600, NO_DST, NO_DST}; }
#endif

bool apply_zone(const std::string &name) {
#ifdef USE_TIME_TIMEZONE
  ParsedTimezone tz;
  if (name == "America/New_York")
    tz = us(5);
  else if (name == "America/Chicago")
    tz = us(6);
  else if (name == "America/Denver")
    tz = us(7);
  else if (name == "America/Phoenix")
    tz = fixed(7);
  else if (name == "America/Los_Angeles")
    tz = us(8);
  else if (name == "America/Anchorage")
    tz = us(9);
  else if (name == "Pacific/Honolulu")
    tz = fixed(10);
  else if (name == "Europe/London")  // GMT0BST,M3.5.0/1,M10.5.0
    tz = ParsedTimezone{0, -3600, mwd(3, 5, 3600), mwd(10, 5, 7200)};
  else if (name == "Europe/Berlin")  // CET-1CEST,M3.5.0,M10.5.0/3
    tz = ParsedTimezone{-3600, -7200, mwd(3, 5, 7200), mwd(10, 5, 10800)};
  else if (name == "UTC")
    tz = fixed(0);
  else
    return false;
  time::set_global_tz(tz);
  return true;
#else
  return false;
#endif
}

// ---------------------------------------------------------------- helpers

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

// Constant-time compare: the result must not leak through timing.
static bool same(const std::string &a, const std::string &b) {
  if (a.size() != b.size() || a.empty())
    return false;
  uint8_t d = 0;
  for (size_t i = 0; i < a.size(); i++)
    d |= a[i] ^ b[i];
  return d == 0;
}

void json_str(std::string &out, const std::string &s) {
  out += '"';
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c < 0x20) {
      char buf[8];
      snprintf(buf, sizeof buf, "\\u%04x", c);
      out += buf;
    } else {
      out += c;
    }
  }
  out += '"';
}

// ---------------------------------------------------------------- setup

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
  this->album_pref_ = global_preferences->make_preference<StoredAlbum>(fnv1_hash("panel_settings_album"), true);
  StoredAlbum sa{};
  if (this->album_pref_.load(&sa) && sa.magic == ALBUM_MAGIC) {
    this->album_link_ = copy_from(sa.link, sizeof(sa.link));
    this->photos_after_s_ = sa.photos_after_s;
  }
  this->display_pref_ = global_preferences->make_preference<StoredDisplay>(fnv1_hash("panel_settings_display"), true);
  StoredDisplay sd{};
  if (this->display_pref_.load(&sd) && sd.magic == DISPLAY_MAGIC)
    this->upside_down_ = sd.upside_down != 0;
  if (this->dial_) {
    this->dial_pref_ = global_preferences->make_preference<StoredDial>(fnv1_hash("panel_settings_dial"), true);
    StoredDial so{};
    if (this->dial_pref_.load(&so) && (so.magic == DIAL_MAGIC || so.magic == DIAL_MAGIC_1)) {
      this->ring_group_ = so.ring_group != 0;
      if (so.magic == DIAL_MAGIC && so.max_volume >= 1 && so.max_volume <= 100)
        this->max_volume_ = so.max_volume;
    }
  }
  this->order_pref_ = global_preferences->make_preference<StoredOrder>(fnv1_hash("panel_settings_order"), true);
  {
    auto so = std::make_unique<StoredOrder>();  // not on the stack
    if (this->order_pref_.load(so.get()) && so->magic == ORDER_MAGIC) {
      std::vector<::sonos_core::FavoriteOrder::Place> places;
      for (size_t i = 0; i < so->count && i < ::sonos_core::FavoriteOrder::MAX; i++)
        places.push_back({so->keys[i], so->missed[i]});
      this->favorite_order_.load(places);
    }
  }
  if (this->password_.size() < 8) {
    // First boot (or erased NVS): a new password and token.
    this->password_ = random_text(12);
    this->token_ = random_text(20);
    ESP_LOGI(TAG, "First boot: new password made");
    this->save_();
  } else if (this->token_.empty()) {
    this->token_ = random_text(20);
    this->save_();
  }
  if (!this->time_zone_.empty() && !apply_zone(this->time_zone_))
    ESP_LOGW(TAG, "Unknown time zone %s", this->time_zone_.c_str());

#ifdef USE_WIFI
  if (this->wifi_ap_ && wifi::global_wifi_component != nullptr) {
    // The setup AP: the panel's own name and password.
    wifi::WiFiAP ap = wifi::global_wifi_component->get_ap();
    ap.set_ssid(this->ap_name());
    ap.set_password(this->password());
    wifi::global_wifi_component->set_ap(ap);
  }
#endif
#ifdef USE_OTA_PASSWORD
  if (this->ota_ != nullptr)
    this->ota_->set_auth_password(this->password());
#endif
#ifdef USE_LOGGER
  if (logger::global_logger != nullptr)
    logger::global_logger->add_log_callback(
        this, [](void *self, uint8_t level, const char *tag, const char *message, size_t len) {
          static_cast<PanelSettings *>(self)->on_log_(level, tag, message, len);
        });
#endif
  this->setup_systems_();
  this->push_to_sonos_();
  this->diagnostics_.setup(this->version_);
}

void PanelSettings::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Panel settings:\n"
                "  AP: %s\n"
                "  Default room: %s\n"
                "  Return timeout: %" PRIu32 " s, dim after %" PRIu32 " s\n"
                "  Time zone: %s\n"
                "  Hidden rooms: %u, hidden favorites: %u",
                this->ap_name().c_str(), this->default_room_.empty() ? "(none)" : this->default_room_.c_str(),
                this->return_timeout_s_, this->dim_after_s_,
                this->time_zone_.empty() ? "(build default)" : this->time_zone_.c_str(),
                (unsigned) this->hidden_rooms_.size(), (unsigned) this->hidden_favorites_.size());
}

void PanelSettings::loop() {
  // Added here, after every setup(): a handler added before the web server
  // starts takes no requests (chunk 3 finding 1).
  if (!this->handler_added_ && this->base_ != nullptr) {
    this->handler_added_ = true;
    this->base_->init();
    this->base_->add_handler(this);
  }
  std::vector<std::pair<std::string, std::string>> changes;
  std::vector<uint32_t> order;
  bool new_order;
  uint32_t order_asked;
  {
    LockGuard guard(this->io_lock_);
    changes.swap(this->changes_);
    order.swap(this->new_order_);
    new_order = this->order_waits_;
    this->order_waits_ = false;
    order_asked = this->order_asked_;
  }
  for (const auto &c : changes)
    this->apply_(c.first, c.second);
  const bool order_ok = new_order && this->set_favorite_order(order);
  if (order_ok) {
    // With no RAM for the new data the page must not get the old order: no
    // data, and it keeps what it shows.
    LockGuard guard(this->io_lock_);
    std::string().swap(this->state_cache_);
  }
#ifdef USE_UPDATE
  if (millis() - this->last_update_check_ > 60000) {
    this->last_update_check_ = millis();
    this->check_auto_update_();
  }
#endif
  this->diagnostics_.loop();
  this->refresh_state_(new_order || !changes.empty());
  if (new_order) {
    // Last: the page then asks for the state, which must have the new order.
    this->order_ok_ = order_ok;
    this->order_done_ = order_asked;
  }
}

// Makes the state JSON again when it is time or something changed.
void PanelSettings::refresh_state_(bool changed) {
  const uint32_t now = millis();
  if (this->dial_) {
    const uint32_t asked = this->state_asked_;
    if (asked == 0)
      return;
    // Signed: the web task can set it after `now` was read, a moment ahead.
    if (static_cast<int32_t>(now - asked) > 20000) {
      this->state_asked_ = 0;
      LockGuard guard(this->io_lock_);
      std::string().swap(this->state_cache_);
      return;
    }
  }
  if (changed || now - this->last_state_ > 2000) {
    this->last_state_ = now;
    std::string json = this->state_json_();
    if (json.empty())
      return;  // short of RAM: the page keeps the last one
    LockGuard guard(this->io_lock_);
    this->state_cache_.swap(json);
  }
}

// ---------------------------------------------------------------- values

std::string PanelSettings::password() const {
  LockGuard guard(this->secret_lock_);
  return this->password_;
}

std::string PanelSettings::token() const {
  LockGuard guard(this->secret_lock_);
  return this->token_;
}

bool PanelSettings::check_password(const std::string &p) const {
  LockGuard guard(this->secret_lock_);
  return same(p, this->password_);
}

bool PanelSettings::check_token(const std::string &t) const {
  LockGuard guard(this->secret_lock_);
  return same(t, this->token_);
}

std::string PanelSettings::password_grouped() const {
  std::string pw = this->password(), out;
  for (size_t i = 0; i < pw.size(); i++) {
    if (i > 0 && i % 4 == 0)
      out += ' ';
    out += pw[i];
  }
  return out;
}

std::string PanelSettings::ap_name() const {
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char buf[24];
  snprintf(buf, sizeof buf, "Sonos %s %02X%02X", this->dial_ ? "Dial" : "Panel", mac[4], mac[5]);
  return buf;
}

bool PanelSettings::set_password_(const std::string &current, const std::string &next, std::string &error) {
  if (!this->check_password(current)) {
    error = "The current password is wrong.";
    return false;
  }
  if (next.size() < 8 || next.size() > 15) {
    error = "Use 8 to 15 characters.";
    return false;
  }
  for (char c : next) {
    if (c < 0x21 || c > 0x7E) {
      error = "Use letters, digits and symbols, with no spaces.";
      return false;
    }
  }
  {
    LockGuard guard(this->secret_lock_);
    this->password_ = next;
    this->token_ = random_text(20);  // old QR codes and sign-ins stop working
  }
  return true;
}

void PanelSettings::set_default_room(const std::string &uuid) {
  if (uuid == this->default_room_ || uuid.size() >= 32)
    return;
  this->default_room_ = uuid;
  if (this->sonos_ != nullptr)
    this->see_default_room_();
  this->save_();
}

void PanelSettings::set_return_timeout_s(uint32_t s) {
  // 0 = never; otherwise 10 s to 1 h.
  if (s != 0)
    s = std::max<uint32_t>(10, std::min<uint32_t>(s, 3600));
  if (s == this->return_timeout_s_)
    return;
  this->return_timeout_s_ = s;
  this->save_();
}

void PanelSettings::set_dim_after_s(uint32_t s) {
  if (s != 0)
    s = std::max<uint32_t>(10, std::min<uint32_t>(s, 3600));
  if (s == this->dim_after_s_)
    return;
  this->dim_after_s_ = s;
  this->save_();
}

void PanelSettings::set_time_zone(const std::string &tz) {
  if (tz == this->time_zone_ || !apply_zone(tz))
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
  if (hidden == this->room_hidden(uuid))
    return;
  if (hidden) {
    if (this->hidden_rooms_.size() >= MAX_HIDDEN_ROOMS || uuid.size() >= 32)
      return;
    this->hidden_rooms_.insert(uuid);
  } else {
    this->hidden_rooms_.erase(uuid);
  }
  this->save_();
}

uint32_t PanelSettings::uri_hash(const std::string &uri) { return fnv1_hash(uri); }

void PanelSettings::set_favorite_hidden(uint32_t h, bool hidden) {
  if (hidden == (this->hidden_favorites_.count(h) != 0))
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

void PanelSettings::order_favorites(std::vector<::sonos_core::FavoriteRow> &list) const {
  this->favorite_order_.sort(list, [](const ::sonos_core::FavoriteRow &f) { return uri_hash(f.uri()); });
}

bool PanelSettings::set_favorite_order(const std::vector<uint32_t> &keys) {
  const ::sonos_core::FavoriteOrder before = this->favorite_order_;
  if (keys.empty()) {
    if (before.empty())
      return true;
    this->favorite_order_.clear();
  } else {
    std::vector<uint32_t> known;
    if (this->sonos_ != nullptr)
      this->sonos_->controller().read([&known](const ::sonos_core::State &s) {
        known.reserve(s.favorites.size() + 2 * s.inputs.size());
        for (const auto &f : s.favorites)
          known.push_back(uri_hash(f.uri));
        for (const auto &i : s.inputs)  // also those that are not offered now
          for (bool tv : {false, true})
            if (tv ? i->tv : i->line_in)
              known.push_back(uri_hash(i->uri(tv)));
      });
    if (!this->favorite_order_.set(keys, known))
      return true;
  }
  if (!this->save_favorite_order_()) {
    ESP_LOGW(TAG, "Could not save the order of the favorites");
    this->favorite_order_ = before;
    return false;
  }
  ESP_LOGI(TAG, "Order of the favorites: %s", keys.empty() ? "as in Sonos" : "changed");
  for (auto &cb : this->callbacks_)
    cb();
  return true;
}

bool PanelSettings::save_favorite_order_() {
  auto so = std::make_unique<StoredOrder>();
  so->magic = ORDER_MAGIC;
  for (const auto &p : this->favorite_order_.places()) {
    so->keys[so->count] = p.key;
    so->missed[so->count++] = p.missed;
  }
  if (this->order_pref_.save(so.get()) && global_preferences->sync())
    return true;
  // sync() also fails when it cannot write a setting of another component.
  auto now = std::make_unique<StoredOrder>();
  return this->order_pref_.load(now.get()) && memcmp(now.get(), so.get(), sizeof(StoredOrder)) == 0;
}

void PanelSettings::save_() {
  Stored st{};
  st.magic = MAGIC;
  {
    LockGuard guard(this->secret_lock_);
    copy_to(st.password, sizeof(st.password), this->password_);
    copy_to(st.token, sizeof(st.token), this->token_);
  }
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

void PanelSettings::save_album_() {
  StoredAlbum sa{};
  sa.magic = ALBUM_MAGIC;
  {
    LockGuard guard(this->secret_lock_);
    copy_to(sa.link, sizeof(sa.link), this->album_link_);
  }
  sa.photos_after_s = this->photos_after_s_;
  if (!this->album_pref_.save(&sa) || !global_preferences->sync())
    ESP_LOGW(TAG, "Could not save the photo settings");
  for (auto &cb : this->callbacks_)
    cb();
}

std::string PanelSettings::album_link() const {
  LockGuard guard(this->secret_lock_);
  return this->album_link_;
}

void PanelSettings::set_album_link(const std::string &link) {
  std::string l = link;
  while (!l.empty() && isspace((unsigned char) l.back()))
    l.pop_back();
  while (!l.empty() && isspace((unsigned char) l.front()))
    l.erase(0, 1);
  if (l.size() >= sizeof(StoredAlbum::link))
    return;
  {
    LockGuard guard(this->secret_lock_);
    if (l == this->album_link_)
      return;
    this->album_link_ = l;
  }
  this->save_album_();
}

void PanelSettings::set_upside_down(bool on) {
  if (on == this->upside_down_)
    return;
  this->upside_down_ = on;
  StoredDisplay sd{DISPLAY_MAGIC, (uint8_t) (on ? 1 : 0)};
  if (!this->display_pref_.save(&sd) || !global_preferences->sync())
    ESP_LOGW(TAG, "Could not save the screen orientation");
  ESP_LOGI(TAG, "Screen %s", on ? "upside down" : "normal");
  for (auto &cb : this->callbacks_)
    cb();
}

void PanelSettings::set_ring_group(bool on) {
  if (on == this->ring_group_ || !this->dial_)
    return;
  this->ring_group_ = on;
  this->save_dial_();
}

void PanelSettings::set_max_volume(uint8_t v) {
  if (v < 1 || v > 100 || v == this->max_volume_ || !this->dial_)
    return;
  this->max_volume_ = v;
  this->save_dial_();
}

void PanelSettings::save_dial_() {
  StoredDial so{DIAL_MAGIC, (uint8_t) (this->ring_group_ ? 1 : 0), this->max_volume_};
  if (!this->dial_pref_.save(&so) || !global_preferences->sync())
    ESP_LOGW(TAG, "Could not save the ring settings");
  for (auto &cb : this->callbacks_)
    cb();
}

void PanelSettings::set_photos_after_s(uint32_t s) {
  if (s != 0)
    s = std::max<uint32_t>(10, std::min<uint32_t>(s, 3600));
  if (s == this->photos_after_s_)
    return;
  this->photos_after_s_ = s;
  this->save_album_();
}

void PanelSettings::push_to_sonos_() {
  if (this->sonos_ == nullptr)
    return;
  auto &ctl = this->sonos_->controller();
  ctl.set_default_room(this->default_room_);
  ctl.set_hidden_rooms(this->hidden_rooms_);
  if (this->dial_)
    ctl.follow_room(this->default_room_);  // the RAM has no place for more
}

// A change from the web page, on the main loop.
void PanelSettings::apply_(const std::string &key, const std::string &value) {
  // The album link opens a family photo album: never in the log.
  if (key == "album")
    ESP_LOGI(TAG, "Web change: album link %s", value.empty() ? "removed" : "set");
  else
    ESP_LOGI(TAG, "Web change: %s = %s", key.c_str(), value.c_str());
  if (key.rfind("room:", 0) == 0) {
    this->set_room_hidden(key.substr(5), value == "1");
  } else if (key.rfind("fav:", 0) == 0) {
    this->set_favorite_hidden(strtoul(key.c_str() + 4, nullptr, 16), value == "1");
  } else if (this->apply_system_(key, value)) {
  } else if (key == "default_room") {
    this->set_default_room(value);
  } else if (key == "return_timeout") {
    this->set_return_timeout_s(strtoul(value.c_str(), nullptr, 10));
  } else if (key == "album") {
    this->set_album_link(value);
  } else if (key == "photos_after") {
    this->set_photos_after_s(strtoul(value.c_str(), nullptr, 10));
  } else if (key == "upside_down") {
    this->set_upside_down(value == "1");
  } else if (key == "ring_group") {
    this->set_ring_group(value == "1");
  } else if (key == "max_volume") {
    this->set_max_volume(std::min(strtoul(value.c_str(), nullptr, 10), 255UL));
  } else if (key == "dim_after") {
    this->set_dim_after_s(strtoul(value.c_str(), nullptr, 10));
  } else if (key == "tz") {
    this->set_time_zone(value);
  } else if (key == "auto_update") {
    this->set_auto_update(value == "1", this->update_hour_);
  } else if (key == "update_hour") {
    this->set_auto_update(this->auto_update_, strtoul(value.c_str(), nullptr, 10));
  } else if (key == "password_saved") {
    this->save_();
#ifdef USE_WIFI
    if (this->wifi_ap_ && wifi::global_wifi_component != nullptr) {
      wifi::WiFiAP ap = wifi::global_wifi_component->get_ap();
      ap.set_password(this->password());
      wifi::global_wifi_component->set_ap(ap);
    }
#endif
#ifdef USE_OTA_PASSWORD
    if (this->ota_ != nullptr)
      this->ota_->set_auth_password(this->password());
#endif
  } else if (key == "install") {
#ifdef USE_UPDATE
    if (this->update_ != nullptr && this->update_->state == update::UPDATE_STATE_AVAILABLE) {
      ESP_LOGI(TAG, "Installing version %s from the settings page", this->update_->update_info.latest_version.c_str());
      this->update_->perform();
    }
#endif
  } else if (key == "reboot") {
    ESP_LOGI(TAG, "Firmware uploaded; restarting");
    this->diagnostics_.update_done();
    this->set_timeout(500, []() { App.safe_reboot(); });
  }
}

#ifdef USE_UPDATE
// Once a minute: in the install hour, install a new version if there is one.
// The update entity checks the manifest every 6 h.
void PanelSettings::check_auto_update_() {
  if (this->update_ == nullptr || !this->auto_update_ ||
      this->update_->state != update::UPDATE_STATE_AVAILABLE)
    return;
  time_t t = ::time(nullptr);
  if (t < 1700000000)
    return;  // no clock yet
  ESPTime now = ESPTime::from_epoch_local(t);
  if (now.hour != this->update_hour_)
    return;
  // An install that fails writes the flash of the Dial for nothing: three
  // tries in the hour, not one each minute.
  if (this->dial_ && this->auto_update_at_ != 0 && millis() - this->auto_update_at_ < 20 * 60 * 1000)
    return;
  this->auto_update_at_ = millis() | 1;
  ESP_LOGI(TAG, "Automatic update to version %s", this->update_->update_info.latest_version.c_str());
  this->update_->perform();
}
#endif

// The data the settings page shows, on the main loop. Empty when the RAM is
// short.
std::string PanelSettings::state_json_() {
  std::string ip;
  for (const auto &a : network::get_ip_addresses()) {
    char buf[network::IP_ADDRESS_BUFFER_SIZE];
    a.str_to(buf);
    if (a.is_ip4() && strcmp(buf, "0.0.0.0") != 0) {
      ip = buf;
      break;
    }
  }
  const std::string systems = this->systems_json_();
  // On the Dial the controller has only one room: the choice is a list of its own.
  ::sonos_core::RoomChoices choices;
  if (this->dial_ && this->sonos_ != nullptr)
    choices = this->sonos_->controller().room_choices();
  std::string j;
  // Growing it needs three times the RAM, so ask for enough at once: 2 KB is
  // more than all that is no list.
  size_t size = 2048 + systems.size();
  for (const auto &r : choices.rooms)
    size += 80 + r.uuid.size() + r.label.size();
  if (this->sonos_ != nullptr)
    this->sonos_->controller().read([&size](const ::sonos_core::State &s) {
      for (const auto &r : s.rooms)
        size += 80 + r.uuid.size() + r.label.size();
      for (const auto &f : s.favorites)
        size += 80 + f.title.size() + f.description.size() + f.album_art_uri.size();
      for (const auto &i : s.inputs)
        size += 260 + i->name.size() + 2 * i->room.size();  // a line-in and a TV
    });
  // The web server sends a copy.
  if (!::sonos_core::memory_free(size, 2 * size)) {
    ESP_LOGW(TAG, "Not enough RAM for the settings page");
    return "";
  }
  j.reserve(size);
  j = "{\"ip\":";
  json_str(j, ip);
  j += ",\"version\":";
  json_str(j, this->version_);
  j += ",\"rooms\":[";
  int favorites_more = 0;
  if (this->sonos_ != nullptr) {
    ::sonos_core::FavoriteList favorites;
    std::vector<::sonos_core::FavoriteRow> inputs;
    std::vector<bool> online;
    bool first = true;
    const auto types = this->system_types_();
    for (const auto &r : choices.rooms) {
      j += first ? "{" : ",{";
      first = false;
      j += "\"uuid\":";
      json_str(j, r.uuid);
      j += ",\"name\":";
      json_str(j, r.label);
      j += ",\"note\":\"\",\"shown\":true}";
    }
    this->sonos_->controller().read([&](const ::sonos_core::State &s) {
      favorites = s.favorites;
      favorites_more = s.favorites_more + s.inputs_more;
      inputs = s.all_inputs();
      for (const auto &i : inputs)
        online.push_back(s.input_online(*i.input));
      if (this->dial_)
        return;
      for (const auto &r : s.rooms) {  // by label
        j += first ? "{" : ",{";
        first = false;
        j += "\"uuid\":";
        json_str(j, r.uuid);
        j += ",\"name\":";
        json_str(j, r.label);
        j += ",\"note\":";
        json_str(j, !r.online ? "Offline" : r.fixed_volume ? "Fixed volume" : "");
        auto type = types.find(r.household_id);
        if (type != types.end()) {
          j += ",\"system\":";
          json_str(j, type->second);
        }
        j += ",\"shown\":";
        j += this->room_hidden(r.uuid) ? "false}" : "true}";
      }
    });
    j += "],\"favs\":[";
    first = true;
    std::vector<::sonos_core::FavoriteRow> list;
    list.reserve(favorites.size() + inputs.size());
    for (const auto &f : favorites)
      list.push_back({&f, nullptr, false});
    std::set<std::string> offline;
    for (size_t i = 0; i < inputs.size(); i++) {
      if (!online[i])
        offline.insert(inputs[i].uri());
      list.push_back(std::move(inputs[i]));
    }
    this->order_favorites(list);
    std::set<uint32_t> seen;
    for (const auto &f : list) {
      const std::string uri = f.uri();
      uint32_t h = uri_hash(uri);
      if (!seen.insert(h).second)
        continue;  // the same favorite in a second household
      char key[12];
      snprintf(key, sizeof key, "%08" PRIx32, h);
      j += first ? "{" : ",{";
      first = false;
      j += "\"key\":\"";
      j += key;
      j += "\",\"t\":";
      json_str(j, f.title());
      j += ",\"svc\":";
      json_str(j, f.description() + (offline.count(uri) ? " \xC2\xB7 Offline" : ""));
      if (f.favorite == nullptr) {
        j += f.tv ? ",\"input\":\"tv\"" : ",\"input\":\"line\"";
      } else {
        j += ",\"art\":";
        json_str(j, ::sonos_core::absolute_art_url(f.favorite->album_art_uri, ""));
      }
      j += ",\"shown\":";
      j += this->hidden_favorites_.count(h) ? "false}" : "true}";
    }
  } else {
    j += "],\"favs\":[";
  }
  j += "],\"fav_order\":";
  j += this->favorite_order_.empty() ? "false" : "true";
  j += ",\"default_room\":";
  json_str(j, this->default_room_);
  if (!systems.empty())
    j += ",\"systems\":" + systems;
  if (this->dial_)
    j += std::string(",\"rooms_known\":") + (choices.known ? "true" : "false") + ",\"rooms_more\":" +
         std::to_string(choices.more) + ",\"favs_more\":" + std::to_string(favorites_more);
  j += ",\"return_timeout\":" + std::to_string(this->return_timeout_s_);
  j += ",\"dim_after\":" + std::to_string(this->dim_after_s_);
  j += std::string(",\"upside_down\":") + (this->upside_down_ ? "1" : "0");
  if (this->dial_)
    j += std::string(",\"dial\":true,\"ring_group\":") + (this->ring_group_ ? "1" : "0") +
         ",\"max_volume\":" + std::to_string(this->max_volume_);
  j += ",\"album_set\":";
  j += this->album_link().empty() ? "false" : "true";
  j += ",\"photos_after\":" + std::to_string(this->photos_after_s_);
  j += ",\"tz\":";
  json_str(j, this->time_zone_.empty() ? "America/Chicago" : this->time_zone_);
  j += ",\"zones\":[";
  for (size_t i = 0; i < ZONE_COUNT; i++) {
    if (i > 0)
      j += ',';
    json_str(j, ZONES[i]);
  }
  j += "],\"updates\":";
#ifdef USE_UPDATE
  j += "true,\"update\":";
  if (this->update_ != nullptr) {
    const char *st = this->update_->state == update::UPDATE_STATE_AVAILABLE    ? "available"
                     : this->update_->state == update::UPDATE_STATE_INSTALLING ? "installing"
                     : this->update_->state == update::UPDATE_STATE_NO_UPDATE  ? "none"
                                                                               : "unknown";
    j += "{\"state\":";
    json_str(j, st);
    j += ",\"latest\":";
    json_str(j, this->update_->update_info.latest_version);
    j += ",\"notes\":";
    json_str(j, this->update_->update_info.release_url);
    j += "}";
  } else {
    j += "null";
  }
#else
  j += "false";
#endif
  j += ",\"auto_update\":";
  j += this->auto_update_ ? "true" : "false";
  j += ",\"update_hour\":" + std::to_string(this->update_hour_) + "}";
  return j;
}

void PanelSettings::on_log_(uint8_t level, const char *tag, const char *message, size_t len) {
  // Strip the color codes the logger adds.
  const size_t max = this->dial_ ? DIAL_LINE_LENGTH : LINE_LENGTH;
  std::string line;
  line.reserve(std::min(len, max));
  for (size_t i = 0; i < len && line.size() < max; i++) {
    if (message[i] == '\x1b') {
      while (i < len && message[i] != 'm')
        i++;
      continue;
    }
    line += message[i];
  }
  time_t t = ::time(nullptr);
  uint32_t up = millis();
  char buf[20];
  if (t > 1700000000) {
    ESPTime now = ESPTime::from_epoch_local(t);
    snprintf(buf, sizeof buf, "[%02d:%02d:%02d]", now.hour, now.minute, now.second);
  } else {
    snprintf(buf, sizeof buf, "[+%u.%01us]", (unsigned) (up / 1000), (unsigned) (up / 100 % 10));
  }
  line = buf + line;
  LockGuard guard(this->io_lock_);
  if (up < 90000 && this->boot_lines_.size() < (this->dial_ ? DIAL_BOOT_LINES : BOOT_LINES))
    this->boot_lines_.push_back(line);
  this->log_lines_.push_back(std::move(line));
  while (this->log_lines_.size() > (this->dial_ ? DIAL_LOG_LINES : LOG_LINES))
    this->log_lines_.pop_front();
}

// ---------------------------------------------------------------- web

bool PanelSettings::canHandle(AsyncWebServerRequest *request) const {
#ifdef USE_WIFI
  // While the setup AP runs with no home WiFi, the captive portal owns "/".
  auto *wifi = wifi::global_wifi_component;
  if (wifi != nullptr && wifi->is_ap_active() && !wifi->is_connected())
    return false;
#endif
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET)
    return url == "/" || url == "/api/state" || url == "/api/log" || url == "/api/diagnostics" ||
           url == "/logout";
  if (request->method() == HTTP_POST) {
    if (url == "/api/firmware")
      return this->authed_(request);  // the body goes to flash: never unsigned
    return url == "/login" || url == "/api/set" || url == "/api/fav_order" || url == "/api/password";
  }
  return false;
}

bool PanelSettings::authed_(AsyncWebServerRequest *request) const {
  auto cookie = request->get_header("Cookie");
  if (!cookie.has_value())
    return false;
  const std::string &c = cookie.value();
  std::string name = std::string(COOKIE) + "=";
  size_t pos = 0;
  while ((pos = c.find(name, pos)) != std::string::npos) {
    if (pos == 0 || c[pos - 1] == ' ' || c[pos - 1] == ';') {
      size_t start = pos + name.size(), end = c.find(';', start);
      if (this->check_token(c.substr(start, end == std::string::npos ? std::string::npos : end - start)))
        return true;
    }
    pos += name.size();
  }
  return false;
}

void PanelSettings::send_login_(AsyncWebServerRequest *request, const char *error) {
  std::string body = std::string(LOGIN_HEAD) + STYLE + LOGIN_BODY;
  size_t p = body.find("%ERROR%");
  body.replace(p, 7, error);
  if (this->dial_) {
    for (const auto &r : DIAL_LOGIN_TEXTS)
      if ((p = body.find(r[0])) != std::string::npos)
        body.replace(p, strlen(r[0]), r[1]);
  }
  auto *rsp = request->beginResponse(error[0] ? 401 : 200, "text/html; charset=utf-8", body);
  rsp->addHeader("Cache-Control", "no-store");
  request->send(rsp);
}

// The IDF web server sends only some status codes (no 3xx with headers), so a
// page that moves on by itself stands in for a redirect.
static const char MOVE_ON[] = "<!doctype html><meta http-equiv=\"refresh\" content=\"0;url=/\"><a href=\"/\">Continue</a>";

static void send_signed_in(AsyncWebServerRequest *request, const std::string &token) {
  auto *rsp = request->beginResponse(200, "text/html", std::string(MOVE_ON));
  std::string cookie =
      std::string(COOKIE) + "=" + token + "; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict";
  rsp->addHeader("Set-Cookie", cookie.c_str());
  request->send(rsp);
}

std::string PanelSettings::cached_state_() {
  this->state_asked_ = millis() | 1;
  // On the Dial the first request waits until the main loop made it.
  for (int i = 0; i < 40; i++) {
    {
      LockGuard guard(this->io_lock_);
      if (!this->state_cache_.empty() || !this->dial_)
        return this->state_cache_;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return "";
}

// The keys in the body of a request. False when it is anything else than 1 to
// MAX keys, each one once.
static bool parse_order(const std::string &body, std::vector<uint32_t> &keys) {
  if (body.empty() || body.size() % 8 != 0 || body.size() > MAX_ORDER_BODY)
    return false;
  keys.reserve(body.size() / 8);
  for (size_t i = 0; i < body.size(); i += 8) {
    uint32_t key = 0;
    for (size_t k = i; k < i + 8; k++) {
      const uint8_t digit = parse_hex_char(body[k]);
      if (digit > 15)
        return false;
      key = key << 4 | digit;
    }
    if (std::find(keys.begin(), keys.end(), key) != keys.end())
      return false;
    keys.push_back(key);
  }
  return true;
}

// Replies when the main loop saved the order.
void PanelSettings::take_order_(AsyncWebServerRequest *request) {
  std::string body;
  body.swap(this->order_body_);
  std::vector<uint32_t> keys;
  // The length differs when handleBody() did not take it, or an older request
  // ended in the middle.
  if (body.size() != request->contentLength() || (body != ORDER_OF_SONOS && !parse_order(body, keys))) {
    request->send(400, "text/plain", "Bad request.");
    return;
  }
  std::string().swap(body);  // 2 KB that the save can need
  uint32_t asked;
  {
    LockGuard guard(this->io_lock_);
    this->new_order_.swap(keys);
    this->order_waits_ = true;
    asked = ++this->order_asked_;
  }
  for (int i = 0; i < 80; i++) {
    if (static_cast<int32_t>(this->order_done_ - asked) >= 0) {
      const bool ok = this->order_ok_;
      request->send(ok ? 200 : 500, "text/plain", ok ? "ok" : "Not saved.");
      return;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  // It must not change later, after the page said that it did not.
  {
    LockGuard guard(this->io_lock_);
    this->order_waits_ = false;
    std::vector<uint32_t>().swap(this->new_order_);
  }
  request->send(503, "text/plain", "The device is busy.");
}

void PanelSettings::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  std::string url = request->url_to(buf).str();

  if (url == "/login") {
    if (this->check_password(request->arg("password"))) {
      send_signed_in(request, this->token());
    } else {
      vTaskDelay(pdMS_TO_TICKS(1000));  // slows guessing
      this->send_login_(request, "That password is wrong.");
    }
    return;
  }
  if (url == "/" && request->hasArg("token")) {
    if (this->check_token(request->arg("token"))) {
      send_signed_in(request, this->token());
    } else {
      this->send_login_(request, "That code is out of date. Scan the code on the panel again.");
    }
    return;
  }
  if (url == "/logout") {
    auto *rsp = request->beginResponse(200, "text/html", std::string(MOVE_ON));
    std::string cookie = std::string(COOKIE) + "=; Path=/; Max-Age=0";
    rsp->addHeader("Set-Cookie", cookie.c_str());
    request->send(rsp);
    return;
  }
  if (!this->authed_(request)) {
    if (url == "/")
      this->send_login_(request, "");
    else
      request->send(401, "text/plain", "Sign in first.");
    return;
  }

  if (url == "/") {
    auto *rsp = request->beginResponse(200, "text/html; charset=utf-8",
                                       reinterpret_cast<const uint8_t *>(PAGE.data()), PAGE.size());
    rsp->addHeader("Cache-Control", "no-store");
    request->send(rsp);
  } else if (url == "/api/state") {
    auto *rsp = request->beginResponse(200, "application/json", this->cached_state_());
    rsp->addHeader("Cache-Control", "no-store");
    request->send(rsp);
  } else if (url == "/api/log") {
    std::string text;
    {
      LockGuard guard(this->io_lock_);
      if (!this->boot_lines_.empty()) {
        text += "--- first 90 s after boot ---\n";
        for (const auto &l : this->boot_lines_)
          text += l + "\n";
        text += "--- latest ---\n";
      }
      for (const auto &l : this->log_lines_)
        text += l + "\n";
    }
    request->send(200, "text/plain; charset=utf-8", text.c_str());
  } else if (url == "/api/diagnostics") {
    const std::string text =
        this->diagnostics_.text(this->dial_ ? "Sonos Dial" : "Sonos Panel", !this->dial_, this->sonos_);
    request->send(text.empty() ? 503 : 200, "text/plain; charset=utf-8",
                  text.empty() ? "Not enough RAM now. Try again." : text.c_str());
  } else if (url == "/api/set") {
    std::string k = request->arg("k"), v = request->arg("v");
    if (k.empty() || k.size() > 80 || v.size() > 199) {
      request->send(400, "text/plain", "Bad request.");
      return;
    }
    {
      LockGuard guard(this->io_lock_);
      this->changes_.emplace_back(k, v);
    }
    request->send(200, "text/plain", "ok");
  } else if (url == "/api/fav_order") {
    this->take_order_(request);
  } else if (url == "/api/password") {
    std::string error;
    if (this->set_password_(request->arg("current"), request->arg("next"), error)) {
      {
        LockGuard guard(this->io_lock_);
        this->changes_.emplace_back("password_saved", "");
      }
      // This browser stays signed in with the new token.
      std::string cookie =
          std::string(COOKIE) + "=" + this->token() + "; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict";
      auto *rsp = request->beginResponse(200, "text/plain", std::string("ok"));
      rsp->addHeader("Set-Cookie", cookie.c_str());
      request->send(rsp);
    } else {
      request->send(400, "text/plain; charset=utf-8", error.c_str());
    }
  } else if (url == "/api/firmware") {
#ifdef USE_OTA
    bool ok = this->ota_backend_ == nullptr && !this->ota_failed_ && this->ota_bytes_ > 0;
    this->ota_failed_ = false;
    this->ota_bytes_ = 0;
    if (this->ota_backend_ != nullptr) {
      this->ota_backend_->abort();
      this->ota_backend_.reset();
    }
    if (ok) {
      {
        LockGuard guard(this->io_lock_);
        this->changes_.emplace_back("reboot", "");
      }
      request->send(200, "text/plain", "ok");
    } else {
      request->send(400, "text/plain", "The panel did not take that file. Check that it is a .ota.bin for this panel.");
    }
#else
    request->send(400, "text/plain", "This build has no firmware upload.");
#endif
  }
}

// Not inlined: the address buffer is large, and must be off the stack again
// before the flash calls (the web server's task has a small one).
static __attribute__((noinline)) bool is_for(AsyncWebServerRequest *request, const char *url) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return request->url_to(buf) == url;
}

// The firmware file or the order of the favorites, in chunks (httpd task).
// handleRequest() follows.
void PanelSettings::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                               size_t total) {
  if (is_for(request, "/api/fav_order")) {
    // No form, because that has a limit of 1 KB: 126 keys.
    if (index == 0)
      this->order_body_.clear();
    // Without a sign-in or with a wrong length the first part stays out, and
    // the next ones do not fit behind it.
    if (index != this->order_body_.size() || total > MAX_ORDER_BODY || (index == 0 && !this->authed_(request)))
      return;
    this->order_body_.append(reinterpret_cast<const char *>(data), len);
    return;
  }
#ifdef USE_OTA
  // The server calls this for each POST that canHandle() takes, when its body
  // is no form. Only /api/firmware, which needs a sign-in, goes to flash.
  if (!is_for(request, "/api/firmware"))
    return;
  if (index == 0) {
    this->ota_failed_ = false;
    this->ota_bytes_ = 0;
    if (this->ota_backend_ != nullptr)
      this->ota_backend_->abort();
    this->ota_backend_ = ota::make_ota_backend();
    if (this->ota_backend_ == nullptr || this->ota_backend_->begin(total) != ota::OTA_RESPONSE_OK) {
      ESP_LOGE(TAG, "Firmware upload: could not start");
      this->ota_backend_.reset();
      this->ota_failed_ = true;
      return;
    }
    ESP_LOGI(TAG, "Firmware upload: %u bytes", (unsigned) total);
  }
  if (this->ota_failed_ || this->ota_backend_ == nullptr)
    return;
  if (this->ota_backend_->write(data, len) != ota::OTA_RESPONSE_OK) {
    ESP_LOGE(TAG, "Firmware upload: write failed at %u", (unsigned) index);
    this->ota_backend_->abort();
    this->ota_backend_.reset();
    this->ota_failed_ = true;
    return;
  }
  this->ota_bytes_ += len;
  if (index + len >= total) {
    // end() checks the image before it is marked to boot.
    if (this->ota_backend_->end() != ota::OTA_RESPONSE_OK) {
      ESP_LOGE(TAG, "Firmware upload: the image did not check out");
      this->ota_backend_->abort();
      this->ota_failed_ = true;
    } else {
      ESP_LOGI(TAG, "Firmware upload: done");
    }
    this->ota_backend_.reset();
  }
#endif
}

}  // namespace esphome::panel_settings
