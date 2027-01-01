// PNG files of every kind, made in the test. The compressor is here too, so
// that a test can choose each part of the stream and break it.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace png {

inline std::string be32(uint32_t v) { return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; }

inline std::string chunk(const std::string &type, const std::string &data) {
  uint32_t crc = ~0u;
  for (unsigned char c : type + data) {
    crc ^= c;
    for (int i = 0; i < 8; i++)
      crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
  }
  return be32(data.size()) + type + data + be32(~crc);
}

// The bits of a deflate stream, the first one lowest in each byte.
struct Bits {
  std::string out;
  uint32_t hold = 0;
  int count = 0;
  void put(uint32_t v, int n) {
    for (int i = 0; i < n; i++) {
      this->hold |= (v >> i & 1) << this->count;
      if (++this->count == 8)
        this->flush();
    }
  }
  // A Huffman code goes with its highest bit first.
  void code(uint32_t c, int len) {
    for (int i = len - 1; i >= 0; i--)
      this->put(c >> i & 1, 1);
  }
  void flush() {
    if (this->count != 0)
      this->out += char(this->hold);
    this->hold = 0;
    this->count = 0;
  }
};

// The code of each symbol from the lengths (RFC 1951, 3.2.2).
inline std::vector<uint32_t> codes(const std::vector<int> &len) {
  int count[16] = {};
  for (int l : len)
    count[l]++;
  count[0] = 0;
  uint32_t next[16] = {};
  for (int l = 1; l < 16; l++)
    next[l] = (next[l - 1] + count[l - 1]) << 1;
  std::vector<uint32_t> out(len.size(), 0);
  for (size_t i = 0; i < len.size(); i++)
    if (len[i] != 0)
      out[i] = next[len[i]]++;
  return out;
}

inline std::vector<int> fixed_lit() {
  std::vector<int> len(288);
  for (int i = 0; i < 288; i++)
    len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
  return len;
}

enum Pack {
  STORED,   // not compressed
  FIXED,    // the fixed codes, with copies of earlier bytes
  DYNAMIC,  // codes of the file's own, from 9 to 15 bits long
};

