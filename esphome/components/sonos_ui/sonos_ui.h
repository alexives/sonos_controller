#pragma once

#include <deque>
#include <map>
#include <string>
#include <vector>

#include "esphome/components/font/font.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#ifdef USE_SONOS_UI_DEBUG
#include "esphome/components/web_server_base/web_server_base.h"
#endif

#include "esphome/components/panel_settings/panel_settings.h"
#include "album.h"
#include "pictures.h"
#include "esphome/components/sonos/sonos_component.h"

namespace esphome::sonos_ui {

// The LVGL pages of the panel, built in C++ from the approved mockups
// on the canvas. Pages, in YAML order: home, groups,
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
  // The last UI events and dry-run lines, one per line, for tap tests.
  std::string debug_events();
  // Read callback of the debug input device (tap=, drag=).
  void debug_indev_read_(lv_indev_data_t *data);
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
  enum class PictureJob : uint8_t { NONE, HOME_ART, PHOTO, FAVORITE };
  // The picture of a favorite. No decoder and no second buffer: those are in fav_picture_.
  struct FavArt {
    PString url;  // "" for a free one
    uint8_t *pixels{nullptr};
    lv_image_dsc_t image{};
    bool ok{false};
    bool failed{false};  // tried again after wait
    uint32_t failed_at{0}, wait{0};  // millis(), ms
    uint32_t used{0};    // the last build of the page that had this picture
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
  std::vector<sonos_core::FavoriteRow> favorite_rows_(const sonos_core::State &s, const sonos_core::GroupState &group) const;
  void rebuild_favorites_(const sonos_core::State &s);
  void refresh_settings_(const sonos_core::State &s);
  void refresh_setup_();
  void refresh_alarm_(const sonos_core::State &s);
  void refresh_clock_();
  void toast_(const std::string &text);
  void check_timeout_(const sonos_core::State &s);
  void check_dim_();
  void load_art_(const std::string &url);
  // Screensaver.
  void build_saver_();
  void check_album_(uint32_t now);
  void check_saver_(const sonos_core::State &s, uint32_t now);
  void open_saver_();
  void close_saver_();
  bool next_photo_();
  bool photos_needed_() const;
  bool list_good_() const;
  bool saver_ready_() const;
  void start_picture_(uint32_t now);
  int next_fav_art_() const;
  bool start_(PictureJob job, Picture &image, const std::string &url, uint32_t limit_ms);
  void picture_done_(PictureResult result);
  void art_done_(PictureResult result);
  void photo_done_(PictureResult result);
  void fav_art_done_(int slot, PictureResult result);
  void drop_photo_();
  int find_fav_art_(const std::string &url) const;
  void share_fav_art_(const std::vector<sonos_core::FavoriteRow> &rows);
  bool keep_fav_art_(FavArt &art);
  // False in a dry run: the command is logged, not sent.
  bool may_send_(const char *what, const std::string &target);
  void note_(const std::string &line);
  void save_last_room_();

  const sonos_core::GroupState *selected_(const sonos_core::State &s) const;
  std::string group_name_(const sonos_core::State &s, const sonos_core::GroupState &g) const;

  lvgl::LvglComponent *lvgl_{nullptr};
  int rotation_{-1};  // the rotation applied from the settings, in degrees
  sonos::SonosComponent *sonos_{nullptr};
  panel_settings::PanelSettings *settings_{nullptr};
  time::RealTimeClock *time_{nullptr};
  // One picture loads at a time, in this order: home art, photo, favorites.
  PictureLoader loader_;
  PictureJob job_{PictureJob::NONE};  // what loads now
  int job_slot_{-1};                  // the same, for a favorite
  uint32_t no_task_at_{0};            // millis() when a picture could not start, 0 = it could
  Picture art_{256, 256};
  Picture fav_picture_{56, 56};  // each one goes from here to its place in fav_art_
  std::vector<FavArt, RAMAllocator<FavArt>> fav_art_;
  uint32_t fav_builds_{0};
  std::map<std::string, font::Font *> fonts_;
  std::vector<lvgl::LvPageType *> pages_;
  std::string version_;
  light::LightState *backlight_{nullptr};
  bool dimmed_{false};

