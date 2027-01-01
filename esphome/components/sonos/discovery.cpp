#include "discovery.h"

#include <arpa/inet.h>
#include <cstring>
#include <map>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "clock.h"
#include "http.h"
#include "xml.h"

namespace sonos_core {

namespace {

void set_error(std::string *error, const std::string &msg) {
  if (error != nullptr)
    *error = msg;
}

#ifndef ESP_PLATFORM
UdpWait &udp_wait_for_test() {
  static UdpWait wait;
  return wait;
}
#endif

// Whether a datagram is there within `ms`.
bool wait_for_data(int fd, int64_t ms) {
#ifndef ESP_PLATFORM
  if (udp_wait_for_test())
    return udp_wait_for_test()(fd, ms);
#endif
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(fd, &rfds);
  timeval tv{static_cast<long>(ms / 1000), static_cast<int>((ms % 1000) * 1000)};
  return select(fd + 1, &rfds, nullptr, nullptr, &tv) > 0;
}

// Receives datagrams on `fd` until `deadline`, calling `on_packet` for each.
template<typename F> void receive_until(int fd, int64_t deadline, F on_packet) {
  uint8_t buf[2048];
  while (true) {
    int64_t left = deadline - now_ms();
    if (left <= 0)
      return;
    if (!wait_for_data(fd, left))
      return;
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&from), &len);
    if (n <= 0)
      continue;
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    on_packet(buf, static_cast<size_t>(n), std::string(ip));
  }
}

// ---- mDNS (RFC 6762) ----

void put_name(std::string &pkt, const char *dotted) {
  const char *p = dotted;
  while (*p) {
    const char *dot = strchr(p, '.');
    size_t len = dot ? static_cast<size_t>(dot - p) : strlen(p);
    pkt += static_cast<char>(len);
    pkt.append(p, len);
    if (!dot)
      break;
    p = dot + 1;
  }
  pkt += '\0';
}

// The longest DNS name as text (RFC 1035: 255 bytes with the length bytes).
constexpr size_t MAX_NAME = 253;

// Reads a (possibly compressed) DNS name at `off`. Moves `off` past it.
bool read_name(const uint8_t *pkt, size_t len, size_t &off, std::string &out) {
  out.clear();
  size_t pos = off;
  bool jumped = false;
  int hops = 0;
  while (pos < len) {
    uint8_t l = pkt[pos];
    if (l == 0) {
      if (!jumped)
        off = pos + 1;
      return true;
    }
    if ((l & 0xC0) == 0xC0) {
      if (pos + 1 >= len || ++hops > 16)
        return false;
      size_t ptr = ((l & 0x3F) << 8) | pkt[pos + 1];
      if (!jumped)
        off = pos + 2;
      jumped = true;
      pos = ptr;
      continue;
    }
    if (pos + 1 + l > len)
      return false;
    if (out.size() + (out.empty() ? 0 : 1) + l > MAX_NAME)
      return false;
    if (!out.empty())
      out += '.';
    out.append(reinterpret_cast<const char *>(pkt + pos + 1), l);
    pos += 1 + l;
  }
  return false;
}

uint16_t rd16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

// Calls `on_record` for each record of `type`, up to the first bad one.
template<typename F> void each_record(const uint8_t *pkt, size_t len, uint16_t type, F on_record) {
  if (len < 12)
    return;
  uint16_t qd = rd16(pkt + 4), an = rd16(pkt + 6), ns = rd16(pkt + 8), ar = rd16(pkt + 10);
  size_t off = 12;
  std::string name;
  for (int i = 0; i < qd; i++) {
    if (!read_name(pkt, len, off, name) || off + 4 > len)
      return;
    off += 4;
  }
  int total = an + ns + ar;
  for (int i = 0; i < total; i++) {
    if (!read_name(pkt, len, off, name) || off + 10 > len)
      return;
    uint16_t rtype = rd16(pkt + off);
    uint16_t rdlen = rd16(pkt + off + 8);
    off += 10;
    if (off + rdlen > len)
      return;
    if (rtype == type)
      on_record(name, off, rdlen);
    off += rdlen;
  }
}

// What a player needs on the heap besides its text, about.
constexpr size_t PLAYER_BYTES = 112;

