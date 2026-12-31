// A picture on its way from the server to the screen.
#include "art.h"

#include <algorithm>

using namespace art;

namespace {

constexpr int GREEN = 0x07E0;

UI_TEST(art_home) {
  chip::WebServer web;
  web.on("/green.png", {.type = "image/png", .body = pictures::png(120, 120, 0x00FF00), .part = 1000});
  web.on("/cut.png", {.type = "image/png", .body = pictures::png(120, 120, 0x00FF00), .stop_after = 20000});
  Device d;
  d.on_main([&] { d.art.set_home("http://10.0.0.1:1400/green.png"); });
  CHECK(d.until([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == GREEN);
  d.on_main([&] { d.art.set_home("http://10.0.0.1:1400/cut.png"); });
  CHECK(d.until([&] { return web.count("/cut.png") == 1 && web.idle(); }));
  d.settle();
  CHECK(d.art.home() == nullptr);
}

// It goes through the flash, and is there after a restart.
UI_TEST(art_favorite) {
  chip::WebServer web;
  const std::string url = "https://pictures.example/green.jpg";
  // An old download is where this one goes.
  std::fill_n(chip::flash.bytes.begin(), 704 * 1024, 0);
  web.on(url, {.type = "image/jpeg", .body = pictures::jpeg(200, 200, 0x00FF00)});
  Device d;
  d.on_main([&] { d.art.set_favorites({url}); });
  CHECK(d.until([&] { return d.art.favorite(url) != nullptr; }));
  Device again;
  const int color = pixel(again.art.favorite(url), 48, 48);
  CHECK(color != -1 && (color & 0x07E0) >= 0x0780 && (color & 0xF81F) == 0);
  CHECK(web.count(url) == 1);
}

}  // namespace
