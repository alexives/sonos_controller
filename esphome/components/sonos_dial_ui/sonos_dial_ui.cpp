// Layout, sizes and colors: Screen.dc.html on the "Sonos dial mockups"
// canvas.
#include "sonos_dial_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "esphome/components/network/util.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::sonos_dial_ui {

static const char *const TAG = "sonos_dial_ui";
namespace core = ::sonos_core;

static const uint32_t BG = 0x0E1433, CARD = 0x1B2350, MEMBER = 0x26306A, TRACK = 0x3A4580, MUTED = 0xAEB6D9,
                      CLOCK = 0xC9CFEA, WHITE = 0xFFFFFF, YELLOW = 0xFFD36B, ORANGE = 0xFF9F6B, INK = 0x2A1400,
                      MINT = 0x6FE3B5, MINT_INK = 0x03261C, CORAL = 0xFF8FA3;

static const uint32_t RETURN_MS = 8000, QR_MS = 60000, NUMBER_MS = 1500, NOTE_MS = 4000;
// How long the volume that the ring asked for shows in place of the one that
// the speaker reports: its events come up to a second late.
static const uint32_t ASKED_MS = 2500;
// How long the old song stays while the state of a new group is read.
static const uint32_t READING_MS = 5000;
// Favorites art loads only this long after the last input.
static const uint32_t IN_USE_MS = 30000;
static const int VOLUME_STEP = 2, SWIPE_PX = 20, SNOOZE_MINUTES = 9;

// Material Design Icons 7.4.47; the icon fonts in dial-ui.yaml hold these.
#define ICON_COG "\U000F0493"
#define ICON_PAUSE "\U000F03E4"
#define ICON_VOLUME "\U000F057E"
#define ICON_MUSIC "\U000F0387"
#define ICON_MUSIC_OFF "\U000F038A"
#define ICON_WIFI_OFF "\U000F05AA"
#define ICON_TV "\U000F0502"
#define ICON_LINE_IN "\U000F0025"
#define ICON_SPEAKER "\U000F04C3"
#define ICON_CLOSE "\U000F0156"
#define ICON_UPDATE "\U000F06B0"

// ---------------------------------------------------------------- helpers

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int64_t bg = -1, int radius = 0) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  if (bg >= 0) {
    lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t) bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  }
  lv_obj_set_style_radius(o, radius, 0);
  // Touches go to the page (touch_event), never to a widget.
  lv_obj_remove_flag(o, (lv_obj_flag_t) (LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
  return o;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *s = "") {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_label_set_text(l, s);
  return l;
}

// Centered text in the box of the mockup: `line` is its CSS line height. Ends
// in "..." when it does not fit in `lines`.
static lv_obj_t *text_at(lv_obj_t *parent, const lv_font_t *f, uint32_t color, int x, int y, int w, int line,
                         int lines = 1, const char *s = "") {
  lv_obj_t *l = text(parent, f, color, s);
  const int own = lv_font_get_line_height(f);
  lv_obj_set_pos(l, x, y + (line - own) / 2);
  lv_obj_set_size(l, w, own * lines);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
  return l;
}

static void set_text(lv_obj_t *l, const std::string &s) {
  const char *old = lv_label_get_text(l);
  if (old == nullptr || s != old)
    lv_label_set_text(l, s.c_str());
}

// The setters below draw again even for the same value, so they check first.
static void show(lv_obj_t *o, bool on) {
  if (lv_obj_is_hidden(o) == on)
    lv_obj_set_hidden(o, !on);
}

static void set_color(lv_obj_t *o, uint32_t c) {
  if (!lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), lv_color_hex(c)))
    lv_obj_set_style_text_color(o, lv_color_hex(c), 0);
}

static void set_fill(lv_obj_t *o, uint32_t a, uint32_t b) {
  if (lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), lv_color_hex(a)) &&
      lv_color_eq(lv_obj_get_style_bg_grad_color(o, LV_PART_MAIN), lv_color_hex(b)))
    return;
  lv_obj_set_style_bg_color(o, lv_color_hex(a), 0);
  lv_obj_set_style_bg_grad_color(o, lv_color_hex(b), 0);
  lv_obj_set_style_bg_grad_dir(o, a == b ? LV_GRAD_DIR_NONE : LV_GRAD_DIR_VER, 0);
}

