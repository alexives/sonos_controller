// Files that are cut off, wrong or not pictures. asan and ubsan look on: a
// damaged file can show damaged, but it must not read or write too far.
#include <cstdint>
#include <utility>

#include "decode.h"
#include "make_jpeg.h"
#include "make_png.h"

using dial_art_core::rgb565;

namespace {

bool refused(const std::string &file, const std::string &why) {
  const auto d = decode(file);
  if (d.ok || d.error != why)
    fprintf(stderr, "ok %d, '%s' and not '%s'\n", d.ok, d.error.c_str(), why.c_str());
  return !d.ok && d.error == why;
}

// A 4 x 4 gray picture of 20 bytes of rows around a stream that a test made.
std::string with_stream(const std::string &stream) {
  png::Spec s;
  s.w = s.h = 4;
  s.color = 0;
  return png::file(s, stream);
}
std::string with_deflate(const png::Bits &bits) {
  png::Bits copy = bits;
  copy.flush();
  // Zeros after it, so that the fault is found and not the end of the file.
  return with_stream("\x78\x01" + copy.out + std::string(64, '\0'));
}

// The first bits of the last block.
png::Bits block(int type) {
  png::Bits bits;
  bits.put(1, 1);
  bits.put(type, 2);
  return bits;
}

// A dynamic block with these lengths for the code of the code lengths, in the
// order of the file: 16, 17, 18, 0, 8, ...
png::Bits tables(int nlit, int ndist, const std::vector<int> &clen) {
  png::Bits bits = block(2);
  bits.put(nlit - 257, 5);
  bits.put(ndist - 1, 5);
  bits.put(clen.size() - 4, 4);
  for (int l : clen)
    bits.put(l, 3);
  return bits;
}

// The same pixels as the file with nothing wrong.
bool shows_as(const std::string &file, const std::string &good) {
  const auto a = decode(file), b = decode(good);
  return a.ok && b.ok && a.px == b.px;
}

png::Spec sample(png::Pack pack) {
  png::Spec s;
  s.w = 40;
  s.h = 30;
  s.pack = pack;
  s.idat = 100;
  s.before = png::chunk("tEXt", "a remark");
  s.filter = [](int y) { return y % 5; };
  s.at = [](int x, int y) { return png::Samples{uint16_t(x * 6), uint16_t(y * 8), uint16_t(png::noise(x / 4, y, 0))}; };
  return s;
}

}  // namespace

TEST(not_a_picture) {
  CHECK(refused("", "no picture data"));
  CHECK(refused("\xFF\xD8\xFF", "no picture data"));
  CHECK(refused("<html>not found</html>", "not a JPEG or PNG"));
  CHECK(refused(std::string("GIF89a\x60\0\x60\0 and more", 19), "not a JPEG or PNG"));
  CHECK(refused("\xFF\xD9 and then some text", "not a JPEG or PNG"));
  CHECK(refused("\x89PNX\r\n\x1a\n and more", "not a JPEG or PNG"));
  CHECK(refused("\x89PNG\n\n\x1a\n and more", "PNG: bad signature"));
  CHECK(decode("", 700, true).error == "the download stopped");
  CHECK(decode("RIFF", 700, true).error == "the download stopped");
  CHECK(decode("<html>not found</html>").asked == 0);
}

// Cut at each byte, as a closed connection (an end) and as a lost one (an
// error).
TEST(png_cut_off) {
  for (png::Pack pack : {png::STORED, png::FIXED, png::DYNAMIC}) {
    const png::Spec s = sample(pack);
    const std::string file = png::make(s);
    const auto whole = decode(file);
    CHECK(whole.ok);
    // The compressed data ends before its checksum (4), the chunk's checksum
    // (4) and IEND (12). The last bytes of it can be done without: zeros stand
    // in for them, but only where the decoder looks ahead (see the test
    // below).
    const size_t data_end = file.size() - 20;
    int accepted_short = 0, wrong_error = 0, lost = 0;
    for (size_t n = 0; n <= file.size(); n++) {
      for (const bool cut : {false, true}) {
        const auto d = decode(file.substr(0, n), 700, cut);
        if (n + 300 < data_end) {
          accepted_short += d.ok;
          if (cut)
            wrong_error += d.error != "the download stopped";
          else
            wrong_error += d.error.empty() || d.error == "the download stopped";
        }
        // With all the data of the pixels, the picture is whole.
        if (n >= data_end + 4)
          lost += !d.ok || d.px != whole.px;
      }
    }
    CHECK(accepted_short == 0);
    CHECK(wrong_error == 0);
    CHECK(lost == 0);
  }
}

