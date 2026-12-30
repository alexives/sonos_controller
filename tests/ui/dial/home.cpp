// The Dial's home screen.
#include "speakers.h"

using namespace dial;

namespace {

const char *const PAUSE_ICON = "\U000F03E4";

// Home with everything that the speakers report at the start.
bool home() {
  return t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1 && t->shown("Ann") == 1; });
}

// ---- Checks ----

UI_TEST(home) {
  CHECK(home());
  CHECK(t->until([] { return t->shown("20") == 1; }));
  CHECK(t->shown(PAUSE_ICON) == 0);
  // run.py compares it with dial/home.png.
  t->picture("home");
}

UI_TEST(tap_pauses) {
  CHECK(home());
  CHECK(t->shown(PAUSE_ICON) == 0);
  t->tap(120, 100);
  CHECK(t->until([] { return t->shown(PAUSE_ICON) == 1; }));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).state == "PAUSED_PLAYBACK");
}

UI_TEST(ring_sets_volume) {
  CHECK(home());
  CHECK(t->until([] { return t->shown("20") == 1; }));
  t->turn(1);
  // The big number over the art, and the small one at the bottom.
  CHECK(t->until([] { return t->shown("22") == 2; }));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(t->net.get(K).count("SetVolume") == 1 && t->net.get(B).volume == 40);
}

}  // namespace
