// Tests of the mDNS and SSDP packet parsers. No packet reaches the network.
#include <algorithm>
#include <list>
#include <string>
#include <vector>

#include "check.h"
#include "discovery.h"

using namespace sonos_core;

static const std::string SERVICE = "_sonos._tcp.local";

static std::string be16(size_t v) { return {static_cast<char>(v >> 8), static_cast<char>(v & 0xFF)}; }

// A name as mDNS sends it: a length byte before each label, then 0.
static std::string wire_name(const std::string &dotted) {
  std::string out;
  for (size_t p = 0; p < dotted.size();) {
    size_t dot = std::min(dotted.find('.', p), dotted.size());
    out += static_cast<char>(dot - p);
    out += dotted.substr(p, dot - p);
    p = dot + 1;
  }
  return out + '\0';
}

static std::string record(const std::string &name, int type, const std::string &data) {
  return wire_name(name) + be16(type) + be16(1) + be16(0) + be16(120) + be16(data.size()) + data;
}
static std::string ptr(const std::string &target) { return record(SERVICE, 12, wire_name(target)); }
static std::string srv(const std::string &name, const std::string &host) {
  return record(name, 33, std::string(6, '\0') + wire_name(host));
}
static std::string addr(const std::string &host, int last) {
  return record(host, 1, std::string("\x0a\0\0", 3) + static_cast<char>(last));
}

static void parse(std::list<MdnsInstance> &found, int count, const std::string &records, const std::string &from = "10.0.0.9") {
  // A copy of the exact size, so that ASan sees a read past the end.
  const std::string s = be16(0) + be16(0x8400) + be16(0) + be16(count) + be16(0) + be16(0) + records;
  std::vector<uint8_t> pkt(s.begin(), s.end());
  parse_mdns(pkt.data(), pkt.size(), from, found);
}

static std::string ip_of(int i) { return "10.1." + std::to_string(i / 250) + "." + std::to_string(i % 250); }

// A name of `size` characters, in labels of 49 at most.
static std::string long_name(size_t size) {
  std::string s(size, 'a');
  for (size_t i = 49; i + 1 < size; i += 50)
    s[i] = '.';
  return s;
}

template<typename T> static size_t sent_by(const std::list<T> &found, const std::string &from) {
  return std::count_if(found.begin(), found.end(), [&](const T &f) { return f.from == from; });
}
static size_t text_size(const std::list<MdnsInstance> &found) {
  size_t n = 0;
  for (const auto &i : found)
    n += i.name.size() + i.from.size() + i.host.size() + i.ip.size();
  return n;
}
static size_t text_size(const std::list<SsdpPlayer> &found) {
  size_t n = 0;
  for (const auto &f : found)
    n += f.player.ip.size() + f.player.uuid.size() + f.player.household.size() + f.from.size();
  return n;
}

static const std::string KITCHEN = "RINCON_347E5CAAAAAA01400@Kitchen." + SERVICE;

static void test_answer() {
  std::list<MdnsInstance> f;
  // The order of the records does not matter.
  parse(f, 3, addr("sonos-1.local", 7) + srv(KITCHEN, "sonos-1.local") + ptr(KITCHEN));
  CHECK(f.size() == 1 && f.front().name == KITCHEN && f.front().from == "10.0.0.9");
  CHECK(f.front().host == "sonos-1.local" && f.front().ip == "10.0.0.7");
  // A second answer adds no player, and its new address wins.
  parse(f, 3, ptr(KITCHEN) + srv(KITCHEN, "sonos-1.local") + addr("sonos-1.local", 8));
  CHECK(f.size() == 1 && f.front().ip == "10.0.0.8");
  // A new host: the address of the old one does not count any more.
  parse(f, 1, srv(KITCHEN, "sonos-2.local"));
  CHECK(f.front().host == "sonos-2.local" && f.front().ip.empty());
  // Records in packets of their own.
  parse(f, 1, addr("sonos-2.local", 6));
  CHECK(f.front().ip == "10.0.0.6");
}

