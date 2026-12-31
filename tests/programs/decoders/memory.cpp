// The Dial has little RAM, in pieces: what the decoders ask for, and what they
// say when they do not get it.
#include <algorithm>
#include <numeric>

#include "decode.h"
#include "make_jpeg.h"
#include "make_png.h"

// The largest picture that Sonos sends.
TEST(png_needs_no_large_block) {
  png::Spec s;
  s.w = s.h = 1242;
  s.pack = png::FIXED;
  g_allocs.reset();
  const auto d = decode(png::make(s));
  CHECK(d.ok && d.asked == 1);
  // The output is asked for when the decoder has all of its memory.
  CHECK(d.allocs_then == static_cast<int>(g_allocs.sizes.size()) && d.allocs_then > 4);
  CHECK(*std::max_element(g_allocs.sizes.begin(), g_allocs.sizes.end()) == 8192);
  CHECK(std::accumulate(g_allocs.sizes.begin(), g_allocs.sizes.end(), size_t{0}) < 48 * 1024);
}

TEST(png_out_of_memory) {
  png::Spec s;
  s.w = s.h = 100;
  const std::string file = png::make(s);
  g_allocs.reset();
  CHECK(decode(file).ok);
  const int allocs = g_allocs.sizes.size();
  for (int i = 0; i < allocs; i++) {
    g_allocs.reset(i);
    const auto d = decode(file);
    CHECK(!d.ok && d.asked == 0 && d.error == "no memory for the PNG decoder");
  }
  g_allocs.reset();
  const auto d = decode(file, 700, false, true);
  CHECK(!d.ok && d.asked == 1 && d.error == "no memory for the picture");
}

TEST(jpeg_out_of_memory) {
  const std::string file = jpg::make({});
  g_allocs.reset(0);
  auto d = decode(file);
  CHECK(!d.ok && d.asked == 0 && d.error == "no memory for the JPEG decoder");
  g_allocs.reset();
  d = decode(file, 700, false, true);
  CHECK(!d.ok && d.asked == 1 && d.error == "no memory for the picture");
  CHECK(g_allocs.sizes.size() == 1);
}
