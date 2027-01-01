// Good pictures of each format and size: the pixels that come out.
#include <cmath>

#include "decode.h"
#include "make_jpeg.h"
#include "make_png.h"

using dial_art_core::rgb565;

namespace {

constexpr uint32_t RED = 0xFF0000, GREEN = 0x00FF00, BLUE = 0x0000FF, WHITE = 0xFFFFFF;

int color(uint32_t rgb) { return rgb565(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

// An RGBA pixel on the background, as it shows.
int shown(const std::array<uint8_t, 4> &c) {
  uint32_t v[3];
  for (int i = 0; i < 3; i++)
    v[i] = (c[i] * c[3] + (BACKGROUND >> (16 - 8 * i) & 255) * (255 - c[3])) / 255;
  return rgb565(v[0], v[1], v[2]);
}

// What read_png gives is, pixel for pixel and in order, what the file says.
bool reads_as_written(const png::Spec &s, const std::string &file, size_t part = 700) {
  Source source(file, part);
  int width = 0, height = 0, next = 0, wrong = 0;
  std::string error;
  const bool ok = dial_art_core::read_png(source.fn(),
                                          {[&](int w, int h) {
                                             width = w;
                                             height = h;
                                             return true;
                                           },
                                           [&](int x, int y, const uint8_t *c) {
                                             const auto want = png::rgba(s, x, y);
                                             if (y * s.w + x != next++ || !std::equal(want.begin(), want.end(), c))
                                               wrong++;
                                           }},
                                          error);
  if (!ok || wrong != 0 || next != s.w * s.h)
    fprintf(stderr, "color %d depth %d %dx%d: ok %d '%s', %d wrong of %d\n", s.color, s.depth, s.w, s.h, ok,
            error.c_str(), wrong, next);
  return ok && error.empty() && width == s.w && height == s.h && wrong == 0 && next == s.w * s.h;
}

struct Kind {
  int color, depth;
};
const Kind KINDS[] = {{0, 1}, {0, 2}, {0, 4}, {0, 8},  {0, 16}, {2, 8},  {2, 16}, {3, 1},
                      {3, 2}, {3, 4}, {3, 8}, {4, 8},  {4, 16}, {6, 8},  {6, 16}};

png::Spec noisy(const Kind &k, int w, int h) {
  png::Spec s;
  s.w = w;
  s.h = h;
  s.color = k.color;
  s.depth = k.depth;
  s.at = png::noisy;
  if (k.color == 3) {
    const int colors = 1 << k.depth;
    for (int i = 0; i < colors * 3; i++)
      s.plte += char(png::noise(i, 1, 2));
    // Only some colors have an alpha: the others are opaque.
    for (int i = 0; i < (colors + 1) / 2; i++)
      s.trns += char(png::noise(i, 3, 4));
  }
  return s;
}

}  // namespace

TEST(png_each_color_type_depth_and_filter) {
  for (const Kind &k : KINDS) {
    // Widths that do not end on a whole byte, and one pixel.
    for (const auto &[w, h] : {std::pair{13, 9}, std::pair{1, 7}, std::pair{32, 1}}) {
      png::Spec s = noisy(k, w, h);
      for (int f = 0; f < 5; f++) {
        s.filter = [f](int) { return f; };
        CHECK(reads_as_written(s, png::make(s)));
      }
      s.filter = [](int y) { return (y * 3 + 1) % 5; };
      CHECK(reads_as_written(s, png::make(s)));
    }
  }
}

// The same picture, 96 x 96, on the screen: with its alpha on the background.
TEST(png_each_color_type_on_the_screen) {
  for (const Kind &k : KINDS) {
    png::Spec s = noisy(k, SIZE, SIZE);
    s.filter = [](int y) { return y % 5; };
    s.pack = png::FIXED;
    const auto d = decode(png::make(s));
    CHECK(d.ok && d.error.empty());
    int wrong = 0;
    for (int y = 0; d.ok && y < SIZE; y++)
      for (int x = 0; x < SIZE; x++)
        wrong += inside(x, y) && d.at(x, y) != shown(png::rgba(s, x, y));
    CHECK(wrong == 0);
  }
}

TEST(png_each_way_to_compress) {
  // Rows that repeat, at once and much later, for copies at short and at far
  // distances. It is larger than the 32 KB that a copy can reach back.
  png::Spec s;
  s.w = 200;
  s.h = 420;
  s.at = [](int x, int y) {
    const int row = y % 52;
    return png::Samples{uint16_t(x < 100 ? png::noise(x, row, 0) : 7), uint16_t(png::noise(x / 9, row, 1)),
                        uint16_t(row)};
  };
  for (png::Pack pack : {png::STORED, png::FIXED, png::DYNAMIC}) {
    s.pack = pack;
    const std::string file = png::make(s);
    CHECK(reads_as_written(s, file));
    CHECK(pack == png::STORED || file.size() < png::rows(s).size() / 3);
  }
  // Many stored blocks, the first one empty.
  s.h = 40;
  s.pack = png::STORED;
  CHECK(reads_as_written(s, png::file(s, "\x78\x01" + png::deflate("", png::STORED).replace(0, 1, 1, '\0') +
                                             png::deflate(png::rows(s), png::STORED, 100))));
  CHECK(reads_as_written(s, png::file(s, png::zlib(png::rows(s), png::STORED, 1))));
}

TEST(png_palettes_that_do_not_fit) {
  png::Spec s = noisy({3, 8}, 16, 16);
  s.at = [](int x, int y) { return png::Samples{uint16_t(y * 16 + x)}; };
  // Fewer colors than the pixels name: the others are black.
  s.plte.resize(30);
  s.trns.resize(5);
  CHECK(reads_as_written(s, png::make(s)));
  // More than 256 colors and alphas, and a part of a color: not read.
  png::Spec more = noisy({3, 8}, 16, 16);
  more.at = s.at;
  png::Spec written = more;
  written.plte += std::string(302, 'x');
  written.trns = more.trns + std::string(300, 'x');
  more.trns = written.trns.substr(0, 256);
  CHECK(reads_as_written(more, png::make(written)));
  // tRNS of a picture with no palette changes nothing.
  png::Spec gray = noisy({0, 8}, 16, 16);
  png::Spec key = gray;
  key.trns = std::string("\0\x10", 2);
  CHECK(reads_as_written(gray, png::make(key)));
}

// Each pixel is a mean of the source pixels that it covers.
TEST(png_larger_than_the_screen_is_averaged) {
  png::Spec s;
  s.w = s.h = 2 * SIZE;
  s.at = png::noisy;
  const auto d = decode(png::make(s));
  CHECK(d.ok);
  int wrong = 0;
  for (int y = 0; d.ok && y < SIZE; y++) {
    for (int x = 0; x < SIZE; x++) {
      int sum[3] = {};
      for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++)
          for (int c = 0; c < 3; c++)
            sum[c] += png::rgba(s, 2 * x + i, 2 * y + j)[c];
      wrong += inside(x, y) && d.at(x, y) != rgb565(sum[0] / 4, sum[1] / 4, sum[2] / 4);
    }
  }
  CHECK(wrong == 0);
}

// The longer side is cut at both ends: here to the green third, and then to the
// middle of red and blue halves.
TEST(png_wide_and_tall_are_cut) {
  for (const bool tall : {false, true}) {
    for (const int short_side : {100, 30}) {
      png::Spec s;
      s.w = tall ? short_side : 3 * short_side;
      s.h = tall ? 3 * short_side : short_side;
      s.at = [&](int x, int y) {
        const int third = (tall ? y : x) / short_side;
        return png::Samples{uint16_t(third == 0 ? 255 : 0), uint16_t(third == 1 ? 255 : 0),
                            uint16_t(third == 2 ? 255 : 0)};
      };
      auto d = decode(png::make(s));
      CHECK(d.ok);
      int wrong = 0;
      for (int y = 0; d.ok && y < SIZE; y++)
        for (int x = 0; x < SIZE; x++)
          wrong += inside(x, y) && d.at(x, y) != color(GREEN);
      CHECK(wrong == 0);

      s.at = [&](int x, int y) {
        const bool first = (tall ? y : x) < 3 * short_side / 2;
        return png::Samples{uint16_t(first ? 255 : 0), 0, uint16_t(first ? 0 : 255)};
      };
      d = decode(png::make(s));
      CHECK(d.ok);
      for (int i : {0, 47, 48, 95})
        CHECK(d.at(tall ? 48 : i, tall ? i : 48) == color(i < 48 ? RED : BLUE));
    }
  }
}

// A picture smaller than the screen: each of its pixels fills a block.
TEST(png_smaller_than_the_screen) {
  for (const int side : {1, 3, 48, 95}) {
    png::Spec s;
    s.w = s.h = side;
    s.at = png::noisy;
    const auto d = decode(png::make(s));
    CHECK(d.ok);
    int wrong = 0;
    for (int y = 0; d.ok && y < SIZE; y++)
      for (int x = 0; x < SIZE; x++)
        wrong += inside(x, y) && d.at(x, y) != shown(png::rgba(s, x * side / SIZE, y * side / SIZE));
    CHECK(wrong == 0);
  }
}

// The corners are round, on the background, with a soft edge.
TEST(round_corners) {
  const auto d = decode(pictures::png(SIZE, SIZE, WHITE));
  CHECK(d.ok);
  const auto at_each_corner = [&](int x, int y, int want) {
    return d.at(x, y) == want && d.at(SIZE - 1 - x, y) == want && d.at(x, SIZE - 1 - y) == want &&
           d.at(SIZE - 1 - x, SIZE - 1 - y) == want;
  };
  CHECK(at_each_corner(0, 0, color(BACKGROUND)));
  CHECK(at_each_corner(3, 3, color(BACKGROUND)));
  CHECK(at_each_corner(4, 4, color(WHITE)));
  CHECK(at_each_corner(RADIUS, 0, color(WHITE)));
  // 34 % of this pixel is inside the circle.
  CHECK(at_each_corner(3, 4, rgb565(96, 100, 120)));
  CHECK(at_each_corner(4, 3, rgb565(96, 100, 120)));
}

namespace {

// Red, green, blue and white quarters.
jpg::Spec quarters(int w, int h) {
  jpg::Spec s;
  s.w = w;
  s.h = h;
  s.at = [w, h](int bx, int by) {
    const bool right = bx * 8 >= w / 2, low = by * 8 >= h / 2;
    return right ? (low ? WHITE : GREEN) : (low ? BLUE : RED);
  };
  return s;
}

bool shows_quarters(const Decoded &d) {
  return d.ok && d.error.empty() && near(d.at(30, 30), color(RED)) && near(d.at(66, 30), color(GREEN)) &&
         near(d.at(30, 66), color(BLUE)) && near(d.at(66, 66), color(WHITE)) && near(d.at(2, 40), color(RED)) &&
         near(d.at(93, 40), color(GREEN)) && near(d.at(40, 93), color(BLUE)) && d.at(0, 0) == color(BACKGROUND);
}

}  // namespace

// Sizes that the decoder reads at 1/1, 1/2, 1/4 and 1/8, with and without the
// 2 x 2 mean.
TEST(jpeg_each_size_and_kind) {
  for (const int side : {96, 144, 192, 288, 384, 768, 1024}) {
    jpg::Spec s = quarters(side, side);
    CHECK(shows_quarters(decode(jpg::make(s))));
    s.half_color = true;
    CHECK(shows_quarters(decode(jpg::make(s))));
    s.half_color = false;
    s.restart = 5;
    CHECK(shows_quarters(decode(jpg::make(s))));
    s.restart = 0;
    if (side <= 768) {
      s.progressive = true;
      CHECK(shows_quarters(decode(jpg::make(s))));
      s.half_color = true;
      CHECK(shows_quarters(decode(jpg::make(s))));
    }
  }
}

TEST(jpeg_gray) {
  jpg::Spec s;
  s.gray = true;
  s.at = [](int bx, int) { return bx < 6 ? 0x404040 : 0xC0C0C0; };
  const auto d = decode(jpg::make(s));
  CHECK(d.ok && near(d.at(20, 48), color(0x404040)) && near(d.at(75, 48), color(0xC0C0C0)));
}

// The longer side is cut: only the green middle is left, also where the size is
// no whole number of blocks.
TEST(jpeg_wide_and_tall_are_cut) {
  for (const int short_side : {96, 200, 400, 801}) {
    for (const bool tall : {false, true}) {
      for (const bool half : {false, true}) {
        jpg::Spec s;
        s.w = tall ? short_side : 3 * short_side;
        s.h = tall ? 3 * short_side : short_side;
        s.half_color = half;
        s.at = [&](int bx, int by) {
          const int at = (tall ? by : bx) * 8 + 4;
          return at < short_side ? RED : at < 2 * short_side ? GREEN : BLUE;
        };
        const auto d = decode(jpg::make(s));
        CHECK(d.ok);
        for (int i : {8, 48, 87})
          CHECK(near(d.at(tall ? 48 : i, tall ? i : 48), color(GREEN)));
      }
    }
  }
}

// 150 x 150 is read in full, and each pixel is the mean of 2 x 2 of it.
TEST(jpeg_mean_of_four_pixels) {
  jpg::Spec s;
  s.w = s.h = 150;
  s.at = [](int bx, int) { return bx % 2 ? WHITE : 0; };
  const auto d = decode(jpg::make(s));
  CHECK(d.ok);
  CHECK(near(d.at(2, 20), color(0)));
  // Source columns 7 and 8: one black and one white.
  CHECK(near(d.at(5, 20), color(0x808080)));
}

// Where four blocks meet, three of one color and one of the other: the mean is
// rounded to the nearest.
TEST(jpeg_mean_is_rounded) {
  for (const bool mostly_white : {true, false}) {
    jpg::Spec s;
    s.w = s.h = 150;
    s.half_color = true;  // rows 7 and 8 come from the decoder at one time
    s.at = [=](int bx, int by) { return (bx % 2 && by % 2) != mostly_white ? WHITE : 0; };
    const auto d = decode(jpg::make(s));
    CHECK(d.ok && d.at(5, 5) == (mostly_white ? 23 << 11 | 47 << 5 | 23 : 8 << 11 | 16 << 5 | 8));
  }
}

// The size that the decoder reads at goes by the short side: the middle of a
// very wide picture is as sharp as a square one of the same content.
TEST(jpeg_wide_is_as_sharp_as_square) {
  jpg::Spec square;
  square.w = square.h = 220;  // not a multiple of 8
  square.at = [](int bx, int by) { return png::noise(bx, by, 0) & 0xFFFFFF; };
  jpg::Spec wide = square;
  wide.w = 1820;
  wide.at = [](int bx, int by) { return png::noise(bx - 100, by, 0) & 0xFFFFFF; };
  const auto a = decode(jpg::make(square)), b = decode(jpg::make(wide));
  CHECK(a.ok && b.ok && a.px == b.px);
}

// Metadata before the picture is skipped, also more than the decoder reads at
// one time.
TEST(jpeg_with_much_metadata) {
  jpg::Spec s = quarters(192, 192);
  for (int i = 0; i < 3; i++)
    s.before += jpg::segment(0xE1, std::string(60000, 'x'));
  CHECK(shows_quarters(decode(jpg::make(s))));
}