size_t text_size(const MdnsInstance &i) { return i.name.size() + i.from.size() + i.host.size() + i.ip.size(); }
size_t text_size(const SsdpPlayer &p) {
  return p.player.ip.size() + p.player.uuid.size() + p.player.household.size() + p.from.size();
}

// True if `text` more bytes from this sender stay inside the limits, for a new
// player or for one that is in `found`. When the list is full, the sender that
// uses the most loses its last players to one that uses less.
template<typename T> bool make_room(std::list<T> &found, const std::string &from, size_t text, bool is_new) {
  struct Use {
    size_t players = 0, bytes = 0;
  };
  Use all;
  std::map<std::string, Use> senders;
  auto add = [&](const std::string &sender, size_t players, size_t bytes) {
    for (Use *u : {&all, &senders[sender]}) {
      u->players += players;
      u->bytes += bytes;
    }
  };
  for (const auto &f : found)
    add(f.from, 1, PLAYER_BYTES + text_size(f));
  add(from, is_new ? 1 : 0, text + (is_new ? PLAYER_BYTES : 0));
  const Use &own = senders[from];
  if (own.players > DiscoveryLimits::SENDER_PLAYERS || own.bytes > DiscoveryLimits::SENDER_BYTES)
    return false;
  while (all.players > DiscoveryLimits::PLAYERS || all.bytes > DiscoveryLimits::BYTES) {
    auto field = all.players > DiscoveryLimits::PLAYERS ? &Use::players : &Use::bytes;
    auto most = std::max_element(senders.begin(), senders.end(),
                                 [&](const auto &x, const auto &y) { return x.second.*field < y.second.*field; });
    if (most->second.players < 2 || most->second.*field <= own.*field)
      return false;
    auto last = std::find_if(found.rbegin(), found.rend(), [&](const T &f) { return f.from == most->first; });
    const size_t bytes = PLAYER_BYTES + text_size(*last);
    for (Use *u : {&all, &most->second}) {
      u->players--;
      u->bytes -= bytes;
    }
    found.erase(std::next(last).base());
  }
  return true;
}

}  // namespace

void parse_mdns(const uint8_t *pkt, size_t len, const std::string &from, std::list<MdnsInstance> &found) {
  each_record(pkt, len, 12, [&](const std::string &name, size_t rd, size_t) {  // PTR
    std::string target;
    if (name != "_sonos._tcp.local" || !read_name(pkt, len, rd, target))
      return;
    for (const auto &i : found) {
      if (i.name == target && i.from == from)
        return;
    }
    if (make_room(found, from, target.size() + from.size(), true))
      found.push_back({target, from, "", ""});
  });
  each_record(pkt, len, 33, [&](const std::string &name, size_t rd, size_t rdlen) {  // SRV
    std::string target;
    size_t t = rd + 6;
    if (rdlen <= 6 || !read_name(pkt, len, t, target))
      return;
    for (auto &i : found) {
      if (i.name != name || i.from != from || i.host == target)
        continue;
      i.host.clear();  // the new host takes the place of the old one
      i.ip.clear();
      if (make_room(found, from, target.size(), false))
        i.host = target;
    }
  });
  each_record(pkt, len, 1, [&](const std::string &name, size_t rd, size_t rdlen) {  // A
    if (rdlen != 4)
      return;
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, pkt + rd, ip, sizeof(ip));
    for (auto &i : found) {
      if (i.host != name || i.from != from)
        continue;
      i.ip.clear();
      if (make_room(found, from, strlen(ip), false))
        i.ip = ip;
    }
  });
}

namespace {

// "RINCON_347E5CAAAAAA01400@Kitchen._sonos._tcp.local" -> "RINCON_347E5CAAAAAA01400"
std::string uuid_from_instance(const std::string &instance) {
  size_t at = instance.find('@');
  if (at == std::string::npos || instance.compare(0, 7, "RINCON_") != 0)
    return "";
  return instance.substr(0, at);
}

int open_udp(std::string *error) {
  int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    set_error(error, "socket failed");
    return -1;
  }
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  local.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr *>(&local), sizeof(local)) != 0) {
    ::close(fd);
    set_error(error, "bind failed");
    return -1;
  }
  uint8_t ttl = 4;
  setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
  return fd;
}

#ifdef SONOS_TEST_HOOKS
UdpRoute &udp_route_for_test() {
  static UdpRoute route;
  return route;
}
#endif

