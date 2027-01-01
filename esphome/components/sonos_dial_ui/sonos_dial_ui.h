#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/dial_art/dial_art.h"
#include "esphome/components/font/font.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/sonos/sonos_component.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#ifdef USE_SONOS_DIAL_UI_DEBUG
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "esphome/components/web_server_base/web_server_base.h"
#endif

namespace esphome::sonos_dial_ui {

// What shows. The first three are where the user is; the others come over
// them from the state of the Dial and its room.
enum class Screen : uint8_t { HOME, FAVORITES, QR, SETUP, CHOOSE_ROOM, MESSAGE, ALARM, IDLE };

enum class Swipe : uint8_t { UP, DOWN, LEFT, RIGHT };

// The UI of the M5 Dial, from the "Sonos dial mockups" canvas
// with one room and no lists. Everything is on
// one LVGL page, one container for each screen. Main loop only.
class SonosDialUi : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::PROCESSOR - 10; }

  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }
  void set_settings(panel_settings::PanelSettings *s) { this->settings_ = s; }
  void set_art(dial_art::DialArt *a) { this->art_ = a; }
  void set_time(time::RealTimeClock *t) { this->time_ = t; }
  void set_page(lvgl::LvPageType *p) { this->page_ = p; }
  void set_ring(sensor::Sensor *s) { this->ring_ = s; }
  void set_press(binary_sensor::BinarySensor *b) { this->press_ = b; }
  // How much of new firmware is installed, in percent, or -1 with no install.
  void set_updating(std::function<int()> percent) { this->updating_ = std::move(percent); }
  void set_backlight(light::LightState *l) { this->backlight_ = l; }
  void add_font(const std::string &key, font::Font *f) { this->fonts_[key] = f; }

  // Every input ends in one of these.
  void turn(int steps);
  void press();
  void swipe(Swipe dir);
  void tap(int x, int y);
  void touch_event(lv_event_code_t code);

#ifdef USE_SONOS_DIAL_UI_DEBUG
  void set_debug_base(web_server_base::WebServerBase *b) { this->debug_base_ = b; }
  // On the httpd task.
  void debug_request(const std::string &query);
  // Rows y to y + SHOT_ROWS - 1 of the screen, as the display takes them
  // (RGB565, high byte first). Free it.
  static constexpr int SHOT_ROWS = 16;
  uint16_t *debug_shot(int y);