static void test_unrelated_records() {
  std::list<MdnsInstance> f;
  parse(f, 3, record("_ipp._tcp.local", 12, wire_name("printer")) + srv("printer", "p.local") + addr("p.local", 3));
  CHECK(f.empty());
  // Another sender cannot change a player.
  parse(f, 3, ptr(KITCHEN) + srv(KITCHEN, "sonos-1.local") + addr("sonos-1.local", 7));
  parse(f, 2, srv(KITCHEN, "bad.local") + addr("sonos-1.local", 66), "10.0.0.66");
  CHECK(f.size() == 1 && f.front().host == "sonos-1.local" && f.front().ip == "10.0.0.7");
}

static void test_name_length() {
  std::list<MdnsInstance> f;
  parse(f, 1, ptr(long_name(253)));
  CHECK(f.size() == 1 && f.front().name.size() == 253);
  parse(f, 1, ptr(long_name(254)));
  CHECK(f.size() == 1);
}

// The answer of one of 64 players, with the longest room name.
static void add_player(std::list<MdnsInstance> &f, int i, const std::string &from) {
  const std::string id = std::to_string(100 + i);
  const std::string inst = "RINCON_347E5CAAA" + id + "01400@" + std::string(32, 'r') + "." + SERVICE;
  const std::string host = "Sonos-347E5CAAA" + id + ".local";
  parse(f, 3, ptr(inst) + srv(inst, host) + addr(host, i), from);
}
static size_t complete(const std::list<MdnsInstance> &f) {
  return std::count_if(f.begin(), f.end(), [](const MdnsInstance &i) { return i.ip.size() > 0; });
}

static void test_64_players_fit() {
  std::list<MdnsInstance> own, router;
  for (int i = 0; i < 64; i++) {
    add_player(own, i, "192.168.100." + std::to_string(100 + i));
    add_player(router, i, "192.168.100.100");
  }
  CHECK(complete(own) == 64 && complete(router) == 64);
}

static void test_mdns_sender_limit() {
  // Short names reach the limit on players, long ones the limit on bytes.
  for (bool big : {false, true}) {
    std::list<MdnsInstance> f;
    for (int i = 0; i < 1000; i++) {
      const std::string name = std::to_string(1000 + i) + (big ? "." + long_name(240) : "");
      parse(f, 2, ptr(name) + srv(name, big ? long_name(253) : "h"), "10.0.0.66");
    }
    CHECK(big ? text_size(f) > DiscoveryLimits::SENDER_BYTES / 2 && text_size(f) <= DiscoveryLimits::SENDER_BYTES
              : f.size() == DiscoveryLimits::SENDER_PLAYERS);
    const size_t bad = f.size();
    // The players of the others still fit.
    for (int i = 0; i < 32; i++)
      add_player(f, i, "10.0.1." + std::to_string(i));
    CHECK(f.size() == bad + 32 && complete(f) == 32);
  }
}

static void test_mdns_total_limit() {
  for (bool big : {false, true}) {
    std::list<MdnsInstance> f;
    for (int i = 0; i < 1000; i++)
      parse(f, 1, ptr("p." + (big ? long_name(240) : "x")), ip_of(i));
    CHECK(big ? text_size(f) > DiscoveryLimits::BYTES / 2 && text_size(f) <= DiscoveryLimits::BYTES
              : f.size() == DiscoveryLimits::PLAYERS);
  }
}

// A host that changes gives its bytes back, and a longer one counts.
static void test_mdns_host_changes() {
  std::list<MdnsInstance> f;
  parse(f, 1, ptr("p"));
  for (int i = 0; i < 500; i++) {
    parse(f, 1, srv("p", "h"));
    parse(f, 1, srv("p", long_name(253)));
  }
  CHECK(f.size() == 1 && f.front().host.size() == 253);
  for (int i = 0; i < 63; i++)
    parse(f, 1, ptr("q" + std::to_string(i)));
  CHECK(f.size() == 64);
  for (int i = 0; i < 63; i++)
    parse(f, 1, srv("q" + std::to_string(i), long_name(253)));
  CHECK(text_size(f) <= DiscoveryLimits::SENDER_BYTES);
  // At the limit, a host still changes to one of the same length.
  const std::string other = "b" + long_name(253).substr(1);
  parse(f, 1, srv("p", other));
  CHECK(f.front().host == other);
}