  // Screensaver.
  // Fits into the screen: a landscape photo gets dark bands.
  Picture photo_{480, 800};
  std::string photo_wanted_;    // the address that loads now or next, or ""
  AlbumFetcher album_;
  PStringList photo_urls_;
  size_t photo_index_{0};
  uint32_t photo_seed_{0};      // the order of the photos comes from it
  uint32_t album_hash_{0};      // hash of the album link in use, 0 = none
  uint32_t album_fetch_hash_{0};  // the same for the list that is on its way
  bool album_busy_{false}, album_asked_{false};
  uint32_t last_album_{0}, last_photo_{0};  // when the last listing ended, when the last photo was chosen
  uint32_t list_at_{0};             // when photo_urls_ came
  uint32_t album_wait_ms_{0};       // wait after a failed listing, 0 = the last one was good
  uint32_t album_retry_ms_{60000};  // the next album_wait_ms_: 1 min, doubling to 2 h
  uint32_t photo_retry_ms_{60000};  // wait for a new list after 5 failed photos: 1 min, doubling to 2 h
  int photo_errors_{0};        // failed photos in a row
  int photos_refused_{0};      // the same, only those with an address that is too old
  bool list_gave_photo_{false};  // a photo of this list did load
  bool list_ended_{false};     // its addresses ended before their time
  bool album_broken_{false};   // 5 photos or listings in a row failed: no screensaver until the next good listing
  bool photo_shown_{false};     // a photo is in the image
  bool saver_on_{false};
  bool saver_test_{false};      // development: /ui?photo=<url> in place of the album
  uint32_t saver_shown_at_{0};
  lv_obj_t *saver_{nullptr}, *saver_img_{nullptr}, *saver_clock_{nullptr}, *saver_ampm_{nullptr},
      *saver_np_{nullptr}, *saver_offline_{nullptr};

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
  ESPPreferenceObject last_room_pref_;
  std::string last_room_saved_;

  // Home widgets.
  struct {
    lv_obj_t *clock, *name, *chip, *chip_text, *art_box, *art_img, *art_icon, *art_title, *title, *sub;
    lv_obj_t *transport, *prev, *play, *play_icon, *next, *pick_fav, *modes, *shuffle, *repeat, *repeat_text,
        *xfade, *vol_row, *vol, *vol_num;
  } h_{};
  std::string art_url_;      // URL asked for
  bool art_ok_{false};       // the image for art_url_ loaded
  bool art_failed_{false};
  bool art_wanted_{false};   // art_url_ must still load
  uint32_t art_at_{0};       // not before this millis(), 0 = now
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
  uint32_t net_since_{0};  // millis() when WiFi came up, 0 = no WiFi
  bool fav_art_new_{false};                // an image loaded; put it in its tiles
  std::vector<lv_obj_t *> fav_tile_art_;   // tile index -> art box
  std::vector<int> fav_tile_slot_;         // tile index -> place in fav_art_, or -1
  std::vector<bool> fav_tile_img_;         // tile index -> shows the image
  void place_fav_art_();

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
  std::deque<std::string> debug_events_;  // guarded by debug_lock_
  uint32_t dry_until_{0};                  // dry run until this millis(), 0 = off
  struct TapStep {
    int16_t x, y;
    bool pressed;
    uint16_t ms;
  };
  std::deque<TapStep> tap_steps_;
  uint32_t tap_step_start_{0};
  bool tap_started_{false};
  int16_t tap_x_{0}, tap_y_{0};
  lv_indev_t *tap_indev_{nullptr};
#endif
};

}  // namespace esphome::sonos_ui
