// Built into each file of this program: the calloc of the decoders is counted,
// and a test can make one fail, as a chip with little RAM does.
#pragma once

#include <cstddef>
#include <cstdlib>
#include <vector>

struct Allocs {
  std::vector<size_t> sizes;  // of each calloc of a decoder since the reset
  int fail_at = -1;           // this one (from 0) gives nullptr
  size_t jpeg_limit = 0;      // a malloc of JPEGDEC above this gives nullptr
  void reset(int fail = -1) {
    this->sizes.clear();
    this->fail_at = fail;
  }
};
extern Allocs g_allocs;

void *test_calloc(size_t n, size_t size);
#define calloc(n, size) test_calloc(n, size)
