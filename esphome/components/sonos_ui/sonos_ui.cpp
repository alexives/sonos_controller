// The panel's LVGL pages. Layout, sizes and colors: the approved mockups
// (canvas Main.dc.html).
#include "sonos_ui.h"

#include <algorithm>
#include <cmath>
#include <random>

#include <esp_heap_caps.h>
#ifdef USE_SONOS_UI_DEBUG
#include <esp_system.h>
#include <nvs_flash.h>
#endif

#include "esphome/components/network/util.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include "icons.h"

namespace esphome::sonos_ui {

static const char *const TAG = "sonos_ui";
namespace core = ::sonos_core;
using core::GroupState;
using core::RoomState;
using core::State;

// Night candy colors (kitchen panel, mockups section 4).
static const uint32_t BG = 0x0E1433, CARD = 0x1B2350, MEMBER = 0x26306A, GROUP_ROW = 0x5A68B8, TRACK = 0x3A4580,
                      MUTED = 0xAEB6D9, MUTED_CARD = 0xC9CFEA, WHITE = 0xFFFFFF, INK = 0x1C1E4A, LINE = 0x2E3765,
                      DIM_ROW = 0x212A5E, DIM_NAME = 0x8C94B8, NOW1 = 0x3A2E8C, NOW2 = 0x24307A, YELLOW = 0xFFD36B;
struct Grad {
  uint32_t a, b, ink;
};
static const Grad WARM{0xFFD36B, 0xFF9F6B, 0x2A1400}, MINT{0x6FE3B5, 0x5FE0E0, 0x03261C},
    CORAL{0xFF8FA3, 0xFFB36B, 0x2A0A12}, BLUEV{0x7FB2FF, 0xA78BFA, 0x0A1230};
static const Grad TILE_GRADS[] = {WARM, BLUEV, MINT, CORAL};
static const uint32_t DOTS[] = {0x7FB2FF, 0x6FE3B5, 0x5FE0E0, 0xFFB36B, 0xD6F07A, 0xFF8FA3, 0xC4A1FF, 0x9DB4FF};
static const int SNOOZE_MINUTES = 9;
static const uint32_t FAV_ART_RETRY_MS = 60 * 60 * 1000;
static const uint32_t MEMORY_RETRY_MS = 60 * 1000;  // a picture that had no RAM
static const uint32_t TASK_RETRY_MS = 5 * 1000;
static const uint32_t PHOTO_EVERY_MS = 60 * 1000;
// The addresses of the photos end 15 minutes after iCloud gave them.
static const uint32_t LIST_EVERY_MS = 12 * 60 * 1000;      // while photos load
static const uint32_t LIST_GOOD_MS = 14 * 60 * 1000;       // no address is used after that
static const uint32_t LIST_AGAIN_MS = 5 * 60 * 1000;       // the same as LIST_EVERY_MS, if they ended before their time
static const uint32_t ALBUM_EVERY_MS = 2 * 60 * 60 * 1000;  // while no photos load
static const uint32_t PICTURE_MS = 120 * 1000, FAV_ART_MS = 30 * 1000;  // the most that one may take
static const size_t FAV_ART_SLOTS = 70;

enum Kind : int {
  K_SETTINGS,
  K_GROUPS,
  K_FAVS,
  K_BACK,
  K_PREV,
  K_PLAY,
  K_NEXT,
  K_SHUFFLE,
  K_REPEAT,
  K_XFADE,
  K_VOL,
  K_VOL_PRESS,
  K_SLIDER_UP,
  K_ROW,
  K_MINI_PREV,
  K_MINI_PLAY,
  K_MINI_NEXT,
  K_MINI_VOL,
  K_MINI_VOL_PRESS,
  K_MEMBER_VOL,
  K_MEMBER_VOL_PRESS,
  K_REMOVE,
  K_ADD_TOGGLE,
  K_GROUP_ALL,
  K_CAND_ADD,
  K_FAV,
  K_SNOOZE,
  K_STOP_ALARM,
  K_ROW_FAVS,
  K_SAVER,
};

#ifdef USE_SONOS_UI_DEBUG
static const char *const KIND_NAMES[] = {
    "settings", "groups",   "favs",      "back",          "prev",        "play",       "next",
    "shuffle",  "repeat",   "xfade",     "vol",           "vol_press",   "slider_up",  "row",
    "mini_prev", "mini_play", "mini_next", "mini_vol",    "mini_vol_press", "member_vol", "member_vol_press",
    "remove",   "add_toggle", "group_all", "cand_add",    "fav",         "snooze",     "stop_alarm",
    "row_favs", "saver",
};
#endif

// What NVS holds for the last selected room.
struct LastRoom {
  char uuid[48];
};

#ifdef USE_SONOS_UI_DEBUG
class DebugHandler : public AsyncWebHandler {
 public:
  explicit DebugHandler(SonosUi *ui) : ui_(ui) {}
  bool canHandle(AsyncWebServerRequest *request) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    return request->method() == HTTP_GET && request->url_to(buf) == "/ui";
  }
  void handleRequest(AsyncWebServerRequest *request) override {
    if (request->hasArg("idle")) {
      char buf[48];
      snprintf(buf, sizeof buf, "idle %u ms\n", (unsigned) lv_display_get_inactive_time(nullptr));
      request->send(200, "text/plain", buf);
      return;
    }
    if (request->hasArg("events")) {
      request->send(200, "text/plain", this->ui_->debug_events().c_str());
      return;
    }
    if (request->hasArg("token") || request->hasArg("password")) {
      // Development only: the sign-in token or password, for testing the
      // settings page.
      request->send(200, "text/plain", this->ui_->debug_secret(request->hasArg("password")).c_str());
      return;
    }
    std::string q;
    for (const char *k : {"factory_reset", "dry", "photo", "page", "row", "add", "alarm", "toast", "room", "demo", "tap", "drag", "saver"}) {
      if (request->hasParam(k))
        q += std::string(k) + "=" + request->arg(k).c_str() + "&";
    }
    this->ui_->debug_request(q);
    request->send(200, "text/plain", "ok\n");
  }

 protected:
  SonosUi *ui_;
};
#endif


// ---------------------------------------------------------------- helpers

static lv_obj_t *box(lv_obj_t *parent, int w, int h, int64_t bg = -1, int radius = 0) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_size(o, w, h);
  if (bg >= 0) {
    lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t) bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  }
  lv_obj_set_style_radius(o, radius, 0);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  // LVGL objects take touches by default: a plain box inside a button would
  // take the tap and the button would never see it.
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  return o;
}

static void flex(lv_obj_t *o, lv_flex_flow_t flow, int gap, lv_flex_align_t main = LV_FLEX_ALIGN_START,
                 lv_flex_align_t cross = LV_FLEX_ALIGN_CENTER) {
  lv_obj_set_layout(o, LV_LAYOUT_FLEX);
  lv_obj_set_flex_flow(o, flow);
  lv_obj_set_flex_align(o, main, cross, cross);
  lv_obj_set_style_pad_row(o, gap, 0);
  lv_obj_set_style_pad_column(o, gap, 0);
}

static void pad(lv_obj_t *o, int top, int right, int bottom, int left) {
  lv_obj_set_style_pad_top(o, top, 0);
  lv_obj_set_style_pad_right(o, right, 0);
  lv_obj_set_style_pad_bottom(o, bottom, 0);
  lv_obj_set_style_pad_left(o, left, 0);
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *s = "") {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_label_set_text(l, s);
  return l;
}

// The widest text of a message: the screen, less the edge of its box and 16 on each side.
static constexpr int TOAST_WIDTH = 404;

// One line with a fixed width that ends in "…" when too long.
static lv_obj_t *text_w(lv_obj_t *parent, const lv_font_t *f, uint32_t color, int width, const char *s = "") {
  lv_obj_t *l = text(parent, f, color, s);
  lv_obj_set_width(l, width);
  lv_obj_set_height(l, lv_font_get_line_height(f));
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
  return l;
}

static void set_text(lv_obj_t *l, const std::string &s) {
  const char *old = lv_label_get_text(l);
  if (old == nullptr || s != old)
    lv_label_set_text(l, s.c_str());
}

