// The file arrives while it is decoded, in parts of any size: the result is
// the same.
#include "decode.h"
#include "make_jpeg.h"
#include "make_png.h"

TEST(data_in_parts) {
  std::vector<std::string> files;
  for (png::Pack pack : {png::STORED, png::FIXED, png::DYNAMIC}) {
    png::Spec s;
    s.w = s.h = 130;
    s.pack = pack;
    s.idat = pack == png::STORED ? 511 : 4096;
    s.at = png::noisy;
    s.filter = [](int y) { return y % 5; };
    files.push_back(png::make(s));
  }
  for (int kind = 0; kind < 3; kind++) {
    jpg::Spec s;
    s.w = s.h = 400;
    s.progressive = kind == 1;
    s.half_color = kind == 2;
    s.at = [](int bx, int by) { return png::noise(bx, by, 0) & 0xFFFFFF; };
    if (kind == 2)
      s.before = jpg::segment(0xE1, std::string(9000, 'x'));
    files.push_back(jpg::make(s));
  }
  for (const std::string &file : files) {
    const auto whole = decode(file, file.size());
    CHECK(whole.ok);
    // 0: many sizes, one after the other.
    for (size_t part : {0, 1, 2, 3, 7, 8, 9, 127, 511, 512, 513, 2047, 2048, 2049}) {
      const auto d = decode(file, part);
      CHECK(d.ok && d.px == whole.px);
    }
  }
}
