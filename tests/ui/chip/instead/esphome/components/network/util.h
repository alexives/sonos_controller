// ESPHome's own file, but a test sets if there is a network: the host platform
// always has one.
#pragma once
#include "chip.h"
#pragma push_macro("USE_WIFI")  // it would ask our test version of wifi
#undef USE_WIFI
#define is_connected is_connected_on_host
#define get_ip_addresses get_ip_addresses_of_host
#include_next "esphome/components/network/util.h"
#undef is_connected
#undef get_ip_addresses
#pragma pop_macro("USE_WIFI")

// Static: the program has ESPHome's get_ip_addresses() too.
namespace esphome::network {
static inline bool is_connected() { return chip::online; }
static inline IPAddresses get_ip_addresses() {
  IPAddresses out;
  const uint32_t ip = chip::ip;
  if (chip::online && ip != 0)
    out[0] = IPAddress(ip >> 24, ip >> 16, ip >> 8, ip);
  return out;
}
}  // namespace esphome::network
