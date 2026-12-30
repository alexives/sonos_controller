#include "speakers.h"

using namespace panel;

void esphome::ui_test::add_speakers(fake::Network &net) {
  const std::string house = "Sonos_H1";
  net.add(K, "10.0.0.1", "Kitchen", house).volume = 20;
  net.add(B, "10.0.0.2", "Bath", house).coordinator = K;
  net.with(B, [](fake::Speaker &s) { s.volume = 40; });
  net.with(K, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + K + "#0";
    s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}};
    s.state = "PLAYING";
  });
}
