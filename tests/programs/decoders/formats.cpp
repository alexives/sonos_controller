// One good picture of each format.
#include "decode.h"

using dial_art_core::rgb565;

// Red at the left, blue at the right.
TEST(png_colors) {
  const auto d = decode(pictures::png(192, 192, [](int x, int) { return x < 96 ? 0xFF0000 : 0x0000FF; }), 7);
  CHECK(d.ok && d.error.empty());
  CHECK(d.at(20, 48) == rgb565(255, 0, 0) && d.at(75, 48) == rgb565(0, 0, 255));
  // The corner is round.
  CHECK(d.at(0, 0) == rgb565(0x0E, 0x14, 0x33));
}

TEST(jpeg_colors) {
  const auto d = decode(pictures::jpeg(192, 192, [](int bx, int) { return bx < 12 ? 0xFF0000 : 0x0000FF; }), 7);
  CHECK(d.ok && d.error.empty());
  CHECK(near(d.at(20, 48), rgb565(255, 0, 0)) && near(d.at(75, 48), rgb565(0, 0, 255)));
}

TEST(not_a_picture) {
  const auto d = decode("<html>not found</html>");
  CHECK(!d.ok && !d.error.empty());
}