// Zeros stand in for the end of the file while the decoder looks ahead. They
// are no part of the picture: they could complete a copy that fills the rest.
TEST(png_cut_off_near_the_end) {
  // The last one has many copies, which can end in the distance of one.
  const auto copies = [](int x, int y) { return png::noisy(x % 30, y % 3); };
  const std::pair<png::Pack, std::function<png::Samples(int, int)>> kinds[] = {
      {png::STORED, png::noisy}, {png::FIXED, png::noisy}, {png::DYNAMIC, png::noisy}, {png::DYNAMIC, copies}};
  for (const auto &[pack, at] : kinds) {
    png::Spec s;
    s.w = 40;
    s.h = 30;
    s.idat = 100;
    s.pack = pack;
    s.at = at;
    const std::string file = png::make(s);
    const auto whole = decode(file);
    int wrong = 0, wrong_error = 0;
    for (size_t n = 60; n < file.size(); n++) {
      for (const bool cut : {false, true}) {
        const auto d = decode(file.substr(0, n), 700, cut);
        wrong += d.ok && d.px != whole.px;
        if (!d.ok && n + 30 > file.size())
          wrong_error += d.error != (cut ? "the download stopped" : "PNG: the file ends early");
      }
    }
    CHECK(whole.ok && wrong == 0 && wrong_error == 0);
  }
}

TEST(jpeg_cut_off) {
  for (const bool progressive : {false, true}) {
    jpg::Spec s;
    s.progressive = progressive;
    s.half_color = true;
    s.restart = 7;
    s.before = jpg::segment(0xE0, std::string(3000, 'x'));
    s.at = [](int bx, int by) { return png::noise(bx / 2, by / 2, 0) & 0xFFFFFF; };
    const std::string file = jpg::make(s);
    const auto whole = decode(file);
    CHECK(whole.ok);
    int accepted_short = 0, no_error = 0;
    for (size_t n = 0; n <= file.size(); n++) {
      for (const bool cut : {false, true}) {
        const auto d = decode(file.substr(0, n), 700, cut);
        // Nothing without the start of the scan is a picture. The tests below
        // are about the cuts after it.
        accepted_short += d.ok && n < file.find("\xFF\xDA");
        no_error += !d.ok && d.error.empty();
      }
    }
    CHECK(accepted_short == 0);
    CHECK(no_error == 0);
  }
}

// How much of a cut picture, from the top, is as in the whole one. What is not
// has to be the background, so there must be nothing made up: -1 if there is.
// A column away from the round corners stands for each row.
double from_the_file(const Decoded &cut, const Decoded &whole) {
  int rows = 0;
  const auto row_is = [&](int y, auto same) {
    for (int x = RADIUS; x < SIZE - RADIUS; x++)
      if (!same(x, y))
        return false;
    return true;
  };
  while (rows < SIZE && row_is(rows, [&](int x, int y) { return cut.at(x, y) == whole.at(x, y); }))
    rows++;
  // A row of blocks can have arrived in part.
  int empty = SIZE;
  const int back = rgb565(BACKGROUND >> 16, BACKGROUND >> 8 & 255, BACKGROUND & 255);
  while (empty > rows && row_is(empty - 1, [&](int x, int y) { return cut.at(x, y) == back; }))
    empty--;
  return empty - rows > SIZE / 6 ? -1 : rows / double(SIZE);
}

uint32_t colorful(int bx, int by) { return 0x202020 + (png::noise(bx, by, 0) & 0xBFBFBF); }

// A file that ends in its picture data shows when at least 80% of the rows are
// there. JPEGDEC itself takes any of these for whole.
TEST(jpeg_cut_off_in_its_scan) {
  struct Kind {
    const char *name;
    int size;
    bool half_color, progressive;
  };
  // 96: all of the file is in the decoder's buffer before the first row.
  const Kind kinds[] = {{"small", 96, false, false},       {"small, progressive", 96, false, true},
                        {"half color", 320, true, false},  {"half color, progressive", 320, true, true},
                        {"large", 800, false, false},      {"large, progressive", 800, false, true},
                        {"odd size", 333, true, false},    {"odd size, progressive", 333, true, true}};
  for (const Kind &k : kinds) {
    for (const int restart : {0, 7}) {
      jpg::Spec s;
      s.w = s.h = k.size;
      s.half_color = k.half_color;
      s.progressive = k.progressive;
      s.restart = restart;
      s.at = colorful;
      const std::string file = jpg::make(s);
      const size_t start = file.find("\xFF\xDA"), data = file.size() - 2 - start;
      const auto whole = decode(file);
      CHECK(whole.ok);
      for (const int percent : {5, 50, 75, 85, 97}) {
        const auto d = decode(file.substr(0, start + data * percent / 100));
        const double rows = d.ok ? from_the_file(d, whole) : 0;
        const bool good = percent < 80 ? !d.ok && !d.error.empty() : d.ok && rows >= 0.78 && rows < percent / 100.0 + 0.02;
        if (!good)
          fprintf(stderr, "%s, restart %d, %d%%: ok %d, '%s', rows %.2f\n", k.name, restart, percent, d.ok,
                  d.error.c_str(), rows);
        CHECK(good);
      }
      // Only the end marker is gone, or a part of it.
      for (const int gone : {1, 2}) {
        const auto d = decode(file.substr(0, file.size() - gone));
        CHECK(d.ok && d.px == whole.px);
      }
    }
  }
}

