// The tests of a program in this folder: TEST(name) { ... } in any file of it,
// with no list to add it to. Several of them can share a file.
#pragma once

#include <vector>

#include "check.h"

struct AddTest {
  AddTest(const Test &test) { all().push_back(test); }
  static std::vector<Test> &all() {
    static std::vector<Test> tests;
    return tests;
  }
};

#define TEST(name) TEST_QUARANTINED(name, "")
// It fails because of a fault that is not fixed yet: only TEST=<name> runs it.
#define TEST_QUARANTINED(name, fault) \
  static void test_##name(); \
  static const AddTest add_##name{{#name, test_##name, fault}}; \
  static void test_##name()