// A sender that names a player without its address does not move that player.
static void test_mdns_other_sender() {
  std::list<MdnsInstance> f;
  parse(f, 1, ptr(KITCHEN), "10.0.0.1");
  auto p = mdns_players(f);
  CHECK(p.size() == 1 && p[0].ip == "10.0.0.1");  // no address at all: the sender
  parse(f, 3, ptr(KITCHEN) + srv(KITCHEN, "sonos-1.local") + addr("sonos-1.local", 7), "10.0.0.7");
  p = mdns_players(f);
  CHECK(p.size() == 1 && p[0].ip == "10.0.0.7" && p[0].uuid == "RINCON_347E5CAAAAAA01400");
}

// Two senders fill the list, and the players of the others still get in.
static void test_mdns_two_senders() {
  for (bool big : {false, true}) {
    std::list<MdnsInstance> f;
    for (const char *from : {"10.0.0.66", "10.0.0.67"})
      for (int i = 0; i < 1000; i++)
        parse(f, 1, ptr(std::to_string(1000 + i) + (big ? "." + long_name(240) : "")), from);
    for (int i = 0; i < 32; i++)
      add_player(f, i, "10.0.1." + std::to_string(i));
    CHECK(complete(f) == 32);
    CHECK(f.size() <= DiscoveryLimits::PLAYERS && text_size(f) <= DiscoveryLimits::BYTES);
    // Both gave up about the same.
    const int a = sent_by(f, "10.0.0.66"), b = sent_by(f, "10.0.0.67");
    CHECK(a > 0 && b > 0 && std::abs(a - b) <= 1);
    CHECK(f.front().name.compare(0, 4, "1000") == 0);  // the first ones stay
  }
}

// Who already has the most, or as much, takes nothing from the others.
static void test_mdns_full() {
  std::list<MdnsInstance> f;
  for (int i = 0; i < 128; i++)
    parse(f, 1, ptr("p" + std::to_string(i)), "10.0.0." + std::to_string(i % 3));
  CHECK(f.size() == 128);
  parse(f, 1, ptr("more"), "10.0.0.0");
  CHECK(f.size() == 128 && f.back().name == "p127" && sent_by(f, "10.0.0.0") == 43);
  CHECK(std::none_of(f.begin(), f.end(), [](const MdnsInstance &i) { return i.name == "more"; }));

  // One player for each sender: a later one with a short name takes no place.
  f.clear();
  for (int i = 0; i < 200; i++)
    parse(f, 1, ptr(long_name(253)), ip_of(i));
  const size_t first = f.size();
  for (int i = 0; i < 20; i++)
    parse(f, 1, ptr("short"), "10.2.0." + std::to_string(i));
  CHECK(first < 128 && std::count_if(f.begin(), f.end(), [](const MdnsInstance &i) { return i.name.size() == 253; }) ==
                           static_cast<long>(first));
}

static std::string ssdp_reply(const std::string &host, const std::string &uuid, const std::string &household) {
  return "HTTP/1.1 200 OK\r\nLOCATION: http://" + host + ":1400/xml/device_description.xml\r\n" +
         "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\nUSN: uuid:" + uuid +
         "::urn:schemas-upnp-org:device:ZonePlayer:1\r\n" +
         (household.empty() ? "" : "X-RINCON-HOUSEHOLD: " + household + "\r\n") + "\r\n";
}

static void test_ssdp_reply() {
  const std::string uuid = "RINCON_347E5CAAAAAA01400";
  std::list<SsdpPlayer> f;
  parse_ssdp_reply(ssdp_reply("10.0.0.7", uuid, ""), "10.0.0.9", f);
  CHECK(f.size() == 1 && f.front().player.ip == "10.0.0.7" && f.front().player.uuid == uuid && f.front().player.household.empty());
  // A second reply from the player adds what the first did not say.
  parse_ssdp_reply(ssdp_reply("10.0.0.7", "other", "Sonos_H1"), "10.0.0.9", f);
  CHECK(f.size() == 1 && f.front().player.uuid == uuid && f.front().player.household == "Sonos_H1");
  parse_ssdp_reply("HTTP/1.1 200 OK\r\nST: ZonePlayer", "10.0.0.9", f);  // cut off: no LOCATION
  CHECK(f.size() == 2 && f.back().player.ip == "10.0.0.9" && f.back().player.uuid.empty());
  parse_ssdp_reply("HTTP/1.1 200 OK\r\nLOCATION: http://10.0.0.5/\r\nST: upnp:rootdevice\r\n\r\n", "10.0.0.5", f);
  CHECK(f.size() == 2);
  // The core connects to IPv4 addresses only.
  for (const char *host : {"nohost", "10.0.0", "10.0.0.256"}) {
    std::list<SsdpPlayer> bad;
    parse_ssdp_reply(ssdp_reply(host, uuid, "Sonos_H1"), "10.0.0.9", bad);
    CHECK(bad.size() == 1 && bad.front().player.ip == "10.0.0.9");
  }
}