// Cut at each byte, and with the end of the file at each place in the buffer.
TEST(jpeg_cut_off_shows_no_made_up_rows) {
  for (const bool progressive : {false, true}) {
    for (const int more : {0, 700, 1500}) {
      jpg::Spec s;
      s.progressive = progressive;
      s.before = jpg::segment(0xFE, std::string(more, 'x'));
      s.h = s.w = more == 0 ? 96 : 240;
      s.at = colorful;
      const std::string file = jpg::make(s);
      const auto whole = decode(file);
      int wrong = 0, shown = 0;
      for (size_t n = file.find("\xFF\xDA"); n < file.size(); n++) {
        const auto d = decode(file.substr(0, n));
        shown += d.ok;
        wrong += d.ok && from_the_file(d, whole) < 0.78;
      }
      CHECK(whole.ok && wrong == 0 && shown > 0);
    }
  }
}

// In a progressive file the rows arrive once in each scan. They count when they
// have their colors: the later scans make them sharper.
TEST(jpeg_progressive_cut_off_between_scans) {
  for (const bool half_color : {false, true}) {
    for (const bool gray : {false, true}) {
      for (const char *apart : {"", "012", "120"}) {
        jpg::Spec s;
        s.w = s.h = 320;
        s.gray = gray;
        s.half_color = half_color;
        s.progressive = s.details = true;
        s.apart = gray && apart[0] != '\0' ? "0" : apart;
        s.at = colorful;
        const std::string file = jpg::make(s);
        const auto whole = decode(file);
        CHECK(whole.ok);
        std::vector<size_t> scans;
        for (size_t at = 0; (at = file.find("\xFF\xDA", at)) != std::string::npos; at += 2)
          scans.push_back(at);
        const size_t colors = s.apart.size() == 3 ? 3 : 1;
        CHECK(scans.size() == colors + (gray ? 1 : 3));
        scans.push_back(file.size() - 2);
        for (size_t i = 0; i + 1 < scans.size(); i++) {
          const size_t length = scans[i + 1] - scans[i];
          for (const int percent : {50, 75, 85, 97, 100}) {
            const auto d = decode(file.substr(0, scans[i] + length * percent / 100));
            // Before the last color, there is none of it.
            const bool shows = i >= colors || (i == colors - 1 && percent > 80);
            const bool good = d.ok == shows && (!shows || (i >= colors ? d.px == whole.px : from_the_file(d, whole) >= 0.78));
            if (!good)
              fprintf(stderr, "half %d gray %d apart '%s', scan %zu, %d%%: ok %d, '%s'\n", half_color, gray, apart, i,
                      percent, d.ok, d.error.c_str());
            CHECK(good);
          }
        }
      }
    }
  }
}

// The end is an error in the middle of the picture: not a bad picture.
TEST(jpeg_download_stops) {
  jpg::Spec s;
  s.w = s.h = 800;
  const std::string file = jpg::make(s);
  CHECK(decode(file.substr(0, file.size() / 2), 700, true).error == "the download stopped");
  CHECK(!decode(file.substr(0, file.size() / 2)).ok);
  // Inside metadata that the decoder skips.
  s.before = jpg::segment(0xE1, std::string(60000, 'x'));
  CHECK(!decode(jpg::make(s).substr(0, 30000), 700, true).ok);
  CHECK(!decode(jpg::make(s).substr(0, 30000)).ok);
}