static void show(lv_obj_t *o, bool on) {
  if (on)
    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void set_color(lv_obj_t *o, uint32_t c) { lv_obj_set_style_text_color(o, lv_color_hex(c), 0); }

static void set_grad(lv_obj_t *o, uint32_t a, uint32_t b, lv_grad_dir_t dir = LV_GRAD_DIR_HOR) {
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(o, lv_color_hex(a), 0);
  lv_obj_set_style_bg_grad_color(o, lv_color_hex(b), 0);
  lv_obj_set_style_bg_grad_dir(o, a == b ? LV_GRAD_DIR_NONE : dir, 0);
}
static void set_grad(lv_obj_t *o, const Grad &g) { set_grad(o, g.a, g.b); }
static void set_fill(lv_obj_t *o, uint32_t c) { set_grad(o, c, c); }

static lv_obj_t *button(lv_obj_t *parent, int w, int h, uint32_t bg, int radius) {
  lv_obj_t *b = box(parent, w, h, bg, radius);
  lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_color_filter_dsc(b, &lv_color_filter_shade, LV_STATE_PRESSED);
  lv_obj_set_style_color_filter_opa(b, LV_OPA_20, LV_STATE_PRESSED);
  flex(b, LV_FLEX_FLOW_ROW, 8, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  return b;
}

// A round icon button.
static lv_obj_t *icon_button(lv_obj_t *parent, int size, uint32_t bg, const lv_font_t *icon_font, const char *icon,
                             uint32_t fg) {
  lv_obj_t *b = button(parent, size, size, bg, size / 2);
  text(b, icon_font, fg, icon);
  return b;
}

// A slider as drawn in the mockups: a thin track, a filled part and a
// white round knob with a ground-colored ring.
static lv_obj_t *slider(lv_obj_t *parent, int w, int track_h, int knob, lv_color_t track, lv_opa_t track_opa,
                        uint32_t fill) {
  lv_obj_t *s = lv_slider_create(parent);
  lv_obj_remove_style_all(s);
  lv_obj_set_size(s, w, track_h);
  lv_slider_set_range(s, 0, 100);
  lv_obj_set_style_bg_color(s, track, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s, track_opa, LV_PART_MAIN);
  lv_obj_set_style_radius(s, track_h / 2, LV_PART_MAIN);
  lv_obj_set_style_bg_color(s, lv_color_hex(fill), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_radius(s, track_h / 2, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(s, lv_color_hex(WHITE), LV_PART_KNOB);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
  lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
  lv_obj_set_style_border_color(s, lv_color_hex(BG), LV_PART_KNOB);
  lv_obj_set_style_border_width(s, 2, LV_PART_KNOB);
  int k = (knob - track_h) / 2;
  lv_obj_set_style_pad_all(s, k, LV_PART_KNOB);
  lv_obj_set_ext_click_area(s, 20);
  return s;
}

static lv_obj_t *spacer(lv_obj_t *parent) {
  lv_obj_t *o = box(parent, 1, 1);
  lv_obj_set_flex_grow(o, 1);
  return o;
}

// "07:00:00" -> "7:00" and "AM".
static void alarm_clock(const std::string &t, std::string &hm, std::string &ampm) {
  int h = 0, m = 0;
  sscanf(t.c_str(), "%d:%d", &h, &m);
  char buf[8];
  snprintf(buf, sizeof buf, "%d:%02d", h % 12 == 0 ? 12 : h % 12, m);
  hm = buf;
  ampm = h < 12 ? "AM" : "PM";
}

static uint32_t hsl(float h, float s, float l) {
  float c = (1 - fabsf(2 * l - 1)) * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = l - c / 2;
  float r = 0, g = 0, b = 0;
  if (h < 60) {
    r = c, g = x;
  } else if (h < 120) {
    r = x, g = c;
  } else if (h < 180) {
    g = c, b = x;
  } else if (h < 240) {
    g = x, b = c;
  } else if (h < 300) {
    r = x, b = c;
  } else {
    r = c, b = x;
  }
  auto ch = [m](float v) { return (uint32_t) lroundf((v + m) * 255); };
  return (ch(r) << 16) | (ch(g) << 8) | ch(b);
}

// A name or password in a WiFi QR code: these signs end a field there unless
// a backslash comes before them.
static std::string qr_escape(const std::string &s) {
  std::string out;
  for (char c : s) {
    if (strchr("\\;,:\"", c) != nullptr)
      out += '\\';
    out += c;
  }
  return out;
}

// The written state of a group, as on the prototype.
struct Info {
  enum Kind { OFFLINE, IDLE, TV, LINE_IN, MEDIA } kind;
  bool paused;
  std::string title, sub, word, row;
};

static Info info_of(const State &s, const GroupState &g, const std::string &name) {
  Info i{};
  const RoomState *coord = s.room(g.coordinator);
  if (coord != nullptr && !coord->online) {
    i.kind = Info::OFFLINE;
    i.title = coord->label + " is offline";
    i.sub = "Check that it has power and WiFi.";
    i.word = i.row = "Offline";
    return i;
  }
  bool nothing = g.source == core::Source::NONE ||
                 (g.play_state != core::PlayState::PLAYING && g.title.empty() && g.station.empty());
  if (nothing) {
    i.kind = Info::IDLE;
    i.title = "Nothing playing";
    i.sub = "Pick a favorite to start";
    i.word = "Nothing playing";
    i.row = "Idle";
    return i;
  }
  i.paused = g.play_state != core::PlayState::PLAYING && g.play_state != core::PlayState::TRANSITIONING;
  std::string row_title;
  if (g.source == core::Source::TV) {
    i.kind = Info::TV;
    i.title = "TV";
    i.sub = name;
    i.word = i.paused ? "Paused" : "TV";
    row_title = "TV";
  } else if (g.source == core::Source::LINE_IN) {
    i.kind = Info::LINE_IN;
    i.title = !g.station.empty() ? core::strip_emoji(g.station) : (coord ? coord->label : "Line-in");
    i.sub = "Line-in";
    i.word = i.paused ? "Paused" : "Line-in";
    row_title = "Line-in";
  } else {
    i.kind = Info::MEDIA;
    i.title = !g.title.empty() ? g.title : g.station;
    if (g.source == core::Source::STREAM) {
      const core::Favorite *f = s.favorite(g.playing_favorite);
      if (!g.station.empty() && g.station != i.title)
        i.sub = g.station;
      else
        i.sub = std::string(f != nullptr && !f->description.empty() ? f->description : "Radio") + " \xC2\xB7 Live";
    } else {
      i.sub = !g.artist.empty() ? g.artist : g.album;
    }
    i.word = i.paused ? "Paused" : "Playing";
    row_title = i.title;
  }
  i.row = std::string(i.paused ? "Paused" : "Playing") + " \xC2\xB7 " + row_title;
  return i;
}

// Members with a volume slider: online, not fixed, volume readable.
static int variable_members(const State &s, const GroupState &g) {
  int n = 0;
  for (const auto &m : g.members) {
    const RoomState *r = s.room(m);
    n += r != nullptr && r->online && !r->fixed_volume && r->volume_available;
  }
  return n;
}

// ---------------------------------------------------------------- setup

const lv_font_t *SonosUi::f_(const char *key) {
  auto it = this->fonts_.find(key);
  if (it == this->fonts_.end()) {
    ESP_LOGE(TAG, "Font %s missing", key);
    return LV_FONT_DEFAULT;
  }
  return it->second->get_lv_font();
}

static void event_cb(lv_event_t *e) {
  auto *d = static_cast<SonosUi::EventData *>(lv_event_get_user_data(e));
  d->ui->handle_(d->kind, d->index, e);
}

void SonosUi::on_(lv_obj_t *obj, int kind, int index, std::deque<EventData> &store, lv_event_code_t code) {
  store.push_back({this, kind, index});
  lv_obj_add_event_cb(obj, event_cb, code, &store.back());
}

void SonosUi::setup() {
  this->boot_ms_ = millis();
  if (this->pages_.size() < 5) {
    ESP_LOGE(TAG, "Needs 5 pages");
    this->mark_failed();
    return;
  }
  this->build_home_();
  this->build_static_pages_();
  this->build_overlay_();

  // The last selected room, kept across restarts. A default room picked on
  // the settings page wins at start.
  this->last_room_pref_ = global_preferences->make_preference<LastRoom>(fnv1_hash("sonos_ui_last_room"), true);
  LastRoom lr{};
  if (this->last_room_pref_.load(&lr)) {
    lr.uuid[sizeof lr.uuid - 1] = 0;
    this->sel_room_ = this->last_room_saved_ = lr.uuid;
    ESP_LOGI(TAG, "Last selected room: %s", lr.uuid);
    this->note_(std::string("boot: last room ") + lr.uuid);
  } else {
    this->note_("boot: no last room");
  }
  if (this->settings_ != nullptr && !this->settings_->default_room().empty())
    this->sel_room_ = this->settings_->default_room();

#ifdef USE_SONOS_UI_DEBUG
  // A second pointer for /ui?tap= and /ui?drag=: presses go through LVGL's
  // own hit test, as a finger does.
  this->tap_indev_ = lv_indev_create();
  lv_indev_set_type(this->tap_indev_, LV_INDEV_TYPE_POINTER);
  lv_indev_set_user_data(this->tap_indev_, this);
  lv_indev_set_read_cb(this->tap_indev_, [](lv_indev_t *indev, lv_indev_data_t *data) {
    static_cast<SonosUi *>(lv_indev_get_user_data(indev))->debug_indev_read_(data);
  });
#endif

  auto mark = [this](core::Change kind) {
    this->sonos_->add_on_change_callback(kind, [this, kind](const std::string &id, const std::string &text) {
      switch (kind) {
        case core::Change::TOPOLOGY:
          this->dirty_home_ = this->dirty_groups_ = this->dirty_favs_ = this->dirty_settings_ = true;
          this->dirty_alarm_ = true;
          break;
        case core::Change::GROUP:
          this->dirty_home_ = this->dirty_groups_ = this->dirty_favs_ = this->dirty_alarm_ = true;
          break;
        case core::Change::ROOM_VOLUME:
          this->dirty_groups_ = this->dirty_home_ = true;
          break;
        case core::Change::FAVORITES:
          this->dirty_favs_ = this->dirty_home_ = true;
          break;
        case core::Change::ALARM_STARTED:
        case core::Change::ALARM_ENDED:
          this->dirty_alarm_ = true;
          break;
        case core::Change::COMMAND_FAILED:
          this->toast_("Did not work: " + text.substr(text.find(':') == std::string::npos ? 0 : text.find(':') + 2));
          this->dirty_home_ = this->dirty_groups_ = true;
          break;
      }
    });
  };
  for (auto k : {core::Change::TOPOLOGY, core::Change::GROUP, core::Change::ROOM_VOLUME, core::Change::FAVORITES,
                 core::Change::ALARM_STARTED, core::Change::ALARM_ENDED, core::Change::COMMAND_FAILED})
    mark(k);
  if (this->settings_ != nullptr)
    this->settings_->add_on_change_callback([this]() {
      this->dirty_home_ = this->dirty_groups_ = this->dirty_favs_ = this->dirty_settings_ = true;
    });

  this->fav_art_.resize(FAV_ART_SLOTS);
  this->show_page_(HOME);
}

void SonosUi::dump_config() {
  ESP_LOGCONFIG(TAG, "Sonos UI: %u fonts, %u favorite art slots", (unsigned) this->fonts_.size(),
                (unsigned) this->fav_art_.size());
}

void SonosUi::show_page_(Page p) {
  this->page_now_ = p;
  this->last_action_ = millis();
  this->lvgl_->show_page(p, LV_SCREEN_LOAD_ANIM_NONE, 0);
  if (p == GROUPS)
    this->dirty_groups_ = true;
  if (p == FAVORITES)
    this->dirty_favs_ = true;
  if (p == SETTINGS)
    this->dirty_settings_ = true;
}

// Back pill and page title, as on Groups and Favorites.
static lv_obj_t *header(SonosUi *ui, lv_obj_t *page, const lv_font_t *f20, const lv_font_t *i24, const lv_font_t *f28,
                        const char *title, lv_obj_t **back) {
  lv_obj_t *row = box(page, LV_PCT(100), 56);
  flex(row, LV_FLEX_FLOW_ROW, 16);
  lv_obj_t *b = button(row, LV_SIZE_CONTENT, 56, WHITE, 28);
  pad(b, 0, 20, 0, 14);
  lv_obj_set_style_pad_column(b, 6, 0);
  text(b, i24, BG, ICON_BACK);
  text(b, f20, BG, "Home");
  *back = b;
  lv_obj_t *col = box(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  flex(col, LV_FLEX_FLOW_COLUMN, 0, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
  text(col, f28, WHITE, title);
  return col;
}

static lv_obj_t *page_column(lv_obj_t *page, int top, int bottom, int gap) {
  lv_obj_set_style_bg_color(page, lv_color_hex(BG), 0);
  lv_obj_t *c = box(page, 480, 800);
  pad(c, top, 20, bottom, 20);
  flex(c, LV_FLEX_FLOW_COLUMN, gap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  return c;
}

void SonosUi::build_home_() {
  lv_obj_t *c = page_column(this->page_(HOME), 20, 20, 12);
  auto &h = this->h_;

  lv_obj_t *top = box(c, 440, 52);
  flex(top, LV_FLEX_FLOW_ROW, 0, LV_FLEX_ALIGN_SPACE_BETWEEN);
  h.clock = text(top, this->f_("f26s"), WHITE, "");
  lv_obj_t *gear = icon_button(top, 52, CARD, this->f_("i26"), ICON_COG, WHITE);
  this->on_(gear, K_SETTINGS, 0, this->ev_static_);

  lv_obj_t *name_row = box(c, 440, 30);
  flex(name_row, LV_FLEX_FLOW_ROW, 12, LV_FLEX_ALIGN_SPACE_BETWEEN);
  h.name = text_w(name_row, this->f_("f24s"), WHITE, 280, "");
  lv_obj_set_flex_grow(h.name, 1);
  h.chip = box(name_row, LV_SIZE_CONTENT, 30, TRACK, 15);
  pad(h.chip, 0, 14, 0, 14);
  flex(h.chip, LV_FLEX_FLOW_ROW, 0, LV_FLEX_ALIGN_CENTER);
  h.chip_text = text(h.chip, this->f_("f16s"), WHITE, "");

  h.art_box = box(c, 256, 256, CARD, 28);
  lv_obj_set_style_clip_corner(h.art_box, true, 0);
  lv_obj_set_style_margin_left(h.art_box, (440 - 256) / 2, 0);
  h.art_img = lv_image_create(h.art_box);
  lv_obj_center(h.art_img);
  h.art_icon = text(h.art_box, this->f_("i88"), MUTED, ICON_MUSIC);
  lv_obj_center(h.art_icon);
  h.art_title = text(h.art_box, this->f_("f16s"), WHITE, "");
  lv_obj_set_width(h.art_title, 220);
  lv_label_set_long_mode(h.art_title, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_height(h.art_title, 40);
  lv_obj_align(h.art_title, LV_ALIGN_BOTTOM_LEFT, 18, -16);

  lv_obj_t *texts = box(c, 440, LV_SIZE_CONTENT);
  flex(texts, LV_FLEX_FLOW_COLUMN, 4, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
  h.title = text_w(texts, this->f_("f26s"), WHITE, 440, "");
  lv_obj_set_style_text_align(h.title, LV_TEXT_ALIGN_CENTER, 0);
  h.sub = text_w(texts, this->f_("f17m"), MUTED, 440, "");
  lv_obj_set_style_text_align(h.sub, LV_TEXT_ALIGN_CENTER, 0);

  h.transport = box(c, 440, 84);
  flex(h.transport, LV_FLEX_FLOW_ROW, 24, LV_FLEX_ALIGN_CENTER);
  h.prev = icon_button(h.transport, 64, WHITE, this->f_("i24"), ICON_PREV, INK);
  this->on_(h.prev, K_PREV, 0, this->ev_static_);
  h.play = button(h.transport, 84, 84, WARM.a, 42);
  set_grad(h.play, WARM);
  h.play_icon = text(h.play, this->f_("i34"), WARM.ink, ICON_PLAY);
  this->on_(h.play, K_PLAY, 0, this->ev_static_);
  h.next = icon_button(h.transport, 64, WHITE, this->f_("i24"), ICON_NEXT, INK);
  this->on_(h.next, K_NEXT, 0, this->ev_static_);

  h.pick_fav = button(c, 440, 72, WARM.a, 36);
  set_grad(h.pick_fav, WARM);
  lv_obj_set_style_pad_column(h.pick_fav, 10, 0);
  text(h.pick_fav, this->f_("i24"), WARM.ink, ICON_STAR);
  text(h.pick_fav, this->f_("f22s"), WARM.ink, "Play a favorite");
  this->on_(h.pick_fav, K_FAVS, 0, this->ev_static_);

  h.modes = box(c, 440, 44);
  flex(h.modes, LV_FLEX_FLOW_ROW, 10, LV_FLEX_ALIGN_CENTER);
  auto pill = [&](const char *icon, const char *label, int kind, lv_obj_t **label_out) {
    lv_obj_t *b = button(h.modes, LV_SIZE_CONTENT, 44, CARD, 22);
    pad(b, 0, 16, 0, 16);
    text(b, this->f_("i20"), WHITE, icon);
    lv_obj_t *l = text(b, this->f_("f16s"), WHITE, label);
    if (label_out != nullptr)
      *label_out = l;
    this->on_(b, kind, 0, this->ev_static_);
    return b;
  };
  h.shuffle = pill(ICON_SHUFFLE, "Shuffle", K_SHUFFLE, nullptr);
  h.repeat = pill(ICON_REPEAT, "Repeat", K_REPEAT, &h.repeat_text);
  h.xfade = pill(ICON_CROSSFADE, "Crossfade", K_XFADE, nullptr);

  h.vol_row = box(c, 440, 44);
  flex(h.vol_row, LV_FLEX_FLOW_ROW, 14);
  text(h.vol_row, this->f_("i26"), WHITE, ICON_VOLUME);
  h.vol = slider(h.vol_row, 300, 12, 32, lv_color_hex(WHITE), LV_OPA_20, YELLOW);
  lv_obj_set_flex_grow(h.vol, 1);
  this->on_(h.vol, K_VOL, 0, this->ev_static_, LV_EVENT_VALUE_CHANGED);
  this->on_(h.vol, K_VOL_PRESS, 0, this->ev_static_, LV_EVENT_PRESSED);
  this->on_(h.vol, K_SLIDER_UP, 0, this->ev_static_, LV_EVENT_RELEASED);
  this->on_(h.vol, K_SLIDER_UP, 0, this->ev_static_, LV_EVENT_PRESS_LOST);
  h.vol_num = text(h.vol_row, this->f_("n20"), WHITE, "");
  lv_obj_set_width(h.vol_num, 36);
  lv_obj_set_style_text_align(h.vol_num, LV_TEXT_ALIGN_RIGHT, 0);

  spacer(c);
  lv_obj_t *bottom = box(c, 440, 64);
  flex(bottom, LV_FLEX_FLOW_ROW, 12);
  lv_obj_t *groups = button(bottom, 214, 64, WHITE, 32);
  lv_obj_set_style_pad_column(groups, 10, 0);
  text(groups, this->f_("i24"), INK, ICON_SPEAKER);
  text(groups, this->f_("f20s"), INK, "Groups");
  this->on_(groups, K_GROUPS, 0, this->ev_static_);
  lv_obj_t *favs = button(bottom, 214, 64, WHITE, 32);
  lv_obj_set_style_pad_column(favs, 10, 0);
  text(favs, this->f_("i24"), INK, ICON_STAR);
  text(favs, this->f_("f20s"), INK, "Favorites");
  this->on_(favs, K_FAVS, 0, this->ev_static_);
}

static lv_obj_t *qr_card(lv_obj_t *parent, lv_obj_t **qr) {
  lv_obj_t *card = box(parent, 248, 248, WHITE, 28);
  lv_obj_set_style_margin_left(card, (440 - 248) / 2, 0);
  *qr = lv_qrcode_create(card);
  lv_qrcode_set_size(*qr, 220);
  lv_qrcode_set_dark_color(*qr, lv_color_hex(BG));
  lv_qrcode_set_light_color(*qr, lv_color_hex(WHITE));
  lv_obj_center(*qr);
  return card;
}

static lv_obj_t *info_row(lv_obj_t *card, bool first, int h, const lv_font_t *lf, const lv_font_t *vf,
                          const char *label) {
  lv_obj_t *row = box(card, 404, h);
  flex(row, LV_FLEX_FLOW_ROW, 8, LV_FLEX_ALIGN_SPACE_BETWEEN);
  if (!first) {
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(row, 2, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(LINE), 0);
  }
  text(row, lf, MUTED, label);
  lv_obj_t *v = text_w(row, vf, WHITE, 260, "");
  lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
  return v;
}

static lv_obj_t *wrap_text(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *s, bool center = true) {
  lv_obj_t *l = text(parent, f, color, s);
  lv_obj_set_width(l, 440);
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
  if (center)
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  return l;
}

void SonosUi::build_static_pages_() {
  // Groups: header and the list; rows are built in rebuild_groups_().
  {
    lv_obj_t *c = page_column(this->page_(GROUPS), 20, 0, 14);
    lv_obj_t *back;
    header(this, c, this->f_("f20s"), this->f_("i24"), this->f_("f28s"), "Groups", &back);
    this->on_(back, K_BACK, 0, this->ev_static_);
    this->groups_list_ = box(c, 440, 1);
    lv_obj_set_flex_grow(this->groups_list_, 1);
    lv_obj_add_flag(this->groups_list_, (lv_obj_flag_t) (LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_scroll_dir(this->groups_list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(this->groups_list_, LV_SCROLLBAR_MODE_OFF);
    pad(this->groups_list_, 0, 0, 20, 0);
    flex(this->groups_list_, LV_FLEX_FLOW_COLUMN, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  }
  // Favorites: header with "Plays on" and the tile grid.
  {
    lv_obj_t *c = page_column(this->page_(FAVORITES), 20, 0, 14);
    lv_obj_t *back;
    lv_obj_t *col = header(this, c, this->f_("f20s"), this->f_("i24"), this->f_("f28s"), "Favorites", &back);
    this->on_(back, K_BACK, 0, this->ev_static_);
    this->favs_title_sub_ = text_w(col, this->f_("f15m"), MUTED, 280, "");
    lv_obj_t *scroll = box(c, 440, 1);
    lv_obj_set_flex_grow(scroll, 1);
    lv_obj_add_flag(scroll, (lv_obj_flag_t) (LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_OFF);
    pad(scroll, 0, 0, 20, 0);
    this->favs_grid_ = scroll;
    flex(scroll, LV_FLEX_FLOW_ROW_WRAP, 12, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  }
  // Settings QR.
  {
    lv_obj_t *c = page_column(this->page_(SETTINGS), 20, 20, 14);
    lv_obj_t *back;
    header(this, c, this->f_("f20s"), this->f_("i24"), this->f_("f28s"), "Settings", &back);
    this->on_(back, K_BACK, 0, this->ev_static_);
    qr_card(c, &this->qr_settings_);
    wrap_text(c, this->f_("f21s"), WHITE, "Scan with your phone camera to open the settings page.");
    lv_obj_t *pill_row = box(c, 440, LV_SIZE_CONTENT);
    flex(pill_row, LV_FLEX_FLOW_ROW, 0, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *pill = box(pill_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT, CARD, 16);
    pad(pill, 8, 16, 8, 16);
    this->url_label_ = text(pill, this->f_("f18s"), WHITE, "");
    wrap_text(c, this->f_("f15m"), MUTED, "The code signs you in, so you do not need the password.");
    lv_obj_t *card = box(c, 440, LV_SIZE_CONTENT, CARD, 24);
    pad(card, 6, 18, 6, 18);
    flex(card, LV_FLEX_FLOW_COLUMN, 0);
    this->info_room_ = info_row(card, true, 42, this->f_("f17m"), this->f_("f17s"), "Default room");
    this->info_wifi_ = info_row(card, false, 42, this->f_("f17m"), this->f_("f17s"), "WiFi");
    lv_obj_t *ver = info_row(card, false, 42, this->f_("f17m"), this->f_("f17s"), "Version");
    lv_label_set_text(ver, this->version_.c_str());
  }
  // Setup (first boot).
  {
    lv_obj_t *c = page_column(this->page_(SETUP), 28, 20, 14);
    lv_obj_t *head = box(c, 440, LV_SIZE_CONTENT);
    flex(head, LV_FLEX_FLOW_COLUMN, 4, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    text(head, this->f_("f32s"), WHITE, "Set up this panel");
    text(head, this->f_("f17m"), MUTED, "It needs your home WiFi to find your speakers.");
    qr_card(c, &this->qr_setup_);
    wrap_text(c, this->f_("f21s"), WHITE, "1. Scan to join the panel's WiFi");
    lv_obj_t *card = box(c, 440, LV_SIZE_CONTENT, CARD, 24);
    pad(card, 6, 18, 6, 18);
    flex(card, LV_FLEX_FLOW_COLUMN, 0);
    this->setup_ssid_ = info_row(card, true, 50, this->f_("f17m"), this->f_("f21s"), "WiFi name");
    this->setup_pass_ = info_row(card, false, 50, this->f_("f17m"), this->f_("f21s"), "Password");
    wrap_text(c, this->f_("f18m"), WHITE, "2. Your phone opens a page. Pick your home WiFi and type its password.",
              false);
    wrap_text(c, this->f_("f15m"), MUTED,
              "Tap the gear on the panel to sign in to settings.", false);
  }
}

// Photos over every page, under the alarm and the toast. The first touch
// only closes it.
void SonosUi::build_saver_() {
  this->saver_ = box(lv_layer_top(), 480, 800, 0x000000);
  lv_obj_add_flag(this->saver_, LV_OBJ_FLAG_CLICKABLE);
  this->on_(this->saver_, K_SAVER, 0, this->ev_static_, LV_EVENT_PRESSED);
  this->saver_img_ = lv_image_create(this->saver_);
  lv_obj_center(this->saver_img_);
  show(this->saver_img_, false);
  // A dark fade at the bottom, so the clock reads on a light photo.
  lv_obj_t *shade = box(this->saver_, 480, 260, 0x000000);
  lv_obj_set_style_bg_opa(shade, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_grad_color(shade, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_grad_dir(shade, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(shade, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_main_opa(shade, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_grad_opa(shade, 190, 0);
  lv_obj_align(shade, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_t *col = box(this->saver_, 440, LV_SIZE_CONTENT);
  flex(col, LV_FLEX_FLOW_COLUMN, 2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_align(col, LV_ALIGN_BOTTOM_LEFT, 20, -28);
  lv_obj_t *t = box(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  flex(t, LV_FLEX_FLOW_ROW, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END);
  this->saver_clock_ = text(t, this->f_("d120"), WHITE, "");
  this->saver_ampm_ = text(t, this->f_("f36s"), WHITE, "");
  lv_obj_set_style_pad_bottom(this->saver_ampm_, 18, 0);
  this->saver_np_ = text_w(col, this->f_("f20s"), WHITE, 440, "");
  this->saver_offline_ = box(this->saver_, LV_SIZE_CONTENT, 34, CORAL.a, 17);
  pad(this->saver_offline_, 0, 14, 0, 14);
  flex(this->saver_offline_, LV_FLEX_FLOW_ROW, 0, LV_FLEX_ALIGN_CENTER);
  text(this->saver_offline_, this->f_("f16s"), CORAL.ink, "Offline");
  lv_obj_align(this->saver_offline_, LV_ALIGN_TOP_RIGHT, -20, 20);
  show(this->saver_offline_, false);
  show(this->saver_, false);
}

void SonosUi::build_overlay_() {
  this->build_saver_();
  lv_obj_t *top = lv_layer_top();
  this->alarm_ = box(top, 480, 800);
  set_grad(this->alarm_, NOW1, BG, LV_GRAD_DIR_VER);
  lv_obj_set_style_bg_main_stop(this->alarm_, 0, 0);
  lv_obj_set_style_bg_grad_stop(this->alarm_, 180, 0);
  lv_obj_add_flag(this->alarm_, LV_OBJ_FLAG_CLICKABLE);  // nothing below takes a touch
  pad(this->alarm_, 40, 24, 28, 24);
  flex(this->alarm_, LV_FLEX_FLOW_COLUMN, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
  lv_obj_t *icon = box(this->alarm_, 96, 96, WARM.a, 48);
  set_grad(icon, WARM);
  lv_obj_set_style_margin_top(icon, 24, 0);
  lv_obj_t *il = text(icon, this->f_("i56"), WARM.ink, ICON_ALARM);
  lv_obj_center(il);
  text(this->alarm_, this->f_("f22s"), MUTED_CARD, "Alarm");
  lv_obj_t *t = box(this->alarm_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  flex(t, LV_FLEX_FLOW_ROW, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END);
  this->alarm_time_ = text(t, this->f_("d120"), WHITE, "");
  this->alarm_ampm_ = text(t, this->f_("f36s"), WHITE, "");
  lv_obj_set_style_pad_bottom(this->alarm_ampm_, 18, 0);
  this->alarm_room_ = text_w(this->alarm_, this->f_("f26s"), WHITE, 432, "");
  lv_obj_set_style_text_align(this->alarm_room_, LV_TEXT_ALIGN_CENTER, 0);
  this->alarm_sub_ = text_w(this->alarm_, this->f_("f18m"), MUTED_CARD, 432, "");
  lv_obj_set_style_text_align(this->alarm_sub_, LV_TEXT_ALIGN_CENTER, 0);
  spacer(this->alarm_);
  lv_obj_t *snooze = button(this->alarm_, 432, 116, WARM.a, 40);
  set_grad(snooze, WARM);
  flex(snooze, LV_FLEX_FLOW_COLUMN, 2, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  text(snooze, this->f_("f36s"), WARM.ink, "Snooze");
  lv_obj_t *mins = text(snooze, this->f_("f18s"), WARM.ink, "9 minutes");
  lv_obj_set_style_opa(mins, 217, 0);
  this->on_(snooze, K_SNOOZE, 0, this->ev_static_);
  lv_obj_t *stop = button(this->alarm_, 432, 84, WHITE, 34);
  lv_obj_set_style_margin_top(stop, 6, 0);
  text(stop, this->f_("f30s"), INK, "Stop");
  this->on_(stop, K_STOP_ALARM, 0, this->ev_static_);
  show(this->alarm_, false);

  this->toast_box_ = box(top, LV_SIZE_CONTENT, LV_SIZE_CONTENT, WHITE, 24);
  pad(this->toast_box_, 12, 22, 12, 22);
  this->toast_text_ = text_w(this->toast_box_, this->f_("f18s"), BG, TOAST_WIDTH);
  lv_obj_align(this->toast_box_, LV_ALIGN_BOTTOM_MID, 0, -100);
  show(this->toast_box_, false);
}

// ---------------------------------------------------------------- state

const GroupState *SonosUi::selected_(const State &s) const {
  const GroupState *g = s.group_of_room(this->sel_room_);
  if (g != nullptr && !g->hidden)
    return g;
  if (this->settings_ != nullptr) {
    g = s.group_of_room(this->settings_->default_room());
    if (g != nullptr && !g->hidden)
      return g;
  }
  for (const auto &gr : s.groups)
    if (!gr.hidden)
      return &gr;
  return nullptr;
}

std::string SonosUi::group_name_(const State &s, const GroupState &g) const {
  std::vector<std::string> names;
  for (const auto &m : g.members) {
    const RoomState *r = s.room(m);
    if (r != nullptr && !r->hidden)
      names.push_back(r->label);
  }
  if (names.empty())
    return g.display_name;
  if (names.size() == 1)
    return names[0];
  if (names.size() == 2)
    return names[0] + " + " + names[1];
  return names[0] + " + " + std::to_string(names.size() - 1);
}

void SonosUi::toast_(const std::string &t) {
  // As wide as the text, but never wider than the screen: the start always shows.
  lv_point_t size;
  lv_text_get_size(&size, t.c_str(), this->f_("f18s"), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  lv_obj_set_width(this->toast_text_, std::min<int>(size.x, TOAST_WIDTH));
  set_text(this->toast_text_, t);
  show(this->toast_box_, true);
  lv_obj_move_foreground(this->toast_box_);
  this->toast_until_ = millis() + 2500;
}

void SonosUi::load_art_(const std::string &url) {
  if (url == this->art_url_)
    return;
  this->art_url_ = url;
  this->art_ok_ = false;
  this->art_failed_ = false;
  this->art_wanted_ = !url.empty();
  this->art_at_ = 0;
  // It goes before a photo or a favorite, which get another turn.
  if (this->loader_.busy() && (this->job_ == PictureJob::HOME_ART || this->art_wanted_))
    this->loader_.stop();
  if (url.empty() && this->job_ != PictureJob::HOME_ART)
    this->art_.release();
}

// ---------------------------------------------------------------- pictures

bool SonosUi::start_(PictureJob job, Picture &image, const std::string &url, uint32_t limit_ms) {
  if (!this->loader_.start(&image, url, limit_ms)) {
    this->no_task_at_ = millis() | 1;
    return false;
  }
  this->job_ = job;
  return true;
}

// Only loop() calls this. The end of a picture only notes the result.
void SonosUi::start_picture_(uint32_t now) {
  if (this->loader_.busy() || (this->no_task_at_ != 0 && now - this->no_task_at_ < TASK_RETRY_MS))
    return;
  this->no_task_at_ = 0;
  // It waited too long, for the WiFi or for memory.
  if (!this->photo_wanted_.empty() && !this->list_good_()) {
    this->photo_wanted_.clear();
    this->last_photo_ = 0;  // another one as soon as there is a new list
  }
  if (this->art_wanted_ && (this->art_at_ == 0 || (int32_t) (now - this->art_at_) >= 0)) {
    if (this->start_(PictureJob::HOME_ART, this->art_, this->art_url_, PICTURE_MS))
      this->art_wanted_ = false;
    return;
  }
  if (!this->photo_wanted_.empty() && !this->album_busy_) {
    this->start_(PictureJob::PHOTO, this->photo_, this->photo_wanted_, PICTURE_MS);
    return;
  }
  const int slot = this->next_fav_art_();
  if (slot >= 0 && this->start_(PictureJob::FAVORITE, this->fav_picture_,
                                 std::string(this->fav_art_[slot].url.c_str()), FAV_ART_MS))
    this->job_slot_ = slot;
}

// The pictures on the screen first, then in the order of the page.
int SonosUi::next_fav_art_() const {
  int next = -1;
  for (size_t t = 0; t < this->fav_tile_slot_.size(); t++) {
    const int slot = this->fav_tile_slot_[t];
    if (slot < 0 || this->fav_art_[slot].ok)
      continue;
    const FavArt &art = this->fav_art_[slot];
    // A second try only while somebody looks at the page.
    if (art.failed && (this->page_now_ != FAVORITES || millis() - art.failed_at < art.wait))
      continue;
    // Two TLS connections run out of internal DMA memory.
    if (this->album_busy_ && art.url.rfind("https:", 0) == 0)
      continue;
    if (this->page_now_ == FAVORITES && lv_obj_is_visible(this->fav_tile_art_[t]))
      return slot;
    if (next < 0)
      next = slot;
  }
  return next;
}

void SonosUi::picture_done_(PictureResult result) {
  const PictureJob job = this->job_;
  this->job_ = PictureJob::NONE;
  if (job == PictureJob::HOME_ART)
    this->art_done_(result);
  else if (job == PictureJob::PHOTO)
    this->photo_done_(result);
  else if (job == PictureJob::FAVORITE)
    this->fav_art_done_(this->job_slot_, result);
}

void SonosUi::art_done_(PictureResult result) {
  if (result == PictureResult::STOPPED) {
    // The art changed in the meantime.
    if (this->art_url_.empty())
      this->art_.release();
    return;
  }
  if (result == PictureResult::NO_MEMORY) {
    ESP_LOGW(TAG, "Album art: no memory; again in 1 min");
    this->art_wanted_ = true;
    this->art_at_ = (millis() + MEMORY_RETRY_MS) | 1;
    return;
  }
  this->art_ok_ = result == PictureResult::LOADED;
  this->art_failed_ = !this->art_ok_;
  if (this->art_ok_)
    lv_image_set_src(this->h_.art_img, this->art_.get_lv_image_dsc());
  else
    ESP_LOGW(TAG, "Album art failed: %s (%s)", this->loader_.error().c_str(), picture_host(this->art_url_).c_str());
  this->dirty_home_ = true;
}

void SonosUi::photo_done_(PictureResult result) {
  // It starts again if only something else had to go first.
  if (result == PictureResult::STOPPED)
    return;
  this->photo_wanted_.clear();
  if (result == PictureResult::LOADED) {
    this->photo_errors_ = 0;
    this->photos_refused_ = 0;
    this->photo_retry_ms_ = 60000;
    this->list_gave_photo_ = true;
    this->list_ended_ = false;
    this->album_broken_ = false;
    this->photo_shown_ = true;
    lv_image_set_src(this->saver_img_, this->photo_.get_lv_image_dsc());
    show(this->saver_img_, true);
    return;
  }
  if (result == PictureResult::NO_MEMORY) {
    ESP_LOGW(TAG, "Photo: no memory");  // the next one comes in its turn
    return;
  }
  // No URL in the log: photo links open the album's photos.
  ESP_LOGW(TAG, "Photo download failed: %s", this->loader_.error().c_str());
  ++this->photo_errors_;
  // iCloud says 410 for an address that is too old. After two in a row the
  // list is read again, also before its time. Not for a new list that gave no
  // photo yet: another one would not help.
  const bool refused = this->loader_.error() == "HTTP 410" || this->loader_.error() == "HTTP 403";
  this->photos_refused_ = refused ? this->photos_refused_ + 1 : 0;
  if (this->photos_refused_ >= 2 && (this->list_gave_photo_ || millis() - this->list_at_ > LIST_AGAIN_MS))
    this->list_ended_ = true;
  // An album whose photos do not load: no screensaver, the screen dims. If
  // only the list ended, the photo stays until the next list.
  if (this->photo_errors_ >= 5 && !this->album_broken_ && !this->list_ended_) {
    ESP_LOGW(TAG, "Photo album: 5 photos in a row did not load; no screensaver until the next listing");
    this->album_broken_ = true;
    this->close_saver_();
    // The internet can be back soon: a new list then, not in 2 hours. Less
    // often while no photo loads, and not if iCloud refused all of them.
    if (this->photos_refused_ < this->photo_errors_) {
      const uint32_t now = millis(), age = now - this->list_at_;
      this->last_album_ = now;
      this->album_wait_ms_ = std::max(this->photo_retry_ms_, age < LIST_AGAIN_MS ? LIST_AGAIN_MS - age : 0);
      this->photo_retry_ms_ = std::min(this->photo_retry_ms_ * 2, ALBUM_EVERY_MS);
    }
  }
  // A file the decoder refuses (a HEIC labelled image/jpeg): the next
  // photo in 3 s, not in a minute.
  this->last_photo_ = millis() - 60000 + 3000;
}

void SonosUi::fav_art_done_(int slot, PictureResult result) {
  if (result == PictureResult::STOPPED)
    return;  // it gets another turn, or the slot has a new address
  FavArt &art = this->fav_art_[slot];
  if (result == PictureResult::LOADED && this->keep_fav_art_(art)) {
    // Not a rebuild of the grid: that deletes the tile under a finger.
    this->fav_art_new_ = true;
    return;
  }
  const bool memory = result != PictureResult::FAILED;
  ESP_LOGW(TAG, "Favorite art failed: %s (%s)", memory ? "no memory" : this->loader_.error().c_str(),
           picture_host(art.url.c_str()).c_str());
  art.failed = true;
  art.failed_at = millis();
  art.wait = memory ? MEMORY_RETRY_MS : FAV_ART_RETRY_MS;
}

// Takes the picture that just loaded. False when there is no memory for it.
bool SonosUi::keep_fav_art_(FavArt &art) {
  const lv_image_dsc_t *from = this->fav_picture_.get_lv_image_dsc();
  // The largest one, so that the next picture fits here too.
  if (art.pixels == nullptr)
    art.pixels = RAMAllocator<uint8_t>().allocate(this->fav_picture_.width * this->fav_picture_.height * 2);
  if (art.pixels == nullptr)
    return false;
  memcpy(art.pixels, from->data, from->data_size);
  art.image = *from;
  art.image.data = art.pixels;
  art.ok = true;
  return true;
}

// The photo that loads now or next is not wanted any more, nor the one that shows.
void SonosUi::drop_photo_() {
  this->photo_wanted_.clear();
  this->photo_shown_ = false;
  show(this->saver_img_, false);
  if (this->job_ == PictureJob::PHOTO)
    this->loader_.stop();
}

// ---------------------------------------------------------------- loop

void SonosUi::loop() {
  uint32_t now = millis();
  if (this->toast_until_ != 0 && (int32_t) (now - this->toast_until_) > 0) {
    show(this->toast_box_, false);
    this->toast_until_ = 0;
  }
  // In each pass: a PNG takes one short step here.
  PictureResult result;
  if (this->loader_.loop(result))
    this->picture_done_(result);
  if (now - this->last_refresh_ < 100)
    return;
  this->last_refresh_ = now;
  if (this->settings_ != nullptr) {
    int rot = this->settings_->upside_down() ? 180 : 0;
    if (rot != this->rotation_) {
      // LVGL turns the picture and the touch points with it.
      this->lvgl_->set_rotation(rot);
      this->rotation_ = rot;
    }
  }
#ifdef USE_SONOS_UI_DEBUG
  // Added here, not in setup(): this component sets up before the web
  // server, and a handler added then does not take requests.
  if (this->debug_base_ != nullptr) {
    this->debug_base_->init();
    this->debug_base_->add_handler_without_auth(new DebugHandler(this));
    this->debug_base_ = nullptr;
  }
  this->run_debug_();
#endif
  this->refresh_clock_();
  this->refresh_setup_();
  this->save_last_room_();
  bool net = network::is_connected();
  if (net && this->net_since_ == 0)
    this->net_since_ = now | 1;
  else if (!net)
    this->net_since_ = 0;
  State s = this->sonos_->snapshot();
  this->check_album_(now);
  this->check_saver_(s, now);
  this->check_dim_();
  this->check_timeout_(s);
  // After the check of the album: a list that waits goes before the next
  // picture. And after those that can leave the page. With no WiFi every
  // picture would fail, and then wait for its second try.
  if (net)
    this->start_picture_(now);
  if (this->dirty_alarm_) {
    this->dirty_alarm_ = false;
    this->refresh_alarm_(s);
  }
  if (this->dirty_home_ && this->page_now_ == HOME) {
    this->dirty_home_ = false;
    this->refresh_home_(s);
  }
  // No rebuild while a finger is down: it deletes the object under it and
  // the tap is lost.
  bool down = false;
  for (lv_indev_t *i = lv_indev_get_next(nullptr); i != nullptr; i = lv_indev_get_next(i))
    down = down || lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED;
  if (down)
    return;
  if (this->fav_art_new_ && this->page_now_ == FAVORITES) {
    this->fav_art_new_ = false;
    this->place_fav_art_();
  }
  if (this->dirty_groups_ && this->page_now_ == GROUPS && !this->dragging_) {
    this->dirty_groups_ = false;
    this->rebuild_groups_(s);
  }
  if (this->dirty_favs_ && this->page_now_ == FAVORITES) {
    this->dirty_favs_ = false;
    this->rebuild_favorites_(s);
  }
  if (this->dirty_settings_ && this->page_now_ == SETTINGS) {
    this->dirty_settings_ = false;
    this->refresh_settings_(s);
  }
}

// ESPHome writes saved preferences to flash at most once a minute
// (flash_write_interval), so a change of room costs no flash write at once.
void SonosUi::save_last_room_() {
  if (this->sel_room_.empty() || this->sel_room_ == this->last_room_saved_)
    return;
  LastRoom lr{};
  strncpy(lr.uuid, this->sel_room_.c_str(), sizeof lr.uuid - 1);
  bool ok = this->last_room_pref_.save(&lr);
  this->note_("save last room " + this->sel_room_ + (ok ? "" : " failed"));
  if (ok)
    this->last_room_saved_ = this->sel_room_;
}

void SonosUi::refresh_clock_() {
  if (this->time_ == nullptr)
    return;
  ESPTime t = this->time_->now();
  if (!t.is_valid()) {
    set_text(this->h_.clock, "");
    return;
  }
  if (t.minute == this->last_minute_)
    return;
  this->last_minute_ = t.minute;
  char buf[12];
  snprintf(buf, sizeof buf, "%d:%02d %s", t.hour % 12 == 0 ? 12 : t.hour % 12, t.minute, t.hour < 12 ? "AM" : "PM");
  set_text(this->h_.clock, buf);
}

void SonosUi::check_timeout_(const State &s) {
  // Idle time: since the last touch, or the last page change or tap.
  uint32_t idle = std::min<uint32_t>(lv_display_get_inactive_time(nullptr), millis() - this->last_action_);
  uint32_t timeout = (this->settings_ != nullptr ? this->settings_->return_timeout_s() : 60) * 1000;
  if (timeout == 0 || idle < timeout || this->page_now_ == SETUP || !this->alarm_coord_.empty())
    return;
  std::string def = this->settings_ != nullptr ? this->settings_->default_room() : "";
  const GroupState *cur = this->selected_(s);
  const GroupState *home = def.empty() ? cur : s.group_of_room(def);
  bool at_default = cur == nullptr || home == nullptr || cur->coordinator == home->coordinator;
  if (this->page_now_ == HOME && at_default)
    return;
  ESP_LOGI(TAG, "No touch for %u s: back to the default room", (unsigned) (timeout / 1000));
  if (!def.empty())
    this->sel_room_ = def;
  this->open_row_.clear();
  this->adding_ = false;
  this->dirty_home_ = true;
  this->show_page_(HOME);
}

// Dim the screen after the "Dim the screen after" time with no touch; a
// touch, or an alarm, brings it back.
void SonosUi::check_dim_() {
  if (this->backlight_ == nullptr || this->settings_ == nullptr)
    return;
  uint32_t idle = lv_display_get_inactive_time(nullptr);
  uint32_t after = this->settings_->dim_after_s() * 1000;
  // With photos, the photos replace the dim.
  bool dim = after != 0 && idle >= after && this->alarm_coord_.empty() && this->page_now_ != SETUP &&
             !this->saver_on_ && !this->saver_ready_();
  if (dim == this->dimmed_)
    return;
  this->dimmed_ = dim;
  ESP_LOGI(TAG, "Screen %s", dim ? "dimmed" : "bright");
  auto call = this->backlight_->make_call();
  call.set_state(true);
  call.set_brightness(dim ? 0.15f : 1.0f);
  call.set_transition_length(dim ? 1500 : 200);
  call.perform();
}

void SonosUi::refresh_setup_() {
  auto *wifi = wifi::global_wifi_component;
  if (wifi == nullptr)
    return;
  // The setup page shows while the panel has no WiFi and runs its own AP.
  bool need = !wifi->is_connected() && wifi->is_ap_active();
  if (need && this->page_now_ != SETUP) {
    auto ap = wifi->get_ap();
    std::string ssid = ap.get_ssid().str(), pass = ap.get_password().str();
    set_text(this->setup_ssid_, ssid);
    std::string shown;
    for (size_t i = 0; i < pass.size(); i++) {
      if (i > 0 && i % 4 == 0)
        shown += ' ';
      shown += pass[i];
    }
    set_text(this->setup_pass_, shown);
    std::string qr = "WIFI:T:" + std::string(pass.empty() ? "nopass" : "WPA") + ";S:" + qr_escape(ssid) + ";P:" + qr_escape(pass) + ";;";
    if (qr != this->qr_setup_text_) {
      this->qr_setup_text_ = qr;
      lv_qrcode_update(this->qr_setup_, qr.c_str(), qr.size());
    }
    this->show_page_(SETUP);
    this->setup_shown_ = true;
  } else if (!need && this->page_now_ == SETUP && wifi->is_connected()) {
    this->dirty_home_ = true;
    this->show_page_(HOME);
  }
}

void SonosUi::refresh_home_(const State &state) {
  auto &h = this->h_;
  const State *sp = &state;
  State demo;
  if (!this->home_demo_.empty() && this->selected_(state) != nullptr) {
    // Development preview of the placeholder states, from the selected group.
    demo = state;
    GroupState &dg = *const_cast<GroupState *>(demo.group(this->selected_(state)->coordinator));
    if (this->home_demo_ == "tv") {
      dg.source = core::Source::TV;
      dg.play_state = core::PlayState::PLAYING;
    } else if (this->home_demo_ == "linein") {
      dg.source = core::Source::LINE_IN;
      dg.play_state = core::PlayState::PLAYING;
      dg.station = "Turntable";
      dg.actions = {};
      dg.actions.play = dg.actions.stop = true;
    } else if (this->home_demo_ == "offline") {
      const_cast<RoomState *>(demo.room(dg.coordinator))->online = false;
    } else if (this->home_demo_ == "artfail") {
      dg.source = core::Source::QUEUE;
      dg.title = "Song with broken art";
      dg.artist = "Test artist";
      dg.art_url = "http://127.0.0.1:1/none.jpg";
    } else if (this->home_demo_ == "noart") {
      dg.source = core::Source::QUEUE;
      dg.title = "Song with no art";
      dg.artist = "Test artist";
      dg.art_url = "";
    }
    sp = &demo;
  }
  const State &s = *sp;
  const GroupState *g = this->selected_(s);
  if (g == nullptr) {
    set_text(h.name, "Looking for speakers");
    set_text(h.chip_text, "Searching");
    set_fill(h.chip, TRACK);
    set_color(h.chip_text, WHITE);
    set_text(h.title, "");
    set_text(h.sub, "This takes a few seconds.");
    for (auto *o : {h.transport, h.pick_fav, h.modes, h.vol_row, h.art_img, h.art_title})
      show(o, false);
    set_text(h.art_icon, ICON_SPEAKER);
    show(h.art_icon, true);
    return;
  }
  std::string name = this->group_name_(s, *g);
  Info inf = info_of(s, *g, name);
  set_text(h.name, name);
  set_text(h.chip_text, inf.word);
  Grad chip{TRACK, TRACK, WHITE};
  if (inf.word == "Playing")
    chip = MINT;
  else if (inf.word == "Paused")
    chip = WARM;
  else if (inf.word == "Offline")
    chip = CORAL;
  else if (inf.word != "Nothing playing")
    chip = BLUEV;
  set_grad(h.chip, chip);
  set_color(h.chip_text, chip.ink);

  // Art: the image when it loaded, else a placeholder icon.
  bool media = inf.kind == Info::MEDIA;
  this->load_art_(media ? g->art_url : "");
  bool img = media && this->art_ok_;
  bool failed = media && this->art_failed_;
  show(h.art_img, img);
  show(h.art_title, media && !img && !failed);
  const char *icon = ICON_MUSIC;
  uint32_t icon_color = MUTED;
  if (inf.kind == Info::IDLE)
    icon = ICON_MUSIC_OFF;
  else if (inf.kind == Info::OFFLINE)
    icon = ICON_WIFI_OFF;
  else if (inf.kind == Info::TV)
    icon = ICON_TV;
  else if (inf.kind == Info::LINE_IN)
    icon = ICON_LINE_IN;
  else if (failed)
    icon = ICON_ART_FAIL;
  if (media && !img && !failed) {
    // No art (yet): a gradient tile with a note and the title.
    uint32_t hue = (fnv1_hash(inf.title) % 360);
    set_grad(h.art_box, hsl(hue, 0.70f, 0.62f), hsl((hue + 50) % 360, 0.65f, 0.38f));
    icon_color = WHITE;
    set_text(h.art_title, inf.title);
  } else {
    set_fill(h.art_box, CARD);
  }
  set_text(h.art_icon, icon);
  set_color(h.art_icon, icon_color);
  lv_obj_set_style_opa(h.art_icon, media && !img && !failed ? 140 : LV_OPA_COVER, 0);
  show(h.art_icon, !img);

  set_text(h.title, inf.title);
  set_text(h.sub, inf.sub);

  bool transport = inf.kind == Info::MEDIA || inf.kind == Info::LINE_IN;
  show(h.transport, transport);
  show(h.prev, g->actions.previous);
  show(h.next, g->actions.next);
  set_text(h.play_icon, inf.paused ? ICON_PLAY : ICON_PAUSE);
  show(h.pick_fav, inf.kind == Info::IDLE);

  bool modes = inf.kind == Info::MEDIA &&
               (g->play_modes.shuffle || g->play_modes.repeat || g->play_modes.repeat_one || g->play_modes.crossfade);
  show(h.modes, modes);
  auto mode = [](lv_obj_t *b, bool supported, bool on) {
    show(b, supported);
    set_grad(b, on ? MINT : Grad{CARD, CARD, WHITE});
    uint32_t fg = on ? MINT.ink : WHITE;
    for (uint32_t i = 0; i < lv_obj_get_child_count(b); i++)
      set_color(lv_obj_get_child(b, i), fg);
  };
  mode(h.shuffle, g->play_modes.shuffle, g->shuffle);
  mode(h.repeat, g->play_modes.repeat || g->play_modes.repeat_one, g->repeat != core::Repeat::OFF);
  set_text(h.repeat_text, g->repeat == core::Repeat::ONE ? "Repeat one" : "Repeat");
  set_text(lv_obj_get_child(h.repeat, 0), g->repeat == core::Repeat::ONE ? ICON_REPEAT_ONE : ICON_REPEAT);
  mode(h.xfade, g->play_modes.crossfade, g->crossfade);

  bool vol = inf.kind != Info::OFFLINE && variable_members(s, *g) > 0 && g->group_volume >= 0;
  show(h.vol_row, vol);
  if (vol && !(this->dragging_ && lv_obj_has_state(h.vol, LV_STATE_PRESSED))) {
    lv_slider_set_value(h.vol, g->group_volume, LV_ANIM_OFF);
    set_text(h.vol_num, std::to_string(g->group_volume));
  }
}

void SonosUi::refresh_alarm_(const State &s) {
  const GroupState *ring = nullptr;
  for (const auto &g : s.groups)
    if (g.alarm_running && !g.snooze_running && !g.hidden)  // snoozed: no overlay
      ring = &g;
  GroupState demo;
  if (ring == nullptr && this->alarm_demo_) {
    // Development preview: what an alarm in the selected room looks like.
    const GroupState *sel = this->selected_(s);
    if (sel != nullptr) {
      demo = *sel;
      demo.alarm.start_time = "07:00:00";
      demo.alarm.room_label = this->group_name_(s, *sel);
      ring = &demo;
    }
  }
  if (ring == nullptr) {
    if (!this->alarm_coord_.empty())
      ESP_LOGI(TAG, "Alarm overlay closed");
    this->alarm_coord_.clear();
    show(this->alarm_, false);
    return;
  }
  if (this->alarm_coord_ != ring->coordinator)
    ESP_LOGI(TAG, "Alarm overlay for %s", ring->display_name.c_str());
  if (this->saver_on_)
    this->close_saver_();
  this->alarm_coord_ = ring->coordinator;
  std::string hm, ampm;
  alarm_clock(ring->alarm.start_time.empty() ? "07:00:00" : ring->alarm.start_time, hm, ampm);
  if (ring->alarm.start_time.empty() && this->time_ != nullptr && this->time_->now().is_valid()) {
    ESPTime t = this->time_->now();
    char buf[12];
    snprintf(buf, sizeof buf, "%02d:%02d:00", t.hour, t.minute);
    alarm_clock(buf, hm, ampm);
  }
  set_text(this->alarm_time_, hm);
  set_text(this->alarm_ampm_, ampm);
  set_text(this->alarm_room_, !ring->alarm.room_label.empty() ? ring->alarm.room_label : this->group_name_(s, *ring));
  std::string sub = !ring->station.empty() ? ring->station : ring->title;
  if (sub.rfind("x-rincon-buzzer", 0) == 0)
    sub = "Sonos chime";
  set_text(this->alarm_sub_, sub);
  show(this->alarm_, true);
  lv_obj_move_foreground(this->toast_box_);
}

void SonosUi::refresh_settings_(const State &s) {
  std::string ip;
  for (const auto &a : network::get_ip_addresses()) {
    char buf[network::IP_ADDRESS_BUFFER_SIZE];
    a.str_to(buf);
    if (a.is_ip4() && strcmp(buf, "0.0.0.0") != 0) {
      ip = buf;
      break;
    }
  }
  std::string url = "http://" + ip + "/";
  set_text(this->url_label_, url);
  std::string qr = url + "?token=" + (this->settings_ != nullptr ? this->settings_->token() : "");
  if (qr != this->qr_settings_text_) {
    this->qr_settings_text_ = qr;
    lv_qrcode_update(this->qr_settings_, qr.c_str(), qr.size());
  }
  std::string room = "Last selected";
  if (this->settings_ != nullptr) {
    const RoomState *r = s.room(this->settings_->default_room());
    if (r != nullptr)
      room = r->label;
  }
  set_text(this->info_room_, room);
  auto *wifi = wifi::global_wifi_component;
  if (wifi != nullptr && wifi->is_connected()) {
    char ssid[wifi::SSID_BUFFER_SIZE];
    wifi->wifi_ssid_to(ssid);
    int rssi = wifi->wifi_rssi();
    const char *q = rssi >= -60 ? "good signal" : rssi >= -72 ? "fair signal" : "weak signal";
    set_text(this->info_wifi_, std::string(ssid) + " \xC2\xB7 " + q);
  } else {
    set_text(this->info_wifi_, "Not connected");
  }
}

// ---------------------------------------------------------------- groups

void SonosUi::rebuild_groups_(const State &state) {
  const State *sp = &state;
  State demo;
  if (this->home_demo_ == "group" && this->selected_(state) != nullptr) {
    // Development preview: one more room in the selected group, on screen
    // only, to test the member rows with no change to the speakers.
    demo = state;
    std::string sel = this->selected_(state)->coordinator;
    for (auto &g : demo.groups) {
      if (g.hidden || g.coordinator == sel || g.members.size() != 1)
        continue;
      const_cast<GroupState *>(demo.group(sel))->members.push_back(g.members[0]);
      g.hidden = true;
      break;
    }
    sp = &demo;
  }
  const State &s = *sp;
  lv_obj_t *list = this->groups_list_;
  int32_t scroll = lv_obj_get_scroll_y(list);
  lv_obj_clean(list);
  this->ev_groups_.clear();
  this->row_coord_.clear();
  this->member_uuid_.clear();
  this->cand_uuid_.clear();
  const GroupState *sel = this->selected_(s);

  std::vector<const GroupState *> groups;
  for (const auto &g : s.groups)
    if (!g.hidden)
      groups.push_back(&g);
  std::sort(groups.begin(), groups.end(), [&](const GroupState *a, const GroupState *b) {
    return this->group_name_(s, *a) < this->group_name_(s, *b);
  });

  for (const GroupState *g : groups) {
    int row = this->row_coord_.size();
    this->row_coord_.push_back(g->coordinator);
    bool open = this->open_row_ == g->coordinator;
    bool is_sel = sel != nullptr && sel->coordinator == g->coordinator;
    std::string name = this->group_name_(s, *g);
    Info inf = info_of(s, *g, name);

    lv_obj_t *wrap = box(list, 440, LV_SIZE_CONTENT, open ? CARD : -1, 32);
    flex(wrap, LV_FLEX_FLOW_COLUMN, 0, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    Grad head = is_sel ? WARM : Grad{GROUP_ROW, GROUP_ROW, WHITE};
    lv_obj_t *hb = button(wrap, 440, 74, head.a, 32);
    set_grad(hb, head);
    flex(hb, LV_FLEX_FLOW_ROW, 14, LV_FLEX_ALIGN_START);
    pad(hb, 0, 18, 0, 18);
    lv_obj_t *dot = box(hb, 14, 14, DOTS[row % 8], 7);
    lv_obj_set_style_border_width(dot, 2, 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(head.ink), 0);
    lv_obj_t *col = box(hb, 370, LV_SIZE_CONTENT);
    flex(col, LV_FLEX_FLOW_COLUMN, 2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    text_w(col, this->f_("f20s"), head.ink, 370, name.c_str());
    lv_obj_t *sub = text_w(col, this->f_("f15m"), head.ink, 370, inf.row.c_str());
    lv_obj_set_style_opa(sub, 217, 0);
    this->on_(hb, K_ROW, row, this->ev_groups_);
    if (!open)
      continue;

    lv_obj_t *in = box(wrap, 440, LV_SIZE_CONTENT);
    pad(in, 12, 12, 14, 12);
    flex(in, LV_FLEX_FLOW_COLUMN, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    // Small player card.
    lv_obj_t *card = box(in, 416, LV_SIZE_CONTENT, NOW1, 26);
    set_grad(card, NOW1, NOW2);
    pad(card, 14, 16, 14, 16);
    flex(card, LV_FLEX_FLOW_COLUMN, 10, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t *top = box(card, 384, LV_SIZE_CONTENT);
    flex(top, LV_FLEX_FLOW_ROW, 12);
    bool can_play = inf.kind == Info::MEDIA || inf.kind == Info::LINE_IN;
    int title_w = 384 - (can_play ? 72 : 0) - (g->actions.previous && can_play ? 60 : 0) -
                  (g->actions.next && can_play ? 60 : 0);
    lv_obj_t *tc = box(top, title_w, LV_SIZE_CONTENT);
    flex(tc, LV_FLEX_FLOW_COLUMN, 2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    text_w(tc, this->f_("f20s"), WHITE, title_w, inf.title.c_str());
    text_w(tc, this->f_("f15m"), MUTED_CARD, title_w, (inf.kind == Info::IDLE ? inf.sub : inf.word).c_str());
    if (can_play && g->actions.previous)
      this->on_(icon_button(top, 48, WHITE, this->f_("i18"), ICON_PREV, INK), K_MINI_PREV, row, this->ev_groups_);
    if (can_play) {
      lv_obj_t *pb = button(top, 60, 60, WARM.a, 30);
      set_grad(pb, WARM);
      text(pb, this->f_("i26"), WARM.ink, inf.paused ? ICON_PLAY : ICON_PAUSE);
      this->on_(pb, K_MINI_PLAY, row, this->ev_groups_);
    }
    if (can_play && g->actions.next)
      this->on_(icon_button(top, 48, WHITE, this->f_("i18"), ICON_NEXT, INK), K_MINI_NEXT, row, this->ev_groups_);
    if (inf.kind != Info::OFFLINE && variable_members(s, *g) > 0 && g->group_volume >= 0) {
      lv_obj_t *vr = box(card, 384, 40);
      flex(vr, LV_FLEX_FLOW_ROW, 16);  // more than half a knob: at 0 and 100 it covers no text
      text(vr, this->f_("f16s"), WHITE, g->members.size() > 1 ? "Group volume" : "Volume");
      lv_obj_t *sl = slider(vr, 200, 10, 28, lv_color_hex(WHITE), LV_OPA_20, YELLOW);
      lv_obj_set_flex_grow(sl, 1);
      lv_slider_set_value(sl, g->group_volume, LV_ANIM_OFF);
      this->on_(sl, K_MINI_VOL, row, this->ev_groups_, LV_EVENT_VALUE_CHANGED);
      this->on_(sl, K_MINI_VOL_PRESS, row, this->ev_groups_, LV_EVENT_PRESSED);
      this->on_(sl, K_SLIDER_UP, row, this->ev_groups_, LV_EVENT_RELEASED);
      this->on_(sl, K_SLIDER_UP, row, this->ev_groups_, LV_EVENT_PRESS_LOST);
      lv_obj_t *num = text(vr, this->f_("n18"), WHITE, std::to_string(g->group_volume).c_str());
      lv_obj_set_width(num, 32);
      lv_obj_set_style_text_align(num, LV_TEXT_ALIGN_RIGHT, 0);
    }

    // Members (a group of one room shows none).
    if (g->members.size() > 1) {
      for (size_t mi = 0; mi < g->members.size(); mi++) {
        const RoomState *r = s.room(g->members[mi]);
        if (r == nullptr || r->hidden)
          continue;
        int idx = this->member_uuid_.size();
        this->member_uuid_.push_back(r->uuid);
        lv_obj_t *m = box(in, 416, LV_SIZE_CONTENT, MEMBER, 22);
        pad(m, 10, 10, 8, 16);
        flex(m, LV_FLEX_FLOW_COLUMN, 2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_t *mr = box(m, 390, 44);
        flex(mr, LV_FLEX_FLOW_ROW, 10);
        bool coord = mi == 0;
        text_w(mr, this->f_("f19s"), WHITE, coord ? 390 : 270, r->label.c_str());
        if (!coord) {
          lv_obj_t *rm = button(mr, 110, 44, WHITE, 22);
          text(rm, this->f_("f17s"), BG, "Remove");
          this->on_(rm, K_REMOVE, idx, this->ev_groups_);
        }
        if (!r->fixed_volume && r->volume_available && r->online && r->volume >= 0) {
          lv_obj_t *vr = box(m, 390, 40);
          flex(vr, LV_FLEX_FLOW_ROW, 16);
          lv_obj_set_style_pad_left(vr, 16, 0);  // the row cuts off what is outside: at 0, half the knob
          lv_obj_t *sl = slider(vr, 300, 10, 28, lv_color_hex(TRACK), LV_OPA_COVER, MINT.a);
          lv_obj_set_flex_grow(sl, 1);
          lv_slider_set_value(sl, r->volume, LV_ANIM_OFF);
          this->on_(sl, K_MEMBER_VOL, idx, this->ev_groups_, LV_EVENT_VALUE_CHANGED);
          this->on_(sl, K_MEMBER_VOL_PRESS, idx, this->ev_groups_, LV_EVENT_PRESSED);
          this->on_(sl, K_SLIDER_UP, idx, this->ev_groups_, LV_EVENT_RELEASED);
          this->on_(sl, K_SLIDER_UP, idx, this->ev_groups_, LV_EVENT_PRESS_LOST);
          lv_obj_t *num = text(vr, this->f_("n18"), WHITE, std::to_string(r->volume).c_str());
          lv_obj_set_width(num, 38);
          lv_obj_set_style_text_align(num, LV_TEXT_ALIGN_RIGHT, 0);
          lv_obj_set_style_pad_right(num, 6, 0);
        }
      }
    }

    // Add speakers / Group all.
    lv_obj_t *br = box(in, 416, 56);
    flex(br, LV_FLEX_FLOW_ROW, 10);
    lv_obj_t *add = button(br, 203, 56, MINT.a, 28);
    set_grad(add, MINT);
    text(add, this->f_("i20"), MINT.ink, this->adding_ ? ICON_CHECK : ICON_PLUS);
    text(add, this->f_("f18s"), MINT.ink, this->adding_ ? "Done" : "Add speakers");
    this->on_(add, K_ADD_TOGGLE, row, this->ev_groups_);
    lv_obj_t *all = button(br, 203, 56, WHITE, 28);
    text(all, this->f_("i20"), INK, ICON_GRID);
    text(all, this->f_("f18s"), INK, "Group all");
    this->on_(all, K_GROUP_ALL, row, this->ev_groups_);
    lv_obj_t *fv = button(in, 416, 56, WHITE, 28);
    lv_obj_set_style_pad_column(fv, 10, 0);
    text(fv, this->f_("i20"), INK, ICON_STAR);
    text(fv, this->f_("f18s"), INK, "Favorites");
    this->on_(fv, K_ROW_FAVS, row, this->ev_groups_);

    if (this->adding_) {
      lv_obj_t *t = text_w(in, this->f_("f18s"), WHITE, 404, ("Add to " + name).c_str());
      lv_obj_set_style_pad_left(t, 6, 0);
      std::vector<const RoomState *> cands;
      for (const auto &r : s.rooms)
        if (s.eligibility(r.uuid, g->coordinator).listed)
          cands.push_back(&r);
      std::sort(cands.begin(), cands.end(), [&](const RoomState *a, const RoomState *b) {
        bool ea = s.eligibility(a->uuid, g->coordinator).can_join, eb = s.eligibility(b->uuid, g->coordinator).can_join;
        return ea != eb ? ea : a->label < b->label;
      });
      for (const RoomState *r : cands) {
        auto el = s.eligibility(r->uuid, g->coordinator);
        int idx = this->cand_uuid_.size();
        this->cand_uuid_.push_back(r->uuid);
        std::string sub = el.text;
        if (el.can_join) {
          const GroupState *og = s.group_of_room(r->uuid);
          if (og != nullptr)
            sub = og->members.size() > 1 ? "In " + this->group_name_(s, *og)
                                         : info_of(s, *og, this->group_name_(s, *og)).row;
        }
        lv_obj_t *cr = box(in, 416, LV_SIZE_CONTENT, el.can_join ? MEMBER : DIM_ROW, 22);
        lv_obj_set_style_min_height(cr, 60, 0);
        pad(cr, 8, 8, 8, 16);
        flex(cr, LV_FLEX_FLOW_ROW, 10);
        int w = el.can_join ? 282 : 384;
        lv_obj_t *cc = box(cr, w, LV_SIZE_CONTENT);
        flex(cc, LV_FLEX_FLOW_COLUMN, 0, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        text_w(cc, this->f_("f19s"), el.can_join ? WHITE : DIM_NAME, w, r->label.c_str());
        text_w(cc, this->f_("f14m"), el.can_join ? MUTED_CARD : MUTED, w, sub.c_str());
        if (el.can_join) {
          lv_obj_t *ab = button(cr, 96, 44, MINT.a, 22);
          set_grad(ab, MINT);
          text(ab, this->f_("f17s"), MINT.ink, "+ Add");
          this->on_(ab, K_CAND_ADD, idx, this->ev_groups_);
        }
      }
    }
  }
  lv_obj_update_layout(list);
  lv_obj_scroll_to_y(list, scroll, LV_ANIM_OFF);
}

// ---------------------------------------------------------------- favorites

int SonosUi::find_fav_art_(const std::string &url) const {
  for (size_t i = 0; i < this->fav_art_.size(); i++)
    if (!url.empty() && this->fav_art_[i].url == url.c_str())
      return i;
  return -1;
}

// Gives the places for pictures to the first favorites of the page. Those after
// them keep the note, or a picture that nobody else needed. Only for
// rebuild_favorites_(): the old tiles are gone then, so no tile shows a picture
// that changes here.
void SonosUi::share_fav_art_(const std::vector<core::FavoriteRow> &rows) {
  this->fav_builds_++;
  std::vector<const std::string *> fresh;
  size_t used = 0;
  for (const core::FavoriteRow &row : rows) {
    if (row.favorite == nullptr)
      continue;  // an input has an icon
    const std::string &url = row.favorite->album_art_uri;
    if (used == this->fav_art_.size())
      break;
    const int slot = this->find_fav_art_(url);
    if (url.empty() || (slot >= 0 && this->fav_art_[slot].used == this->fav_builds_) ||
        std::any_of(fresh.begin(), fresh.end(), [&](const std::string *other) { return *other == url; }))
      continue;
    used++;
    if (slot >= 0)
      this->fav_art_[slot].used = this->fav_builds_;
    else
      fresh.push_back(&url);
  }
  for (const std::string *url : fresh) {
    // A free one, or else the one that no page had for the longest time.
    auto art = std::min_element(this->fav_art_.begin(), this->fav_art_.end(),
                                [](const FavArt &a, const FavArt &b) { return a.used < b.used; });
    if (this->job_ == PictureJob::FAVORITE && this->job_slot_ == art - this->fav_art_.begin())
      this->loader_.stop();
    art->url.assign(url->c_str(), url->size());
    art->ok = art->failed = false;
    art->used = this->fav_builds_;
  }
}

// The favorites and the inputs that this group can play, as the user wants them.
std::vector<core::FavoriteRow> SonosUi::favorite_rows_(const State &s, const GroupState &group) const {
  std::vector<core::FavoriteRow> rows;
  for (const core::Favorite *f : s.favorites_for(group.coordinator))
    rows.push_back({f, nullptr, false});
  for (auto &input : s.inputs_for(group.coordinator))
    rows.push_back(std::move(input));
  if (this->settings_ == nullptr)
    return rows;
  this->settings_->order_favorites(rows);
  rows.erase(std::remove_if(rows.begin(), rows.end(),
                            [this](const core::FavoriteRow &row) { return this->settings_->favorite_hidden(row.uri()); }),
             rows.end());
  return rows;
}

void SonosUi::rebuild_favorites_(const State &s) {
  lv_obj_t *grid = this->favs_grid_;
  int32_t scroll = lv_obj_get_scroll_y(grid);
  lv_obj_clean(grid);
  this->ev_favs_.clear();
  this->fav_ids_.clear();
  this->fav_tile_art_.clear();
  this->fav_tile_slot_.clear();
  this->fav_tile_img_.clear();
  const GroupState *sel = this->selected_(s);
  set_text(this->favs_title_sub_, sel != nullptr ? "Plays on " + this->group_name_(s, *sel) : "No speakers found");
  if (sel == nullptr)
    return;
  const std::vector<core::FavoriteRow> rows = this->favorite_rows_(s, *sel);
  this->share_fav_art_(rows);
  int n = 0;
  for (const core::FavoriteRow &f : rows) {
    int idx = this->fav_ids_.size();
    this->fav_ids_.push_back(f.id());
    bool playing = sel->playing_favorite == this->fav_ids_.back();
    Grad gr = playing ? Grad{WHITE, WHITE, BG} : TILE_GRADS[n % 4];
    n++;
    lv_obj_t *tile = button(grid, 214, 188, gr.a, 28);
    set_grad(tile, gr);
    pad(tile, 14, 16, 14, 16);
    flex(tile, LV_FLEX_FLOW_COLUMN, 8, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START);
    this->on_(tile, K_FAV, idx, this->ev_favs_);

    // Art: the image when it loaded, else a gradient square with a note.
    lv_obj_t *art = box(tile, 56, 56, CARD, 14);
    lv_obj_set_style_clip_corner(art, true, 0);
    int slot = f.favorite != nullptr ? this->find_fav_art_(f.favorite->album_art_uri) : -1;
    const bool loaded = slot >= 0 && this->fav_art_[slot].ok;
    this->fav_tile_art_.push_back(art);
    this->fav_tile_slot_.push_back(slot);
    this->fav_tile_img_.push_back(loaded);
    if (loaded) {
      lv_obj_t *img = lv_image_create(art);
      lv_image_set_src(img, &this->fav_art_[slot].image);
      lv_obj_center(img);
    } else {
      uint32_t hue = (idx * 47 + 200) % 360;
      set_grad(art, hsl(hue, 0.70f, 0.62f), hsl((hue + 50) % 360, 0.65f, 0.38f));
      const char *icon = f.favorite != nullptr ? ICON_MUSIC : f.tv ? ICON_TV : ICON_LINE_IN;
      lv_obj_center(text(art, this->f_("i26"), WHITE, icon));
    }
    lv_obj_t *tag = box(tile, 182, LV_SIZE_CONTENT);
    flex(tag, LV_FLEX_FLOW_ROW, 6);
    if (playing)
      text(tag, this->f_("i14"), gr.ink, ICON_PLAY);
    text_w(tag, this->f_("f14b"), gr.ink, playing ? 160 : 182, playing ? "Playing" : f.description().c_str());
    lv_obj_t *t = text(tile, this->f_("f19s"), gr.ink, f.title().c_str());
    lv_obj_set_width(t, 182);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(t, lv_font_get_line_height(this->f_("f19s")) * 3);
    lv_obj_set_flex_grow(t, 1);
  }
  lv_obj_update_layout(grid);
  lv_obj_scroll_to_y(grid, scroll, LV_ANIM_OFF);
}

// Put art that loaded since the grid was built into its tiles.
void SonosUi::place_fav_art_() {
  for (size_t t = 0; t < this->fav_tile_art_.size(); t++) {
    int slot = this->fav_tile_slot_[t];
    if (this->fav_tile_img_[t] || slot < 0 || !this->fav_art_[slot].ok)
      continue;
    lv_obj_t *art = this->fav_tile_art_[t];
    lv_obj_clean(art);
    lv_obj_set_style_bg_grad_dir(art, LV_GRAD_DIR_NONE, 0);
    lv_obj_t *img = lv_image_create(art);
    lv_image_set_src(img, &this->fav_art_[slot].image);
    lv_obj_center(img);
    this->fav_tile_img_[t] = true;
  }
}

// ---------------------------------------------------------------- screensaver

bool SonosUi::saver_ready_() const {
  // Only an album that gave a photo: an empty or broken album leaves the
  // screen to dim as with no link.
  return this->settings_ != nullptr && this->album_hash_ != 0 && this->settings_->photos_after_s() != 0 &&
         this->photo_shown_ && !this->album_broken_;
}

// More photos load now or soon, so their addresses must be good. A single
// photo stays as it is.
bool SonosUi::photos_needed_() const {
  return !this->album_broken_ && (this->saver_on_ || !this->photo_shown_) &&
         this->photo_urls_.size() > (this->photo_shown_ ? 1u : 0u);
}

bool SonosUi::list_good_() const { return this->saver_test_ || millis() - this->list_at_ < LIST_GOOD_MS; }

// Lists the album in its own task: at start, every 12 minutes while the photos
// show, every 2 hours while they do not, after a new link, and after photo
// downloads fail.
void SonosUi::check_album_(uint32_t now) {
  if (this->settings_ == nullptr || this->saver_test_)
    return;
  std::string link = this->settings_->photos_after_s() != 0 ? this->settings_->album_link() : "";
  uint32_t h = link.empty() ? 0 : fnv1_hash(link);
  if (h != this->album_hash_) {
    this->album_hash_ = h;
    this->photo_urls_.clear();
    this->drop_photo_();
    this->album_broken_ = false;
    this->photo_errors_ = 0;
    this->photos_refused_ = 0;
    this->list_ended_ = false;
    this->album_wait_ms_ = 0;
    this->album_retry_ms_ = 60000;
    this->photo_retry_ms_ = 60000;
    this->album_asked_ = false;
    if (this->saver_on_)
      this->close_saver_();
  }
  PStringList urls;
  std::string error;
  if (this->album_.take(urls, error)) {
    this->album_busy_ = false;
    if (this->album_fetch_hash_ != h) {
      // The list of a link that changed in the meantime: not for the new one,
      // which is due already.
      urls.clear();
    } else if (!error.empty() || urls.empty()) {
      ESP_LOGW(TAG, "Photo album: %s; again in %u min", error.empty() ? "no photos" : error.c_str(),
               (unsigned) (this->album_retry_ms_ / 60000));
      // Again soon (a TLS handshake can fail for want of memory just after a
      // boot), but less often while it keeps failing.
      this->last_album_ = now;
      this->album_wait_ms_ = this->album_retry_ms_;
      this->album_retry_ms_ = std::min<uint32_t>(this->album_retry_ms_ * 2, ALBUM_EVERY_MS);
      // The fifth in a row, 15 minutes after the first: the addresses ended,
      // and the same photo must not stay for hours.
      if (this->album_wait_ms_ >= 16 * 60 * 1000 && this->photo_urls_.size() > 1 && !this->album_broken_) {
        ESP_LOGW(TAG, "Photo album: no new list; no screensaver until the next listing");
        this->album_broken_ = true;
        this->close_saver_();
      }
    }
    if (!urls.empty() && h != 0) {
      // Shuffled, so each photo shows once a round. A list is too short for a
      // round of a large album: the next one goes on in the same order.
      if (urls.size() != this->photo_urls_.size() || this->photo_index_ >= urls.size()) {
        this->photo_seed_ = random_uint32();
        this->photo_index_ = 0;
      }
      std::minstd_rand random(this->photo_seed_);
      for (size_t i = urls.size() - 1; i > 0; i--)
        std::swap(urls[i], urls[random() % (i + 1)]);
      this->photo_urls_.swap(urls);
      this->last_album_ = this->list_at_ = now;
      this->photo_errors_ = 0;
      this->photos_refused_ = 0;
      this->list_gave_photo_ = false;
      this->list_ended_ = false;
      this->album_wait_ms_ = 0;
      this->album_retry_ms_ = 60000;
      this->album_broken_ = false;
      ESP_LOGI(TAG, "Photo album: %u photos", (unsigned) this->photo_urls_.size());
    }
  }
  uint32_t wait = this->album_wait_ms_;
  if (wait == 0)
    wait = !this->photos_needed_() ? ALBUM_EVERY_MS : this->list_ended_ ? LIST_AGAIN_MS : LIST_EVERY_MS;
  bool due = !this->album_asked_ || now - this->last_album_ > wait;
  // The album waits 20 s after WiFi comes up: the speakers come first, and
  // the TLS handshakes of a fetch slow the first screens (kitchen panel).
  // Signed: net_since_ is now | 1, which can be 1 ms ahead.
  bool settled = this->net_since_ != 0 && (int32_t) (now - this->net_since_) > 20000;
  if (h != 0 && !this->album_busy_ && !this->album_.busy() && due && settled && !this->loader_.busy()) {
    this->album_asked_ = true;
    ESP_LOGI(TAG, "Photo album: listing (WiFi up %u s, internal DMA RAM free %u, largest %u)",
             (unsigned) ((int32_t) (now - this->net_since_) / 1000),
             (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    this->album_fetch_hash_ = h;
    if (this->album_.start(link))
      this->album_busy_ = true;
  }
}

// False if none can load now.
bool SonosUi::next_photo_() {
  if (!this->photo_wanted_.empty())
    return true;
  // One TLS connection at a time: two run out of internal DMA memory.
  if (this->photo_urls_.empty() || this->album_busy_)
    return false;
  // The photo that shows stays until there are new addresses.
  if (!this->list_good_() || (this->list_ended_ && this->photo_errors_ >= 5))
    return false;
  // One photo that already shows: no need to load it again each minute.
  if (this->photo_urls_.size() == 1 && this->photo_shown_)
    return false;
  if (this->photo_index_ >= this->photo_urls_.size())
    this->photo_index_ = 0;
  const PString &url = this->photo_urls_[this->photo_index_++];
  this->photo_wanted_.assign(url.c_str(), url.size());
  return true;
}

void SonosUi::open_saver_() {
  ESP_LOGI(TAG, "Photos on");
  this->saver_on_ = true;
  this->saver_shown_at_ = millis();
  this->last_photo_ = 0;
  show(this->saver_, true);
  lv_obj_move_foreground(this->toast_box_);
}

void SonosUi::close_saver_() {
  if (!this->saver_on_)
    return;
  ESP_LOGI(TAG, "Photos off");
  this->saver_on_ = false;
  show(this->saver_, false);
  if (this->page_now_ != HOME && this->page_now_ != SETUP) {
    this->adding_ = false;
    this->show_page_(HOME);
  }
  this->dirty_home_ = true;
  this->last_action_ = millis();
}

void SonosUi::check_saver_(const State &s, uint32_t now) {
  // The first photo loads before the screensaver may start, so an album
  // that gives none never shows a black screen.
  if (!this->saver_on_ && !this->photo_shown_ && !this->album_broken_ && !this->photo_urls_.empty() &&
      (this->last_photo_ == 0 || now - this->last_photo_ > PHOTO_EVERY_MS)) {
    if (this->next_photo_())
      this->last_photo_ = now;
  }
  if (!this->saver_on_) {
    if (!this->saver_ready_() || !this->alarm_coord_.empty() || this->page_now_ == SETUP)
      return;
    uint32_t idle = lv_display_get_inactive_time(nullptr);
    if (idle < this->settings_->photos_after_s() * 1000)
      return;
    this->open_saver_();
  }
  if (this->last_photo_ == 0 || now - this->last_photo_ > PHOTO_EVERY_MS) {
    if (this->next_photo_())
      this->last_photo_ = now;
  }
  // Clock and what plays in the selected room.
  if (this->time_ != nullptr && this->time_->now().is_valid()) {
    ESPTime t = this->time_->now();
    char buf[8];
    snprintf(buf, sizeof buf, "%d:%02d", t.hour % 12 == 0 ? 12 : t.hour % 12, t.minute);
    set_text(this->saver_clock_, buf);
    set_text(this->saver_ampm_, t.hour < 12 ? "AM" : "PM");
  }
  std::string np;
  const GroupState *g = this->selected_(s);
  if (g != nullptr) {
    std::string name = this->group_name_(s, *g);
    Info inf = info_of(s, *g, name);
    if (inf.kind != Info::IDLE && inf.kind != Info::OFFLINE && !inf.paused)
      np = name + " \xC2\xB7 " + inf.title;
  }
  set_text(this->saver_np_, np);
  auto *wifi = wifi::global_wifi_component;
  show(this->saver_offline_, wifi != nullptr && !wifi->is_connected());
}

// ---------------------------------------------------------------- events

bool SonosUi::may_send_(const char *what, const std::string &target) {
#ifdef USE_SONOS_UI_DEBUG
  if (this->dry_until_ != 0 && (int32_t) (millis() - this->dry_until_) < 0) {
    ESP_LOGI(TAG, "Dry run: would send %s to %s", what, target.c_str());
    this->note_(std::string("would send ") + what);
    return false;
  }
#endif
  return true;
}

void SonosUi::note_(const std::string &line) {
#ifdef USE_SONOS_UI_DEBUG
  LockGuard guard(this->debug_lock_);
  this->debug_events_.push_back(line);
  while (this->debug_events_.size() > 60)
    this->debug_events_.pop_front();
#endif
}

void SonosUi::handle_(int kind, int index, lv_event_t *e) {
  this->last_action_ = millis();
#ifdef USE_SONOS_UI_DEBUG
  if (kind >= 0 && kind < (int) (sizeof KIND_NAMES / sizeof KIND_NAMES[0]))
    this->note_(std::string("event ") + KIND_NAMES[kind] + " " + std::to_string(index));
#endif
  State s = this->sonos_->snapshot();
  auto &ctl = this->sonos_->controller();
  const GroupState *sel = this->selected_(s);
  auto row_group = [&](int i) -> const GroupState * {
    return i >= 0 && i < (int) this->row_coord_.size() ? s.group(this->row_coord_[i]) : nullptr;
  };
  auto toggle_play = [&](const GroupState *g) {
    if (g == nullptr)
      return;
    Info inf = info_of(s, *g, "");
    const char *what = !inf.paused ? (g->actions.pause ? "pause" : "stop") : "play";
    if (!this->may_send_(what, g->coordinator))
      return;
    if (!inf.paused)
      g->actions.pause ? ctl.pause(g->coordinator) : ctl.stop_playback(g->coordinator);
    else
      ctl.play(g->coordinator);
  };
  switch (kind) {
    case K_SETTINGS:
      this->show_page_(SETTINGS);
      break;
    case K_GROUPS:
      if (sel != nullptr && this->open_row_.empty())
        this->open_row_ = sel->coordinator;
      this->show_page_(GROUPS);
      break;
    case K_FAVS:
      this->show_page_(FAVORITES);
      break;
    case K_BACK:
      this->adding_ = false;
      this->dirty_home_ = true;
      this->show_page_(HOME);
      break;
    case K_PREV:
      if (sel != nullptr && this->may_send_("previous", sel->coordinator))
        ctl.previous(sel->coordinator);
      break;
    case K_NEXT:
      if (sel != nullptr && this->may_send_("next", sel->coordinator))
        ctl.next(sel->coordinator);
      break;
    case K_PLAY:
      toggle_play(sel);
      break;
    case K_SHUFFLE:
      if (sel != nullptr && this->may_send_("shuffle", sel->coordinator))
        ctl.set_play_mode(sel->coordinator, !sel->shuffle, sel->repeat);
      break;
    case K_REPEAT:
      if (sel != nullptr) {
        // off -> all -> one -> off; "one" only where the speaker allows it.
        core::Repeat next = sel->repeat == core::Repeat::OFF ? core::Repeat::ALL
                            : sel->repeat == core::Repeat::ALL && sel->play_modes.repeat_one ? core::Repeat::ONE
                                                                                             : core::Repeat::OFF;
        if (this->may_send_("repeat", sel->coordinator))
          ctl.set_play_mode(sel->coordinator, sel->shuffle, next);
      }
      break;
    case K_XFADE:
      if (sel != nullptr && this->may_send_("crossfade", sel->coordinator))
        ctl.set_crossfade(sel->coordinator, !sel->crossfade);
      break;
    case K_VOL_PRESS:
      this->dragging_ = true;
      if (sel != nullptr && this->may_send_("begin_group_volume", sel->coordinator))
        ctl.begin_group_volume(sel->coordinator);
      break;
    case K_VOL: {
      int v = lv_slider_get_value((lv_obj_t *) lv_event_get_target(e));
      set_text(this->h_.vol_num, std::to_string(v));
      if (sel != nullptr && this->may_send_("group_volume", sel->coordinator))
        ctl.set_group_volume(sel->coordinator, v);
      break;
    }
    case K_SLIDER_UP:
      this->dragging_ = false;
      this->dirty_groups_ = this->dirty_home_ = true;
      break;
    case K_ROW: {
      const GroupState *g = row_group(index);
      if (g == nullptr)
        break;
      this->sel_room_ = g->coordinator;
      this->open_row_ = this->open_row_ == g->coordinator ? "" : g->coordinator;
      this->adding_ = false;
      this->dirty_groups_ = this->dirty_home_ = this->dirty_favs_ = true;
      break;
    }
    case K_MINI_PREV:
      if (auto *g = row_group(index); g != nullptr && this->may_send_("previous", g->coordinator))
        ctl.previous(g->coordinator);
      break;
    case K_MINI_NEXT:
      if (auto *g = row_group(index); g != nullptr && this->may_send_("next", g->coordinator))
        ctl.next(g->coordinator);
      break;
    case K_MINI_PLAY:
      toggle_play(row_group(index));
      break;
    case K_MINI_VOL_PRESS:
      this->dragging_ = true;
      if (auto *g = row_group(index); g != nullptr && this->may_send_("begin_group_volume", g->coordinator))
        ctl.begin_group_volume(g->coordinator);
      break;
    case K_MINI_VOL: {
      lv_obj_t *sl = (lv_obj_t *) lv_event_get_target(e);
      int v = lv_slider_get_value(sl);
      lv_obj_t *num = lv_obj_get_child(lv_obj_get_parent(sl), 2);
      if (num != nullptr)
        lv_label_set_text(num, std::to_string(v).c_str());
      if (auto *g = row_group(index); g != nullptr && this->may_send_("group_volume", g->coordinator))
        ctl.set_group_volume(g->coordinator, v);
      break;
    }
    case K_MEMBER_VOL_PRESS:
      this->dragging_ = true;
      break;
    case K_MEMBER_VOL: {
      lv_obj_t *sl = (lv_obj_t *) lv_event_get_target(e);
      int v = lv_slider_get_value(sl);
      lv_obj_t *num = lv_obj_get_child(lv_obj_get_parent(sl), 1);
      if (num != nullptr)
        lv_label_set_text(num, std::to_string(v).c_str());
      if (index < (int) this->member_uuid_.size() && this->may_send_("room_volume", this->member_uuid_[index]))
        ctl.set_room_volume(this->member_uuid_[index], v);
      break;
    }
    case K_REMOVE:
      if (index < (int) this->member_uuid_.size() && this->may_send_("leave", this->member_uuid_[index]))
        ctl.leave(this->member_uuid_[index]);
      break;
    case K_ADD_TOGGLE:
      this->adding_ = !this->adding_;
      this->dirty_groups_ = true;
      break;
    case K_GROUP_ALL:
      if (auto *g = row_group(index)) {
        if (this->may_send_("group_all", g->coordinator))
          ctl.group_all(g->coordinator);
        const RoomState *c = s.room(g->coordinator);
        this->toast_("Every room joined " + (c != nullptr ? c->label : this->group_name_(s, *g)));
      }
      break;
    case K_CAND_ADD:
      if (index < (int) this->cand_uuid_.size() && !this->open_row_.empty() &&
          this->may_send_("join", this->cand_uuid_[index]))
        ctl.join(this->cand_uuid_[index], this->open_row_);
      break;
    case K_FAV:
      if (sel != nullptr && index < (int) this->fav_ids_.size()) {
        std::string t;
        for (const core::FavoriteRow &row : this->favorite_rows_(s, *sel))
          if (row.id() == this->fav_ids_[index])
            t = row.title();
        if (this->may_send_("play_favorite", sel->coordinator))
          ctl.play_favorite(sel->coordinator, this->fav_ids_[index]);
        if (t.size() > 26) {
          // Cut before a character, not inside one (UTF-8).
          size_t end = 24;
          while (end > 0 && (t[end] & 0xC0) == 0x80)
            end--;
          t = t.substr(0, end) + "\xE2\x80\xA6";
        }
        this->toast_("Playing " + t);
        this->dirty_home_ = true;
        this->show_page_(HOME);
      }
      break;
    case K_ROW_FAVS:
      if (auto *g = row_group(index)) {
        this->sel_room_ = g->coordinator;
        this->adding_ = false;
        this->dirty_home_ = this->dirty_favs_ = true;
        this->show_page_(FAVORITES);
      }
      break;
    case K_SAVER:
      this->close_saver_();
      break;
    case K_SNOOZE:
      if (!this->alarm_coord_.empty()) {
        if (this->may_send_("snooze", this->alarm_coord_))
          ctl.snooze_alarm(this->alarm_coord_, SNOOZE_MINUTES);
        this->toast_("Snoozed for 9 minutes");
      }
      break;
    case K_STOP_ALARM:
      if (!this->alarm_coord_.empty()) {
        if (this->may_send_("stop_alarm", this->alarm_coord_))
          ctl.stop_alarm(this->alarm_coord_);
        this->toast_("Alarm stopped");
      }
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------- debug

#ifdef USE_SONOS_UI_DEBUG
std::string SonosUi::debug_secret(bool password) {
  if (this->settings_ == nullptr)
    return "";
  return password ? this->settings_->password() : this->settings_->token();
}

std::string SonosUi::debug_events() {
  LockGuard guard(this->debug_lock_);
  std::string out;
  for (const auto &l : this->debug_events_)
    out += l + "\n";
  this->debug_events_.clear();
  return out;
}

void SonosUi::debug_indev_read_(lv_indev_data_t *data) {
  if (this->tap_steps_.empty()) {
    data->point.x = this->tap_x_;
    data->point.y = this->tap_y_;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  uint32_t now = millis();
  const TapStep st = this->tap_steps_.front();
  if (!this->tap_started_) {
    this->tap_started_ = true;
    this->tap_step_start_ = now;
  }
  data->point.x = this->tap_x_ = st.x;
  data->point.y = this->tap_y_ = st.y;
  data->state = st.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  if (now - this->tap_step_start_ >= st.ms) {
    this->tap_steps_.pop_front();
    this->tap_started_ = false;
  }
}

void SonosUi::debug_request(const std::string &query) {
  LockGuard guard(this->debug_lock_);
  this->debug_queue_.push_back(query);
}

// Main loop. page=0..4; row=N taps Groups row N; add=1 taps Add speakers;
// alarm=1|0 shows a demo alarm overlay; toast=text; room=<label> selects.
void SonosUi::run_debug_() {
  std::vector<std::string> queue;
  {
    LockGuard guard(this->debug_lock_);
    queue.swap(this->debug_queue_);
  }
  for (const auto &q : queue) {
    ESP_LOGI(TAG, "Debug: %s", q.c_str());
    this->last_action_ = millis();
    size_t pos = 0;
    while (pos < q.size()) {
      size_t amp = q.find('&', pos);
      std::string kv = q.substr(pos, amp - pos);
      pos = amp == std::string::npos ? q.size() : amp + 1;
      size_t eq = kv.find('=');
      if (eq == std::string::npos)
        continue;
      std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
      if (k == "factory_reset") {
        // Development: the first-boot test. Erases NVS (password, WiFi,
        // settings) and restarts at once, with no shutdown save.
        if (v == "yes") {
          ESP_LOGW(TAG, "Factory reset: erasing NVS and restarting");
          delay(200);
          esp_err_t err = nvs_flash_erase();
          ESP_LOGW(TAG, "nvs_flash_erase: %s", esp_err_to_name(err));
          delay(100);
          esp_restart();
        }
      } else if (k == "dry") {
        // A dry run ends by itself after 10 minutes, so real touches work
        // again if a test stops early.
        this->dry_until_ = v == "1" ? (millis() + 600000) | 1 : 0;
        ESP_LOGI(TAG, "Dry run %s", this->dry_until_ != 0 ? "on" : "off");
      } else if (k == "tap" || k == "drag") {
        int c[4] = {0, 0, 0, 0};
        int n = sscanf(v.c_str(), "%d,%d,%d,%d", &c[0], &c[1], &c[2], &c[3]);
        if (k == "tap" && n >= 2) {
          this->tap_steps_.push_back({(int16_t) c[0], (int16_t) c[1], true, 120});
          this->tap_steps_.push_back({(int16_t) c[0], (int16_t) c[1], false, 80});
        } else if (k == "drag" && n == 4) {
          this->tap_steps_.push_back({(int16_t) c[0], (int16_t) c[1], true, 150});
          for (int i = 1; i <= 10; i++)
            this->tap_steps_.push_back({(int16_t) (c[0] + (c[2] - c[0]) * i / 10),
                                        (int16_t) (c[1] + (c[3] - c[1]) * i / 10), true, 40});
          this->tap_steps_.push_back({(int16_t) c[2], (int16_t) c[3], true, 150});
          this->tap_steps_.push_back({(int16_t) c[2], (int16_t) c[3], false, 80});
        }
        this->note_("press " + k + " " + v);
      } else if (k == "photo") {
        // One test image in place of the album, to check the screen.
        this->saver_test_ = !v.empty();
        this->photo_urls_.clear();
        this->drop_photo_();
        this->album_hash_ = v.empty() ? 0 : 1;
        if (!v.empty())
          this->photo_urls_.push_back(PString(v.c_str()));
        else
          this->close_saver_();
      } else if (k == "saver") {
        if (v == "1" && this->saver_ready_())
          this->open_saver_();
        else if (v == "0")
          this->close_saver_();
        this->note_(std::string("saver ") + (this->saver_on_ ? "on" : "off") +
                    " photos=" + std::to_string(this->photo_urls_.size()) + " shown=" +
                    (this->photo_shown_ ? "1" : "0"));
      } else if (k == "page") {
        this->show_page_((Page) atoi(v.c_str()));
      } else if (k == "row") {
        this->handle_(K_ROW, atoi(v.c_str()), nullptr);
      } else if (k == "add") {
        this->handle_(K_ADD_TOGGLE, 0, nullptr);
      } else if (k == "toast") {
        this->toast_(v);
      } else if (k == "alarm") {
        this->alarm_demo_ = v == "1";
        this->dirty_alarm_ = true;
      } else if (k == "demo") {
        this->home_demo_ = v;
        this->dirty_home_ = true;
      } else if (k == "room") {
        State s = this->sonos_->snapshot();
        for (const auto &r : s.rooms)
          if (r.label == v)
            this->sel_room_ = r.uuid;
        this->dirty_home_ = this->dirty_groups_ = this->dirty_favs_ = true;
      }
    }
  }
}
#endif

}  // namespace esphome::sonos_ui
