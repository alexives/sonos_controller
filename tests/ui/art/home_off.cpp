// The block of the home art goes back when the RAM is short, and is taken again.
#include "art.h"

#include <thread>

using namespace art;

namespace {

const std::string SLOW = "http://10.0.0.1/slow.png", ONE = "http://10.0.0.1/one.png", TWO = "http://10.0.0.1/two.png";

void off(Device &d, bool on) {
  d.on_main([&] { d.art.set_home_off(on); });
}

UI_TEST(art_home_off_and_on) {
  chip::WebServer web;
  web.on("one.png", picture(0xFF0000));
  web.on("two.png", picture(0x00FF00));
  Device d;
  const int with = heap_blocks();
  d.home(ONE);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  off(d, true);
  CHECK(d.art.home() == nullptr && chip::heap_blocks == with - 1);
  // Nothing loads, also for a new song.
  d.home(TWO);
  d.later(5000);
  CHECK(web.count("two.png") == 0 && d.art.home() == nullptr && !d.art.loading());
  off(d, false);
  CHECK(chip::heap_blocks == with);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == GREEN && web.count("one.png") == 1);
}

// The task writes to the block, so it goes back only when that has ended.
UI_TEST(art_home_off_in_a_download) {
  chip::WebServer web;
  web.on("slow.png", [&web](const chip::WebRequest &) {
    return web.count("slow.png") == 1 ? slow(0x0000FF) : picture(0x0000FF);
  });
  Device d;
  const int with = heap_blocks();
  d.home(SLOW);
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  CHECK(d.art.loading());
  // real time: no event says that the decoder has the block
  std::this_thread::sleep_for(std::chrono::milliseconds(200));  // the decoder has the block now
  const int busy = chip::heap_blocks;
  off(d, true);
  CHECK(d.art.home() == nullptr && chip::heap_blocks >= busy - 1 && d.art.loading());
  CHECK(chip::heap_blocks >= with);
  CHECK(d.until([&] { return !d.art.loading() && chip::heap_blocks == with - 1; }));
  CHECK(d.art.home() == nullptr && d.changes == 0);
  off(d, false);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == BLUE);
}

// Off and on again before the download ends: the block never went, and the
// picture comes.
UI_TEST(art_home_off_for_a_moment) {
  chip::WebServer web;
  web.on("slow.png", [&web](const chip::WebRequest &) {
    return web.count("slow.png") == 1 ? slow(0x0000FF) : picture(0x0000FF);
  });
  Device d;
  const int with = heap_blocks();
  d.home(SLOW);
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  off(d, true);
  off(d, false);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == BLUE && chip::heap_blocks == with);
}

// A pause: the block can go back, but is not taken until the pause is over.
UI_TEST(art_home_off_in_a_pause) {
  chip::WebServer web;
  web.on("one.png", picture(0xFF0000));
  Device d;
  const int with = heap_blocks();
  d.home(ONE);
  CHECK(d.soon([&] { return d.art.home() != nullptr && !d.art.loading(); }));
  d.on_main([&] { d.art.set_paused(true); });
  CHECK(d.art.loading() && !d.art.running());
  off(d, true);
  CHECK(d.art.home() == nullptr && chip::heap_blocks == with - 1);
  off(d, false);
  CHECK(chip::heap_blocks == with - 1);
  d.later(61000);
  CHECK(chip::heap_blocks == with - 1 && d.art.home() == nullptr && web.count("one.png") == 1);
  d.on_main([&] { d.art.set_paused(false); });
  CHECK(d.soon([&] { return d.art.home() != nullptr && !d.art.loading(); }));
  CHECK(chip::heap_blocks == with && pixel(d.art.home(), 48, 48) == RED && web.count("one.png") == 2);
}

// The block is not there: no picture, and a try each minute.
UI_TEST(art_home_block_is_missing) {
  chip::WebServer web;
  web.on("one.png", picture(0xFF0000));
  Device d;
  d.home(ONE);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  off(d, true);
  chip::largest_malloc = 10000;
  off(d, false);
  d.later(1000);
  CHECK(d.art.home() == nullptr && web.count("one.png") == 1);
  chip::largest_malloc = SIZE_MAX;
  d.later(50000);
  CHECK(d.art.home() == nullptr);
  d.later(10000);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == RED && web.count("one.png") == 2);
}

}  // namespace