TEST(png_bad_header) {
  CHECK(refused(png::header(0, 4, 8, 2), "PNG: bad header"));
  CHECK(refused(png::header(4, 0, 8, 2), "PNG: bad header"));
  CHECK(refused(png::header(4, 65536, 8, 2), "PNG: bad header"));
  CHECK(refused(png::header(4, 0xFFFFFFFF, 8, 2), "PNG: bad header"));
  for (int color : {1, 5, 7, 255})
    CHECK(refused(png::header(4, 4, 8, color), "PNG: bad header"));
  for (int depth : {0, 3, 7, 32})
    CHECK(refused(png::header(4, 4, depth, 0), "PNG: bad header"));
  CHECK(refused(png::header(4, 4, 16, 3), "PNG: bad header"));
  for (int color : {2, 4, 6})
    CHECK(refused(png::header(4, 4, 4, color), "PNG: bad header"));
  CHECK(refused(png::header(4097, 4, 8, 2), "PNG: too wide"));
  CHECK(refused(png::header(0x80000000, 4, 8, 2), "PNG: too wide"));
  CHECK(refused(png::header(0xFFFFFFFF, 65535, 16, 6), "PNG: too wide"));
  CHECK(refused(png::header(4, 4, 8, 2, 1), "PNG: interlaced"));
  const std::string signature = "\x89PNG\r\n\x1a\n";
  CHECK(refused(signature + png::chunk("IDAT", std::string(13, 'x')), "PNG: bad header"));
  CHECK(refused(signature + png::chunk("IHDR", std::string(12, 'x')), "PNG: bad header"));
  CHECK(refused(signature + png::chunk("IHDR", std::string(14, 'x')), "PNG: bad header"));
  CHECK(refused(png::header(4, 4, 8, 2).substr(0, 20), "PNG: bad header"));
  // Nothing was allocated for a picture that is refused by its header.
  g_allocs.reset();
  CHECK(decode(png::header(0xFFFFFFFF, 65535, 16, 6)).asked == 0 && g_allocs.sizes.empty());
}

// The largest sizes that are read.
TEST(png_very_wide_and_very_tall) {
  png::Spec s;
  s.w = 4096;
  s.h = 2;
  s.color = 6;
  s.depth = 16;
  s.pack = png::FIXED;
  s.at = [](int, int) { return png::Samples{0xFFFF, 0, 0, 0xFFFF}; };
  auto d = decode(png::make(s));
  CHECK(d.ok && d.at(48, 48) == rgb565(255, 0, 0));
  s.w = 2;
  s.h = 65535;
  d = decode(png::make(s));
  CHECK(d.ok && d.at(48, 48) == rgb565(255, 0, 0));
  // A very large picture of which there is only the start.
  const std::string start = png::chunk("IDAT", png::zlib("\0\0\0", png::STORED));
  CHECK(refused(png::header(4096, 4096, 16, 6) + start, "PNG: the file ends early"));
}

// More pixels than any album art has. Refused by its header, before anything
// is allocated.
TEST(png_too_many_pixels) {
  const std::string start = png::chunk("IDAT", png::zlib("\0\0\0", png::STORED));
  const std::pair<uint32_t, uint32_t> sizes[] = {{4096, 4097}, {4096, 65535}, {300, 65535}};
  for (const auto &[w, h] : sizes) {
    g_allocs.reset();
    const auto d = decode(png::header(w, h, 8, 6) + start);
    CHECK(!d.ok && d.error == "PNG: too large" && d.asked == 0 && g_allocs.sizes.empty());
  }
  CHECK(refused(png::header(256, 65535, 8, 6) + start, "PNG: the file ends early"));
}

TEST(png_bad_chunks) {
  const std::string head = png::header(4, 4, 8, 3);
  CHECK(refused(head, "PNG: no picture"));
  CHECK(refused(head + png::chunk("IEND", ""), "PNG: no picture"));
  CHECK(refused(head + png::chunk("PLTE", "abcdef").substr(0, 12), "PNG: no picture"));
  // A chunk that says it has 4 GB.
  CHECK(refused(head + "\xFF\xFF\xFF\xFFtEXt and no more", "PNG: no picture"));
  CHECK(refused(head + "\xFF\xFF\xFF\xFFIDAT", "PNG: bad data"));
  const png::Spec s = sample(png::FIXED);
  const std::string rows = png::rows(s), stream = png::zlib(rows, png::FIXED);
  // The data stops at another chunk.
  const std::string half = png::header(s.w, s.h, 8, 2) + png::chunk("IDAT", stream.substr(0, stream.size() / 2)) +
                           png::chunk("IEND", "");
  CHECK(refused(half, "PNG: the file ends early"));
  // Empty chunks between the others.
  std::string many = png::header(s.w, s.h, 8, 2);
  for (char c : stream)
    many += png::chunk("IDAT", "") + png::chunk("IDAT", std::string(1, c));
  CHECK(shows_as(many, png::make(s)));
}

