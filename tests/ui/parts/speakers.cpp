// The speakers for the tests in settings/ and art/. A test can change them, or
// give a room another name (t->net.rename).
#include <cstdlib>

#include "esphome/components/ui_test/ui_test.h"

void esphome::ui_test::add_speakers(fake::Network &net) {
  net.add("RINCON_K", "10.0.0.1", "Kitchen", "Sonos_H1");
  net.add("RINCON_B", "10.0.0.2", "Bath", "Sonos_H1");
  // Tests with a second system (S1), and with more rooms than the limit.
  const char *env = getenv("UI_TEST");
  const std::string test = env != nullptr ? env : "";
  if (test.find("two_systems") == std::string::npos)
    return;
  net.add("RINCON_O", "10.0.1.1", "Office", "Sonos_H2");
  if (test.find("same_type") != std::string::npos)
    net.set_type("Sonos_H2", 2);
  if (test.find("too_many") == std::string::npos)
    return;
  for (int i = 0; i < 31; i++)
    net.add("RINCON_X" + std::to_string(i), "10.0.2." + std::to_string(i + 1), "Room " + std::to_string(10 + i), "Sonos_H1");
}