// Writes the header of a dynamic block: the lengths of both codes, with the
// three ways to repeat one.
inline void put_tables(Bits &bits, const std::vector<int> &lit, const std::vector<int> &dist) {
  static const int ORDER[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  const std::vector<int> clen(19, 5);
  const auto code = codes(clen);
  bits.put(lit.size() - 257, 5);
  bits.put(dist.size() - 1, 5);
  bits.put(19 - 4, 4);
  for (int i : ORDER)
    bits.put(clen[i], 3);
  std::vector<int> all = lit;
  all.insert(all.end(), dist.begin(), dist.end());
  for (size_t i = 0; i < all.size();) {
    size_t run = 1;
    while (i + run < all.size() && all[i + run] == all[i])
      run++;
    const auto send = [&](int s) { bits.code(code[s], clen[s]); };
    if (all[i] == 0 && run >= 11) {
      run = std::min<size_t>(run, 138);
      send(18);
      bits.put(run - 11, 7);
    } else if (all[i] == 0 && run >= 3) {
      run = std::min<size_t>(run, 10);
      send(17);
      bits.put(run - 3, 3);
    } else if (run >= 4) {
      send(all[i]);
      run = std::min<size_t>(run - 1, 6);
      send(16);
      bits.put(run - 3, 2);
      run++;
    } else {
      run = 1;
      send(all[i]);
    }
    i += run;
  }
}

// The deflate stream (no zlib header) of `raw`.
inline std::string deflate(const std::string &raw, Pack pack, size_t block = 65535) {
  Bits bits;
  if (pack == STORED) {
    size_t at = 0;
    do {
      const size_t n = std::min(block, raw.size() - at);
      bits.put(at + n == raw.size(), 1);
      bits.put(0, 2);
      bits.flush();
      bits.put(n, 16);
      bits.put(~n, 16);
      bits.out.append(raw, at, n);
      at += n;
    } while (at < raw.size());
    return bits.out;
  }
  std::vector<int> lit = fixed_lit(), dist(30, 5);
  if (pack == DYNAMIC) {
    // Not complete codes, which is allowed: many are longer than the 9 bits
    // that a decoder has in its table.
    lit.resize(286);
    for (int i = 0; i < 286; i++)
      lit[i] = 9 + i % 7;
    for (int i = 0; i < 30; i++)
      dist[i] = 5 + i % 11;
  }
  bits.put(1, 1);
  bits.put(pack == FIXED ? 1 : 2, 2);
  if (pack == DYNAMIC)
    put_tables(bits, lit, dist);
  const auto lit_code = codes(lit), dist_code = codes(dist);
  static const int LEN[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const int LEN_BITS[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  static const int DIST[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  std::vector<int> last(1 << 16, -1);  // where 3 bytes were seen
  const auto key = [&](size_t i) {
    return (uint8_t(raw[i]) << 8 ^ uint8_t(raw[i + 1]) << 4 ^ uint8_t(raw[i + 2])) & 0xFFFF;
  };
  for (size_t at = 0; at < raw.size();) {
    int n = 0, back = 0;
    if (at + 3 <= raw.size()) {
      const int was = last[key(at)];
      if (was >= 0 && at - was <= 32768) {
        while (n < 258 && at + n < raw.size() && raw[was + n] == raw[at + n])
          n++;
        back = at - was;
      }
    }
    if (n < 3) {
      n = 1;
      bits.code(lit_code[uint8_t(raw[at])], lit[uint8_t(raw[at])]);
    } else {
      int l = 28, d = 29;
      while (LEN[l] > n)
        l--;
      while (DIST[d] > back)
        d--;
      bits.code(lit_code[257 + l], lit[257 + l]);
      bits.put(n - LEN[l], LEN_BITS[l]);
      bits.code(dist_code[d], dist[d]);
      bits.put(back - DIST[d], d < 2 ? 0 : d / 2 - 1);
    }
    for (int i = 0; i < n; i++, at++)
      if (at + 3 <= raw.size())
        last[key(at)] = at;
  }
  bits.code(lit_code[256], lit[256]);
  bits.flush();
  return bits.out;
}

inline std::string zlib(const std::string &raw, Pack pack, size_t block = 65535) {
  uint32_t a = 1, b = 0;
  for (unsigned char c : raw) {
    a = (a + c) % 65521;
    b = (b + a) % 65521;
  }
  return "\x78\x01" + deflate(raw, pack, block) + be32(b << 16 | a);
}

using Samples = std::array<uint16_t, 4>;

// What a file says. `at` gives the samples of a pixel as the file has them
// (for a palette: the number of the color).
struct Spec {
  int w = 1, h = 1, color = 2, depth = 8, interlace = 0;
  std::function<Samples(int x, int y)> at = [](int, int) { return Samples{}; };
  std::string plte, trns;
  std::function<int(int y)> filter = [](int) { return 0; };
  Pack pack = STORED;
  size_t idat = SIZE_MAX;  // bytes in each IDAT chunk
  std::string before;      // more chunks, before PLTE
};

inline int channels(int color) { return color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 1; }

inline std::string header(int64_t w, int64_t h, int depth, int color, int interlace = 0) {
  return "\x89PNG\r\n\x1a\n" +
         chunk("IHDR", be32(w) + be32(h) + std::string{char(depth), char(color), 0, 0, char(interlace)});
}

// The rows as they are compressed: a filter byte, then the filtered samples.
inline std::string rows(const Spec &s) {
  const int n = channels(s.color), bytes = (s.w * n * s.depth + 7) / 8, step = std::max(1, n * s.depth / 8);
  std::string out;
  std::vector<int> above(bytes, 0);
  for (int y = 0; y < s.h; y++) {
    std::vector<int> row(bytes, 0);
    for (int x = 0; x < s.w; x++) {
      const Samples p = s.at(x, y);
      for (int c = 0; c < n; c++) {
        const int bit = (x * n + c) * s.depth;
        if (s.depth == 16) {
          row[bit / 8] = p[c] >> 8;
          row[bit / 8 + 1] = p[c] & 255;
        } else {
          row[bit / 8] |= (p[c] & ((1 << s.depth) - 1)) << (8 - s.depth - bit % 8);
        }
      }
    }
    const int f = s.filter(y);
    out += char(f);
    for (int i = 0; i < bytes; i++) {
      const int a = i >= step ? row[i - step] : 0, b = above[i], c = i >= step ? above[i - step] : 0;
      const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
      const int paeth = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      const int guess = f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : f == 4 ? paeth : 0;
      out += char(row[i] - guess);
    }
    above = row;
  }
  return out;
}

// A file around a compressed stream that the test made.
inline std::string file(const Spec &s, const std::string &stream) {
  std::string out = header(s.w, s.h, s.depth, s.color, s.interlace) + s.before;
  if (!s.plte.empty())
    out += chunk("PLTE", s.plte);
  if (!s.trns.empty())
    out += chunk("tRNS", s.trns);
  size_t at = 0;
  do {
    const size_t n = std::min(s.idat, stream.size() - at);
    out += chunk("IDAT", stream.substr(at, n));
    at += n;
  } while (at < stream.size());
  return out + chunk("IEND", "");
}

inline std::string make(const Spec &s) { return file(s, zlib(rows(s), s.pack)); }

// The RGBA that a reader must give for a pixel.
inline std::array<uint8_t, 4> rgba(const Spec &s, int x, int y) {
  const Samples p = s.at(x, y);
  const auto byte = [&](int v) -> uint8_t {
    return s.depth == 16 ? v >> 8 : (v & ((1 << s.depth) - 1)) * 255 / ((1 << s.depth) - 1);
  };
  if (s.color == 3) {
    const size_t i = p[0] & ((1 << s.depth) - 1);
    const auto pal = [&](size_t c) -> uint8_t { return i * 3 + c < s.plte.size() ? s.plte[i * 3 + c] : 0; };
    return {pal(0), pal(1), pal(2), i < s.trns.size() ? uint8_t(s.trns[i]) : uint8_t(255)};
  }
  if (s.color == 0 || s.color == 4)
    return {byte(p[0]), byte(p[0]), byte(p[0]), s.color == 4 ? byte(p[1]) : uint8_t(255)};
  return {byte(p[0]), byte(p[1]), byte(p[2]), s.color == 6 ? byte(p[3]) : uint8_t(255)};
}

// Noise that is the same in each run: it gives every filter something to do.
inline uint32_t noise(uint32_t x, uint32_t y, uint32_t c) {
  uint32_t v = x * 0x9E3779B1u ^ (y + 1) * 0x85EBCA6Bu ^ (c + 1) * 0xC2B2AE35u;
  v ^= v >> 15;
  v *= 0x2C1B3C6Du;
  return v ^ v >> 13;
}

inline Samples noisy(int x, int y) {
  return {uint16_t(noise(x, y, 0)), uint16_t(noise(x, y, 1)), uint16_t(noise(x, y, 2)), uint16_t(noise(x, y, 3))};
}

}  // namespace png