// Checksums are not looked at.
TEST(png_bad_checksums) {
  const png::Spec s = sample(png::FIXED);
  const std::string good = png::file(s, png::zlib(png::rows(s), png::FIXED));
  std::string bad = good;
  for (const char *type : {"tEXt", "IDAT", "IEND"})
    bad[bad.find(type) - 5] ^= 1;  // the checksum of the chunk before it
  bad[bad.size() - 17] ^= 1;       // the checksum of the zlib stream
  CHECK(bad != good && shows_as(bad, good));
}

TEST(png_bad_data) {
  const std::string bad = "PNG: bad data", early = "PNG: the file ends early";
  // The first two bytes: the method, the check and a preset dictionary.
  const std::string good = png::deflate(std::string(20, '\0'), png::STORED);
  CHECK(decode(with_stream("\x78\x01" + good)).ok);
  for (const char *start : {"\x77\x09", "\x78\x02", "\x78\x20"})
    CHECK(refused(with_stream(start + good), bad));
  CHECK(refused(with_deflate(block(3)), bad));
  // A stored block with a wrong check of its size.
  png::Bits stored = block(0);
  stored.flush();
  stored.put(20, 16);
  stored.put(20, 16);
  CHECK(refused(with_deflate(stored), bad));
  CHECK(refused(with_stream("\x78\x01" + png::deflate(std::string(19, '\0'), png::STORED)), early));
  CHECK(refused(with_stream("\x78\x01" + png::deflate(std::string(19, '\0'), png::FIXED)), early));
  CHECK(refused(with_stream("\x78\x01"), bad));
  // A filter that does not exist, in each kind of block and in a copy.
  std::string rows(20, '\0');
  rows[5] = 5;
  for (png::Pack pack : {png::STORED, png::FIXED})
    CHECK(refused(with_stream(png::zlib(rows, pack)), "PNG: bad filter"));
  const auto lit = png::fixed_lit();
  const auto code = png::codes(lit);
  png::Bits copy = block(1);
  for (int v : {0, 9, 9, 9, 9})  // one row: no filter, then 4 pixels of 9
    copy.code(code[v], lit[v]);
  copy.code(code[260], lit[260]);  // copy 6 bytes from 4 back: 9 9 9 9 ...
  copy.code(3, 5);
  CHECK(refused(with_deflate(copy), "PNG: bad filter"));
  // The codes 286 and 287, and the distances 30 and 31, mean nothing.
  for (int symbol : {286, 287}) {
    png::Bits bits = block(1);
    bits.code(code[symbol], lit[symbol]);
    CHECK(refused(with_deflate(bits), bad));
  }
  for (int distance : {30, 31}) {
    png::Bits bits = block(1);
    bits.code(code[257], lit[257]);
    bits.code(distance, 5);
    CHECK(refused(with_deflate(bits), bad));
  }
}

// Copies from before the start of the data read zeros.
TEST(png_copy_from_before_the_start) {
  const auto lit = png::fixed_lit();
  const auto code = png::codes(lit);
  png::Bits bits = block(1);
  bits.code(code[285], lit[285]);  // 258 bytes
  bits.code(29, 5);                // from 24577 + 8191 back
  bits.put(8191, 13);
  const auto d = decode(with_deflate(bits));
  CHECK(d.ok && d.at(48, 48) == 0);
}

TEST(png_bad_tables) {
  const std::string bad = "PNG: bad data";
  const std::vector<int> some(19, 5);
  CHECK(refused(with_deflate(tables(287, 1, some)), bad));
  CHECK(refused(with_deflate(tables(257, 31, some)), bad));
  // More codes of one length than there can be.
  CHECK(refused(with_deflate(tables(257, 1, {1, 1, 1, 0})), bad));
  // Only the code "0", for 16: a repeat with nothing before it. And "1", which
  // is no code.
  png::Bits first = tables(257, 1, {1, 0, 0, 0});
  first.put(0, 3);
  CHECK(refused(with_deflate(first), bad));
  png::Bits none = tables(257, 1, {1, 0, 0, 0});
  none.put(0xFFFF, 16);
  CHECK(refused(with_deflate(none), bad));
  // Only the code for 18: twice 138 zeros are more than the 258 lengths.
  png::Bits over = tables(257, 1, {0, 0, 1, 0});
  for (int i = 0; i < 2; i++) {
    over.put(0, 1);
    over.put(127, 7);
  }
  CHECK(refused(with_deflate(over), bad));
  // Good lengths for the code of the lengths, and then codes that have too many
  // of one length. All of 0 to 15 have 5 bits, in the order of the file.
  const std::vector<int> clen(19, 5);
  const auto code = png::codes(clen);
  for (const bool dist_side : {false, true}) {
    png::Bits bits = tables(257, 3, clen);
    for (int i = 0; i < 260; i++) {
      const int length = dist_side ? (i < 257 ? 9 : 1) : (i < 3 ? 1 : 0);
      bits.code(code[length], 5);
    }
    CHECK(refused(with_deflate(bits), bad));
  }
  // The file ends in the middle of the tables.
  png::Bits cut = tables(286, 30, clen);
  cut.flush();
  CHECK(refused(with_stream("\x78\x01" + cut.out), bad));
  // Tables with no code at all.
  png::Bits empty = tables(257, 1, clen);
  for (int i = 0; i < 258; i++)
    empty.code(code[0], 5);
  CHECK(refused(with_deflate(empty), bad));
}

