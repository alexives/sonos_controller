// The speakers of the Dial tests, and what the tests read from the screen.
#pragma once

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "esphome/components/dial_art/dial_art.h"
#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/ui_test/ui_test.h"
#include "esphome/core/application.h"

namespace dial {

using esphome::ui_test::t;

// How much of new firmware is installed, in percent, or -1 with no install.
inline std::atomic<int> updating{-1};

// The Dial's room (default_room in dial-ui-test.yaml) and another in its group.
inline const std::string K = "RINCON_K", B = "RINCON_B";
inline const std::string HOUSE = "Sonos_H1";

// The icons and colors of the screens.
inline const char *const PAUSE_ICON = "\U000F03E4", *const MUSIC_ICON = "\U000F0387",
                        *const MUSIC_OFF_ICON = "\U000F038A", *const TV_ICON = "\U000F0502",
                        *const LINE_IN_ICON = "\U000F0025", *const COG_ICON = "\U000F0493";
constexpr uint32_t WHITE = 0xFFFFFF, YELLOW = 0xFFD36B, MINT = 0x6FE3B5, MUTED = 0xAEB6D9, TRACK = 0x3A4580;

// Home with everything that the speakers report at the start.
inline bool home() {
  return t->until([] {
    return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1 && t->shown("Ann") == 1 && t->shown("20") == 1;
  });
}

// For a check that nothing happens: time for the screen to change.
// real time: not looked at yet
inline void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(400)); }

// As t->until(), but less than the 8 s after which the Dial goes home by itself:
// a screen that did not close must not pass as closed.
// real time: not looked at yet
inline bool soon(const std::function<bool()> &ok) {
  const auto start = std::chrono::steady_clock::now();
  return t->until(ok) && std::chrono::steady_clock::now() - start < std::chrono::seconds(5);
}

inline bool see(const std::string &text) {
  return soon([&] { return t->shown(text) == 1; });
}

inline bool gone(const std::string &text) {
  return soon([&] { return t->shown(text) == 0; });
}

inline void change(const std::function<void(esphome::panel_settings::Values &)> &fn) {
  t->on_main([&] { esphome::panel_settings::global_panel_settings->change(fn); });
}

inline void swipe_up() { t->drag(120, 180, 120, 60); }
inline void swipe_down() { t->drag(120, 60, 120, 180); }
inline void swipe_left() { t->drag(180, 120, 60, 120); }
inline void swipe_right() { t->drag(60, 120, 180, 120); }

inline void find_class(lv_obj_t *o, const lv_obj_class_t *type, std::vector<lv_obj_t *> &out) {
  if (lv_obj_is_hidden(o))
    return;
  if (lv_obj_check_type(o, type))
    out.push_back(o);
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    find_class(lv_obj_get_child(o, i), type, out);
}

// The widgets of this kind on the screen. Main loop only.
inline std::vector<lv_obj_t *> widgets(const lv_obj_class_t *type) {
  std::vector<lv_obj_t *> out;
  find_class(lv_screen_active(), type, out);
  return out;
}

inline uint32_t rgb(lv_color_t c) { return (c.red << 16) | (c.green << 8) | c.blue; }

// The volume ring of home: its value, its color, and if it draws at all.
struct Arc {
  int value{-1};
  uint32_t color{0};
  bool drawn{false};
};

inline Arc arc() {
  Arc out;
  t->on_main([&] {
    for (lv_obj_t *o : widgets(&lv_arc_class))
      out = {(int) lv_arc_get_value(o), rgb(lv_obj_get_style_arc_color(o, LV_PART_INDICATOR)),
             lv_obj_get_style_arc_opa(o, LV_PART_INDICATOR) != LV_OPA_TRANSP};
  });
  return out;
}

inline bool ring(int value, uint32_t color) {
  return t->until([&] {
    const Arc a = arc();
    return a.value == value && a.color == color;
  });
}

inline lv_obj_t *label(lv_obj_t *o, const std::string &text) {
  if (lv_obj_is_hidden(o))
    return nullptr;
  if (lv_obj_check_type(o, &lv_label_class) && text == lv_label_get_text(o))
    return o;
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    if (lv_obj_t *found = label(lv_obj_get_child(o, i), text))
      return found;
  return nullptr;
}

// The text color of the label with this text, or 0 when none shows.
inline uint32_t color_of(const std::string &text) {
  uint32_t out = 0;
  t->on_main([&] {
    if (lv_obj_t *o = label(lv_screen_active(), text))
      out = rgb(lv_obj_get_style_text_color(o, LV_PART_MAIN));
  });
  return out;
}

// The pictures that show, by their x position, with the source of each.
inline std::vector<std::pair<int, const void *>> images() {
  std::vector<std::pair<int, const void *>> out;
  t->on_main([&] {
    lv_obj_update_layout(lv_screen_active());
    for (lv_obj_t *o : widgets(&lv_image_class))
      out.emplace_back(lv_obj_get_x(o), lv_image_get_src(o));
  });
  return out;
}

// A picture of one color (RGB565) for a url.
inline void give_picture(const std::string &url, uint16_t color) {
  using esphome::dial_art::DialArt;
  t->on_main([&] {
    esphome::dial_art::global_dial_art->set_picture(url, std::vector<uint16_t>(DialArt::SIZE * DialArt::SIZE, color));
  });
}

inline const void *picture_of(const std::string &url) {
  const void *out = nullptr;
  t->on_main([&] { out = esphome::dial_art::global_dial_art->favorite(url); });
  return out;
}

// The brightness that the backlight goes to.
inline float brightness() {
  float out = -1;
  t->on_main([&] { out = esphome::App.get_lights()[0]->remote_values.get_brightness(); });
  return out;
}

// Changes what the Dial's room plays, and sends the event.
inline void playing(const std::function<void(fake::Speaker &)> &fn) {
  t->net.with(K, fn);
  t->net.play_track(K, 0);
}

// The Dial's room stops and has nothing to play.
inline void play_nothing() {
  t->net.with(K, [](fake::Speaker &s) {
    s.uri.clear();
    s.queue.clear();
  });
  t->on_main([] { t->sonos()->controller().stop_playback(K); });
}

}  // namespace dial
