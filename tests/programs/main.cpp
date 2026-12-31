// The start of each program in this folder.
//   <program> [part of a name]
#include "test.h"

int main(int argc, char **argv) {
  if (AddTest::all().empty()) {
    fprintf(stderr, "no tests\n");
    return 1;
  }
  return run_tests(AddTest::all(), argc > 1 ? argv[1] : nullptr);
}
