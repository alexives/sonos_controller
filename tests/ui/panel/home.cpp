// The Panel's home screen.
#include "speakers.h"

using namespace panel;

namespace {

const char *const NO_ART_ICON = "\U000F11D1";

UI_TEST(home) {
  CHECK(t->until([] { return t->shown("Kitchen + Bath") == 1 && t->shown("First") == 1 && t->shown("Ann") == 1; }));
  CHECK(t->until([] { return t->shown("30") == 1 && t->shown("9:41 AM") == 1; }));
  // The art cannot load: the container has no network.
  CHECK(t->until([] { return t->shown(NO_ART_ICON) == 1; }));
  // The picture waits for approval.
}

}  // namespace
