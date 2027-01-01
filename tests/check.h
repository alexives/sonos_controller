// CHECK, and the runner for a list of named tests.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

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

struct Test {
  const char *name;
  void (*run)();
  // Not empty: the test fails because of a fault that is not fixed yet. It
  // is listed and skipped, unless it is asked for by name. The fix for the
  // fault takes this text away.
  const char *quarantine = "";
};

// Runs every test, or those with `only` in the name.
// real time: how long each test takes, for the one who reads it
template<class Tests> int run_tests(const Tests &tests, const char *only) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  for (const Test &t : tests) {
    if (only != nullptr && strstr(t.name, only) == nullptr)
      continue;
    if (only == nullptr && t.quarantine[0] != 0) {
      printf("QUARANTINED %s: %s\n", t.name, t.quarantine);
      continue;
    }
    const int failed = g_fail;
    const auto t0 = std::chrono::steady_clock::now();
    t.run();
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    printf("%s %s (%lld ms)\n", g_fail == failed ? "ok  " : "FAIL", t.name, static_cast<long long>(ms));
  }
  return test_result();
}
