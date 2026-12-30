// Finds Sonos players: mDNS _sonos._tcp first, SSDP ZonePlayer as a fallback.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sonos_core {

struct DiscoveredPlayer {
  std::string ip;
  std::string uuid;       // RINCON_..., empty if the source did not say
  std::string household;  // from SSDP X-RINCON-HOUSEHOLD, else empty
};

// What the mDNS answers said. Any device on the network can send them, so what
// is kept has a limit: records past it are ignored. 64 players need about 24 KB.
struct MdnsRecords {
  static constexpr size_t MAX_INSTANCES = 128;
  static constexpr size_t MAX_BYTES = 32 * 1024;

  struct Instance {
    std::string name;
    std::string from;  // the address that sent the answer
  };
  std::vector<Instance> instances;                // from PTR, each name once
  std::map<std::string, std::string> srv_target;  // instance -> host
  std::map<std::string, std::string> a;           // host -> ip
  size_t bytes = 0;                               // text, and an estimate for each record
};

// Adds the records of one mDNS packet, sent by `from`.
void parse_mdns(const uint8_t *pkt, size_t len, const std::string &from, MdnsRecords &recs);

// Sends one mDNS PTR query for _sonos._tcp.local and collects answers for
// `timeout_ms`. Players come from the A and SRV records.
std::vector<DiscoveredPlayer> mdns_discover(int timeout_ms, std::string *error = nullptr);

// Adds the player of one SSDP search reply, sent by `from`, with the limits of
// MdnsRecords. Ignores devices that are not a ZonePlayer.
void parse_ssdp_reply(const std::string &msg, const std::string &from, std::vector<DiscoveredPlayer> &players);

// Sends SSDP M-SEARCH for urn:schemas-upnp-org:device:ZonePlayer:1 (twice)
// and collects replies for `timeout_ms`.
std::vector<DiscoveredPlayer> ssdp_discover(int timeout_ms, std::string *error = nullptr);

// mDNS, then SSDP if mDNS found nothing. Merged by IP.
std::vector<DiscoveredPlayer> discover(int timeout_ms, std::string *error = nullptr);

// SSDP NOTIFY from a player: ssdp:alive or ssdp:byebye. Returns false for
// other messages (M-SEARCH, non-Sonos devices).
struct SsdpNotify {
  std::string uuid;  // RINCON_...
  std::string ip;    // from LOCATION
  std::string household;
  bool alive = true;  // false: ssdp:byebye
};
bool parse_ssdp_notify(const std::string &msg, SsdpNotify &out);

// Listens for SSDP NOTIFY messages on 239.255.255.250:1900, so a speaker
// that leaves (byebye) goes offline at once.
class SsdpListener {
 public:
  ~SsdpListener() { this->stop(); }
  bool start(std::string *error = nullptr);
  void stop();
  bool running() const { return this->fd_ >= 0; }
  // Reads the waiting messages (no wait) and calls `on_notify` for each.
  template<typename F> void poll(F on_notify) {
    std::string msg;
    SsdpNotify n;
    while (this->read_(msg))
      if (parse_ssdp_notify(msg, n))
        on_notify(n);
  }

 private:
  bool read_(std::string &msg);
  int fd_ = -1;
};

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
