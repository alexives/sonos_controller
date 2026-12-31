// JPEG files of several kinds, made in the test. Each block of 8 x 8 pixels has
// one color, which comes back with an error of 2 or less in each part.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace jpg {

struct Spec {
  int w = 96, h = 96;
  // The color (0xRRGGBB) of a block, counted from the top left in blocks of 8.
  std::function<uint32_t(int bx, int by)> at = [](int, int) { return 0x808080; };
  bool gray = false;
  bool half_color = false;   // 4:2:0, as most files are
  bool progressive = false;  // one scan, with the mean of each block
  int restart = 0;           // blocks (MCUs) between two restart markers
  std::string before;        // more segments, before the tables
};

inline std::string segment(int marker, const std::string &data) {
  const size_t n = data.size() + 2;
  return std::string{char(0xFF), char(marker), char(n >> 8), char(n)} + data;
}

// The header of the picture, with any size.
inline std::string frame(int marker, int w, int h, int components, int sampling = 0x11) {
  std::string data{8, char(h >> 8), char(h), char(w >> 8), char(w), char(components)};
  for (int i = 0; i < components; i++)
    data += {char(i + 1), char(i == 0 ? sampling : 0x11), 0};
  return segment(marker, data);
}

inline std::string make(const Spec &s) {
  const int comps = s.gray ? 1 : 3, mcu = s.half_color ? 2 : 1;
  std::string out = "\xFF\xD8" + s.before;
  out += segment(0xDB, std::string(1, 0) + std::string(64, 8));  // divide by 8: DC = value - 128
  out += frame(s.progressive ? 0xC2 : 0xC0, s.w, s.h, comps, s.half_color ? 0x22 : 0x11);
  // DC: the sizes 0 to 8, 4 bits each. AC: only "end of block", one bit.
  out += segment(0xC4, std::string({0, 0, 0, 0, 9}) + std::string(12, 0) + std::string({0, 1, 2, 3, 4, 5, 6, 7, 8}));
  out += segment(0xC4, std::string({0x10, 1}) + std::string(15, 0) + std::string(1, 0));
  if (s.restart != 0)
    out += segment(0xDD, {char(s.restart >> 8), char(s.restart)});
  std::string scan{char(comps)};
  for (int i = 0; i < comps; i++)
    scan += {char(i + 1), 0};
  scan += {0, char(s.progressive ? 0 : 63), 0};
  out += segment(0xDA, scan);

  uint32_t bits = 0;
  int count = 0;
  const auto put = [&](uint32_t value, int n) {
    for (int i = n - 1; i >= 0; i--) {
      bits = bits << 1 | (value >> i & 1);
      if (++count == 8) {
        out += char(bits);
        if ((bits & 0xFF) == 0xFF)
          out += '\0';
        count = 0;
      }
    }
  };
  const auto pad = [&] {
    if (count != 0)
      put(~0u, 8 - count);
  };
  int last[3] = {0, 0, 0}, done = 0, marker = 0;
  const auto block = [&](int comp, uint32_t c) {
    const double r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    const double v = comp == 0   ? 0.299 * r + 0.587 * g + 0.114 * b - 128
                     : comp == 1 ? -0.1687 * r - 0.3313 * g + 0.5 * b
                                 : 0.5 * r - 0.4187 * g - 0.0813 * b;
    const int dc = static_cast<int>(v + 1000.5) - 1000, diff = dc - last[comp];
    last[comp] = dc;
    int size = 0;
    while ((diff < 0 ? -diff : diff) >> size)
      size++;
    put(size, 4);
    put(diff < 0 ? diff + (1 << size) - 1 : diff, size);
    if (!s.progressive)
      put(0, 1);
  };
  for (int y = 0; y < (s.h + 8 * mcu - 1) / (8 * mcu); y++) {
    for (int x = 0; x < (s.w + 8 * mcu - 1) / (8 * mcu); x++) {
      if (s.restart != 0 && done != 0 && done % s.restart == 0) {
        pad();
        out += {char(0xFF), char(0xD0 + marker++ % 8)};
        last[0] = last[1] = last[2] = 0;
      }
      done++;
      for (int j = 0; j < mcu; j++)
        for (int i = 0; i < mcu; i++)
          block(0, s.at(x * mcu + i, y * mcu + j));
      for (int c = 1; c < comps; c++)
        block(c, s.at(x * mcu, y * mcu));
    }
  }
  pad();
  return out + "\xFF\xD9";
}

}  // namespace jpg
