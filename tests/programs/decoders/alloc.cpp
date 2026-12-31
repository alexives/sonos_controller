#include "alloc.h"
#include "jpeg_alloc.h"

#undef calloc

// The same as the RAM of the Dial, so that a picture that is too large for the
// chip is also too large here.
Allocs g_allocs{{}, -1, 200 * 1024};

void *test_calloc(size_t n, size_t size) {
  g_allocs.sizes.push_back(n * size);
  if (static_cast<int>(g_allocs.sizes.size()) - 1 == g_allocs.fail_at)
    return nullptr;
  return calloc(n, size);
}

void *test_jpeg_malloc(size_t size) { return size > g_allocs.jpeg_limit ? nullptr : malloc(size); }