static uint32_t hsl(float h, float s, float l) {
  const float c = (1 - fabsf(2 * l - 1)) * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = l - c / 2;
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

// "Upstairs Bedroom" + " + 2" -> "Upstairs… + 2": the end always shows.
static std::string fit(const std::string &name, const std::string &end, const lv_font_t *f, int width) {
  auto wide = [&](const std::string &s) {
    lv_point_t p;
    lv_text_get_size(&p, s.c_str(), f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x > width;
  };
  if (!wide(name + end))
    return name + end;
  std::string cut = name;
  do {
    // One character: the bytes that follow its first one, then that one.
    while (!cut.empty() && ((uint8_t) cut.back() & 0xC0) == 0x80)
      cut.pop_back();
    if (!cut.empty())
      cut.pop_back();
    while (!cut.empty() && cut.back() == ' ')
      cut.pop_back();
  } while (!cut.empty() && wide(cut + "\u2026" + end));
  return cut + "\u2026" + end;
}

static std::string clock_text(int hour, int minute) {
  char buf[8];
  snprintf(buf, sizeof buf, "%d:%02d", hour % 12 == 0 ? 12 : hour % 12, minute);
  return buf;
}

static std::string ip_text() {
  for (const auto &a : network::get_ip_addresses()) {
    char buf[network::IP_ADDRESS_BUFFER_SIZE];
    a.str_to(buf);
    if (a.is_ip4() && strcmp(buf, "0.0.0.0") != 0)
      return buf;
  }
  return "";
}

// ---------------------------------------------------------------- setup

const lv_font_t *SonosDialUi::f_(const char *key) {
  auto it = this->fonts_.find(key);
  return it == this->fonts_.end() ? LV_FONT_DEFAULT : it->second->get_lv_font();
}

lv_obj_t *SonosDialUi::screen_(lv_obj_t *parent) {
  lv_obj_t *o = box(parent, 0, 0, 240, 240);
  lv_obj_set_hidden(o, true);
  return o;
}

static void touch_cb(lv_event_t *e) {
  static_cast<SonosDialUi *>(lv_event_get_user_data(e))->touch_event(lv_event_get_code(e));
}

void SonosDialUi::setup() {
  this->build_();
  this->last_input_ = this->offline_since_ = millis() | 1;

  this->ring_->add_on_state_callback([this](float value) {
    const int at = lroundf(value), steps = at - this->ring_at_;
    this->ring_at_ = at;
    if (steps != 0)
      this->turn(steps);
  });
  this->press_->add_on_state_callback([this](bool down) {
    if (down)
      this->press();
  });

  auto &ctl = this->sonos_->controller();
  this->art_->set_hold([&ctl](bool on) { return ctl.hold(on); });
  this->art_->add_on_change_callback([this]() { this->redraw_ = true; });
  for (auto kind : {core::Change::TOPOLOGY, core::Change::GROUP, core::Change::ROOM_VOLUME, core::Change::FAVORITES,
                    core::Change::ALARM_STARTED, core::Change::ALARM_ENDED})
    this->sonos_->add_on_change_callback(kind,
                                         [this](const std::string &, const std::string &) { this->stale_ = true; });
  this->sonos_->add_on_change_callback(core::Change::COMMAND_FAILED,
                                       [this](const std::string &, const std::string &text) {
                                         ESP_LOGW(TAG, "Command failed: %s", text.c_str());
                                         this->asked_volume_ = -1;
                                         this->note_("That did not work");
                                       });
  this->settings_->add_on_change_callback([this]() { this->stale_ = true; });

#ifdef USE_SONOS_DIAL_UI_DEBUG
  this->shot_done_ = xSemaphoreCreateBinary();
  lv_display_add_event_cb(
      lv_display_get_default(), [](lv_event_t *e) { static_cast<SonosDialUi *>(lv_event_get_user_data(e))->on_flush_(e); },
      LV_EVENT_FLUSH_START, this);
#endif
}

void SonosDialUi::dump_config() {
  ESP_LOGCONFIG(TAG, "Sonos Dial UI: %u fonts%s", (unsigned) this->fonts_.size(),
#ifdef USE_SONOS_DIAL_UI_DEBUG
                ", debug at /ui"
#else
                ""
#endif
  );
}

void SonosDialUi::build_() {
  lv_obj_t *page = this->page_->obj;
  lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(page, LV_OBJ_FLAG_CLICKABLE);
  for (auto code : {LV_EVENT_PRESSED, LV_EVENT_RELEASED})
    lv_obj_add_event_cb(page, touch_cb, code, this);

  auto tile = [this](lv_obj_t *parent, int x, int y, int size, int radius, const char *icon_font) {
    Tile t;
    t.box = box(parent, x, y, size, size, CARD, radius);
    t.icon = text(t.box, this->f_(icon_font), WHITE);
    lv_obj_center(t.icon);
    t.image = lv_image_create(parent);
    lv_obj_set_pos(t.image, x, y);
    lv_obj_set_size(t.image, size, size);
    if (size != dial_art::DialArt::SIZE)
      lv_image_set_inner_align(t.image, LV_IMAGE_ALIGN_STRETCH);
    lv_obj_set_hidden(t.image, true);
    return t;
  };

  // Home
  this->home_ = this->screen_(page);
  auto &h = this->h_;
  h.arc = lv_arc_create(this->home_);
  lv_obj_remove_style_all(h.arc);
  lv_obj_set_pos(h.arc, 3, 3);
  lv_obj_set_size(h.arc, 234, 234);
  lv_obj_remove_flag(h.arc, LV_OBJ_FLAG_CLICKABLE);
  lv_arc_set_bg_angles(h.arc, 135, 45);
  lv_arc_set_range(h.arc, 0, 100);
  for (auto part : {LV_PART_MAIN, LV_PART_INDICATOR}) {
    lv_obj_set_style_arc_width(h.arc, 9, part);
    lv_obj_set_style_arc_rounded(h.arc, true, part);
    lv_obj_set_style_arc_opa(h.arc, LV_OPA_COVER, part);
    lv_obj_set_style_arc_color(h.arc, lv_color_hex(part == LV_PART_MAIN ? TRACK : YELLOW), part);
  }
  h.label = text(this->home_, this->f_("f15s"), WHITE);
  lv_obj_set_style_pad_hor(h.label, 12, 0);
  lv_obj_set_style_pad_ver(h.label, std::max(0, (26 - (int) lv_font_get_line_height(this->f_("f15s"))) / 2), 0);
  lv_obj_set_style_radius(h.label, 14, 0);
  lv_obj_set_style_bg_opa(h.label, LV_OPA_COVER, 0);
  lv_obj_align(h.label, LV_ALIGN_TOP_MID, 0, 19);
  const Tile art = tile(this->home_, 72, 52, 96, 14, "i48");
  h.tile = art.box;
  h.image = art.image;
  h.icon = art.icon;
  h.cover = box(this->home_, 72, 52, 96, 96, BG, 14);
  h.number = text(h.cover, this->f_("n56"), WHITE);
  lv_obj_center(h.number);
  h.paused = text(h.cover, this->f_("i48"), WHITE, ICON_PAUSE);
  lv_obj_center(h.paused);
  h.title = text_at(this->home_, this->f_("f18s"), WHITE, 32, 153, 176, 22);
  h.artist = text_at(this->home_, this->f_("f14m"), MUTED, 46, 176, 148, 18);
  h.volume_icon = text(this->home_, this->f_("i16"), YELLOW, ICON_VOLUME);
  h.volume = text(this->home_, this->f_("n16"), YELLOW);
  lv_obj_align(h.volume_icon, LV_ALIGN_TOP_MID, -11, 204);
  lv_obj_align_to(h.volume, h.volume_icon, LV_ALIGN_OUT_RIGHT_MID, 5, 0);

  // Favorites
  this->favorites_ = this->screen_(page);
  text_at(this->favorites_, this->f_("f14m"), MUTED, 55, 22, 130, 18, 1, "Favorites");
  this->f_prev_ = tile(this->favorites_, -4, 72, 52, 10, "i24");
  this->f_next_ = tile(this->favorites_, 192, 72, 52, 10, "i24");
  for (const Tile *t : {&this->f_prev_, &this->f_next_}) {
    lv_obj_set_style_bg_opa(t->box, LV_OPA_60, 0);
    lv_obj_set_style_text_opa(t->icon, LV_OPA_60, 0);
    lv_obj_set_style_image_opa(t->image, LV_OPA_60, 0);
  }
  this->f_now_ = tile(this->favorites_, 72, 50, 96, 14, "i48");
  this->f_name_ = text_at(this->favorites_, this->f_("f19s"), WHITE, 34, 152, 172, 22, 2);
  this->f_count_ = text_at(this->favorites_, this->f_("f14m"), MUTED, 70, 200, 100, 18);

  // QR code: the settings page, the setup WiFi
  this->qr_ = this->screen_(page);
  this->q_card_ = box(this->qr_, 46, 30, 148, 148, WHITE, 14);
  this->q_code_ = lv_qrcode_create(this->qr_);
  lv_obj_set_pos(this->q_code_, 54, 38);
  lv_qrcode_set_size(this->q_code_, 132);
  this->q_text_ = text_at(this->qr_, this->f_("f15s"), WHITE, 45, 183, 150, 18, 2);
  this->q_ip_ = text_at(this->qr_, this->f_("n13"), MUTED, 60, 202, 120, 16);

  // Alarm
  this->alarm_ = this->screen_(page);
  this->a_time_ = text_at(this->alarm_, this->f_("n50"), WHITE, 40, 28, 160, 54);
  this->a_room_ = text_at(this->alarm_, this->f_("f15m"), MUTED, 22, 83, 196, 20);
  lv_obj_t *snooze = box(this->alarm_, 30, 111, 180, 52, YELLOW, 26);
  lv_obj_set_style_bg_grad_color(snooze, lv_color_hex(ORANGE), 0);
  lv_obj_set_style_bg_grad_dir(snooze, LV_GRAD_DIR_HOR, 0);
  lv_obj_center(text(snooze, this->f_("f22s"), INK, "Snooze"));
  lv_obj_center(text(box(this->alarm_, 62, 171, 116, 44, TRACK, 22), this->f_("f18s"), WHITE, "Stop"));

  // Message
  this->message_ = this->screen_(page);
  this->m_circle_ = box(this->message_, 80, 38, 80, 80, CORAL, 40);
  this->m_icon_ = text(this->m_circle_, this->f_("i48"), BG);
  lv_obj_center(this->m_icon_);
  this->m_title_ = text_at(this->message_, this->f_("f20s"), WHITE, 20, 128, 200, 24, 2);
  this->m_text_ = text_at(this->message_, this->f_("f14m"), MUTED, 36, 156, 168, 18);

  // Clock
  this->idle_ = this->screen_(page);
  this->i_time_ = text_at(this->idle_, this->f_("n62"), CLOCK, 20, 78, 200, 66);
  this->i_date_ = text_at(this->idle_, this->f_("f15m"), MUTED, 40, 146, 160, 20);
}

// ---------------------------------------------------------------- state

std::string SonosDialUi::room_id_() const {
#ifdef USE_SONOS_DIAL_UI_DEBUG
  if (!this->debug_room_.empty())
    return this->debug_room_;
#endif
  return this->settings_->default_room();
}

void SonosDialUi::read_state_() {
  const core::RoomView s = this->sonos_->controller().view(this->room_id_());
  View v;
  v.not_found = !s.found && s.not_found;
  if (s.found) {
    const core::RoomState *room = &s.room;
    const core::GroupInfo *g = &s.group;
    v.room = room->uuid;
    v.label = room->label;
    v.coordinator = g->coordinator;
    v.room_fixed = room->fixed_volume || !room->volume_available;
    v.room_volume = v.room_fixed ? -1 : room->volume;
    v.group_fixed = !g->group_volume_changeable;
    v.group_volume = v.group_fixed ? -1 : g->group_volume;
    v.members = s.members;
    v.playing = g->play_state == core::PlayState::PLAYING || g->play_state == core::PlayState::TRANSITIONING;
    v.can_pause = g->actions.pause;
    v.can_next = g->actions.next;
    v.can_previous = g->actions.previous;
    if (!room->online || !s.coordinator_online) {
      v.kind = View::OFFLINE;
      v.playing = false;
    } else if (g->source == core::Source::NONE || (!v.playing && g->title.empty() && g->station.empty())) {
      v.kind = View::NOTHING;
      v.title = "Nothing playing";
      v.sub = "Swipe up to pick";
    } else if (g->source == core::Source::TV) {
      v.kind = View::TV;
      v.title = "TV";
      v.sub = v.label;
    } else if (g->source == core::Source::LINE_IN) {
      v.kind = View::LINE_IN;
      v.title = g->station.empty() ? "Line-in" : core::strip_emoji(g->station);
      v.sub = g->station.empty() ? v.label : "Line-in";
    } else {
      v.kind = View::MEDIA;
      v.title = g->title.empty() ? g->station : g->title;
      v.sub = !g->artist.empty() ? g->artist : g->station != v.title ? g->station : g->album;
      v.art_url = g->art_url;
    }
    // Only what is on the screen stays; every control waits for the new group.
    // A room that plays what another one plays is in that group a moment later.
    const View &old = this->view_;
    const bool unread = g->play_state == core::PlayState::UNKNOWN || g->av_transport_uri.rfind("x-rincon:", 0) == 0;
    if (unread && v.kind != View::OFFLINE && old.room == v.room && old.kind != View::OFFLINE) {
      if (this->reading_since_ == 0)
        this->reading_since_ = std::max<uint32_t>(millis(), 1);
      if (millis() - this->reading_since_ < READING_MS) {
        v.reading = true;
        v.kind = old.kind;
        v.title = old.title;
        v.sub = old.sub;
        v.art_url = old.art_url;
        v.playing = old.playing;
      }
    } else {
      this->reading_since_ = 0;
    }
    v.alarm = g->alarm_running && !g->snooze_running;
    if (v.alarm) {
      int hour = 0, minute = 0;
      if (sscanf(g->alarm.start_time.c_str(), "%d:%d", &hour, &minute) == 2)
        v.alarm_time = clock_text(hour, minute);
      v.alarm_room = g->alarm.room_label.empty() ? v.label : g->alarm.room_label;
    }
  }
#ifdef USE_SONOS_DIAL_UI_DEBUG
  // States that the speakers do not have now, on screen only.
  if (this->demo_ == "alarm") {
    v.alarm = true;
    v.alarm_time = "7:00";
    v.alarm_room = v.label;
  } else if (this->demo_ == "offline") {
    v.kind = View::OFFLINE;
    v.playing = false;
  } else if (this->demo_ == "nothing") {
    v.kind = View::NOTHING;
    v.title = "Nothing playing";
    v.sub = "Swipe up to pick";
    v.art_url.clear();
    v.playing = false;
  } else if (this->demo_ == "group") {
    v.members = 3;
    if (v.group_volume < 0)
      v.group_volume = 31;
  } else if (this->demo_ == "paused") {
    v.playing = false;
  } else if (this->demo_ == "noroom") {
    v = {};
  }
#endif
  if (v.members < 2 || v.coordinator != this->view_.coordinator)
    this->other_target_ = false;
  this->view_ = std::move(v);
  if (this->asked_volume_ >= 0 && this->asked_for_ != this->target_())
    this->asked_volume_ = -1;

  this->fav_list_ = s.favorites;
  this->favs_more_ = s.favorites_more;
  this->favs_short_ = s.list_short;
  this->favs_.clear();
  const std::string &household = s.room.household_id;
  std::vector<std::string> urls;
  uint32_t hash = 0;
  for (const auto &f : this->fav_list_) {
    if (f.household_id != household || this->settings_->favorite_hidden(f.uri))
      continue;
    this->favs_.push_back({&f, nullptr, false});
  }
  for (const auto &input : s.inputs)
    if (!this->settings_->favorite_hidden(input.uri()))
      this->favs_.push_back(input);
  this->settings_->order_favorites(this->favs_);
  for (const auto &row : this->favs_) {
    if (row.favorite == nullptr)
      continue;  // an icon
    urls.push_back(row.favorite->album_art_uri);
    hash = hash * 31 + fnv1a_hash(row.favorite->album_art_uri.c_str()) + 1;
  }
  if (this->favorite_art_off_) {
    urls.clear();  // those in the flash still show
    hash = 0;
  }
  if (hash != this->favs_hash_) {
    this->favs_hash_ = hash;
    this->art_->set_favorites(std::move(urls));
  }
  this->keep_selected_();
  this->art_->set_home(this->view_.art_url);
}

Screen SonosDialUi::pick_screen_() const {
#ifdef USE_SONOS_DIAL_UI_DEBUG
  if (this->demo_ == "idle")
    return Screen::IDLE;
  if (this->demo_ == "setup")
    return Screen::SETUP;
  if (this->demo_ == "noroom")
    return Screen::CHOOSE_ROOM;
#endif
  // Nothing else works during an install: the Sonos task waits for it.
  if (this->update_percent_() >= 0)
    return Screen::MESSAGE;
  const uint32_t now = millis();
  if (this->offline_since_ != 0) {
    auto *wifi = wifi::global_wifi_component;
    if (wifi != nullptr && wifi->is_ap_active())
      return Screen::SETUP;
    // A short loss of the WiFi does not change the screen.
    if (!this->was_online_ || now - this->offline_since_ > 5000)
      return Screen::MESSAGE;
  }
  if (this->view_.alarm)
    return Screen::ALARM;
  if (this->place_ != Screen::HOME)
    return this->place_;
  if (this->room_id_().empty())
    return Screen::CHOOSE_ROOM;
  if (this->view_.kind == View::NO_ROOM || this->view_.kind == View::OFFLINE)
    return Screen::MESSAGE;
  const uint32_t dim = this->settings_->dim_after_s() * 1000;
  if (dim != 0 && this->nothing_plays_() && now - this->last_input_ >= dim && this->time_->now().is_valid())
    return Screen::IDLE;
  return Screen::HOME;
}

// Two systems can use the same id for a favorite.
static std::string row_key(const core::FavoriteRow &row) {
  return (row.favorite != nullptr ? row.favorite->household_id : "") + " " + row.id();
}

void SonosDialUi::select_(int index) {
  const int n = this->favorite_count_();
  this->index_ = (index % n + n) % n;
  this->selected_ = this->index_ == n - 1 ? "" : row_key(this->favs_[this->index_]);
}

// The list changed: the same favorite stays under the finger, at its new place.
// If it is gone, the next one shows. While a part of the list is missing for
// lack of RAM, the next one shows too, but the favorite comes back with its part.
void SonosDialUi::keep_selected_() {
  const int settings = this->favorite_count_() - 1;
  this->index_ = std::min(this->index_, settings);
  if (this->selected_.empty()) {
    this->index_ = settings;
    return;
  }
  for (int i = 0; i < settings; i++)
    if (row_key(this->favs_[i]) == this->selected_) {
      this->index_ = i;
      return;
    }
  if (settings > 0 && !this->favs_short_)
    this->select_(this->index_);
}

// Whose volume the ring sets.
std::string SonosDialUi::target_() const {
  return this->group_target_() ? this->view_.coordinator + " " + std::to_string(this->view_.members) : this->view_.room;
}

bool SonosDialUi::group_target_() const {
  return this->view_.members > 1 && this->settings_->ring_group() != this->other_target_;
}

int SonosDialUi::volume_() const {
  if (this->asked_volume_ >= 0)
    return this->asked_volume_;
  return this->group_target_() ? this->view_.group_volume : this->view_.room_volume;
}

// What the controller gives up for lack of RAM, and takes back later. The
// pictures are the first two steps.
void SonosDialUi::check_memory_() {
  auto &ctl = this->sonos_->controller();
  ctl.set_picture_loads(this->art_->loading());
  const core::GiveUp up = ctl.given_up();
  const bool art = up >= core::GiveUp::ALBUM_ART, favorites = up >= core::GiveUp::FAVORITE_ART;
  if (art != this->art_off_) {
    this->art_off_ = art;
    if (art) {
      // The tile first: the picture goes away.
      show(this->h_.image, false);
      show(this->h_.tile, true);
    }
    this->art_->set_home_off(art);
    this->redraw_ = true;
  }
  if (favorites != this->favorite_art_off_) {
    this->favorite_art_off_ = favorites;
    this->stale_ = true;
  }
}

void SonosDialUi::loop() {
#ifdef USE_SONOS_DIAL_UI_DEBUG
  this->run_debug_();
#endif
  const uint32_t now = millis();
  if (network::is_connected()) {
    this->offline_since_ = 0;
    this->was_online_ = true;
  } else if (this->offline_since_ == 0) {
    this->offline_since_ = now | 1;
  }

  // Automatic return: home, and the ring target of the setting.
  const uint32_t quiet = now - this->last_input_;
  if (quiet >= (this->place_ == Screen::QR ? QR_MS : RETURN_MS) &&
      (this->place_ != Screen::HOME || this->other_target_)) {
    this->place_ = Screen::HOME;
    this->other_target_ = false;
    this->asked_volume_ = -1;
    this->redraw_ = true;
  }
  if (this->number_ && now - this->turned_at_ >= NUMBER_MS) {
    this->number_ = false;
    this->redraw_ = true;
  }
  if (this->asked_volume_ >= 0 && now - this->turned_at_ >= ASKED_MS) {
    this->asked_volume_ = -1;
    this->redraw_ = true;
  }
  this->check_memory_();
  if (this->note_until_ != 0 && (int32_t) (now - this->note_until_) >= 0) {
    this->note_until_ = 0;
    this->redraw_ = true;
  }
  if (this->in_use_ && quiet >= IN_USE_MS) {
    this->in_use_ = false;
  }
  // A download holds the Sonos task: between two of them it gets only one step
  // of a full read done.
  const bool art_waits = this->in_use_ || this->sonos_->controller().busy();
  if (art_waits != this->art_waits_) {
    this->art_waits_ = art_waits;
    this->art_->set_in_use(art_waits);
  }

  if (this->view_.reading && now - this->reading_since_ >= READING_MS)
    this->stale_ = true;

  // Not more than 5 times a second, also when every speaker reports something.
  if (this->stale_ && now - this->last_read_ >= 200) {
    this->stale_ = false;
    this->last_read_ = now;
    this->read_state_();
    this->redraw_ = true;
  }
  if (now - this->last_tick_ >= 1000) {
    this->last_tick_ = now;
    this->redraw_ = true;  // the clock and the IP address; the setters skip what did not change
  }
  if (this->redraw_ || this->pick_screen_() != this->shown_) {
    this->redraw_ = false;
    this->render_();
  }
}

// ---------------------------------------------------------------- drawing

void SonosDialUi::render_() {
  const Screen s = this->pick_screen_();
  if (s != this->shown_) {
    ESP_LOGD(TAG, "Screen %d", (int) s);
    this->shown_ = s;
  }
  switch (s) {
    case Screen::HOME:
      this->render_home_();
      break;
    case Screen::FAVORITES:
      this->render_favorites_();
      break;
    case Screen::QR:
    case Screen::SETUP:
    case Screen::CHOOSE_ROOM:
      this->render_qr_(s);
      break;
    case Screen::MESSAGE:
      this->render_message_();
      break;
    case Screen::ALARM:
      this->render_alarm_();
      break;
    case Screen::IDLE:
      this->render_idle_();
      break;
  }
  show(this->home_, s == Screen::HOME);
  show(this->favorites_, s == Screen::FAVORITES);
  show(this->qr_, s == Screen::QR || s == Screen::SETUP || s == Screen::CHOOSE_ROOM);
  show(this->message_, s == Screen::MESSAGE);
  show(this->alarm_, s == Screen::ALARM);
  show(this->idle_, s == Screen::IDLE);
  // An install at night does not light up the room.
  this->set_dim_(s == Screen::IDLE || (this->dimmed_ && this->update_percent_() >= 0));
}

// A picture, or without one a colored tile with an icon. An empty
// `color_from` gives the plain card color.
void SonosDialUi::set_tile_(lv_obj_t *box, lv_obj_t *image, lv_obj_t *icon, const lv_image_dsc_t *art,
                            const char *glyph, uint32_t color_from) {
  if (art != nullptr) {
    // The home art keeps its address when the picture changes.
    if (lv_image_get_src(image) != art)
      lv_image_set_src(image, art);
    else if (lv_obj_is_hidden(image))
      lv_obj_invalidate(image);
  } else {
    if (color_from != 0) {
      const float hue = color_from % 360;
      set_fill(box, hsl(hue, 0.70f, 0.62f), hsl(fmodf(hue + 50, 360), 0.65f, 0.38f));
    } else {
      set_fill(box, CARD, CARD);
    }
    set_text(icon, glyph);
    set_color(icon, color_from != 0 ? WHITE : MUTED);
  }
  show(image, art != nullptr);
  show(box, art == nullptr);
}

void SonosDialUi::render_home_() {
  auto &h = this->h_;
  const View &v = this->view_;
  const bool group = this->group_target_();
  const uint32_t color = group ? MINT : YELLOW;

  show(h.label, v.members > 1);
  if (v.members > 1) {
    set_text(h.label, group ? "All " + std::to_string(v.members) + " rooms"
                            : fit(v.label, this->settings_->ring_group() ? " only" : " + " + std::to_string(v.members - 1),
                                  this->f_("f15s"), 112));
    set_fill(h.label, group ? MINT : MEMBER, group ? MINT : MEMBER);
    set_color(h.label, group ? MINT_INK : WHITE);
  }

  const char *icon = v.kind == View::NOTHING   ? ICON_MUSIC_OFF
                     : v.kind == View::TV      ? ICON_TV
                     : v.kind == View::LINE_IN ? ICON_LINE_IN
                                               : ICON_MUSIC;
  this->set_tile_(h.tile, h.image, h.icon, v.kind == View::MEDIA ? this->art_->home() : nullptr, icon,
                  v.kind == View::MEDIA ? fnv1a_hash(v.title.c_str()) | 1 : 0);

  const int volume = this->volume_();
  const bool number = this->number_ && volume >= 0;
  const bool paused = !number && !v.playing && v.kind != View::NOTHING;
  show(h.cover, number || paused);
  show(h.number, number);
  show(h.paused, paused);
  const lv_opa_t opa = number ? 209 : 168;  // 0.82, 0.66
  if (lv_obj_get_style_bg_opa(h.cover, LV_PART_MAIN) != opa)
    lv_obj_set_style_bg_opa(h.cover, opa, 0);

  set_text(h.title, v.title);
  const bool note = this->note_until_ != 0;
  set_text(h.artist, note ? this->note_text_ : v.sub);
  set_color(h.artist, note ? WHITE : MUTED);

  show(h.volume, volume >= 0);
  show(h.volume_icon, volume >= 0);
  const uint32_t arc = volume >= 0 ? color : TRACK;
  if (!lv_color_eq(lv_obj_get_style_arc_color(h.arc, LV_PART_INDICATOR), lv_color_hex(arc)))
    lv_obj_set_style_arc_color(h.arc, lv_color_hex(arc), LV_PART_INDICATOR);
  if (lv_arc_get_value(h.arc) != std::max(volume, 0))
    lv_arc_set_value(h.arc, std::max(volume, 0));
  // An empty indicator with round ends still draws a dot.
  const lv_opa_t shown = volume > 0 ? LV_OPA_COVER : LV_OPA_TRANSP;
  if (lv_obj_get_style_arc_opa(h.arc, LV_PART_INDICATOR) != shown)
    lv_obj_set_style_arc_opa(h.arc, shown, LV_PART_INDICATOR);
  if (volume >= 0) {
    const std::string n = std::to_string(volume);
    set_color(h.volume, color);
    set_color(h.volume_icon, color);
    set_text(h.number, n);
    if (n != lv_label_get_text(h.volume)) {
      lv_label_set_text(h.volume, n.c_str());
      lv_obj_align(h.volume_icon, LV_ALIGN_TOP_MID, n.size() == 1 ? -7 : n.size() == 2 ? -11 : -16, 204);
      lv_obj_align_to(h.volume, h.volume_icon, LV_ALIGN_OUT_RIGHT_MID, 5, 0);
    }
  }
}

void SonosDialUi::render_favorites_() {
  const int n = this->favorite_count_();
  auto put = [this, n](const Tile &t, int i) {
    i = (i % n + n) % n;
    if (i == n - 1) {
      this->set_tile_(t.box, t.image, t.icon, nullptr, ICON_COG, 0);
      return;
    }
    const core::FavoriteRow &f = this->favs_[i];
    const bool input = f.favorite == nullptr;
    this->set_tile_(t.box, t.image, t.icon, input ? nullptr : this->art_->favorite(f.favorite->album_art_uri),
                    !input ? ICON_MUSIC : f.tv ? ICON_TV : ICON_LINE_IN, fnv1a_hash(f.title().c_str()) | 1);
  };
  put(this->f_now_, this->index_);
  put(this->f_prev_, this->index_ - 1);
  put(this->f_next_, this->index_ + 1);
  // With one or two items the same one would show on both sides.
  for (const Tile *t : {&this->f_prev_, &this->f_next_})
    if (n < 2 || (n == 2 && t == &this->f_prev_)) {
      show(t->box, false);
      show(t->image, false);
    }
  set_text(this->f_name_, this->index_ == n - 1 ? "Settings" : this->favs_[this->index_].title());
  set_text(this->f_count_, std::to_string(this->index_ + 1) + " of " + std::to_string(n) +
                               (this->favs_more_ > 0 ? "+" : ""));
}

void SonosDialUi::render_qr_(Screen s) {
  const bool setup = s == Screen::SETUP;
  std::string code;
  if (setup) {
    auto *wifi = wifi::global_wifi_component;
    if (wifi == nullptr)
      return;
    const auto ap = wifi->get_ap();
    const std::string pass = ap.get_password().str();
    code = std::string("WIFI:T:") + (pass.empty() ? "nopass" : "WPA") + ";S:" + qr_escape(ap.get_ssid().str()) +
           ";P:" + qr_escape(pass) + ";;";
    set_text(this->q_text_, "Scan to set\nup the WiFi");
  } else {
    const std::string ip = ip_text();
    code = "http://" + ip + "/?token=" + this->settings_->token();
    set_text(this->q_text_, s == Screen::CHOOSE_ROOM ? "Scan to choose\nthe room" : "Scan for settings");
    set_text(this->q_ip_, ip);
  }
  show(this->q_ip_, s == Screen::QR);
  show(this->q_card_, !setup);
  if (code != this->q_shown_) {
    this->q_shown_ = code;
    // The setup code is white on the page, the others dark on a white card.
    lv_qrcode_set_dark_color(this->q_code_, lv_color_hex(setup ? WHITE : BG));
    lv_qrcode_set_light_color(this->q_code_, lv_color_hex(setup ? BG : WHITE));
    lv_qrcode_update(this->q_code_, code.c_str(), code.size());
  }
}

void SonosDialUi::render_message_() {
  const char *icon = ICON_CLOSE;
  uint32_t color = CORAL;
  std::string title, sub = "Trying again";
  if (const int percent = this->update_percent_(); percent >= 0) {
    icon = ICON_UPDATE;
    color = YELLOW;
    title = "Updating " + std::to_string(percent) + "%";
    sub = "Keep it plugged in";
  } else if (this->offline_since_ != 0 && !this->was_online_) {
    icon = ICON_SPEAKER;
    color = YELLOW;
    title = "Sonos Dial";
    sub = "Connecting to the WiFi";
  } else if (this->offline_since_ != 0) {
    icon = ICON_WIFI_OFF;
    title = "No WiFi";
  } else if (this->view_.kind == View::NO_ROOM && this->view_.not_found) {
    icon = ICON_SPEAKER;
    title = "Room not found";
    sub = "Swipe up for settings";
  } else if (this->view_.kind == View::NO_ROOM) {
    icon = ICON_SPEAKER;
    color = YELLOW;
    title = "Looking for speakers";
    sub = "This takes a few seconds";
  } else {
    title = this->view_.label + " is offline";
  }
  // The title takes two lines with a long room name.
  lv_point_t p;
  lv_text_get_size(&p, title.c_str(), this->f_("f20s"), 0, 0, 200, LV_TEXT_FLAG_NONE);
  if (p.y > 2 * lv_font_get_line_height(this->f_("f20s"))) {
    // Only a room name is this long. Cut off, it would hide what is wrong.
    title = this->view_.label;
    sub = "Offline, trying again";
  }
  set_text(this->m_icon_, icon);
  set_fill(this->m_circle_, color, color);
  set_text(this->m_title_, title);
  set_text(this->m_text_, sub);
  const int y = p.y > 30 ? 180 : 156;
  if (lv_obj_get_style_y(this->m_text_, LV_PART_MAIN) != y)
    lv_obj_set_y(this->m_text_, y);
}

void SonosDialUi::render_alarm_() {
  std::string at = this->view_.alarm_time;
  const ESPTime t = this->time_->now();
  if (at.empty() && t.is_valid())
    at = clock_text(t.hour, t.minute);
  set_text(this->a_time_, at);
  set_text(this->a_room_, this->view_.alarm_room + " alarm");
}

void SonosDialUi::render_idle_() {
  const ESPTime t = this->time_->now();
  if (!t.is_valid())
    return;
  set_text(this->i_time_, clock_text(t.hour, t.minute));
  static const char *const DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static const char *const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  set_text(this->i_date_, std::string(DAYS[(t.day_of_week + 6) % 7]) + ", " + MONTHS[(t.month + 11) % 12] + " " +
                              std::to_string(t.day_of_month));
}

void SonosDialUi::set_dim_(bool dim) {
  if (dim == this->dimmed_)
    return;
  this->dimmed_ = dim;
  auto call = this->backlight_->make_call();
  call.set_state(true);
  call.set_brightness(dim ? 0.15f : 1.0f);
  call.set_transition_length(dim ? 1500 : 200);
  call.perform();
}

// ---------------------------------------------------------------- input

void SonosDialUi::input_() {
  this->last_input_ = millis();
  this->redraw_ = true;
  this->in_use_ = true;
  if (!this->art_waits_) {
    this->art_waits_ = true;
    this->art_->set_in_use(true);
  }
}

void SonosDialUi::go_(Screen s) {
  this->place_ = s;
  this->number_ = false;
}

void SonosDialUi::note_(const std::string &text) {
  this->note_text_ = text;
  this->note_until_ = (millis() + NOTE_MS) | 1;
  this->redraw_ = true;
}

bool SonosDialUi::may_send_(const char *what) {
#ifdef USE_SONOS_DIAL_UI_DEBUG
  if (this->dry_until_ != 0 && (int32_t) (millis() - this->dry_until_) < 0) {
    ESP_LOGI(TAG, "Dry run: would send %s", what);
    return false;
  }
#endif
  ESP_LOGD(TAG, "Send %s", what);
  return true;
}

void SonosDialUi::turn(int steps) {
  if (this->update_percent_() >= 0)
    return;
  const Screen s = this->pick_screen_();
  this->input_();
  if (s == Screen::FAVORITES) {
    this->select_(this->index_ + steps);
    return;
  }
  if (s != Screen::HOME && s != Screen::IDLE)
    return;
  const int from = this->volume_();
  const bool group = this->group_target_();
  if (from < 0) {
    if (group ? this->view_.group_fixed : this->view_.room_fixed)
      this->note_("The volume is fixed");
    return;  // or the speaker did not say it yet
  }
  const uint32_t now = millis();
  // A volume that is above the maximum already (set in the Sonos app) stays
  // until the ring turns it down.
  const int top = std::max<int>(from, this->settings_->max_volume());
  const int to = std::max(0, std::min(top, from + steps * VOLUME_STEP));
  if (to == from && steps > 0 && top < 100)
    this->note_("Maximum volume");
  const bool first = this->asked_volume_ < 0;
  this->asked_volume_ = to;
  this->asked_for_ = this->target_();
  this->turned_at_ = now;
  this->number_ = true;
  if (to == from || !this->may_send_(group ? "group volume" : "room volume"))
    return;
  auto &ctl = this->sonos_->controller();
  if (!group) {
    ctl.set_room_volume(this->view_.room, to);
    return;
  }
  // The speakers keep the balance between the rooms from here on.
  if (first)
    ctl.begin_group_volume(this->view_.coordinator);
  ctl.set_group_volume(this->view_.coordinator, to);
}

void SonosDialUi::press() {
  if (this->update_percent_() >= 0)
    return;
  const Screen s = this->pick_screen_();
  ESP_LOGD(TAG, "Press on screen %d, %s", (int) s, this->view_.playing ? "playing" : "not playing");
  this->input_();
  switch (s) {
    case Screen::HOME:
    case Screen::IDLE:
      this->number_ = false;
      this->toggle_play_();
      break;
    case Screen::FAVORITES:
      if (this->index_ == this->favorite_count_() - 1)
        this->go_(Screen::QR);
      else
        this->play_favorite_();
      break;
    case Screen::QR:
      this->go_(Screen::HOME);
      break;
    case Screen::ALARM:
      this->snooze_();
      break;
    default:
      break;
  }
}

void SonosDialUi::swipe(Swipe dir) {
  if (this->update_percent_() >= 0)
    return;
  const Screen s = this->pick_screen_();
  this->input_();
  if (s == Screen::FAVORITES || s == Screen::QR) {
    if (dir == Swipe::DOWN)
      this->go_(Screen::HOME);
    return;
  }
  if (dir == Swipe::UP && (s == Screen::HOME || s == Screen::IDLE || (s == Screen::MESSAGE && this->offline_since_ == 0))) {
    // From a message too: Settings is in this list.
    this->select_(0);
    this->go_(Screen::FAVORITES);
    return;
  }
  if (s != Screen::HOME || (dir != Swipe::LEFT && dir != Swipe::RIGHT))
    return;
  this->number_ = false;
  if (this->view_.reading)
    return;
  const bool next = dir == Swipe::LEFT;
  if (next ? !this->view_.can_next : !this->view_.can_previous) {
    this->note_("Cannot skip here");
    return;
  }
  if (!this->may_send_(next ? "next" : "previous"))
    return;
  auto &ctl = this->sonos_->controller();
  next ? ctl.next(this->view_.coordinator) : ctl.previous(this->view_.coordinator);
}

void SonosDialUi::tap(int x, int y) {
  if (this->update_percent_() >= 0)
    return;
  const Screen s = this->pick_screen_();
  this->input_();
  auto in = [x, y](int left, int top, int w, int h) { return x >= left && x < left + w && y >= top && y < top + h; };
  if (s == Screen::HOME && this->view_.members > 1 && in(55, 0, 130, 50)) {
    this->other_target_ = !this->other_target_;
    this->asked_volume_ = -1;
    this->number_ = false;
  } else if (s == Screen::HOME && in(64, 50, 112, 106)) {
    this->press();  // the art and a small margin
  } else if (s == Screen::FAVORITES && in(34, 50, 172, 148)) {
    this->press();
  } else if (s == Screen::ALARM && in(30, 107, 180, 60)) {
    this->snooze_();
  } else if (s == Screen::ALARM && in(54, 167, 132, 60)) {
    this->stop_alarm_();
  }
}

void SonosDialUi::touch_event(lv_event_code_t code) {
  lv_indev_t *indev = lv_indev_active();
  if (indev == nullptr)
    return;
  lv_point_t p;
  lv_indev_get_point(indev, &p);
  if (code == LV_EVENT_PRESSED) {
    this->touch_x_ = p.x;
    this->touch_y_ = p.y;
    return;
  }
  const int dx = p.x - this->touch_x_, dy = p.y - this->touch_y_;
  if (std::max(abs(dx), abs(dy)) < SWIPE_PX)
    this->tap(this->touch_x_, this->touch_y_);
  else if (abs(dx) > abs(dy))
    this->swipe(dx < 0 ? Swipe::LEFT : Swipe::RIGHT);
  else
    this->swipe(dy < 0 ? Swipe::UP : Swipe::DOWN);
}

void SonosDialUi::toggle_play_() {
  const View &v = this->view_;
  if (v.reading)
    return;
  if (v.kind == View::NOTHING) {
    this->select_(0);
    this->go_(Screen::FAVORITES);
    return;
  }
  auto &ctl = this->sonos_->controller();
  if (!v.playing) {
    if (this->may_send_("play"))
      ctl.play(v.coordinator);
  } else if (this->may_send_(v.can_pause ? "pause" : "stop")) {
    v.can_pause ? ctl.pause(v.coordinator) : ctl.stop_playback(v.coordinator);
  }
}

void SonosDialUi::play_favorite_() {
  const core::FavoriteRow f = this->favs_[this->index_];
  this->go_(Screen::HOME);
  if (this->view_.kind == View::NO_ROOM || this->view_.kind == View::OFFLINE)
    return;
  this->note_("Starting " + f.title());
  if (this->may_send_("play favorite"))
    this->sonos_->controller().play_favorite(this->view_.coordinator, f.id());
}

void SonosDialUi::snooze_() {
  if (this->may_send_("snooze"))
    this->sonos_->controller().snooze_alarm(this->view_.coordinator, SNOOZE_MINUTES);
}

void SonosDialUi::stop_alarm_() {
  if (this->may_send_("stop alarm"))
    this->sonos_->controller().stop_alarm(this->view_.coordinator);
}

// ---------------------------------------------------------------- debug

#ifdef USE_SONOS_DIAL_UI_DEBUG
// GET /ui?turn=2, ?press=1, ?tap=x,y, ?swipe=up, ?demo=alarm, ?room=Kitchen, ?max=40, ?dry=1 and
// ?shot=<row>. A demo ends with ?demo= (empty), a dry run after 10 minutes.
class DebugHandler : public AsyncWebHandler {
 public:
  explicit DebugHandler(SonosDialUi *ui) : ui_(ui) {}
  bool canHandle(AsyncWebServerRequest *request) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    return request->method() == HTTP_GET && request->url_to(buf) == "/ui";
  }
  void handleRequest(AsyncWebServerRequest *request) override {
    if (request->hasParam("shot")) {
      uint16_t *px = this->ui_->debug_shot(atoi(request->arg("shot").c_str()));
      if (px == nullptr) {
        request->send(500, "text/plain", "no picture");
        return;
      }
      httpd_req_t *req = *request;
      httpd_resp_set_type(req, "application/octet-stream");
      httpd_resp_send(req, reinterpret_cast<const char *>(px), 240 * SonosDialUi::SHOT_ROWS * 2);
      free(px);
      return;
    }
    for (const char *k : {"dry", "demo", "room", "turn", "press", "swipe", "tap", "max"})
      if (request->hasParam(k))
        this->ui_->debug_request(std::string(k) + "=" + request->arg(k).c_str());
    request->send(200, "text/plain", "ok\n");
  }

 protected:
  SonosDialUi *ui_;
};

void SonosDialUi::debug_request(const std::string &query) {
  LockGuard guard(this->debug_lock_);
  this->debug_queue_.push_back(query);
}

void SonosDialUi::run_debug_() {
  if (this->debug_base_ != nullptr) {
    this->debug_base_->init();
    this->debug_base_->add_handler_without_auth(new DebugHandler(this));
    this->debug_base_ = nullptr;
  }
  std::vector<std::string> queue;
  {
    LockGuard guard(this->debug_lock_);
    queue.swap(this->debug_queue_);
  }
  for (const auto &q : queue) {
    ESP_LOGI(TAG, "Debug: %s", q.c_str());
    const size_t eq = q.find('=');
    const std::string k = q.substr(0, eq), v = q.substr(eq + 1);
    int x = 0, y = 0;
    if (k == "dry") {
      this->dry_until_ = v == "1" ? (millis() + 600000) | 1 : 0;
    } else if (k == "demo") {
      this->demo_ = v;
      this->stale_ = true;
    } else if (k == "room") {
      this->debug_room_.clear();
      this->debug_label_ = v;
      this->sonos_->controller().follow_room(this->settings_->default_room());
      this->stale_ = true;
    } else if (k == "max") {
      // Saved. It takes a byte: more than that must not wrap to a lower number.
      this->settings_->set_max_volume(std::min(strtoul(v.c_str(), nullptr, 10), 255UL));
    } else if (k == "turn") {
      this->turn(atoi(v.c_str()));
    } else if (k == "press") {
      this->press();
    } else if (k == "swipe") {
      if (v == "up" || v == "down" || v == "left" || v == "right")
        this->swipe(v == "up" ? Swipe::UP : v == "down" ? Swipe::DOWN : v == "left" ? Swipe::LEFT : Swipe::RIGHT);
    } else if (k == "tap" && sscanf(v.c_str(), "%d,%d", &x, &y) == 2) {
      this->tap(x, y);
    }
  }
  if (!this->debug_label_.empty()) {
    // The Dial knows the other rooms only while it is asked for them.
    const auto choices = this->sonos_->controller().room_choices();
    if (choices.known) {
      for (const auto &r : choices.rooms)
        if (r.label == this->debug_label_)
          this->debug_room_ = r.uuid;
      this->debug_label_.clear();
      this->stale_ = true;
    }
  }
  if (!this->debug_room_.empty())
    this->sonos_->controller().follow_room(this->debug_room_);  // the settings page can have changed it
  if (this->shot_y_ >= 0 && this->shot_rows_ == 0) {
    const int top = this->shot_y_;
    lv_area_t area{0, top, 239, top + SHOT_ROWS - 1};
    lv_obj_invalidate_area(this->page_->obj, &area);
    this->shot_rows_ = -1;
  }
}

// A picture of the full screen needs 115 KB, so it goes in strips that are
// copied from what LVGL sends to the display.
uint16_t *SonosDialUi::debug_shot(int y) {
  if (y < 0 || y > 240 - SHOT_ROWS)
    return nullptr;
  auto *px = static_cast<uint16_t *>(calloc(240 * SHOT_ROWS, 2));
  if (px == nullptr)
    return nullptr;
  xSemaphoreTake(this->shot_done_, 0);
  this->shot_ = px;
  this->shot_rows_ = 0;
  this->shot_y_ = y;
  const bool ok = xSemaphoreTake(this->shot_done_, pdMS_TO_TICKS(3000)) == pdTRUE;
  if (ok)
    return px;
  this->shot_y_ = -1;
  delay(100);  // the main loop can be in a copy
  free(px);
  return nullptr;
}

void SonosDialUi::on_flush_(lv_event_t *e) {
  const int top = this->shot_y_;
  if (top < 0 || this->shot_rows_ == 0)
    return;
  const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(e));
  const lv_draw_buf_t *buf = lv_display_get_buf_active(lv_display_get_default());
  // Only the strip that run_debug_() asked for, or an area that holds it.
  if (buf == nullptr || area->x1 != 0 || area->x2 != 239 || area->y1 > top || area->y2 < top + SHOT_ROWS - 1)
    return;
  const uint32_t stride = lv_draw_buf_width_to_stride(240, LV_COLOR_FORMAT_RGB565);
  for (int i = 0; i < SHOT_ROWS; i++)
    memcpy(this->shot_ + i * 240, buf->data + (top - area->y1 + i) * stride, 480);
  this->shot_y_ = -1;
  xSemaphoreGive(this->shot_done_);
}
#endif

}  // namespace esphome::sonos_dial_ui
