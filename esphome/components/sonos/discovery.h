// Finds Sonos players: mDNS _sonos._tcp first, SSDP ZonePlayer as a fallback.
#pragma once

#include <string>
#include <vector>

namespace sonos_core {

struct DiscoveredPlayer {
  std::string ip;
  std::string uuid;       // RINCON_..., empty if the source did not say
  std::string household;  // from SSDP X-RINCON-HOUSEHOLD, else empty
};

// Sends one mDNS PTR query for _sonos._tcp.local and collects answers for
// `timeout_ms`. Players come from the A and SRV records.
std::vector<DiscoveredPlayer> mdns_discover(int timeout_ms, std::string *error = nullptr);

// Sends SSDP M-SEARCH for urn:schemas-upnp-org:device:ZonePlayer:1 (twice)
// and collects replies for `timeout_ms`.
std::vector<DiscoveredPlayer> ssdp_discover(int timeout_ms, std::string *error = nullptr);

// mDNS, then SSDP if mDNS found nothing. Merged by IP.
std::vector<DiscoveredPlayer> discover(int timeout_ms, std::string *error = nullptr);

struct DeviceInfo {
  std::string ip;
  std::string uuid;  // RINCON_... (UDN without "uuid:")
  std::string room;
  std::string model;         // "Sonos Beam"
  std::string model_number;  // "S14"
  std::string software_version;
  std::string display_version;  // "27.5"
  int sw_gen = 0;               // 1 = S1, 2 = S2, 0 = unknown
};

// Parses /xml/device_description.xml.
bool parse_device_description(const std::string &xml, DeviceInfo &info);
// Fetches and parses /xml/device_description.xml from `ip`.
bool read_device_info(const std::string &ip, DeviceInfo &info, std::string *error = nullptr);

}  // namespace sonos_core
