// The way to the fake speakers of tests/fake_speakers.cpp. Plain C++, tested
// by tests/test_fake_network.cpp.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esphome/components/sonos/controller.h"

namespace sonos_core {

struct FakeNetwork {
  std::string host;       // the computer
  uint16_t port = 20000;  // its commands; the speakers are on the ports after it

  // The speaker 10.0.<household>.<player> is port + 100 * (household - 1) +
  // player on the computer. False for every other address, except the
  // commands of the computer: no request can reach a real speaker.
  bool route(std::string &to, uint16_t &to_port) const;
  // Asks the computer for the speakers. Empty if it does not answer.
  std::vector<DiscoveredPlayer> players(std::string *error) const;
  // Before the controller starts. `failed` gets the reason when the computer
  // does not answer.
  void install(Controller &controller, std::function<void(const std::string &)> failed) const;
};

}  // namespace sonos_core
