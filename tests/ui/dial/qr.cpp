// The Dial's QR codes: the settings page and the setup WiFi.
#include <cstring>

#include "speakers.h"

#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"

using namespace dial;
using namespace esphome;

namespace {

// If the one code on the screen holds `text`, in these colors: it has the same
// pixels as a code that LVGL makes from them now.
bool code_is(const std::string &text, uint32_t dark, uint32_t light) {
  return t->until([&] {
    bool same = false;
    t->on_main([&] {
      const auto codes = widgets(&lv_qrcode_class);
      if (codes.size() != 1)
        return;
      lv_obj_t *other = lv_qrcode_create(lv_layer_top());
      lv_qrcode_set_size(other, 132);
      lv_qrcode_set_dark_color(other, lv_color_hex(dark));
      lv_qrcode_set_light_color(other, lv_color_hex(light));
      lv_qrcode_update(other, text.c_str(), text.size());
      const lv_draw_buf_t *a = lv_canvas_get_draw_buf(codes[0]), *b = lv_canvas_get_draw_buf(other);
      same = a->data_size == b->data_size && memcmp(a->data, b->data, a->data_size) == 0;
      lv_obj_delete(other);
    });
    return same;
  });
}

constexpr uint32_t PAGE = 0x0E1433;

// The settings page of the Dial at this address.
std::string page(const std::string &token = "test") { return "http://192.0.2.10/?token=" + token; }

UI_TEST(settings_code) {
  CHECK(home());
  CHECK(t->quiet());
  chip::ip = chip::EXAMPLE_IP;
  swipe_up();
  CHECK(see("Favorites"));
  t->turn(-1);
  CHECK(see("Settings"));
  t->press();
  CHECK(see("Scan for settings"));
  CHECK(see("192.0.2.10"));
  CHECK(code_is(page(), PAGE, WHITE));
  // A new token is a new code.
  change([](auto &v) { v.token = "other"; });
  CHECK(code_is(page("other"), PAGE, WHITE));
  // It stays for a minute, not for the 8 s of the other screens.
  t->advance(57000);
  settle();
  CHECK(t->shown("Scan for settings") == 1);
  t->turn(1);
  swipe_left();
  swipe_up();
  settle();
  CHECK(t->shown("Scan for settings") == 1);
  t->advance(57000);
  settle();
  CHECK(t->shown("Scan for settings") == 1);
  t->advance(3100);
  CHECK(see("First"));
  CHECK(t->net.get(K).count("SetVolume") == 0);
}

UI_TEST(settings_code_closes) {
  CHECK(home());
  auto open = [] {
    swipe_up();
    if (!see("Favorites"))
      return false;
    t->turn(-1);
    t->tap(120, 100);
    return see("Scan for settings");
  };
  CHECK(open());
  t->press();
  CHECK(see("First"));
  CHECK(open());
  swipe_down();
  CHECK(see("First"));
  CHECK(t->net.get(K).count("Pause") == 0);
}

UI_TEST(choose_room) {
  CHECK(home());
  CHECK(t->quiet());
  chip::ip = chip::EXAMPLE_IP;
  change([](auto &v) { v.default_room.clear(); });
  CHECK(see("Scan to choose\nthe room"));
  CHECK(code_is(page(), PAGE, WHITE));
  // The address is for the code from Settings only.
  CHECK(t->shown("192.0.2.10") == 0);
  // run.py compares it with dial/choose_room.png.
  t->picture("choose_room");
  t->press();
  t->turn(1);
  swipe_up();
  settle();
  CHECK(t->shown("Scan to choose\nthe room") == 1);
  change([](auto &v) { v.default_room = B; });
  CHECK(gone("Scan to choose\nthe room"));
  CHECK(t->shown("Favorites") == 0);
  CHECK(see("Bath + 1"));
  CHECK(see("40"));
}

UI_TEST(setup_wifi) {
  CHECK(home());
  t->on_main([] {
    chip::online = false;
    wifi::global_wifi_component->ap_active = true;
  });
  CHECK(see("Scan to set\nup the WiFi"));
  // White on the page, with no password.
  CHECK(code_is("WIFI:T:nopass;S:Sonos Setup;P:;;", WHITE, PAGE));
  CHECK(t->shown("No WiFi") == 0);
  // run.py compares it with dial/setup_wifi.png.
  t->picture("setup_wifi");
  t->on_main([] {
    auto ap = wifi::global_wifi_component->get_ap();
    ap.set_password("example-pass");
    wifi::global_wifi_component->set_ap(ap);
  });
  CHECK(code_is("WIFI:T:WPA;S:Sonos Setup;P:example-pass;;", WHITE, PAGE));
  // The signs that would end a field get a backslash, in the name too.
  t->on_main([] {
    auto ap = wifi::global_wifi_component->get_ap();
    ap.set_ssid("a\\b;c,d:e\"f");
    ap.set_password("1\\2;3,4:5\"6");
    wifi::global_wifi_component->set_ap(ap);
  });
  CHECK(code_is("WIFI:T:WPA;S:a\\\\b\\;c\\,d\\:e\\\"f;P:1\\\\2\\;3\\,4\\:5\\\"6;;", WHITE, PAGE));
  t->on_main([] {
    chip::online = true;
    wifi::global_wifi_component->ap_active = false;
  });
  CHECK(see("First"));
}

}  // namespace
