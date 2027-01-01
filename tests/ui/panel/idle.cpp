// What the Panel does when it is left alone: the way back to the default room,
// the dim of the screen, and its clock.
#include "speakers.h"

#include "esphome/components/panel_settings/panel_settings.h"

#include "chip.h"

using namespace panel;
using namespace esphome;

namespace {

float brightness() { return backlight->remote_values.get_brightness(); }

void change(const std::function<void(panel_settings::Values &)> &fn) {
  t->on_main([&] { panel_settings::global_panel_settings->change(fn); });
}

UI_TEST(idle_returns_to_the_default_room) {
  CHECK(select("Office") && see("Nothing playing"));
  chip::pass(50000);
  settle();
  CHECK(t->shown("Office") == 1);
  chip::pass(11000);
  CHECK(see("Kitchen + Bath") && see("Second"));
}

UI_TEST(idle_leaves_a_page) {
  CHECK(panel::home() && tap("Favorites") && see("Jazz radio"));
  chip::pass(50000);
  settle();
  CHECK(t->shown("Jazz radio") == 1);
  chip::pass(11000);
  CHECK(see("Groups") && gone("Jazz radio"));
}

// The list of rooms to add is closed again.
UI_TEST(idle_closes_the_groups_page) {
  CHECK(rows() && tap("Office") && tap("Add speakers") && see("Add to Office"));
  chip::pass(61000);
  CHECK(see("Kitchen + Bath") && see("Second") && gone("Add to Office"));
  CHECK(tap("Groups"));
  CHECK(see("Add speakers") && gone("Done"));
  // The open row is the one of the room that shows.
  CHECK(see("Group volume"));
}

UI_TEST(idle_time_from_the_settings) {
  CHECK(panel::home());
  change([](auto &v) { v.return_timeout_s = 0; });
  CHECK(tap("Favorites") && see("Jazz radio"));
  chip::pass(3600000);
  settle();
  CHECK(t->shown("Jazz radio") == 1);
  change([](auto &v) { v.return_timeout_s = 600; });
  CHECK(see("Groups"));
}

UI_TEST(idle_starts_again_at_a_touch) {
  CHECK(panel::home() && tap("Favorites") && see("Jazz radio"));
  chip::pass(40000);
  t->tap(5, 5);
  chip::pass(40000);
  settle();
  CHECK(t->shown("Jazz radio") == 1);
}

// With no default room, the room that shows stays.
UI_TEST(idle_with_no_default_room) {
  CHECK(panel::home());
  change([](auto &v) { v.default_room = ""; });
  CHECK(tap("Groups") && see("Group all") && tap("Kitchen + Bath") && gone("Group all"));
  CHECK(tap("Office") && see("Group all"));
  chip::pass(61000);
  CHECK(see("Favorites") && see("Nothing playing") && gone("Group all"));
  settle();
  CHECK(t->shown("Office") == 1);
}

UI_TEST(idle_dims_the_screen) {
  CHECK(panel::home());
  chip::pass(100000);
  settle();
  CHECK(brightness() == 1.0f);
  chip::pass(21000);
  CHECK(t->until([] { return brightness() < 0.2f; }));
  CHECK(brightness() > 0.1f);
  t->tap(5, 5);
  CHECK(t->until([] { return brightness() == 1.0f; }));
}

UI_TEST(idle_dim_time_from_the_settings) {
  CHECK(panel::home());
  change([](auto &v) { v.dim_after_s = 0; });
  chip::pass(3600000);
  settle();
  CHECK(brightness() == 1.0f);
  change([](auto &v) { v.dim_after_s = 30; });
  CHECK(t->until([] { return brightness() < 0.2f; }));
}

UI_TEST(clock_follows_the_time) {
  CHECK(panel::home() && see("9:41 AM"));
  t->set_time(1768435200 + 5 * 60);
  CHECK(see("12:05 AM"));
  t->set_time(1768435200 + 12 * 3600);
  CHECK(see("12:00 PM"));
  t->set_time(1768435200 + 23 * 3600 + 59 * 60);
  CHECK(see("11:59 PM"));
  // With no time from the network there is no clock.
  t->set_time(0);
  CHECK(gone("11:59 PM"));
  CHECK(t->shown_part("AM") == 0 && t->shown_part("PM") == 0);
}

}  // namespace
