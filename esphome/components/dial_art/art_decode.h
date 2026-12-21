// Decodes a JPEG or PNG into a small square RGB565 picture while it arrives,
// so the file (up to 230 KB for a favorite) is never in RAM. Plain C++ with
// JPEGDEC and png_small; tools/dialart runs it on a Mac.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "png_small.h"

namespace dial_art_core {


// Gives the output, size * size pixels, or nullptr if there is no memory.
using OutFn = std::function<uint16_t *()>;

// Fills the output (native RGB565). Asks for it once, after the decoder has
// its memory, so that it does not split a large block first. The picture
// covers the square: the longer side is cut at both ends. The corners are rounded onto
// `background`, because LVGL needs extra RAM to round an image itself.
bool decode_art(const ReadFn &read, const OutFn &out, int size, int radius, uint32_t background, std::string &error);

inline uint16_t rgb565(uint32_t r, uint32_t g, uint32_t b) { return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3; }

}  // namespace dial_art_core
