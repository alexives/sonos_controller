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

// A start of the Dial. A second one, with the first at rest, is a restart: it
// finds what the flash has.
struct Device {
  Device() {
    this->art.set_background(0x0E1433);
    t->on_main([this] { this->art.setup(); });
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

  // Runs its loop for 300 ms: for a check that something does not come.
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

}  // namespace art