// Each of these would give the whole picture if the one wrong thing in it was
// let through.
TEST(png_tables_with_one_thing_wrong) {
  const std::string bad = "PNG: bad data";
  // A dynamic block of 20 zeros, each length written on its own.
  const auto stream = [](const std::vector<int> &lit, const std::vector<int> &dist, bool repeat_first,
                         bool repeat_last) {
    const std::vector<int> clen(19, 5);
    const auto clen_code = png::codes(clen);
    png::Bits bits = tables(lit.size(), dist.size(), clen);
    if (repeat_first) {
      bits.code(clen_code[16], 5);
      bits.put(0, 2);
    }
    std::vector<int> all = lit;
    all.insert(all.end(), dist.begin(), dist.end());
    // The 3 that the repeat before them wrote are not written again; the last
    // one is written by a repeat of at least 3.
    for (size_t i = 0; i + (repeat_last ? 1 : 0) < all.size(); i++)
      bits.code(clen_code[all[i]], 5);
    if (repeat_last) {
      bits.code(clen_code[16], 5);
      bits.put(0, 2);
    }
    const auto code = png::codes(lit);
    for (int i = 0; i < 20; i++)
      bits.code(code[0], lit[0]);
    bits.code(code[256], lit[256]);
    return with_deflate(bits);
  };
  std::vector<int> lit = png::fixed_lit();
  lit.resize(286);
  const std::vector<int> dist(30, 5);
  CHECK(decode(stream(lit, dist, false, false)).ok);
  std::vector<int> more = lit;
  more.resize(287, 0);
  CHECK(refused(stream(more, dist, false, false), bad));
  CHECK(refused(stream(lit, std::vector<int>(31, 5), false, false), bad));
  CHECK(refused(stream(lit, dist, true, false), bad));
  CHECK(refused(stream(lit, dist, false, true), bad));
  // 30 codes of 4 bits: there are 16.
  CHECK(refused(stream(lit, std::vector<int>(30, 4), false, false), bad));
}

TEST(jpeg_that_is_not_read) {
  jpg::Spec s;
  const std::string file = jpg::make(s);
  const size_t frame = file.find("\xFF\xC0");
  std::string lossless = file;
  lossless[frame + 1] = '\xC3';
  CHECK(!decode(lossless).ok);
  // Four colors (CMYK).
  std::string cmyk = file;
  cmyk.replace(frame, 19, jpg::frame(0xC0, 96, 96, 4));
  CHECK(!decode(cmyk).ok);
  CHECK(refused("\xFF\xD8 and then only text", "bad JPEG header, error 2"));
  CHECK(refused(std::string("\xFF\xD8") + std::string(5000, '\0'), "bad JPEG header, error 2"));
}

// The picture is the same with any metadata.
TEST(jpeg_metadata_is_not_read) {
  const std::string plain = jpg::make({});
  const auto want = decode(plain);
  CHECK(want.ok);
  for (const uint32_t offset : {8u, 0x800u, 0x10000u, 0x7FFFFFF0u, 0xFFFFFFFFu}) {
    for (const char order : {'M', 'I'}) {
      std::string exif("Exif\0\0", 6);
      exif += {order, order, 0, 42};
      for (int i = 0; i < 4; i++)
        exif += char(offset >> (order == 'M' ? 24 - 8 * i : 8 * i));
      jpg::Spec s;
      s.before = jpg::segment(0xE1, exif + std::string(20, '\0'));
      const auto d = decode(jpg::make(s));
      CHECK(d.ok && d.px == want.px);
    }
  }
  // Also what stands between the segments, and fill bytes before a marker.
  jpg::Spec s;
  s.before = std::string("junk\0\xFF\x00 more\xFF\xD0\xFF\xD9\xFF\x01\xFF\xFF", 19) + jpg::segment(0xFE, "a comment");
  const auto d = decode(jpg::make(s), 1);
  CHECK(d.ok && d.px == want.px);
}

