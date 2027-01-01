// Pictures for the tests, made in the test: no album cover, no real photo.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace pictures {

// A PNG of w x h pixels, not compressed. `rgb` gives 0xRRGGBB for each pixel.
inline std::string png(int w, int h, const std::function<uint32_t(int x, int y)> &rgb) {
  const auto be32 = [](uint32_t v) {
    return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
  };
  const auto chunk = [&](const std::string &type, const std::string &data) {
    uint32_t crc = ~0u;
    for (unsigned char c : type + data) {
      crc ^= c;
      for (int i = 0; i < 8; i++)
        crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return be32(data.size()) + type + data + be32(~crc);
  };
  std::string raw;
  for (int y = 0; y < h; y++) {
    raw += '\0';  // no filter
    for (int x = 0; x < w; x++) {
      const uint32_t c = rgb(x, y);
      raw += {char(c >> 16), char(c >> 8), char(c)};
    }
  }
  std::string zlib = "\x78\x01";
  uint32_t a = 1, b = 0;
  for (unsigned char c : raw) {
    a = (a + c) % 65521;
    b = (b + a) % 65521;
  }
  for (size_t at = 0; at < raw.size(); at += 65535) {
    const std::string part = raw.substr(at, 65535);
    const uint16_t n = part.size(), not_n = ~n;
    zlib += {char(at + part.size() == raw.size()), char(n), char(n >> 8), char(not_n), char(not_n >> 8)};
    zlib += part;
  }
  zlib += be32(b << 16 | a);
  return "\x89PNG\r\n\x1a\n" + chunk("IHDR", be32(w) + be32(h) + std::string("\x08\x02\0\0\0", 5)) +
         chunk("IDAT", zlib) + chunk("IEND", "");
}

inline std::string png(int w, int h, uint32_t color) {
  return png(w, h, [color](int, int) { return color; });
}

// A JPEG (baseline, 4:4:4) with one color for each block of 8 x 8 pixels:
// `rgb` gets the number of the block, from the top left. The colors come back
// with an error of 2 or less in each part.
inline std::string jpeg(int w, int h, const std::function<uint32_t(int bx, int by)> &rgb) {
  const auto segment = [](char marker, const std::string &data) {
    const size_t n = data.size() + 2;
    return std::string{char(0xFF), marker, char(n >> 8), char(n)} + data;
  };
  std::string out = "\xFF\xD8";
  out += segment(char(0xDB), std::string(1, 0) + std::string(64, 8));  // divide by 8: DC = value - 128
  out += segment(char(0xC0), {8, char(h >> 8), char(h), char(w >> 8), char(w), 3, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0});
  // DC: the sizes 0 to 8, 4 bits each. AC: only "end of block", one bit.
  out += segment(char(0xC4), std::string({0, 0, 0, 0, 9}) + std::string(12, 0) + std::string({0, 1, 2, 3, 4, 5, 6, 7, 8}));
  out += segment(char(0xC4), std::string({0x10, 1}) + std::string(15, 0) + std::string(1, 0));
  out += segment(char(0xDA), {3, 1, 0, 2, 0, 3, 0, 0, 63, 0});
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
  int last[3] = {0, 0, 0};
  for (int by = 0; by < (h + 7) / 8; by++) {
    for (int bx = 0; bx < (w + 7) / 8; bx++) {
      const uint32_t c = rgb(bx, by);
      const double r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
      const double parts[3] = {0.299 * r + 0.587 * g + 0.114 * b - 128, -0.1687 * r - 0.3313 * g + 0.5 * b,
                               0.5 * r - 0.4187 * g - 0.0813 * b};
      for (int i = 0; i < 3; i++) {
        const int dc = static_cast<int>(parts[i] + 1000.5) - 1000, diff = dc - last[i];
        last[i] = dc;
        int size = 0;
        while ((diff < 0 ? -diff : diff) >> size)
          size++;
        put(size, 4);
        put(diff < 0 ? diff + (1 << size) - 1 : diff, size);
        put(0, 1);
      }
    }
  }
  if (count != 0)
    put(~0u, 8 - count);
  return out + "\xFF\xD9";
}

inline std::string jpeg(int w, int h, uint32_t color) {
  return jpeg(w, h, [color](int, int) { return color; });
}

}  // namespace pictures
