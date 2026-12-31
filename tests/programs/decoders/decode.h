// Decodes a file as the Dial does, for the tests here.
#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "art_decode.h"
#include "pictures.h"
#include "test.h"

constexpr int SIZE = 96, RADIUS = 14;
constexpr uint32_t BACKGROUND = 0x0E1433;

struct Decoded {
  bool ok = false;
  std::string error;
  std::vector<uint16_t> px;  // SIZE x SIZE, RGB565
  int at(int x, int y) const { return this->px[y * SIZE + x]; }
};

// The file comes in parts of `part` bytes, and the end is an error (-1) if
// `cut` is set. All buffers have the exact size, so that asan sees each byte
// too far.
inline Decoded decode(const std::string &file, size_t part = 700, bool cut = false) {
  Decoded out;
  const std::unique_ptr<uint8_t[]> data(new uint8_t[file.size()]);
  std::copy(file.begin(), file.end(), data.get());
  size_t pos = 0;
  out.ok = dial_art_core::decode_art(
      [&](uint8_t *buf, int len) -> int {
        const size_t n = std::min({static_cast<size_t>(len), part, file.size() - pos});
        if (n == 0)
          return cut ? -1 : 0;
        std::copy_n(data.get() + pos, n, buf);
        pos += n;
        return n;
      },
      [&] {
        out.px.assign(SIZE * SIZE, 0);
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