void send_to(int fd, const char *group, uint16_t port, const std::string &data) {
#ifdef SONOS_TEST_HOOKS
  std::string to = group;
  if (udp_route_for_test())
    udp_route_for_test()(to, port);
  group = to.c_str();
#endif
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(port);
  inet_pton(AF_INET, group, &dst.sin_addr);
  sendto(fd, data.data(), data.size(), 0, reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
}

void merge(std::vector<DiscoveredPlayer> &into, const DiscoveredPlayer &p) {
  for (auto &q : into) {
    if (q.ip == p.ip) {
      if (q.uuid.empty())
        q.uuid = p.uuid;
      if (q.household.empty())
        q.household = p.household;
      return;
    }
  }
  into.push_back(p);
}

}  // namespace

#ifdef SONOS_TEST_HOOKS
void set_udp_route_for_test(UdpRoute route) { udp_route_for_test() = std::move(route); }
#ifndef ESP_PLATFORM
void set_udp_wait_for_test(UdpWait wait) { udp_wait_for_test() = std::move(wait); }
#endif
#endif

std::vector<DiscoveredPlayer> mdns_players(const std::list<MdnsInstance> &found) {
  std::vector<DiscoveredPlayer> out;
  for (const auto &inst : found) {
    DiscoveredPlayer p;
    p.uuid = uuid_from_instance(inst.name);
    p.ip = inst.ip;
    if (p.ip.empty()) {
      // No A record: what another sender said, else the address that answered.
      auto other = std::find_if(found.begin(), found.end(),
                                [&](const MdnsInstance &i) { return i.name == inst.name && !i.ip.empty(); });
      p.ip = other != found.end() ? other->ip : inst.from;
    }
    merge(out, p);
  }
  return out;
}

void parse_ssdp_reply(const std::string &s, const std::string &from, std::list<SsdpPlayer> &found) {
  if (s.find("ZonePlayer") == std::string::npos)
    return;
  DiscoveredPlayer p;
  p.ip = from;
  size_t pos = 0;
  while (pos < s.size()) {
    size_t eol = s.find("\r\n", pos);
    std::string line = s.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
    pos = eol == std::string::npos ? s.size() : eol + 2;
    size_t colon = line.find(':');
    if (colon == std::string::npos)
      continue;
    std::string key = line.substr(0, colon);
    for (auto &c : key)
      c = static_cast<char>(toupper(c));
    std::string val = line.substr(colon + 1);
    val.erase(0, val.find_first_not_of(' '));
    if (key == "X-RINCON-HOUSEHOLD") {
      p.household = val;
    } else if (key == "USN") {
      // uuid:RINCON_...::urn:...
      size_t a = val.find("uuid:");
      size_t b = val.find("::");
      if (a != std::string::npos)
        p.uuid = val.substr(a + 5, b == std::string::npos ? std::string::npos : b - a - 5);
    } else if (key == "LOCATION") {
      std::string host, path;
      uint16_t port;
      in_addr addr;
      if (parse_url(val, host, port, path) && inet_pton(AF_INET, host.c_str(), &addr) == 1)
        p.ip = host;
    }
  }
  if (p.uuid.size() > MAX_NAME || p.household.size() > MAX_NAME)
    return;
  for (auto &f : found) {
    if (f.player.ip != p.ip || f.from != from)
      continue;
    // The second reply of a player adds what the first did not say.
    for (auto field : {&DiscoveredPlayer::uuid, &DiscoveredPlayer::household}) {
      if ((f.player.*field).empty() && make_room(found, from, (p.*field).size(), false))
        f.player.*field = p.*field;
    }
    return;
  }
  if (make_room(found, from, text_size(SsdpPlayer{p, from}), true))
    found.push_back({p, from});
}

std::vector<DiscoveredPlayer> ssdp_players(const std::list<SsdpPlayer> &found) {
  std::vector<DiscoveredPlayer> out;
  for (const auto &f : found)
    merge(out, f.player);
  return out;
}

bool PlayerSearch::start(How how, int timeout_ms, std::string *error) {
  this->stop();
  this->fd_ = open_udp(error);
  if (this->fd_ < 0)
    return false;
  this->how_ = how;
  this->left_ms_ = timeout_ms;
  this->ask_at_left_ = timeout_ms - timeout_ms / (how == How::MDNS ? 3 : 2);
  this->ask_();
  return true;
}

