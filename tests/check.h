// The test macros. Each test program ends main() with `return test_result();`.
#pragma once

#include <atomic>
#include <cstdio>

inline std::atomic<int> g_pass{0}, g_fail{0};

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (cond) {                                                        \
      g_pass++;                                                        \
    } else {                                                           \
      g_fail++;                                                        \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                  \
  } while (0)

inline int test_result() {
  printf("%d passed, %d failed\n", g_pass.load(), g_fail.load());
  return g_fail == 0 ? 0 : 1;
}

// A fault that a test found and that is not fixed yet: it is printed, and
// does not fail the run. Once the fix is in, this fails: use CHECK then.
#define KNOWN_BUG(cond, what)                                                 \
  do {                                                                        \
    if (cond) {                                                               \
      g_fail++;                                                               \
      fprintf(stderr, "FIXED %s:%d: %s: use CHECK\n", __FILE__, __LINE__, what); \
    } else {                                                                  \
      printf("known bug: %s\n", what);                                        \
    }                                                                         \
  } while (0)
