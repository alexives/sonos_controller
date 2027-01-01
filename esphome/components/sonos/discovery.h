// Finds Sonos players: mDNS _sonos._tcp first, SSDP ZonePlayer as a fallback.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include "http.h"

namespace sonos_core {

struct DiscoveredPlayer {
  std::string ip;
  std::string uuid;       // RINCON_..., empty if the source did not say
  std::string household;  // from SSDP X-RINCON-HOUSEHOLD, else empty
};

// Any device on the network can answer a search, so what one search keeps has
// limits. One sender gets half at most, and when the list is full, the sender
// that uses the most makes room for one that uses less. 64 players fit in that
// half, for a router that passes on the answers from another network.
struct DiscoveryLimits {
  static constexpr size_t PLAYERS = 128;
  static constexpr size_t BYTES = 32 * 1024;  // text, and an estimate for each player
  static constexpr size_t SENDER_PLAYERS = PLAYERS / 2;
  static constexpr size_t SENDER_BYTES = BYTES / 2;
};

// One player in the mDNS answers of one sender.
struct MdnsInstance {
  std::string name;  // from PTR
  std::string from;  // the address that sent the answer
  std::string host;  // from SRV
  std::string ip;    // from A
};

// Adds the players of one mDNS packet, sent by `from`. SRV and A records count
// only for a player that the same sender named, in this packet or before.
void parse_mdns(const uint8_t *pkt, size_t len, const std::string &from, std::list<MdnsInstance> &found);

// The players in the answers, merged by IP.
std::vector<DiscoveredPlayer> mdns_players(const std::list<MdnsInstance> &found);

// Sends one mDNS PTR query for _sonos._tcp.local and collects answers for
// `timeout_ms`. Players come from the A and SRV records.
std::vector<DiscoveredPlayer> mdns_discover(int timeout_ms, std::string *error = nullptr);

struct SsdpPlayer {
  DiscoveredPlayer player;
  std::string from;  // the address that sent the reply
};

// Adds the player of one SSDP search reply, sent by `from`. Ignores devices
// that are not a ZonePlayer.
void parse_ssdp_reply(const std::string &msg, const std::string &from, std::list<SsdpPlayer> &found);

// The players in the replies, merged by IP.
std::vector<DiscoveredPlayer> ssdp_players(const std::list<SsdpPlayer> &found);

// Sends SSDP M-SEARCH for urn:schemas-upnp-org:device:ZonePlayer:1 (twice)
// and collects replies for `timeout_ms`.
std::vector<DiscoveredPlayer> ssdp_discover(int timeout_ms, std::string *error = nullptr);

// One search in parts, so that the caller can do other work in between.
class PlayerSearch {
 public:
  enum class How : uint8_t { MDNS, SSDP };

  PlayerSearch() = default;
  PlayerSearch(const PlayerSearch &) = delete;
  PlayerSearch &operator=(const PlayerSearch &) = delete;
  ~PlayerSearch() { this->stop(); }

  // Sends the question; the second time after a part of `timeout_ms`. A search
  // that runs already ends. Returns false if no socket opens.
  bool start(How how, int timeout_ms, std::string *error = nullptr);
  bool running() const { return this->fd_ >= 0; }
  How how() const { return this->how_; }
  // Collects answers for `wait_ms` at most. Returns true when the search is
  // over. Only the time in here counts for its `timeout_ms`: while the caller
  // does other work, the system keeps only a few answers.
  bool receive(int wait_ms);
  // The players so far, merged by IP. Ends the search and frees its memory.
  std::vector<DiscoveredPlayer> take();
  void stop();

 private:
  void ask_();

  How how_ = How::MDNS;
  int fd_ = -1;
  int64_t left_ms_ = 0;       // of `timeout_ms`
  int64_t ask_at_left_ = -1;  // asks again when only this much is left; -1: it did
  std::list<MdnsInstance> mdns_;
  std::list<SsdpPlayer> ssdp_;
};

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
  // Reads the waiting messages (no wait), MAX_MESSAGES at most, and calls
  // `on_notify` for each. The rest waits for the next call: messages can arrive
  // as fast as they are read. A chip queues far fewer than this.
  static constexpr int MAX_MESSAGES = 32;
  template<typename F> void poll(F on_notify) {
    std::string msg;
    SsdpNotify n;
    for (int i = 0; i < MAX_MESSAGES && this->read_(msg); i++)
      if (parse_ssdp_notify(msg, n))
        on_notify(n);
  }

 private:
  bool read_(std::string &msg);
  int fd_ = -1;
};

#ifdef SONOS_TEST_HOOKS
// Tests send each search to a socket on this computer. The function changes
// the address and the port that a search goes to, or the group and the port of
// the listener, which then joins the group on the loopback interface only. An
// empty function takes it away.
using UdpRoute = std::function<void(std::string &host, uint16_t &port)>;
void set_udp_route_for_test(UdpRoute route);
#ifndef ESP_PLATFORM
// Takes the place of each wait for an answer to a search: whether one is there
// within the time. With clock_for_test, a test moves the time by hand. An empty
// function takes it away. Not in the firmware.
using UdpWait = std::function<bool(int fd, int64_t ms)>;
void set_udp_wait_for_test(UdpWait wait);
#endif
#endif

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
// Only the uuid, from the start of the same file: works with little RAM.
bool read_speaker_uuid(const std::string &ip, std::string &uuid, std::string *error = nullptr);

}  // namespace sonos_core