void PlayerSearch::ask_() {
  if (this->how_ == How::SSDP) {
    send_to(this->fd_, "239.255.255.250", 1900,
            "M-SEARCH * HTTP/1.1\r\n"
            "HOST: 239.255.255.250:1900\r\n"
            "MAN: \"ssdp:discover\"\r\n"
            "MX: 1\r\n"
            "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n");
    return;
  }
  // A query from a port other than 5353 is a "legacy unicast" query: the
  // responders answer to our port directly (RFC 6762 section 6.7).
  std::string q;
  q.append("\0\0\0\0\0\1\0\0\0\0\0\0", 12);  // id 0, flags 0, 1 question
  put_name(q, "_sonos._tcp.local");
  q.append("\0\x0c\0\x01", 4);  // PTR, IN
  send_to(this->fd_, "224.0.0.251", 5353, q);
}

bool PlayerSearch::receive(int wait_ms) {
  if (this->fd_ < 0)
    return true;
  const int64_t begin = now_ms();
  int64_t wait = std::min<int64_t>(wait_ms, this->left_ms_);
  if (this->ask_at_left_ >= 0)
    wait = std::min(wait, this->left_ms_ - this->ask_at_left_);
  receive_until(this->fd_, begin + wait, [this](const uint8_t *pkt, size_t len, const std::string &from) {
    if (this->how_ == How::MDNS)
      parse_mdns(pkt, len, from, this->mdns_);
    else
      parse_ssdp_reply(std::string(reinterpret_cast<const char *>(pkt), len), from, this->ssdp_);
  });
  this->left_ms_ -= now_ms() - begin;
  if (this->ask_at_left_ >= 0 && this->left_ms_ <= this->ask_at_left_) {
    this->ask_();
    this->ask_at_left_ = -1;
  }
  return this->left_ms_ <= 0;
}

std::vector<DiscoveredPlayer> PlayerSearch::take() {
  auto out = this->how_ == How::MDNS ? mdns_players(this->mdns_) : ssdp_players(this->ssdp_);
  this->stop();
  return out;
}

void PlayerSearch::stop() {
  if (this->fd_ >= 0)
    ::close(this->fd_);
  this->fd_ = -1;
  this->mdns_.clear();
  this->ssdp_.clear();
}

namespace {

std::vector<DiscoveredPlayer> search(PlayerSearch::How how, int timeout_ms, std::string *error) {
  PlayerSearch s;
  if (!s.start(how, timeout_ms, error))
    return {};
  while (!s.receive(timeout_ms)) {
  }
  return s.take();
}

}  // namespace

std::vector<DiscoveredPlayer> mdns_discover(int timeout_ms, std::string *error) {
  return search(PlayerSearch::How::MDNS, timeout_ms, error);
}

std::vector<DiscoveredPlayer> ssdp_discover(int timeout_ms, std::string *error) {
  return search(PlayerSearch::How::SSDP, timeout_ms, error);
}

bool parse_ssdp_notify(const std::string &msg, SsdpNotify &out) {
  out = SsdpNotify{};
  if (msg.compare(0, 6, "NOTIFY") != 0)
    return false;
  std::string nts;
  size_t pos = msg.find("\r\n");
  while (pos != std::string::npos && pos + 2 < msg.size()) {
    size_t start = pos + 2;
    size_t end = msg.find("\r\n", start);
    std::string line = msg.substr(start, end == std::string::npos ? std::string::npos : end - start);
    pos = end;
    size_t colon = line.find(':');
    if (colon == std::string::npos)
      continue;
    std::string key = line.substr(0, colon);
    for (auto &c : key)
      c = static_cast<char>(toupper(c));
    std::string val = line.substr(colon + 1);
    val.erase(0, val.find_first_not_of(' '));
    if (key == "NTS") {
      nts = val;
    } else if (key == "USN") {
      size_t a = val.find("uuid:");
      size_t b = val.find("::");
      if (a != std::string::npos)
        out.uuid = val.substr(a + 5, b == std::string::npos ? std::string::npos : b - a - 5);
    } else if (key == "LOCATION") {
      std::string host, path;
      uint16_t port;
      if (parse_url(val, host, port, path))
        out.ip = host;
    } else if (key == "X-RINCON-HOUSEHOLD") {
      out.household = val;
    }
  }
  if (out.uuid.compare(0, 7, "RINCON_") != 0)
    return false;
  if (nts == "ssdp:byebye")
    out.alive = false;
  else if (nts != "ssdp:alive")
    return false;
  return true;
}

