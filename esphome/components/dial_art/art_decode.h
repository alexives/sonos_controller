// Decodes a JPEG or PNG into a small square RGB565 picture while it arrives,
// so the file (up to 230 KB for a favorite) is never in RAM. Plain C++ with
// JPEGDEC and pngle; tools/dialart runs it on a Mac.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace dial_art_core {

// Reads up to `len` bytes and waits for them. 0 = the end, < 0 = failed.
using ReadFn = std::function<int(uint8_t *buf, int len)>;

// Gives the output, size * size pixels, or nullptr if there is no memory.
using OutFn = std::function<uint16_t *()>;

// Fills the output (native RGB565). Asks for it once, after the decoder has
// its memory: the PNG decoder needs 45 KB in one block, and an output taken
// first can split the only block of that size. The picture covers the
// square: the longer side is cut at both ends. The corners are rounded onto
// `background`, because LVGL needs extra RAM to round an image itself.
bool decode_art(const ReadFn &read, const OutFn &out, int size, int radius, uint32_t background, std::string &error);

inline uint16_t rgb565(uint32_t r, uint32_t g, uint32_t b) { return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3; }

}  // namespace dial_art_core