static void test_ssdp_limits() {
  const std::string ok(253, 'x'), longer(254, 'x');
  std::list<SsdpPlayer> f;
  parse_ssdp_reply(ssdp_reply("10.0.0.1", ok, ok), "10.0.0.9", f);
  CHECK(f.size() == 1);
  parse_ssdp_reply(ssdp_reply("10.0.0.2", longer, "h"), "10.0.0.9", f);
  parse_ssdp_reply(ssdp_reply("10.0.0.2", "u", longer), "10.0.0.9", f);
  CHECK(f.size() == 1);

  for (bool big : {false, true}) {
    // One sender, then all of them.
    std::list<SsdpPlayer> one, all;
    for (int i = 0; i < 1000; i++) {
      parse_ssdp_reply(ssdp_reply(ip_of(i), big ? ok : "u", big ? ok : ""), "10.0.0.66", one);
      parse_ssdp_reply(ssdp_reply(ip_of(i), big ? ok : "u", big ? ok : ""), ip_of(i), all);
    }
    CHECK(big ? text_size(one) > DiscoveryLimits::SENDER_BYTES / 2 && text_size(one) <= DiscoveryLimits::SENDER_BYTES
              : one.size() == DiscoveryLimits::SENDER_PLAYERS);
    CHECK(big ? text_size(all) > DiscoveryLimits::BYTES / 2 && text_size(all) <= DiscoveryLimits::BYTES
              : all.size() == DiscoveryLimits::PLAYERS);
    for (int i = 0; i < 32; i++)
      parse_ssdp_reply(ssdp_reply(ip_of(i), "RINCON_347E5CAAAAAA01400", "Sonos_H1"), ip_of(i), one);
    CHECK(sent_by(one, "10.0.0.66") + 32 == one.size());
  }

  // What a known player adds counts, and only that.
  std::list<SsdpPlayer> grow;
  for (int i = 0; i < 64; i++)
    parse_ssdp_reply(ssdp_reply(ip_of(i), "", ""), "10.0.0.9", grow);
  parse_ssdp_reply(ssdp_reply(ip_of(63), "", "Sonos_H1"), "10.0.0.9", grow);
  CHECK(grow.size() == 64 && grow.back().player.household == "Sonos_H1");
  for (int i = 0; i < 63; i++)
    parse_ssdp_reply(ssdp_reply(ip_of(i), "", ok), "10.0.0.9", grow);
  CHECK(text_size(grow) <= DiscoveryLimits::SENDER_BYTES);
  // Almost full: 8 bytes fit where a whole new player does not.
  int added = 0;
  for (auto &g : grow) {
    if (!g.player.household.empty())
      continue;
    parse_ssdp_reply(ssdp_reply(g.player.ip, "", "Sonos_H1"), "10.0.0.9", grow);
    added += g.player.household == "Sonos_H1";
  }
  CHECK(added > 0);
}

int main(int argc, char **argv) {
  const Test tests[] = {
      {"mdns_answer", test_answer},
      {"mdns_name_length", test_name_length},
      {"mdns_64_players_fit", test_64_players_fit},
      {"mdns_unrelated_records", test_unrelated_records},
      {"mdns_sender_limit", test_mdns_sender_limit},
      {"mdns_total_limit", test_mdns_total_limit},
      {"mdns_host_changes", test_mdns_host_changes},
      {"mdns_other_sender", test_mdns_other_sender},
      {"mdns_two_senders", test_mdns_two_senders},
      {"mdns_full", test_mdns_full},
      {"ssdp_reply", test_ssdp_reply},
      {"ssdp_limits", test_ssdp_limits},
  };
  return run_tests(tests, argc > 1 ? argv[1] : nullptr);
}
