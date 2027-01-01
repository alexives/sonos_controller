// The real dial_art, for the tests here. chip::flash (chip.h) is its
// partition, and a chip::WebServer (test_web.h) has the pictures.
#pragma once

#include <chrono>

#include "esphome/components/dial_art/dial_art.h"
#include "esphome/components/ui_test/ui_test.h"

#include "chip.h"
#include "pictures.h"
#include "test_web.h"

namespace art {

using esphome::dial_art::DialArt;
using esphome::ui_test::t;

// The flash, as dial_art.cpp divides it: the area for one download, then the slots.
constexpr uint32_t SCRATCH = 704 * 1024, SLOT = 20 * 1024;

// Parts of its state that a test needs. Not a subclass with objects: the
// coverage of the inline functions of dial_art.h would be in the test files.
struct Peek : DialArt {
  // A download runs, or its end is not handled yet.
  static bool running(const DialArt &art) { return art.*&Peek::running_; }
  // Where the next HTTPS download goes.
  static uint32_t &scratch_at(DialArt &art) { return art.*&Peek::scratch_at_; }
};

// The dial_art of the build itself can set up after a test starts. It takes a
// buffer and maps the flash, so wait before a count of the blocks, or before
// the flash moves. The main loop runs only after every setup.
inline void booted() { t->on_main([] {}); }
inline int heap_blocks() {
  booted();
  return chip::heap_blocks;
}

// A start of the Dial. A second one, with the first at rest, is a restart: it
// finds what the flash has.
struct Device {
  Device() {
    this->art.set_background(0x0E1433);
    t->on_main([this] {
      this->art.add_on_change_callback([this] { this->changes++; });
      this->art.setup();
    });
  }
  void on_main(const std::function<void()> &fn) { t->on_main(fn); }
  // Runs its loop until `ok`, which can use `art`; false after 10 s.
  bool until(const std::function<bool()> &ok) {
    return t->until([&] {
      bool yes = false;
      t->on_main([&] {
        this->art.loop();
        yes = ok();
      });
      return yes;
    });
  }

  // The same with a clock that runs fast, so that the waits of dial_art are short.
  bool soon(const std::function<bool()> &ok) {
    return this->until([&] {
      chip::pass(200);
      return ok();
    });
  }
  // Until `web` has had `n` requests for `part`, and what they started is over.
  bool done(chip::WebServer &web, const std::string &part, int n = 1) {
    return this->soon([&] { return web.count(part) >= n && !Peek::running(this->art); });
  }
  // As if `ms` went by, and the loop ran.
  void later(uint32_t ms) {
    chip::pass(ms);
    this->settle();
  }
  bool has(const std::string &url) {
    bool yes = false;
    t->on_main([&] { yes = this->art.favorite(url) != nullptr; });
    return yes;
  }
  void favorites(const std::vector<std::string> &urls) {
    t->on_main([&] { this->art.set_favorites(urls); });
  }
  void home(const std::string &url) {
    t->on_main([&] { this->art.set_home(url); });
  }
  void in_use(bool on) {
    t->on_main([&] { this->art.set_in_use(on); });
  }

  // How often a picture changed.
  int changes{0};

  // Runs its loop for 300 ms: for a check that something does not come.
  // real time: not looked at yet
  void settle() {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    this->until([&] { return std::chrono::steady_clock::now() >= end; });
  }

  // Not on the stack: its task can still run at the end of a test.
  DialArt &art = *new DialArt;
};

// The color (RGB565) of a pixel, or -1 with no picture.
inline int pixel(const lv_image_dsc_t *picture, int x, int y) {
  return picture == nullptr ? -1 : reinterpret_cast<const uint16_t *>(picture->data)[y * DialArt::SIZE + x];
}

// One color as a PNG, 120 x 120 pixels (43 KB).
inline chip::WebReply picture(uint32_t rgb) { return {.type = "image/png", .body = pictures::png(120, 120, rgb)}; }
// The same, slow enough (about 1 s) that something can happen on the way.
inline chip::WebReply slow(uint32_t rgb) {
  chip::WebReply reply = picture(rgb);
  reply.part = 1000;
  reply.part_delay_ms = 20;
  return reply;
}
constexpr int RED = 0xF800, GREEN = 0x07E0, BLUE = 0x001F;

}  // namespace art
