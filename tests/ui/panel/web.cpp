// What the Panel loads from the web.
#include "speakers.h"

#include "esphome/components/panel_settings/panel_settings.h"

#include "chip.h"
#include "pictures.h"
#include "test_web.h"

using namespace panel;
using namespace esphome;

namespace {

UI_TEST(web_song_art) {
  chip::WebServer web;
  web.on("10.0.0.1:1400/getaa", {.type = "image/png", .body = pictures::png(64, 64, 0x3366FF)});
  CHECK(see("Second") && gone(NO_ART));
  CHECK(t->until([&] { return web.count("/getaa") >= 1; }));
}

// 20 s after the start, with an album link in the settings.
UI_TEST(web_album_list) {
  chip::WebServer web;
  CHECK(panel::home());
  t->on_main([] {
    panel_settings::global_panel_settings->change(
        [](auto &v) { v.album_link = "https://www.icloud.com/sharedalbum/#TestAlbum"; });
  });
  CHECK(web.count("records/resolve") == 0);
  chip::pass(21000);
  CHECK(t->until([&] { return web.count("records/resolve") == 1; }));
  for (const auto &r : web.requests())
    if (r.url.find("records/resolve") != std::string::npos)
      CHECK(r.method == "POST" && r.url.find("https://") == 0 && r.body.find("\"TestAlbum\"") != std::string::npos);
}

}  // namespace