bool SsdpListener::start(std::string *error) {
  this->stop();
  std::string group = "239.255.255.250";
  uint16_t port = 1900;
  in_addr_t iface = htonl(INADDR_ANY);
#ifdef SONOS_TEST_HOOKS
  if (udp_route_for_test()) {
    udp_route_for_test()(group, port);
    iface = htonl(INADDR_LOOPBACK);
  }
#endif
  int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    set_error(error, "SSDP listener: socket failed");
    return false;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
  setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    set_error(error, "SSDP listener: bind to port 1900 failed");
    ::close(fd);
    return false;
  }
  ip_mreq mreq{};
  inet_pton(AF_INET, group.c_str(), &mreq.imr_multiaddr);
  mreq.imr_interface.s_addr = iface;
  if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
    set_error(error, "SSDP listener: multicast join failed");
    ::close(fd);
    return false;
  }
  this->fd_ = fd;
  return true;
}

void SsdpListener::stop() {
  if (this->fd_ >= 0)
    ::close(this->fd_);
  this->fd_ = -1;
}

bool SsdpListener::read_(std::string &msg) {
  if (this->fd_ < 0)
    return false;
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(this->fd_, &rfds);
  timeval tv{0, 0};
  if (select(this->fd_ + 1, &rfds, nullptr, nullptr, &tv) <= 0)
    return false;
  char buf[2048];
  ssize_t n = recv(this->fd_, buf, sizeof(buf), 0);
  if (n <= 0)
    return false;
  msg.assign(buf, static_cast<size_t>(n));
  return true;
}

std::vector<DiscoveredPlayer> discover(int timeout_ms, std::string *error) {
  std::vector<DiscoveredPlayer> out = mdns_discover(timeout_ms, error);
  if (out.empty())
    out = ssdp_discover(timeout_ms, error);
  return out;
}

bool parse_device_description(const std::string &xml, DeviceInfo &info) {
  XmlElement device;
  if (!xml_first(xml, "device", device))
    return false;
  // The first <device> holds the player's own fields; nested devices follow
  // in <deviceList>, so read the fields before it.
  std::string_view own = device.inner;
  size_t list = own.find("<deviceList");
  if (list != std::string_view::npos)
    own = own.substr(0, list);
  info.room = xml_text(own, "roomName");
  info.model = xml_text(own, "modelName");
  info.model_number = xml_text(own, "modelNumber");
  info.software_version = xml_text(own, "softwareVersion");
  info.display_version = xml_text(own, "displayVersion");
  std::string gen = xml_text(own, "swGen");
  info.sw_gen = gen.empty() ? 0 : atoi(gen.c_str());
  std::string udn = xml_text(own, "UDN");
  info.uuid = udn.compare(0, 5, "uuid:") == 0 ? udn.substr(5) : udn;
  return !info.uuid.empty();
}

bool read_device_info(const std::string &ip, DeviceInfo &info, std::string *error) {
  HttpResponse resp;
  if (!http_request(ip, 1400, "GET", "/xml/device_description.xml", {}, "", resp, 4000, error))
    return false;
  if (resp.status != 200) {
    set_error(error, "HTTP " + std::to_string(resp.status));
    return false;
  }
  info.ip = ip;
  if (!parse_device_description(resp.body, info)) {
    set_error(error, "bad device description");
    return false;
  }
  return true;
}

bool read_speaker_uuid(const std::string &ip, std::string &uuid, std::string *error) {
  static const size_t START = 3000;  // the ID of a real speaker is in the first 1000 bytes
  HttpResponse resp;
  size_t left = START;
  auto start = [&left](std::string &piece) {
    piece.resize(std::min(piece.size(), left));
    left -= piece.size();
  };
  if (!http_request(ip, 1400, "GET", "/xml/device_description.xml", {}, "", resp, 4000, error, start))
    return false;
  const std::string udn = resp.status == 200 ? xml_text(resp.body, "UDN") : "";
  if (udn.compare(0, 5, "uuid:") != 0) {
    set_error(error, "no speaker ID from " + ip);
    return false;
  }
  uuid = udn.substr(5);
  return true;
}

}  // namespace sonos_core
