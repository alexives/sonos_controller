// The favorite pictures in flash.
#include "art.h"

#include <cstring>

using namespace art;

namespace {

// 0 to 71: a color of its own for each, the same after RGB565.
uint32_t color_of(int i) { return uint32_t((i % 31 + 1) * 8) << 16 | uint32_t(i / 31 * 8 + 8); }
int pixel_of(int i) { return (i % 31 + 1) << 11 | (i / 31 + 1); }

std::string url_of(int i) { return "http://10.0.0.1/" + std::to_string(i) + ".png"; }

// A server with the pictures 0 to n - 1.
void serve(chip::WebServer &web, int n) {
  for (int i = 0; i < n; i++)
    web.on("/" + std::to_string(i) + ".png",
           {.type = "image/png", .body = pictures::png(96, 96, color_of(i))});
}

std::vector<std::string> urls(int from, int to) {
  std::vector<std::string> out;
  for (int i = from; i < to; i++)
    out.push_back(url_of(i));
  return out;
}

// The partition with room for only `n` pictures.
void slots(int n) {
  booted();
  chip::flash.bytes.resize(SCRATCH + n * SLOT);
}

UI_TEST(art_cache_full) {
  chip::WebServer web;
  serve(web, 72);
  Device d;
  d.favorites(urls(0, 70));
  CHECK(d.soon([&] { return d.art.favorite(url_of(69)) != nullptr; }));
  // In the order of the list, one request for each.
  const auto requests = web.requests();
  CHECK(requests.size() == 70);
  for (size_t i = 0; i < requests.size(); i++)
    CHECK(requests[i].url == url_of(i));
  CHECK(d.changes == 70);
  // What it has is not loaded again.
  d.favorites(urls(0, 70));
  d.later(120000);
  CHECK(web.requests().size() == 70);

  // A restart finds all of them.
  Device again;
  for (int i = 0; i < 70; i++)
    CHECK(pixel(again.art.favorite(url_of(i)), 48, 48) == pixel_of(i));
  again.favorites(urls(0, 70));
  again.later(120000);
  CHECK(web.requests().size() == 70);

  // No room for one more while all 70 are favorites.
  again.favorites(urls(0, 71));
  again.later(120000);
  CHECK(web.requests().size() == 70);

  // It takes the place of one that no favorite uses now, and of no other.
  std::vector<std::string> list = urls(0, 71);
  list.erase(list.begin() + 7);
  again.favorites(list);
  CHECK(again.soon([&] { return again.art.favorite(url_of(70)) != nullptr; }));
  CHECK(!again.has(url_of(7)));
  for (int i = 0; i < 71; i++)
    if (i != 7)
      CHECK(pixel(again.art.favorite(url_of(i)), 48, 48) == pixel_of(i));
}

// A new list does not wait for the next look at the old one, a minute after
// all of it is there. The clock stands, but for what the test moves.
UI_TEST(art_cache_new_list) {
  chip::WebServer web;
  serve(web, 2);
  Device d;
  d.favorites(urls(0, 1));
  CHECK(d.done(web, "/0.png"));
  d.later(2000);
  d.favorites(urls(0, 2));
  CHECK(d.until([&] { return d.art.favorite(url_of(1)) != nullptr; }));
}

// An empty place goes first: a favorite that comes back is still there.
UI_TEST(art_cache_keeps_what_fits) {
  chip::WebServer web;
  serve(web, 3);
  slots(3);
  Device d;
  d.favorites(urls(0, 2));
  CHECK(d.soon([&] { return d.art.favorite(url_of(1)) != nullptr; }));
  d.favorites({url_of(0), url_of(2)});
  CHECK(d.soon([&] { return d.art.favorite(url_of(2)) != nullptr; }));
  CHECK(d.has(url_of(1)));
  d.favorites(urls(0, 3));
  d.later(120000);
  CHECK(web.requests().size() == 3);
}

// What a picture is: its size and format for LVGL, the corners in the color of
// the page.
UI_TEST(art_picture) {
  chip::WebServer web;
  web.on("/green.png", picture(0x00FF00));
  Device d;
  // Before what uses it.
  CHECK(d.art.get_setup_priority() == esphome::setup_priority::DATA);
  d.favorites({"", "http://10.0.0.1/green.png", "http://10.0.0.1/green.png"});
  CHECK(d.done(web, "/green.png"));
  d.later(120000);
  CHECK(web.requests().size() == 1);
  CHECK(d.art.favorite("") == nullptr);
  const lv_image_dsc_t *p = d.art.favorite("http://10.0.0.1/green.png");
  CHECK(p != nullptr && p->header.magic == LV_IMAGE_HEADER_MAGIC && p->header.cf == LV_COLOR_FORMAT_RGB565);
  CHECK(p != nullptr && p->header.w == 96 && p->header.h == 96 && p->header.stride == 192 && p->data_size == 96 * 192);
  constexpr int PAGE = 0x08A6;  // 0x0E1433
  CHECK(pixel(p, 0, 0) == PAGE && pixel(p, 95, 95) == PAGE && pixel(p, 14, 14) == GREEN && pixel(p, 48, 0) == GREEN);
}

// A damaged entry is an empty one, and its picture is loaded again.
UI_TEST(art_cache_damaged) {
  chip::WebServer web;
  serve(web, 3);
  Device d;
  d.favorites(urls(0, 3));
  CHECK(d.soon([&] { return d.art.favorite(url_of(2)) != nullptr; }));
  chip::flash.bytes[SCRATCH + SLOT] ^= 1;  // the mark of the second one
  Device again;
  CHECK(again.has(url_of(0)) && !again.has(url_of(1)) && again.has(url_of(2)));
  again.favorites(urls(0, 3));
  CHECK(again.soon([&] { return again.art.favorite(url_of(1)) != nullptr; }));
  CHECK(web.requests().size() == 4);
  CHECK(pixel(Device().art.favorite(url_of(1)), 48, 48) == pixel_of(1));
}

// The pictures of an older version are where they were, but not as this one
// has them: its mark is another one.
UI_TEST(art_cache_of_an_older_version) {
  chip::WebServer web;
  serve(web, 2);
  Device d;
  d.favorites(urls(0, 2));
  CHECK(d.soon([&] { return d.art.favorite(url_of(1)) != nullptr; }));
  for (int i = 0; i < 2; i++) {
    CHECK(memcmp(&chip::flash.bytes[SCRATCH + i * SLOT], "3RAD", 4) == 0);
    chip::flash.bytes[SCRATCH + i * SLOT] = '2';
  }
  Device again;
  CHECK(!again.has(url_of(0)) && !again.has(url_of(1)));
  again.favorites(urls(0, 2));
  CHECK(again.soon([&] { return again.art.favorite(url_of(1)) != nullptr; }));
  CHECK(web.requests().size() == 4);
}

// A restart in the middle of a save, or a write that fails, leaves an empty
// place: the mark of an entry goes in last.
UI_TEST(art_cache_half_saved) {
  chip::WebServer web;
  serve(web, 1);
  Device d;
  chip::flash.writes_left = 1;
  d.favorites(urls(0, 1));
  CHECK(d.done(web, "/0.png"));
  CHECK(!d.has(url_of(0)) && d.changes == 0);
  CHECK(!Device().has(url_of(0)));
}

// A favorite with no art takes no place.
UI_TEST(art_cache_no_art) {
  chip::WebServer web;
  serve(web, 1);
  slots(1);
  Device d;
  d.favorites(urls(0, 1));
  CHECK(d.done(web, "/0.png"));
  d.favorites({""});
  d.later(120000);
  CHECK(d.has(url_of(0)));
}

// While a place is written it shows nothing. The old picture is still in the
// flash when the download fails.
UI_TEST(art_cache_replace) {
  chip::WebServer web;
  serve(web, 1);
  chip::WebReply cut = slow(0xFF0000);
  cut.stop_after = 20000;
  web.on("/cut.png", cut);
  slots(1);
  Device d;
  d.favorites(urls(0, 1));
  CHECK(d.done(web, "/0.png"));
  d.favorites({"http://10.0.0.1/cut.png"});
  CHECK(d.soon([&] { return web.count("/cut.png") == 1; }));
  CHECK(!d.has(url_of(0)));
  CHECK(d.done(web, "/cut.png"));
  CHECK(pixel(Device().art.favorite(url_of(0)), 48, 48) == pixel_of(0));
}

// With no partition, or one that cannot be used, the home art of a speaker
// still loads.
UI_TEST(art_no_flash) {
  chip::WebServer web;
  web.on("/green.png", picture(0x00FF00));
  web.on("https://pictures.example/green.png", picture(0x00FF00));
  booted();
  for (int what = 0; what < 3; what++) {
    chip::flash.missing = what == 0;
    chip::flash.fail_map = what == 1;
    if (what == 2)
      chip::flash.bytes.resize(SCRATCH + SLOT - 1);
    Device d;
    d.favorites({"http://10.0.0.1/green.png"});
    d.later(120000);
    CHECK(web.count("http://10.0.0.1/green.png") == what);
    d.home("https://pictures.example/green.png");
    d.settle();
    CHECK(d.art.home() == nullptr && !Peek::running(d.art));
    d.home("http://10.0.0.1/green.png");
    CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  }
  CHECK(web.count("https:") == 0);
}

}  // namespace