#endif

 protected:
  // What the room and its group do now, from the controller.
  struct View {
    enum Kind : uint8_t { NO_ROOM, OFFLINE, NOTHING, TV, LINE_IN, MEDIA } kind{NO_ROOM};
    std::string room, label, coordinator;
    std::string title, sub, art_url;
    bool playing{false}, can_pause{false}, can_next{false}, can_previous{false};
    int members{0};       // visible rooms in the group
    int room_volume{-1};  // -1 = not known, or it cannot change
    int group_volume{-1};
    bool room_fixed{false}, group_fixed{false};  // it cannot change
    bool reading{false};    // a new group: what it plays is not known yet
    bool not_found{false};  // the room is in no Sonos system that is here
    bool alarm{false};
    std::string alarm_time, alarm_room;
  };

  const lv_font_t *f_(const char *key);
  lv_obj_t *screen_(lv_obj_t *parent);
  void build_();
  void read_state_();
  std::string room_id_() const;
  Screen pick_screen_() const;
  void render_();
  void render_home_();
  void render_favorites_();
  void render_qr_(Screen s);
  void render_message_();
  void render_alarm_();
  void render_idle_();
  void set_tile_(lv_obj_t *box, lv_obj_t *image, lv_obj_t *icon, const lv_image_dsc_t *art, const char *glyph,
                 uint32_t color_from);
  void input_();
  void go_(Screen s);
  void toggle_play_();
  void play_favorite_();
  void snooze_();
  void stop_alarm_();
  void note_(const std::string &text);
  void check_memory_();
  void select_(int index);
  void keep_selected_();
  void set_dim_(bool dim);
  int update_percent_() const { return this->updating_ == nullptr ? -1 : this->updating_(); }
  bool group_target_() const;
  std::string target_() const;
  int volume_() const;
  bool may_send_(const char *what);
  int favorite_count_() const { return this->favs_.size() + 1; }  // and Settings
  bool nothing_plays_() const { return !this->view_.playing; }

  sonos::SonosComponent *sonos_{nullptr};
  panel_settings::PanelSettings *settings_{nullptr};
  dial_art::DialArt *art_{nullptr};
  time::RealTimeClock *time_{nullptr};
  lvgl::LvPageType *page_{nullptr};
  sensor::Sensor *ring_{nullptr};
  binary_sensor::BinarySensor *press_{nullptr};
  light::LightState *backlight_{nullptr};
  std::function<int()> updating_;
  std::map<std::string, font::Font *> fonts_;

  View view_;
  // The list keeps the items alive; favs_ points into it.
  ::sonos_core::FavoriteList fav_list_;
  std::vector<::sonos_core::FavoriteRow> favs_;  // and the inputs
  uint32_t favs_hash_{0};
  int favs_more_{0};  // these did not fit in the RAM
  bool favs_short_{false};  // a part of the list is missing, for lack of RAM

  bool stale_{true};   // read the state again
  bool redraw_{true};  // draw again, from view_
  Screen place_{Screen::HOME};
  Screen shown_{Screen::MESSAGE};
  int index_{0};               // in favorites
  std::string selected_;       // the one at index_: household and id, "" = Settings
  bool other_target_{false};   // the label tap: not the target of the setting
  uint32_t last_input_{0};
  uint32_t last_read_{0};
  uint32_t last_tick_{0};
  uint32_t offline_since_{0};  // no WiFi since, 0 = WiFi
  bool was_online_{false};     // since the boot
  uint32_t reading_since_{0};  // the old song shows for the new group since, 0 = it does not
  bool art_off_{false}, favorite_art_off_{false};  // for lack of RAM
  bool in_use_{false};
  bool art_waits_{false};  // as set_in_use() has it
  bool dimmed_{false};
  int ring_at_{0};
  // The volume that the ring asked for, until the speaker reports it.
  int asked_volume_{-1};
  std::string asked_for_;  // the target_() of then
  uint32_t turned_at_{0};
  bool number_{false};  // the number over the art
  std::string note_text_;
  uint32_t note_until_{0};
  int touch_x_{0}, touch_y_{0};

  lv_obj_t *home_{nullptr}, *favorites_{nullptr}, *qr_{nullptr}, *alarm_{nullptr}, *message_{nullptr}, *idle_{nullptr};
  struct {
    lv_obj_t *arc, *label, *tile, *image, *icon, *cover, *number, *paused, *title, *artist, *volume, *volume_icon;
  } h_{};
  struct Tile {
    lv_obj_t *box, *image, *icon;
  };
  Tile f_prev_{}, f_now_{}, f_next_{};
  lv_obj_t *f_name_{nullptr}, *f_count_{nullptr};
  lv_obj_t *q_card_{nullptr}, *q_code_{nullptr}, *q_text_{nullptr}, *q_ip_{nullptr};
  std::string q_shown_;
  lv_obj_t *a_time_{nullptr}, *a_room_{nullptr};
  lv_obj_t *m_circle_{nullptr}, *m_icon_{nullptr}, *m_title_{nullptr}, *m_text_{nullptr};
  lv_obj_t *i_time_{nullptr}, *i_date_{nullptr};

#ifdef USE_SONOS_DIAL_UI_DEBUG
  void run_debug_();
  void on_flush_(lv_event_t *e);
  web_server_base::WebServerBase *debug_base_{nullptr};
  Mutex debug_lock_;
  std::vector<std::string> debug_queue_;
  std::string debug_room_;  // a room uuid in place of the setting
  std::string debug_label_;  // and its name, until the list of the rooms is read
  std::string demo_;       // a state that the speakers do not have now
  uint32_t dry_until_{0};  // until then, commands are only logged
  SemaphoreHandle_t shot_done_{nullptr};
  std::atomic<int> shot_y_{-1};
  int shot_rows_{0};
  uint16_t *shot_{nullptr};
#endif
};

}  // namespace esphome::sonos_dial_ui