// The same after the first segment that is passed on.
TEST(jpeg_metadata_between_tables_is_not_read) {
  std::string file = jpg::make({});
  const std::string exif = std::string("Exif\0\0MM\0\x2a\x7f\xff\xff\xf0", 14) + std::string(20, '\0');
  const auto want = decode(file);
  file.insert(file.find("\xFF\xC0"), jpg::segment(0xE1, exif));
  const auto d = decode(file);
  CHECK(d.ok && d.px == want.px);
}

// Tables and other segments that are passed on have a limit.
TEST(jpeg_segments_too_long) {
  for (const int marker : {0xC0, 0xC4, 0xDA, 0xDB, 0xDD}) {
    for (const size_t size : {1001, 3000, 65533}) {
      jpg::Spec s;
      s.before = jpg::segment(marker, std::string(size, '\0'));
      CHECK(refused(jpg::make(s), "bad JPEG header"));
    }
  }
  // A length that does not count itself.
  CHECK(refused(std::string("\xFF\xD8\xFF\xDB\0\1 and more", 15), "bad JPEG header"));
  // The longest that passes: 15 quantization tables of 65 bytes.
  std::string tables;
  for (int i = 0; i < 15; i++)
    tables += std::string(1, char(i % 4)) + std::string(64, 8);
  jpg::Spec s;
  s.before = jpg::segment(0xDB, tables);
  CHECK(decode(jpg::make(s)).ok);
}

// What a damaged file does not reach is the background, not what was in the
// buffer before.
TEST(rest_of_a_cut_picture_is_background) {
  const std::string file = pictures::png(SIZE, SIZE, 0xFFFFFF);
  const auto d = decode(file.substr(0, file.size() / 2));
  CHECK(!d.ok && d.asked == 1);
  CHECK(d.at(48, 0) == rgb565(255, 255, 255));
  CHECK(d.at(48, 90) == rgb565(0x0E, 0x14, 0x33));
}

// A size that the data does not have.
TEST(jpeg_wrong_sizes) {
  for (const bool progressive : {false, true}) {
    jpg::Spec s;
    s.progressive = progressive;
    std::string file = jpg::make(s);
    const size_t frame = file.find("\xFF\xC0") != std::string::npos ? file.find("\xFF\xC0") : file.find("\xFF\xC2");
    for (const uint32_t size : {0x0001u, 0x0008u, 0x7FFFu, 0x8000u, 0xFFFFu}) {
      for (const int at : {5, 7}) {
        std::string wrong = file;
        wrong[frame + at] = char(size >> 8);
        wrong[frame + at + 1] = char(size);
        const auto d = decode(wrong);
        CHECK(d.ok || !d.error.empty());
      }
    }
    std::string huge = file;
    huge.replace(frame + 5, 4, "\xFF\xFF\xFF\xFF");
    CHECK(!decode(huge).ok);
  }
}

// Columns and rows are 16-bit numbers with a sign: 32767 is the most.
TEST(jpeg_very_wide_and_very_tall) {
  jpg::Spec s;
  s.h = 96;
  s.at = [](int, int) { return 0xFF0000; };
  s.w = 32767;
  const auto d = decode(jpg::make(s));
  CHECK(d.ok && near(d.at(5, 48), rgb565(255, 0, 0)) && near(d.at(90, 48), rgb565(255, 0, 0)));
  s.w = 32768;
  CHECK(refused(jpg::make(s), "JPEG: too large"));
  s.w = 65535;
  CHECK(refused(jpg::make(s), "JPEG: too large"));
  s.w = 96;
  s.h = 32768;
  CHECK(refused(jpg::make(s), "JPEG: too large"));
}

TEST(jpeg_of_no_size) {
  const std::string file = jpg::make({});
  const size_t frame = file.find("\xFF\xC0");
  for (const int at : {5, 7}) {  // the height, the width
    std::string none = file;
    none[frame + at] = none[frame + at + 1] = 0;
    const auto d = decode(none);
    CHECK(!d.ok && !d.error.empty());
  }
}

