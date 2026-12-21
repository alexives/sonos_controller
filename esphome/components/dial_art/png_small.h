// A PNG reader for a fragmented heap: pngle needs 45 KB in one block, this
// takes 8 KB pieces (about 38 KB in all). Plain C++.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace dial_art_core {

// Reads up to `len` bytes and waits for them. 0 = the end, < 0 = failed.
using ReadFn = std::function<int(uint8_t *buf, int len)>;

struct PngSink {
  // The size is known and the decoder has its memory. False stops.
  std::function<bool(int w, int h)> start;
  // One pixel, rows from the top, each from the left. rgba has 4 bytes.
  std::function<void(int x, int y, const uint8_t *rgba)> pixel;
};

// Reads the whole file. All color types and depths; no interlaced files.
// Checksums are not checked: a damaged picture shows damaged.
bool read_png(const ReadFn &read, const PngSink &sink, std::string &error);

}  // namespace dial_art_core
