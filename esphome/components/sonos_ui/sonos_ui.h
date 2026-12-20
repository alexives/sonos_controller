#pragma once

#include <deque>
#include <map>
#include <string>
#include <vector>

#include "esphome/components/font/font.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/online_image/online_image.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#ifdef USE_SONOS_UI_DEBUG
#include "esphome/components/web_server_base/web_server_base.h"
#endif

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/sonos/sonos_component.h"

namespace esphome::sonos_ui {

// The LVGL pages of the panel, built in C++ from the approved mockups
// (docs/plans/2026-12-20-mockups.md). Pages, in YAML order: home, groups,
// favorites, settings QR, setup. The alarm overlay and the toast sit on
// LVGL's top layer, over every page.
class SonosUi : public Component {
 public:
  enum Page : uint8_t { HOME = 0, GROUPS, FAVORITES, SETTINGS, SETUP };

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::PROCESSOR - 10; }

  void set_lvgl(lvgl::LvglComponent *l) { this->lvgl_ = l; }
  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }
  void set_settings(panel_settings::PanelSettings *s) { this->settings_ = s; }
  void set_time(time::RealTimeClock *t) { this->time_ = t; }
  void set_art(online_image::OnlineImage *img) { this->art_ = img; }
  void add_favorite_art(online_image::OnlineImage *img) { this->fav_art_.push_back(img); }
  void add_font(const std::string &key, font::Font *f) { this->fonts_[key] = f; }
  void add_page(lvgl::LvPageType *p) { this->pages_.push_back(p); }
  void set_version(const std::string &v) { this->version_ = v; }
  void set_backlight(light::LightState *l) { this->backlight_ = l; }

  // Event entry from the LVGL callbacks.
  void handle_(int kind, int index, lv_event_t *e);

#ifdef USE_SONOS_UI_DEBUG
  // Development builds: GET /ui?... works the UI without touch, for
  // screenshots. Only UI actions; nothing is sent to the speakers.
  void set_debug_base(web_server_base::WebServerBase *b) { this->debug_base_ = b; }
  void debug_request(const std::string &query);
  std::string debug_secret(bool password);
#endif

  struct EventData {
    SonosUi *ui;
    int kind;
    int index;
  };

 protected:
  struct GroupRow {
    std::string coordinator;
  };

  const lv_font_t *f_(const char *key);
  lv_obj_t *page_(Page p) { return this->pages_[p]->obj; }
  void on_(lv_obj_t *obj, int kind, int index, std::deque<EventData> &store,
           lv_event_code_t code = LV_EVENT_CLICKED);
  void show_page_(Page p);

  void build_home_();
  void build_static_pages_();
  void build_overlay_();
  void refresh_home_(const sonos_core::State &s);
  void rebuild_groups_(const sonos_core::State &s);
  void rebuild_favorites_(const sonos_core::State &s);
  void refresh_settings_(const sonos_core::State &s);
  void refresh_setup_();
  void refresh_alarm_(const sonos_core::State &s);
  void refresh_clock_();
  void toast_(const std::string &text);
  void check_timeout_(const sonos_core::State &s);
  void check_dim_();
  void load_art_(const std::string &url);
  void load_next_fav_art_();

  const sonos_core::GroupState *selected_(const sonos_core::State &s) const;
  std::string group_name_(const sonos_core::State &s, const sonos_core::GroupState &g) const;

  lvgl::LvglComponent *lvgl_{nullptr};
  sonos::SonosComponent *sonos_{nullptr};
  panel_settings::PanelSettings *settings_{nullptr};
  time::RealTimeClock *time_{nullptr};
  online_image::OnlineImage *art_{nullptr};
  std::vector<online_image::OnlineImage *> fav_art_;
  std::map<std::string, font::Font *> fonts_;
  std::vector<lvgl::LvPageType *> pages_;
  std::string version_;
  light::LightState *backlight_{nullptr};
  bool dimmed_{false};

  // State of the UI.
  Page page_now_{HOME};
  std::string sel_room_;     // the selected group is the group of this room
  std::string open_row_;     // coordinator of the open Groups row, or ""
  bool adding_{false};       // the Add speakers list is open
  uint32_t last_action_{0};  // millis() of the last page change or tap
  bool dirty_home_{true}, dirty_groups_{true}, dirty_favs_{true}, dirty_settings_{true}, dirty_alarm_{true};
  uint32_t last_refresh_{0};
  uint32_t toast_until_{0};
  int last_minute_{-1};
  bool setup_shown_{false};
  uint32_t boot_ms_{0};

  // Home widgets.
  struct {
    lv_obj_t *clock, *name, *chip, *chip_text, *art_box, *art_img, *art_icon, *art_title, *title, *sub;
    lv_obj_t *transport, *prev, *play, *play_icon, *next, *pick_fav, *modes, *shuffle, *repeat, *repeat_text,
        *xfade, *vol_row, *vol, *vol_num;
  } h_{};
  std::string art_url_;      // URL asked for
  bool art_ok_{false};       // the image for art_url_ loaded
  bool art_failed_{false};
  std::deque<EventData> ev_static_, ev_groups_, ev_favs_;

  // Groups page.
  lv_obj_t *groups_list_{nullptr};
  std::vector<std::string> row_coord_;     // index -> coordinator
  std::vector<std::string> member_uuid_;   // index -> room uuid (member rows)
  std::vector<std::string> cand_uuid_;     // index -> room uuid (add list rows)
  bool dragging_{false};

  // Favorites page.
  lv_obj_t *favs_title_sub_{nullptr}, *favs_grid_{nullptr};
  std::vector<std::string> fav_ids_;       // tile index -> favorite id
  std::vector<std::string> fav_art_url_;   // pool slot -> URL loaded
  std::vector<bool> fav_art_ok_;
  std::map<std::string, int> art_slot_of_;  // art URL -> pool slot
  int fav_art_busy_{-1};

  // Settings QR and setup pages.
  lv_obj_t *qr_settings_{nullptr}, *url_label_{nullptr}, *info_room_{nullptr}, *info_wifi_{nullptr},
      *qr_setup_{nullptr}, *setup_ssid_{nullptr}, *setup_pass_{nullptr};
  std::string qr_settings_text_, qr_setup_text_;

  // Overlay.
  lv_obj_t *alarm_{nullptr}, *alarm_time_{nullptr}, *alarm_ampm_{nullptr}, *alarm_room_{nullptr},
      *alarm_sub_{nullptr}, *toast_box_{nullptr}, *toast_text_{nullptr};
  std::string alarm_coord_;
  bool alarm_demo_{false};
  std::string home_demo_;  // development: tv, linein, offline, artfail or ""

#ifdef USE_SONOS_UI_DEBUG
  void run_debug_();
  web_server_base::WebServerBase *debug_base_{nullptr};
  Mutex debug_lock_;
  std::vector<std::string> debug_queue_;
#endif
};

}  // namespace esphome::sonos_ui