// A frame header whose length does not fit its components is refused.
TEST(jpeg_frame_length_wrong) {
  const std::string exif = std::string("Exif\0\0MM\0\x2a\x7f\xff\xff\xf0", 14) + std::string(20, '\0');
  std::string behind(64500, 'x');
  for (int i = 0; i < 100; i++)
    behind += jpg::segment(0xE1, exif);
  for (const int marker : {0xC0, 0xC1, 0xC2}) {
    std::string file = jpg::make({});
    const size_t frame = file.find("\xFF\xC0");
    file[frame + 1] = char(marker);
    file.insert(frame + 19, jpg::segment(0xDD, std::string(2, '\0')));
    for (int length = 2; length < 24; length++) {
      std::string wrong = file + behind;
      wrong[frame + 3] = char(length);
      if (length != 17)
        CHECK(refused(wrong, "bad JPEG header"));
    }
    // The count of components does not fit the length.
    for (const int components : {0, 1, 2, 4, 5, 255}) {
      std::string wrong = file + behind;
      wrong[frame + 9] = char(components);
      CHECK(refused(wrong, "bad JPEG header"));
    }
  }
  // The file ends inside the frame header.
  const std::string file = jpg::make({});
  const size_t inside = file.find("\xFF\xC0") + 10;
  CHECK(!decode(file.substr(0, inside)).ok);
  CHECK(!decode(file.substr(0, inside), 700, true).ok);
}

// The decoder refuses less than 256 bytes at the start. A small picture still
// decodes without its metadata.
TEST(jpeg_small_with_much_metadata) {
  jpg::Spec s;
  s.w = s.h = 16;
  s.gray = true;
  s.at = [](int, int) { return 0x404040; };
  CHECK(jpg::make(s).size() < 256);
  s.before = jpg::segment(0xE1, std::string(400, 'x'));
  const std::string file = jpg::make(s);
  for (const size_t part : {1, 700}) {
    const auto d = decode(file, part);
    CHECK(d.ok && d.error.empty() && near(d.at(48, 48), rgb565(0x40, 0x40, 0x40)));
  }
  CHECK(!decode(file.substr(0, file.size() - 40), 700, true).ok);
}

// Progressive JPEG needs RAM for the whole picture. Sizes that do not fit give
// an error.
TEST(jpeg_progressive_too_large) {
  jpg::Spec s;
  s.w = s.h = 1600;
  s.progressive = true;
  CHECK(refused(jpg::make(s), "no memory for a 1600 x 1600 progressive JPEG"));
  s.progressive = false;
  CHECK(decode(jpg::make(s)).ok);
}

// Every byte of a good file, changed: no crash, no read or write too far, and
// either a picture or a reason.
TEST(every_byte_changed) {
  std::vector<std::string> files;
  for (png::Pack pack : {png::STORED, png::FIXED, png::DYNAMIC}) {
    png::Spec s = sample(pack);
    s.w = 9;
    s.h = 7;
    files.push_back(png::make(s));
  }
  png::Spec palette;
  palette.w = palette.h = 9;
  palette.color = 3;
  palette.depth = 4;
  palette.at = png::noisy;
  palette.plte = std::string(48, 'p');
  palette.trns = std::string(16, 't');
  palette.pack = png::DYNAMIC;
  files.push_back(png::make(palette));
  for (const bool progressive : {false, true}) {
    jpg::Spec s;
    s.w = 24;
    s.h = 16;
    s.progressive = progressive;
    s.half_color = true;
    s.restart = 1;
    files.push_back(jpg::make(s));
  }
  int silent = 0, asked_again = 0;
  for (const std::string &file : files) {
    for (size_t at = 0; at < file.size(); at++) {
      const uint8_t was = file[at];
      for (int value : {0, 1, 0x7F, 0x80, 0xFF, was ^ 1, was ^ 0x10, was ^ 0x80, (was + 1) & 255}) {
        std::string wrong = file;
        wrong[at] = char(value);
        const auto d = decode(wrong);
        silent += !d.ok && d.error.empty();
        asked_again += d.asked > 1;
      }
    }
  }
  CHECK(silent == 0);
  CHECK(asked_again == 0);
}

// Noise after the first bytes of each format.
TEST(noise) {
  const std::string starts[] = {"\xFF\xD8\xFF", png::header(33, 33, 8, 3) + png::chunk("IDAT", "\x78\x01"),
                                png::header(33, 33, 8, 6) + "\0\0\x10\0IDAT\x78\x01\x05", "\x89PNG\r\n\x1a\n"};
  int silent = 0;
  for (const std::string &start : starts) {
    for (int i = 0; i < 1500; i++) {
      std::string file = start;
      for (int n = png::noise(i, 0, 0) % 700; n > 0; n--)
        file += char(png::noise(i, n, 1));
      const auto d = decode(file);
      silent += !d.ok && d.error.empty();
    }
  }
  CHECK(silent == 0);
}
