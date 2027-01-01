// Decodes a file as the Dial does, for the tests here.
#pragma once

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "alloc.h"
#include "art_decode.h"
#include "pictures.h"
#include "test.h"

constexpr int SIZE = 96, RADIUS = 14;
constexpr uint32_t BACKGROUND = 0x0E1433;

struct Decoded {
  bool ok = false;
  std::string error;
  std::vector<uint16_t> px;  // SIZE x SIZE, RGB565; empty if it was not asked for
  int asked = 0;             // for the output
  int allocs_then = 0;       // of the decoder, when it asked
  int at(int x, int y) const { return this->px[y * SIZE + x]; }
};

// Gives a file in parts of `part` bytes, or of many sizes when `part` is 0.
// The end is an error (-1) if `cut` is set. The copy has the exact size of the
// file, so that asan sees each byte too far.
class Source {
 public:
  Source(const std::string &file, size_t part = 700, bool cut = false)
      : data_(new uint8_t[file.size()]), size_(file.size()), part_(part), cut_(cut) {
    std::copy(file.begin(), file.end(), this->data_.get());
  }
  int read(uint8_t *buf, int len) {
    size_t part = this->part_;
    if (part == 0) {
      this->random_ = this->random_ * 1103515245u + 12345;
      part = 1 + (this->random_ >> 16) % 1500;
    }
    const size_t n = std::min({static_cast<size_t>(len), part, this->size_ - this->pos_});
    if (n == 0)
      return this->cut_ ? -1 : 0;
    std::copy_n(this->data_.get() + this->pos_, n, buf);
    this->pos_ += n;
    return n;
  }
  dial_art_core::ReadFn fn() {
    return [this](uint8_t *buf, int len) { return this->read(buf, len); };
  }

 private:
  std::unique_ptr<uint8_t[]> data_;
  size_t size_, part_, pos_ = 0;
  bool cut_;
  uint32_t random_ = 1;
};

inline Decoded decode(const std::string &file, size_t part = 700, bool cut = false, bool no_output = false) {
  Decoded out;
  Source source(file, part, cut);
  out.ok = dial_art_core::decode_art(
      source.fn(),
      [&]() -> uint16_t * {
        out.asked++;
        out.allocs_then = g_allocs.sizes.size();
        if (no_output)
          return nullptr;
        out.px.assign(SIZE * SIZE, 0xABCD);  // what was there before
        return out.px.data();
      },
      SIZE, RADIUS, BACKGROUND, out.error);
  return out;
}

// No part of an RGB565 color is more than `by` away.
inline bool near(int a, int b, int by = 1) {
  return std::abs((a >> 11) - (b >> 11)) <= by && std::abs((a >> 5 & 63) - (b >> 5 & 63)) <= 2 * by &&
         std::abs((a & 31) - (b & 31)) <= by;
}

// Not in the round corners.
inline bool inside(int x, int y) {
  return (x >= RADIUS && x < SIZE - RADIUS) || (y >= RADIUS && y < SIZE - RADIUS);
}
