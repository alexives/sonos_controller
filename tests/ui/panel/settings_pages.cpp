// The page with the code for the settings page, and the page that sets up the
// WiFi.
#include "speakers.h"

#include <cstring>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"

using namespace panel;
using namespace esphome;

namespace {

lv_obj_t *find_qr(lv_obj_t *o) {
  if (lv_obj_is_hidden(o))
    return nullptr;
  if (lv_obj_check_type(o, &lv_qrcode_class))
    return o;
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    if (lv_obj_t *found = find_qr(lv_obj_get_child(o, i)))
      return found;
  return nullptr;
}

// The QR code on the screen holds exactly `text`: its pixels are those of a
// code that is made here from it.
bool qr_is(const std::string &text) {
  bool same = false;
  t->on_main([&] {
    lv_obj_t *shown = find_qr(lv_screen_active());
    if (shown == nullptr)
      return;
    lv_obj_t *want = lv_qrcode_create(lv_layer_sys());
    lv_qrcode_set_size(want, 220);
    lv_qrcode_set_dark_color(want, lv_color_hex(0x0E1433));
    lv_qrcode_set_light_color(want, lv_color_hex(0xFFFFFF));
    lv_qrcode_update(want, text.c_str(), text.size());
    const lv_draw_buf_t *a = lv_canvas_get_draw_buf(shown), *b = lv_canvas_get_draw_buf(want);
    same = a->data_size == b->data_size && memcmp(a->data, b->data, a->data_size) == 0;
    lv_obj_delete(want);
  });
  return same;
}

bool qr(const std::string &text) {
  return t->until([&] { return qr_is(text); });
}

// The gear has no label of its own to tap.
bool settings() {
  t->tap(434, 46);
  return see("Settings") && see("WiFi");
}

void address() {
  t->on_main([] { chip::ip = chip::EXAMPLE_IP; });
}

void lose_wifi(const std::string &password) {
  t->on_main([&] {
    wifi::WiFiAP ap;
    ap.set_ssid("Sonos Panel Setup");
    ap.set_password(password);
    wifi::global_wifi_component->set_ap(ap);
    wifi::global_wifi_component->connected = false;
    wifi::global_wifi_component->ap_active = true;
    chip::online = false;
  });
}

void wifi_is_back() {
  t->on_main([] {
    wifi::global_wifi_component->connected = true;
    wifi::global_wifi_component->ap_active = false;
    chip::online = true;
  });
}

UI_TEST(settings_code) {
  CHECK(panel::home());
  address();
  CHECK(settings());
  CHECK(see("http://192.0.2.10/") && see("Kitchen") && see("Test WiFi \u00B7 good signal") && see("test"));
  CHECK(qr("http://192.0.2.10/?token=test"));
  t->picture("settings");
  // A new token, as after a new password: the old code must go.
  t->on_main([] { panel_settings::global_panel_settings->change([](auto &v) { v.token = "newtoken"; }); });
  CHECK(qr("http://192.0.2.10/?token=newtoken"));
  CHECK(tap("Home"));
  CHECK(see("Groups") && gone("Settings"));
}

UI_TEST(settings_default_room) {
  CHECK(panel::home() && settings() && see("Kitchen"));
  t->on_main([] { panel_settings::global_panel_settings->set_default_room(""); });
  CHECK(see("Last selected") && gone("Kitchen"));
  t->on_main([] { panel_settings::global_panel_settings->set_default_room("RINCON_D"); });
  CHECK(see("Den") && gone("Last selected"));
}

UI_TEST(settings_signal) {
  CHECK(panel::home());
  const std::pair<int, const char *> signals[] = {
      {-60, "good"}, {-61, "fair"}, {-72, "fair"}, {-73, "weak"}};
  for (const auto &[rssi, word] : signals) {
    t->on_main([rssi = rssi] { wifi::global_wifi_component->rssi = rssi; });
    CHECK(settings());
    CHECK(see(std::string("Test WiFi \u00B7 ") + word + " signal"));
    CHECK(tap("Home") && see("Groups"));
  }
  t->on_main([] { wifi::global_wifi_component->connected = false; });
  CHECK(settings() && see("Not connected"));
}

// The setting turns the picture, and the touch points with it.
UI_TEST(settings_upside_down) {
  CHECK(panel::home());
  t->on_main([] { panel_settings::global_panel_settings->change([](auto &v) { v.upside_down = true; }); });
  settle();
  const auto at = t->find(PAUSE);
  CHECK(at.size() == 1);
  if (at.size() != 1)
    return;
  t->tap(479 - at[0].x, 799 - at[0].y);
  CHECK(see(PLAY) && t->net.get(K).state == "PAUSED_PLAYBACK");
}

UI_TEST(setup_page) {
  CHECK(panel::home());
  lose_wifi("abcdefghij");
  CHECK(see("Set up this panel"));
  CHECK(see("Sonos Panel Setup") && see("abcd efgh ij"));
  CHECK(qr("WIFI:T:WPA;S:Sonos Panel Setup;P:abcdefghij;;"));
  t->picture("setup");
  wifi_is_back();
  CHECK(see("Groups") && see("Kitchen + Bath") && gone("Set up this panel"));
}

// The signs that have a meaning in such a code are part of the password here.
UI_TEST(setup_password_with_signs) {
  CHECK(panel::home());
  lose_wifi("a;b,c:d\\e\"f");
  CHECK(see("a;b, c:d\\ e\"f"));
  CHECK(qr("WIFI:T:WPA;S:Sonos Panel Setup;P:a\\;b\\,c\\:d\\\\e\\\"f;;"));
}

UI_TEST(setup_open_network) {
  CHECK(panel::home());
  lose_wifi("");
  CHECK(see("Set up this panel"));
  CHECK(qr("WIFI:T:nopass;S:Sonos Panel Setup;P:;;"));
}

// It stays for as long as there is no WiFi, at full light.
UI_TEST(setup_page_stays) {
  CHECK(panel::home());
  lose_wifi("abcdefghij");
  CHECK(see("Set up this panel"));
  chip::pass(3600000);
  settle();
  CHECK(t->shown("Set up this panel") == 1);
  CHECK(backlight->remote_values.get_brightness() == 1.0f);
}

// No setup page while the WiFi only looks for its network, or has it.
UI_TEST(setup_page_only_with_its_own_wifi) {
  CHECK(panel::home());
  t->on_main([] { wifi::global_wifi_component->connected = false; });
  settle();
  CHECK(t->shown("Set up this panel") == 0);
  t->on_main([] {
    wifi::global_wifi_component->connected = true;
    wifi::global_wifi_component->ap_active = true;
  });
  settle();
  CHECK(t->shown("Set up this panel") == 0 && t->shown("Groups") == 1);
}

}  // namespace
