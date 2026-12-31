// The speakers of the Panel tests, and the steps that several files share.
#pragma once

#include "esphome/components/light/light_state.h"
#include "esphome/components/online_image/online_image.h"
#include "esphome/components/ui_test/ui_test.h"

namespace panel {

using esphome::ui_test::Point;
using esphome::ui_test::t;

// Kitchen (default_room in panel-ui-test.yaml) and Bath play a queue of three
// songs. Den plays a radio stream. Office is idle. Shop is in another
// household, so it cannot join the others.
inline const std::string K = "RINCON_K", B = "RINCON_B", D = "RINCON_D", O = "RINCON_O", S = "RINCON_S";
inline const std::string HOUSE = "Sonos_H1";

inline const char *const PLAY = "\U000F040A", *const PAUSE = "\U000F03E4", *const PREV = "\U000F04AE",
                 *const NEXT = "\U000F04AD", *const REPEAT_ONE = "\U000F0458", *const NO_ART = "\U000F11D1";

// Waits until a label with this text shows.
bool see(const std::string &text);
bool gone(const std::string &text);
// Waits for the label, then taps it.
bool tap(const std::string &text);
// Home with everything that the speakers report at the start.
bool home();
// From home to the Groups page with every row closed.
bool rows();
// Home for the group of another room, by the Groups page.
bool select(const std::string &row);

// Time for the UI to act on what just happened, before a check that nothing
// changed: it reads the state ten times a second.
void settle();

// The screen's light.
inline esphome::light::LightState *backlight = nullptr;
// The first image that the Favorites page loads a picture into.
inline esphome::online_image::OnlineImage *first_favorite_art = nullptr;

}  // namespace panel
