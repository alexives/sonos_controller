#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "esphome/components/sonos/favorite_order.h"
#include "esphome/components/sonos/systems.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

#include "diagnostics.h"

#ifdef USE_OTA
#include "esphome/components/ota/ota_backend_factory.h"
#endif
#ifdef USE_OTA_PASSWORD
#include "esphome/components/esphome/ota/ota_esphome.h"
#endif
#ifdef USE_UPDATE
#include "esphome/components/update/update_entity.h"
#endif

namespace esphome::sonos {
class SonosComponent;
}
namespace sonos_core {
struct FavoriteRow;
}

namespace esphome::panel_settings {

// The time zones the settings page offers, by IANA name.
extern const char *const ZONES[];
extern const size_t ZONE_COUNT;
// Sets the clock's time zone from a name in ZONES. False for an unknown name.
bool apply_zone(const std::string &name);

// The panel's settings, kept in NVS, and the web settings page that changes
// them (GET / on the panel).
//
// Threads: the web handler runs in the httpd task. The state JSON is made on
// the main loop; changes go through a queue that the main loop applies. The
// password and token have their own lock.
class PanelSettings : public Component, public AsyncWebHandler {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override { this->diagnostics_.on_shutdown(); }
  // Before WiFi and the sonos component: WiFi takes the AP password, and the
  // controller the hidden rooms, at their setup.
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }
  void set_base(web_server_base::WebServerBase *b) { this->base_ = b; }
  void set_version(const std::string &v) { this->version_ = v; }
  void set_wifi_ap(bool on) { this->wifi_ap_ = on; }
  // The M5 Dial: its name, its settings on the page, and less RAM (no PSRAM).
  void set_dial(bool on) { this->dial_ = on; }
#ifdef USE_OTA_PASSWORD
  void set_ota(esphome::ESPHomeOTAComponent *ota) { this->ota_ = ota; }
#endif
#ifdef USE_UPDATE
  // The release manifest check. With "Automatic updates" on, a new version
  // installs in the install hour.
  void set_update(update::UpdateEntity *u) { this->update_ = u; }
#endif

  // The password made at first boot: 12 characters ("k7m2p9qx4rtv").
  std::string password() const;
  // In groups of four, as on the setup page: "k7m2 p9qx 4rtv".
  std::string password_grouped() const;
  bool check_password(const std::string &p) const;
  // The sign-in token in the settings QR code. A new password makes a new one.
  std::string token() const;
  bool check_token(const std::string &t) const;
  // The WiFi AP name: "Sonos Panel" or "Sonos Dial", and the last 4 MAC digits.
  std::string ap_name() const;

  const std::string &default_room() const { return this->default_room_; }
  void set_default_room(const std::string &uuid);
  // 0 = never.
  uint32_t return_timeout_s() const { return this->return_timeout_s_; }
  void set_return_timeout_s(uint32_t s);
  // 0 = never.
  uint32_t dim_after_s() const { return this->dim_after_s_; }
  void set_dim_after_s(uint32_t s);
  const std::string &time_zone() const { return this->time_zone_; }
  void set_time_zone(const std::string &tz);
  // The screensaver: a public iCloud shared album link ("" = none) and the
  // idle time before photos show (0 = never). Kept apart from the other
  // settings, and never logged or sent back to the page.
  std::string album_link() const;
  void set_album_link(const std::string &link);
  uint32_t photos_after_s() const { return this->photos_after_s_; }
  // The screen turned 180 degrees (a panel mounted the other way up).
  bool upside_down() const { return this->upside_down_; }
  void set_upside_down(bool on);
  void set_photos_after_s(uint32_t s);
  // Dial: in a group, the ring changes the full group, not this room.
  bool ring_group() const { return this->ring_group_; }
  void set_ring_group(bool on);
  // Dial: the ring does not go above this volume. 100 = no limit.
  uint8_t max_volume() const { return this->max_volume_; }
  void set_max_volume(uint8_t v);
  bool auto_update() const { return this->auto_update_; }
  uint8_t update_hour() const { return this->update_hour_; }
  void set_auto_update(bool on, uint8_t hour);

  bool room_hidden(const std::string &uuid) const { return this->hidden_rooms_.count(uuid) != 0; }
  void set_room_hidden(const std::string &uuid, bool hidden);
  // Favorites are hidden by a hash of their res URI: the FV:2 item id
  // changes when favorites are edited in the Sonos app.
  bool favorite_hidden(const std::string &uri) const { return this->hidden_favorites_.count(uri_hash(uri)) != 0; }
  void set_favorite_hidden(uint32_t hash, bool hidden);
  static uint32_t uri_hash(const std::string &uri);
  // Puts a list in the order that the user gave the favorites, by the same
  // hash. With no such order, it stays as in Sonos. The inputs of the speakers
  // are in it too, and come after the favorites until the user moves them.
  void order_favorites(std::vector<::sonos_core::FavoriteRow> &list) const;
  // Each key once; none = the order of Sonos again. False when the flash did
  // not take it: then the old order stays.
  bool set_favorite_order(const std::vector<uint32_t> &keys);

