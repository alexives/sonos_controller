#include "fake_network.h"

#include <cstdio>

#include "esphome/components/sonos/http.h"

namespace sonos_core {

bool FakeNetwork::route(std::string &to, uint16_t &to_port) const {
  // Only that port: the computer can have the address of a fake speaker.
  if (to == this->host && to_port == this->port)
    return true;
  unsigned house = 0, player = 0;
  if (sscanf(to.c_str(), "10.0.%u.%u", &house, &player) != 2 || house < 1 || house > 9 || player < 1 || player > 99)
    return false;
  to = this->host;
  to_port = static_cast<uint16_t>(this->port + 100 * (house - 1) + player);
  return true;
}

std::vector<DiscoveredPlayer> FakeNetwork::players(std::string *error) const {
  std::vector<DiscoveredPlayer> out;
  HttpResponse resp;
  if (!http_request(this->host, this->port, "GET", "/players", {}, "", resp, 4000, error))
    return out;
  // A line for each one: "<address> <uuid>".
  for (size_t pos = 0, end; (end = resp.body.find('\n', pos)) != std::string::npos; pos = end + 1) {
    const std::string line = resp.body.substr(pos, end - pos);
    const size_t space = line.find(' ');
    if (space != std::string::npos)
      out.push_back({line.substr(0, space), line.substr(space + 1), ""});
  }
  return out;
}

void FakeNetwork::install(Controller &controller, std::function<void(const std::string &)> failed) const {
  const FakeNetwork self = *this;
  set_http_route_for_test([self](std::string &to, uint16_t &to_port) { return self.route(to, to_port); });
  controller.set_discover_for_test([self, failed] {
    std::string error;
    auto found = self.players(&error);
    if (!error.empty())
      failed(error);
    return found;
  });
}

}  // namespace sonos_core
