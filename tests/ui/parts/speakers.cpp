// The speakers for the tests in settings/ and art/. A test can change them, or
// give a room another name (t->net.rename).
#include "esphome/components/ui_test/ui_test.h"

void esphome::ui_test::add_speakers(fake::Network &net) {
  net.add("RINCON_K", "10.0.0.1", "Kitchen", "Sonos_H1");
  net.add("RINCON_B", "10.0.0.2", "Bath", "Sonos_H1");
}