  // Called on the main loop after any change.
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

  // AsyncWebHandler (httpd task).
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;
  bool isRequestHandlerTrivial() const override { return false; }

 protected:
  void save_();
  void save_dial_();
  bool save_favorite_order_();
  void push_to_sonos_();
  bool set_password_(const std::string &current, const std::string &next, std::string &error);
  void apply_(const std::string &key, const std::string &value);
  std::string state_json_();
  void refresh_state_(bool changed);
  void on_log_(uint8_t level, const char *tag, const char *message, size_t len);
  bool authed_(AsyncWebServerRequest *request) const;
  void send_login_(AsyncWebServerRequest *request, const char *error);

  sonos::SonosComponent *sonos_{nullptr};
  web_server_base::WebServerBase *base_{nullptr};
  bool handler_added_{false};
  bool wifi_ap_{false};
  bool dial_{false};
  std::string version_;
#ifdef USE_OTA_PASSWORD
  esphome::ESPHomeOTAComponent *ota_{nullptr};
#endif
#ifdef USE_UPDATE
  void check_auto_update_();
  update::UpdateEntity *update_{nullptr};
  uint32_t last_update_check_{0};
  uint32_t auto_update_at_{0};  // Dial: the last automatic install, 0 = none
#endif
  Diagnostics diagnostics_;
  ESPPreferenceObject pref_;
  ESPPreferenceObject album_pref_;
  ESPPreferenceObject display_pref_;
  ESPPreferenceObject dial_pref_;
  ESPPreferenceObject order_pref_;
  bool upside_down_{false};
  bool ring_group_{false};
  uint8_t max_volume_{100};
  void save_album_();
  // The Sonos systems (systems.cpp).
  void setup_systems_();
  void save_systems_();
  void see_default_room_();
  bool apply_system_(const std::string &key, const std::string &value);  // false: not a key for them
  std::map<std::string, std::string> system_types_();  // household -> "S1" or "S2", with both on
  std::string systems_json_();  // empty: nothing to say about them
  ESPPreferenceObject systems_pref_;
  ::sonos_core::SonosSystems saved_systems_;
  std::pair<std::string, std::string> default_room_system_;  // the room, and the ID of its system
  std::string album_link_;  // under secret_lock_
  uint32_t photos_after_s_{120};

  mutable Mutex secret_lock_;
  std::string password_;
  std::string token_;

  std::string default_room_;
  uint32_t return_timeout_s_{60};
  uint32_t dim_after_s_{120};
  std::string time_zone_;
  bool auto_update_{true};
  uint8_t update_hour_{3};
  std::set<std::string> hidden_rooms_;
  std::set<uint32_t> hidden_favorites_;
  ::sonos_core::FavoriteOrder favorite_order_;
  std::vector<std::function<void()>> callbacks_;

  // Shared with the httpd task, under io_lock_.
  Mutex io_lock_;
  std::vector<std::pair<std::string, std::string>> changes_;
  std::string state_cache_;
  // A new order of the favorites, for the main loop. The web task waits for
  // the result, so that the page can tell when the flash did not take it.
  std::vector<uint32_t> new_order_;
  bool order_waits_{false};
  uint32_t order_asked_{0};               // counts them
  std::atomic<uint32_t> order_done_{0};   // the last one with a result
  std::atomic<bool> order_ok_{false};
  void take_order_(AsyncWebServerRequest *request);  // httpd task
  std::string order_body_;                           // httpd task only
  // Dial: the state JSON (10 KB) is only in RAM while a page asks for it.
  std::atomic<uint32_t> state_asked_{0};  // millis() of the last request, 0 = none
  std::string cached_state_();            // httpd task
  std::deque<std::string> log_lines_;
  // The first 90 s after a boot, kept apart: the rolling log loses them
  // before anyone can open the page (as on the kitchen panel).
  std::vector<std::string> boot_lines_;
  uint32_t last_state_{0};

#ifdef USE_OTA
  // Firmware upload (httpd task only).
  ota::OTABackendPtr ota_backend_;
  bool ota_failed_{false};
  size_t ota_bytes_{0};
#endif
};

std::string random_text(size_t n);
void json_str(std::string &out, const std::string &s);  // adds it with its quotes

}  // namespace esphome::panel_settings
