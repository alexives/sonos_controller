// Tests of the mDNS and SSDP packet parsers, the two searches, the SSDP
// listener and the device description. Every packet stays on this computer:
// main() sends the searches to local ports.
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <list>
#include <netinet/in.h>
#include <string>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.h"
#include "clock.h"
#include "discovery.h"
#include "fake_sonos.h"
#include "http.h"
#include "memory.h"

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

// The start of an answer: the number of questions, answers, authority records
// and additional records.
static std::string header(int qd, int an, int ns, int ar) {
  return be16(0) + be16(0x8400) + be16(qd) + be16(an) + be16(ns) + be16(ar);
}

static void parse_packet(std::list<MdnsInstance> &found, const std::string &s, const std::string &from = "10.0.0.9") {
  // A copy of the exact size, so that ASan sees a read past the end.
  std::vector<uint8_t> pkt(s.begin(), s.end());
  parse_mdns(pkt.data(), pkt.size(), from, found);
}
static std::list<MdnsInstance> parsed(const std::string &packet) {
  std::list<MdnsInstance> f;
  parse_packet(f, packet);
  return f;
}
static void parse(std::list<MdnsInstance> &found, int count, const std::string &records, const std::string &from = "10.0.0.9") {
  parse_packet(found, header(0, count, 0, 0) + records, from);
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

// ---- Broken packets ----

// What a list with one player at most knows: the number of its fields, in the
// order of the records in FULL. -1: more than one player, or a wrong value.
static int known(const std::list<MdnsInstance> &f) {
  if (f.empty())
    return 0;
  const MdnsInstance &i = f.front();
  if (f.size() > 1 || i.name != KITCHEN)
    return -1;
  if (i.host.empty())
    return i.ip.empty() ? 1 : -1;
  if (i.host != "sonos-1.local")
    return -1;
  return i.ip.empty() ? 2 : i.ip == "10.0.0.7" ? 3 : -1;
}
static const std::string PTR = ptr(KITCHEN), SRV = srv(KITCHEN, "sonos-1.local"), ADDR = addr("sonos-1.local", 7);
static const std::string FULL = PTR + SRV + ADDR;

// The records before the cut count, and nothing of the one that is cut.
static void test_mdns_cut_off() {
  const std::string pkt = header(0, 3, 0, 0) + FULL;
  const size_t end1 = 12 + PTR.size(), end2 = end1 + SRV.size();
  for (size_t n = 0; n <= pkt.size(); n++)
    CHECK(known(parsed(pkt.substr(0, n))) == (n < end1 ? 0 : n < end2 ? 1 : n < pkt.size() ? 2 : 3));
}

static void test_mdns_counts() {
  CHECK(known(parsed(header(0, 0, 0, 0) + FULL)) == 0);
  CHECK(known(parsed(header(0, 1, 0, 0) + FULL)) == 1);
  CHECK(known(parsed(header(0, 2, 0, 0) + FULL)) == 2);
  // More than there are: the ones that are there count.
  CHECK(known(parsed(header(0, 65535, 65535, 65535) + FULL)) == 3);
  // Authority and additional records count too.
  CHECK(known(parsed(header(0, 1, 1, 1) + FULL)) == 3);
  CHECK(known(parsed(header(0, 1, 0, 1) + FULL)) == 2);
  // A repeated question comes before the records.
  const std::string question = wire_name(SERVICE) + be16(12) + be16(1);
  CHECK(known(parsed(header(1, 3, 0, 0) + question + FULL)) == 3);
  CHECK(known(parsed(header(2, 3, 0, 0) + question + question + FULL)) == 3);
  // A question that is not there, or that nobody counted.
  CHECK(known(parsed(header(1, 3, 0, 0) + FULL)) == 0);
  CHECK(known(parsed(header(65535, 3, 0, 0) + FULL)) == 0);
  CHECK(known(parsed(header(0, 3, 0, 0) + question + FULL)) == 0);
  // No records at all.
  CHECK(parsed("").empty() && parsed(header(0, 1, 0, 0)).empty() && parsed(header(1, 0, 0, 0)).empty());
}

static void test_mdns_lengths() {
  // Data that is one byte longer than the packet.
  std::string last = ADDR;
  last[last.size() - 5]++;
  CHECK(known(parsed(header(0, 3, 0, 0) + PTR + SRV + last)) == 2);
  // An address has 4 bytes, and a host comes after 6 others.
  CHECK(known(parsed(header(0, 3, 0, 0) + PTR + SRV + record("sonos-1.local", 1, std::string("\x0a\0\0", 3)))) == 2);
  CHECK(known(parsed(header(0, 3, 0, 0) + PTR + SRV + record("sonos-1.local", 1, std::string(16, '\x0a')))) == 2);
  CHECK(known(parsed(header(0, 3, 0, 0) + PTR + record(KITCHEN, 33, std::string(6, '\0')) + ADDR)) == 1);
  CHECK(known(parsed(header(0, 1, 0, 0) + record(SERVICE, 12, ""))) == 0);
  // A label that goes on after the end, by one byte and by many.
  for (int more : {1, 57}) {
    std::string label = record(SERVICE, 12, std::string(1, static_cast<char>(3 + more)) + "abc");
    CHECK(parsed(header(0, 1, 0, 0) + label).empty());
  }
  CHECK(parsed(header(0, 1, 0, 0) + record(SERVICE, 12, std::string("\3abc", 4))).empty());  // no end
}

static std::string pointer(size_t to) { return be16(0xC000 | to); }

// Names that go on at another place in the packet, as every player sends them.
static void test_mdns_pointers() {
  const std::string head = header(0, 3, 0, 0), id = "RINCON_347E5CAAAAAA01400@Kitchen";
  const std::string rest = be16(1) + be16(0) + be16(120);  // class and TTL
  const std::string label = static_cast<char>(id.size()) + id;
  const size_t name = 12 + wire_name(SERVICE).size() + 10;
  std::string pkt = head + wire_name(SERVICE) + be16(12) + rest + be16(label.size() + 2) + label + pointer(12);
  const size_t host = pkt.size() + 2 + 10 + 6;
  pkt += pointer(name) + be16(33) + rest + be16(6 + 15) + std::string(6, '\0') + wire_name("sonos-1.local");
  pkt += pointer(host) + be16(1) + rest + be16(4) + std::string("\x0a\0\0\x07", 4);
  CHECK(known(parsed(pkt)) == 3);
  for (size_t n = 0; n < pkt.size(); n++)
    CHECK(known(parsed(pkt.substr(0, n))) == (n < name + label.size() + 2 ? 0 : n < host + 15 ? 1 : 2));

  // A pointer to itself, two that point to each other, a label that comes
  // again and again, one past the end, and one that is cut in two.
  const size_t data = name;
  auto target = [&](const std::string &bytes) {
    return parsed(header(0, 1, 0, 0) + record(SERVICE, 12, bytes));
  };
  CHECK(target(pointer(data)).empty());
  CHECK(target(pointer(data + 2) + pointer(data)).empty());
  CHECK(target("\1a" + pointer(data)).empty());
  CHECK(target(pointer(data + 2)).empty());
  CHECK(target(pointer(0x3FFF)).empty());
  CHECK(target("\xC0").empty());
  // The same as the name of a record: the records after it do not count.
  CHECK(known(parsed(header(0, 4, 0, 0) + pointer(12) + be16(12) + rest + be16(0) + FULL)) == 0);
  CHECK(known(parsed(header(0, 4, 0, 0) + PTR + pointer(12 + PTR.size()) + be16(12) + rest + be16(0) + SRV + ADDR)) == 1);

  // 16 pointers in a row are the limit.
  for (int count : {16, 17}) {
    std::string chain;
    for (int i = 1; i < count; i++)
      chain += pointer(data + 2 * i);
    const auto f = target(chain + pointer(data + 2 * count) + wire_name("end"));
    CHECK(count == 16 ? f.size() == 1 && f.front().name == "end" : f.empty());
  }
}

// Each byte with each value: never more than the packet can hold.
static void test_mdns_any_byte() {
  const std::string pkt = header(0, 3, 0, 0) + FULL;
  int players = 0;
  bool ok = true;
  for (size_t at = 0; at < pkt.size(); at++) {
    for (int v = 0; v < 256; v++) {
      std::string bad = pkt;
      bad[at] = static_cast<char>(v);
      const auto f = parsed(bad);
      players += f.size();
      ok = ok && f.size() <= 1;
      for (const auto &i : f)
        ok = ok && i.name.size() <= 253 && i.host.size() <= 253 && i.ip.size() <= 15 && i.from == "10.0.0.9";
    }
  }
  CHECK(ok);
  // Most bytes are in a name or in a field that does not count.
  CHECK(players > static_cast<int>(pkt.size()) * 128);
}

static std::string text(const std::vector<DiscoveredPlayer> &players) {
  std::string s;
  for (const auto &p : players)
    s += p.ip + " " + p.uuid + " " + p.household + ";";
  return s;
}

// One player for each address, with what each answer said about it.
static void test_merge() {
  CHECK(mdns_players({}).empty() && ssdp_players({}).empty());
  const std::string other = "RINCON_347E5CBBBBBB01400@Den." + SERVICE;
  CHECK(text(mdns_players({{"Kitchen." + SERVICE, "10.0.0.7", "", ""},
                           {KITCHEN, "10.0.0.9", "h", "10.0.0.7"},
                           {other, "10.0.0.9", "h", "10.0.0.7"},
                           {other, "10.0.0.8", "", ""},
                           {"RINCON_1." + SERVICE, "10.0.0.6", "", ""},
                           {"Den@RINCON_1." + SERVICE, "10.0.0.5", "", ""}})) ==
        "10.0.0.7 RINCON_347E5CAAAAAA01400 ;10.0.0.6  ;10.0.0.5  ;");
  CHECK(text(ssdp_players({{{"10.0.0.7", "", ""}, "10.0.0.1"},
                           {{"10.0.0.8", "B", "H2"}, "10.0.0.1"},
                           {{"10.0.0.7", "A", ""}, "10.0.0.2"},
                           {{"10.0.0.7", "C", "H1"}, "10.0.0.3"},
                           {{"10.0.0.7", "D", "H3"}, "10.0.0.4"}})) == "10.0.0.7 A H1;10.0.0.8 B H2;");
}

static void test_ssdp_cut_off() {
  const std::string uuid = "RINCON_347E5CAAAAAA01400", hh = "Sonos_H1";
  const std::string msg = ssdp_reply("10.0.0.7", uuid, hh);
  const size_t type = msg.find("ZonePlayer") + 10, id = msg.find("RINCON_");
  const size_t household = msg.rfind(hh);
  // What is there of a value that starts at `at`, if the packet has `n` bytes.
  // Half of the line end stays in the value.
  auto part = [&](size_t at, size_t size, size_t n) {
    return n <= at ? std::string() : msg.substr(at, n - at == size + 1 ? size + 1 : std::min(n - at, size));
  };
  for (size_t n = 0; n <= msg.size(); n++) {
    std::list<SsdpPlayer> f;
    parse_ssdp_reply(msg.substr(0, n), "10.0.0.9", f);
    CHECK(f.size() == (n < type ? 0 : 1));
    if (f.empty())
      continue;
    const DiscoveredPlayer &p = f.front().player;
    CHECK(p.ip == "10.0.0.7");
    CHECK(p.household == part(household, hh.size(), n));
    // The ID ends at "::", so the first ":" alone stays in it.
    CHECK(p.uuid == part(id, uuid.size(), n));
  }
  // The address counts only when it is complete.
  const std::string where = "ZonePlayer\r\nLOCATION: http://10.0.0.7";
  for (size_t n = 10; n <= where.size(); n++) {
    std::list<SsdpPlayer> f;
    parse_ssdp_reply(where.substr(0, n), "10.0.0.9", f);
    CHECK(f.size() == 1 && f.front().player.ip == (n < where.size() ? "10.0.0.9" : "10.0.0.7"));
  }
  // Lines with no value, no colon, or the parts of the ID in the wrong order.
  std::list<SsdpPlayer> f;
  parse_ssdp_reply("ZonePlayer\r\n:\r\nUSN:\r\nLOCATION:\r\nx-rincon-household:   \r\n\r\n", "10.0.0.9", f);
  CHECK(f.size() == 1 && f.front().player.ip == "10.0.0.9" && f.front().player.uuid.empty() && f.front().player.household.empty());
  f.clear();
  parse_ssdp_reply("ZonePlayer\r\nusn: ::uuid:A\r\nhousehold\r\nx-rincon-household:   H 1\r\n", "10.0.0.9", f);
  CHECK(f.size() == 1 && f.front().player.uuid == "A" && f.front().player.household == "H 1");
}

// ---- The searches ----

// A UDP socket that no other can share its port with. Port 0: a free one.
static int udp_socket(uint16_t port, uint32_t address) {
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(address);
  if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0)
    return fd;
  ::close(fd);
  return -1;
}
static uint16_t port_of(int fd) {
  sockaddr_in a{};
  socklen_t len = sizeof(a);
  getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
  return ntohs(a.sin_port);
}

// The number that the next socket gets. It stays the same if nothing leaks.
static int next_fd() {
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  ::close(fd);
  return fd;
}

// Answers the searches on two local ports. All answers come from 127.0.0.1.
// The time moves only when a search waits and no answer is on its way.
struct Responder {
  using Answers = std::vector<std::vector<std::string>>;  // for the first request, the second, ...
  struct Service {
    std::string group;
    uint16_t port = 0;
    Answers answers = {};
    int fd = -1;
    std::vector<std::string> requests = {};
    std::vector<int64_t> sent = {};  // when
  };
  Service mdns{"224.0.0.251", 5353}, ssdp{"239.255.255.250", 1900};
  int unknown = 0;  // requests to any other address

  Responder(Answers mdns_answers, Answers ssdp_answers) {
    this->mdns.answers = std::move(mdns_answers);
    this->ssdp.answers = std::move(ssdp_answers);
    for (Service *s : {&this->mdns, &this->ssdp})
      s->fd = udp_socket(0, INADDR_LOOPBACK);
    set_udp_route_for_test([this](std::string &host, uint16_t &port) {
      Service *to = nullptr;
      for (Service *s : {&this->mdns, &this->ssdp})
        if (host == s->group && port == s->port)
          to = s;
      host = "127.0.0.1";
      if (to == nullptr) {
        this->unknown++;
        port = 9;
        return;
      }
      port = port_of(to->fd);
      to->sent.push_back(now_ms());
    });
    clock_for_test = [] { return now_; };
    set_udp_wait_for_test([this](int fd, int64_t ms) { return this->wait_(fd, ms); });
  }
  void stop() {
    if (this->stopped_)
      return;
    this->stopped_ = true;
    this->answer_();  // reads the requests that are left
    set_udp_wait_for_test(nullptr);
    clock_for_test = nullptr;
    no_network();
    ::close(this->mdns.fd);
    ::close(this->ssdp.fd);
  }
  ~Responder() { this->stop(); }

  // The time in which the program does something else.
  static void pass(int64_t ms) { now_ += ms; }

  // Between the tests, no search gets anywhere.
  static void no_network() {
    set_udp_route_for_test([](std::string &host, uint16_t &port) {
      host = "127.0.0.1";
      port = 9;
    });
  }

 private:
  // Reads the requests that were sent, and answers.
  void answer_() {
    for (Service *s : {&this->mdns, &this->ssdp}) {
      while (s->requests.size() < s->sent.size()) {
        char buf[2048];
        sockaddr_in from{};
        socklen_t len = sizeof(from);
        if (!ready_(s->fd))
          return;
        const ssize_t n = recvfrom(s->fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&from), &len);
        s->requests.emplace_back(buf, static_cast<size_t>(std::max<ssize_t>(0, n)));
        if (s->requests.size() > s->answers.size())
          continue;
        for (const auto &a : s->answers[s->requests.size() - 1])
          this->on_their_way_ += sendto(s->fd, a.data(), a.size(), 0, reinterpret_cast<sockaddr *>(&from), len) >= 0;
      }
    }
  }
  // The answers come at once, in the time of the test. With none, the wait
  // takes its whole time.
  bool wait_(int fd, int64_t ms) {
    this->answer_();
    if (this->on_their_way_ == 0) {
      now_ += ms;
      return false;
    }
    this->on_their_way_--;
    return ready_(fd);
  }
  // Something was sent to `fd`, so it comes. The limit is only for a fault in the test.
  static bool ready_(int fd) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    timeval tv{60, 0};
    const bool ok = select(fd + 1, &set, nullptr, nullptr, &tv) == 1;
    CHECK(ok);
    return ok;
  }
  static inline int64_t now_ = 1000;
  int on_their_way_ = 0;
  bool stopped_ = false;
};

static constexpr int SEARCH_MS = 1200;

static std::string mdns_answer(const std::string &id, const std::string &room, int last) {
  const std::string inst = id + "@" + room + "." + SERVICE, host = room + ".local";
  return header(0, 1, 0, 2) + ptr(inst) + srv(inst, host) + addr(host, last);
}

static void test_mdns_search() {
  const std::string printer = header(0, 1, 0, 0) + record("_ipp._tcp.local", 12, wire_name("printer._ipp._tcp.local"));
  const std::string den = mdns_answer("RINCON_B", "Den", 8);
  // A packet with no bytes, and one that is longer than the buffer, stop nothing.
  Responder net({{printer, "", den + std::string(3000, 'x'), den},
                 {den, mdns_answer("RINCON_A", "Kitchen", 7)}}, {});
  std::string err;
  const int64_t t0 = now_ms();
  const auto players = mdns_discover(SEARCH_MS, &err);
  const int64_t took = now_ms() - t0;
  net.stop();
  CHECK(text(players) == "10.0.0.8 RINCON_B ;10.0.0.7 RINCON_A ;");
  CHECK(err.empty());
  CHECK(took == SEARCH_MS);  // a slow player still counts
  // One question for the PTR records of the service, sent two times.
  const std::string query = be16(0) + be16(0) + be16(1) + be16(0) + be16(0) + be16(0) + wire_name(SERVICE) + be16(12) + be16(1);
  CHECK(net.mdns.requests == std::vector<std::string>(2, query));
  CHECK(net.mdns.sent.size() == 2 && net.mdns.sent[1] - net.mdns.sent[0] == SEARCH_MS / 3);
  CHECK(net.ssdp.requests.empty() && net.unknown == 0);
}

static void test_ssdp_search() {
  const std::string router =
      "HTTP/1.1 200 OK\r\nLOCATION: http://10.0.0.1:80/\r\nST: upnp:rootdevice\r\nUSN: uuid:R::upnp:rootdevice\r\n\r\n";
  // The Kitchen answers twice, and only the second time with its household.
  Responder net({}, {{router, "", ssdp_reply("10.0.0.7", "RINCON_A", "")},
                     {ssdp_reply("10.0.0.7", "RINCON_A", "Sonos_H1"), ssdp_reply("10.0.0.8", "RINCON_B", "Sonos_H1")}});
  std::string err;
  const int64_t t0 = now_ms();
  const auto players = ssdp_discover(SEARCH_MS, &err);
  const int64_t took = now_ms() - t0;
  net.stop();
  CHECK(text(players) == "10.0.0.7 RINCON_A Sonos_H1;10.0.0.8 RINCON_B Sonos_H1;");
  CHECK(err.empty());
  CHECK(took == SEARCH_MS);
  const std::string query =
      "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\n"
      "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n";
  CHECK(net.ssdp.requests == std::vector<std::string>(2, query));
  CHECK(net.ssdp.sent.size() == 2 && net.ssdp.sent[1] - net.ssdp.sent[0] == SEARCH_MS / 2);
  CHECK(net.mdns.requests.empty() && net.unknown == 0);
}

// The time between two parts does not count, and nothing is left after the end.
static void test_search_parts() {
  Responder net({{"", mdns_answer("RINCON_A", "Kitchen", 7)}}, {{ssdp_reply("10.0.0.8", "RINCON_B", "Sonos_H1")}});
  PlayerSearch s;
  CHECK(!s.running() && s.receive(1000) && s.take().empty());
  CHECK(s.start(PlayerSearch::How::MDNS, 600) && s.running() && s.how() == PlayerSearch::How::MDNS);
  Responder::pass(700);
  int64_t inside = 0;
  int parts = 0;
  for (bool over = false; !over && parts < 100; parts++) {
    const int64_t t0 = now_ms();
    over = s.receive(100);
    inside += now_ms() - t0;
    Responder::pass(20);  // the answer waits here
  }
  CHECK(parts >= 3 && inside == 600);
  CHECK(text(s.take()) == "10.0.0.7 RINCON_A ;" && !s.running());
  // A new one takes nothing over from the one before.
  CHECK(s.start(PlayerSearch::How::MDNS, 600) && s.start(PlayerSearch::How::SSDP, 600));
  while (!s.receive(100)) {
  }
  CHECK(text(s.take()) == "10.0.0.8 RINCON_B Sonos_H1;");
  net.stop();
  CHECK(net.mdns.requests.size() == 3 && net.ssdp.requests.size() == 2);
}

static void test_discover() {
  const Responder::Answers ssdp{{ssdp_reply("10.0.0.7", "RINCON_A", "Sonos_H1")}};
  const std::string printer = header(0, 1, 0, 0) + record("_ipp._tcp.local", 12, wire_name("printer._ipp._tcp.local"));
  {
    // mDNS finds a player: no SSDP.
    Responder net({{mdns_answer("RINCON_B", "Den", 8)}}, ssdp);
    const auto players = discover(SEARCH_MS);
    net.stop();
    CHECK(text(players) == "10.0.0.8 RINCON_B ;");
    CHECK(net.mdns.requests.size() == 2 && net.ssdp.requests.empty());
  }
  {
    // Only a printer answers to mDNS: SSDP finds the player.
    Responder net({{printer}, {printer}}, ssdp);
    const auto players = discover(SEARCH_MS);
    net.stop();
    CHECK(text(players) == "10.0.0.7 RINCON_A Sonos_H1;");
    CHECK(net.mdns.requests.size() == 2 && net.ssdp.requests.size() == 2);
    CHECK(net.mdns.sent.size() == 2 && net.ssdp.sent.size() == 2 && net.mdns.sent[1] <= net.ssdp.sent[0]);
  }
  {
    // Nobody answers. That is not an error.
    Responder net({}, {});
    std::string err;
    const int fd = next_fd();
    const auto players = discover(SEARCH_MS, &err);
    CHECK(next_fd() == fd);  // both searches closed their socket
    net.stop();
    CHECK(players.empty() && err.empty());
    CHECK(net.mdns.requests.size() == 2 && net.ssdp.requests.size() == 2 && net.unknown == 0);
  }
}

// A search with the real clock ends, and it sees what comes.
static void test_search_in_real_time() {
  std::string got;
  // Again when this computer was too slow for the answer: with a new socket, so
  // that no request of the last search is left in it.
  for (int i = 0; i < 20 && got.empty(); i++) {
    const int fd = udp_socket(0, INADDR_LOOPBACK);
    set_udp_route_for_test([to = port_of(fd)](std::string &host, uint16_t &port) {
      host = "127.0.0.1";
      port = to;
    });
    std::thread player([fd] {
      char buf[2048];
      sockaddr_in from{};
      socklen_t len = sizeof(from);
      recvfrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&from), &len);
      const std::string a = ssdp_reply("10.0.0.7", "RINCON_A", "Sonos_H1");
      sendto(fd, a.data(), a.size(), 0, reinterpret_cast<sockaddr *>(&from), len);
    });
    got = text(ssdp_discover(200));
    player.join();
    ::close(fd);
  }
  CHECK(got == "10.0.0.7 RINCON_A Sonos_H1;");
  Responder::no_network();
}

// ---- The listener ----

static std::string notify(const std::string &uuid, const std::string &nts) {
  return "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nLOCATION: http://10.0.0.7:1400/xml/device_description.xml\r\n"
         "NTS: " + nts + "\r\nUSN: uuid:" + uuid + "::upnp:rootdevice\r\n\r\n";
}

// A free port in place of 1900, which another program can have. The listener
// joins the group on the loopback interface, so the messages stay here too.
struct ListenerPort {
  uint16_t port;
  std::string asked;  // the group and the port that the listener wanted
  explicit ListenerPort(const std::string &group = "") {
    int fd = udp_socket(0, INADDR_ANY);
    this->port = port_of(fd);
    ::close(fd);
    set_udp_route_for_test([this, group](std::string &host, uint16_t &to) {
      this->asked = host + ":" + std::to_string(to);
      if (!group.empty())
        host = group;
      to = this->port;
    });
  }
  ~ListenerPort() { Responder::no_network(); }

  void send(const std::vector<std::string> &messages) const {
    int fd = udp_socket(0, INADDR_LOOPBACK);
    in_addr lo{htonl(INADDR_LOOPBACK)};
    unsigned char ttl = 0;  // not past this computer
    CHECK(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &lo, sizeof(lo)) == 0);
    CHECK(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) == 0);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(this->port);
    inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
    for (const auto &m : messages)
      CHECK(sendto(fd, m.data(), m.size(), 0, reinterpret_cast<sockaddr *>(&to), sizeof(to)) ==
            static_cast<ssize_t>(m.size()));
    ::close(fd);
  }
  // True if no socket has the port any more.
  bool free() const {
    int fd = udp_socket(this->port, INADDR_ANY);
    if (fd >= 0)
      ::close(fd);
    return fd >= 0;
  }
};

static std::string poll_once(SsdpListener &l) {
  std::string out;
  l.poll([&](const SsdpNotify &n) { out += (n.alive ? "+" : "-") + n.uuid + "@" + n.ip + ";"; });
  return out;
}
// Polls until `last` is there, for a minute at most.
static std::string poll_until(SsdpListener &l, const std::string &last) {
  std::string out;
  for (const int64_t end = now_ms() + 60000; now_ms() < end && out.find(last) == std::string::npos;) {
    out += poll_once(l);
    // real time: the long limit of a wait for an event
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return out;
}

static void test_listener() {
  ListenerPort net;
  SsdpListener l;
  CHECK(!l.running() && poll_once(l).empty());
  std::string err;
  CHECK(l.start(&err) && l.running() && err.empty());
  CHECK(net.asked == "239.255.255.250:1900");
  CHECK(poll_once(l).empty());  // no message: no wait
  // Other messages, one with no bytes, and one longer than the buffer.
  net.send({"M-SEARCH * HTTP/1.1\r\nST: ssdp:all\r\n\r\n", notify("RINCON_A", "ssdp:alive"), "", notify("printer", "ssdp:alive"),
            notify("RINCON_A", "ssdp:update"),
            notify("RINCON_B", "ssdp:alive") + std::string(3000, 'x'), notify("RINCON_A", "ssdp:byebye")});
  CHECK(poll_until(l, "-RINCON_A") == "+RINCON_A@10.0.0.7;+RINCON_B@10.0.0.7;-RINCON_A@10.0.0.7;");

  // A second start takes the place of the first.
  CHECK(l.start() && l.running());
  net.send({notify("RINCON_C", "ssdp:alive")});
  CHECK(poll_until(l, "RINCON_C") == "+RINCON_C@10.0.0.7;");
  CHECK(!net.free());
  l.stop();
  CHECK(!l.running() && net.free() && poll_once(l).empty());
  l.stop();
  CHECK(!l.running());
  {
    SsdpListener other;
    CHECK(other.start() && !net.free());
  }
  CHECK(net.free());
}

// Messages that arrive without a break: one poll reads a part of them, and the
// rest is still there for the next ones.
static void test_listener_flood() {
  ListenerPort net;
  SsdpListener l;
  CHECK(l.start());
  const std::vector<std::string> many(40, notify("RINCON_A", "ssdp:alive"));
  net.send(many);
  size_t read = 0, sent = many.size(), most = 0;
  for (const int64_t end = now_ms() + 5000; now_ms() < end && read < 200;) {
    size_t in_poll = 0;
    l.poll([&](const SsdpNotify &) {
      in_poll++;
      if (sent < 200) {
        net.send({many[0]});  // one more for each that is read
        sent++;
      }
    });
    read += in_poll;
    most = std::max(most, in_poll);
  }
  CHECK(most <= 32 && read == 200);
}

// One poll reads the few messages that wait. Another program can listen too.
static void test_listener_shares_port() {
  ListenerPort net;
  SsdpListener a, b;
  CHECK(a.start() && b.start());
  net.send({notify("RINCON_1", "ssdp:alive"), notify("RINCON_2", "ssdp:alive"), notify("RINCON_3", "ssdp:alive"),
            notify("RINCON_4", "ssdp:alive")});
  const std::string all = "+RINCON_1@10.0.0.7;+RINCON_2@10.0.0.7;+RINCON_3@10.0.0.7;+RINCON_4@10.0.0.7;";
  CHECK(poll_until(a, "RINCON_4") == all && poll_until(b, "RINCON_4") == all);
}

static void test_listener_errors() {
  std::string err;
  {
    // A program that does not share the port.
    ListenerPort net;
    int holder = udp_socket(net.port, INADDR_ANY);
    const int fd = next_fd();
    SsdpListener l;
    CHECK(holder >= 0 && !l.start(&err) && !l.running() && err == "SSDP listener: bind to port 1900 failed");
    CHECK(!l.start() && next_fd() == fd);
    ::close(holder);
    CHECK(net.free() && l.start() && l.running());
  }
  // An address that is not a group: the join fails, and the port is free again.
  ListenerPort net("127.0.0.1");
  SsdpListener l;
  CHECK(!l.start(&err) && !l.running() && err == "SSDP listener: multicast join failed");
  CHECK(net.free());
}

// This process may open no more files: the searches fail at once.
static void test_no_socket() {
  Responder::no_network();
  rlimit old{};
  CHECK(getrlimit(RLIMIT_NOFILE, &old) == 0);
  rlimit none = old;
  none.rlim_cur = 0;
  CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0);
  std::string mdns, ssdp, both, listener;
  SsdpListener l;
  // A search that starts to wait asks for the time.
  static int asked = 0;
  clock_for_test = [] { return int64_t(100000) * ++asked; };
  const bool empty = mdns_discover(20000, &mdns).empty() && ssdp_discover(20000, &ssdp).empty() &&
                     discover(20000, &both).empty() && discover(20000).empty();
  const bool started = l.start(&listener);
  clock_for_test = nullptr;
  CHECK(setrlimit(RLIMIT_NOFILE, &old) == 0);
  CHECK(empty && asked == 0);
  CHECK(mdns == "socket failed" && ssdp == "socket failed" && both == "socket failed");
  CHECK(!started && !l.running() && listener == "SSDP listener: socket failed");
}

// ---- The device description ----

// Calls `read` with a server at 10.0.0.7 that sends `reply`.
static bool with_reply(const std::string &reply, const std::function<bool()> &read, std::string *request = nullptr) {
  uint16_t port = 0;
  int lfd = fake::listen_local(port);
  std::string asked;
  set_http_route_for_test([&](std::string &host, uint16_t &to) {
    asked = host + ":" + std::to_string(to) + " ";
    host = "127.0.0.1";
    to = port;
    return true;
  });
  std::string got;
  std::thread server([&] {
    int fd = ::accept(lfd, nullptr, nullptr);
    char buf[2048];
    while (got.find("\r\n\r\n") == std::string::npos) {
      ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0)
        break;
      got.append(buf, static_cast<size_t>(n));
    }
    fake::send_text(fd, reply);
    ::close(fd);
  });
  const bool ok = read();
  server.join();
  ::close(lfd);
  set_http_route_for_test(nullptr);
  if (request != nullptr)
    *request = asked + got.substr(0, got.find("\r\n"));
  return ok;
}

static bool device_info(const std::string &reply, DeviceInfo &info, std::string *error, std::string *request = nullptr) {
  return with_reply(reply, [&] { return read_device_info("10.0.0.7", info, error); }, request);
}

// Only the ID, with no check of the RAM: the rest of the file is not kept.
static void test_speaker_uuid() {
  const std::string head = "HTTP/1.1 200 OK\r\n\r\n";
  std::string uuid, err, request;
  auto read = [&](const std::string &reply) {
    return with_reply(reply, [&] { return read_speaker_uuid("10.0.0.7", uuid, &err); }, &request);
  };
  static std::atomic<int> asked{0};
  memory_for_test = [](size_t, size_t) {
    asked++;
    return false;
  };
  const std::string rest(60000, 'x');
  CHECK(read(head + "<root><device><UDN>uuid:RINCON_A</UDN>" + rest + "</device></root>") && uuid == "RINCON_A" && asked == 0);
  CHECK(request == "10.0.0.7:1400 GET /xml/device_description.xml HTTP/1.1" && err.empty());
  memory_for_test = nullptr;
  for (const std::string &bad : {head, head + "<html>a printer</html>", head + "<UDN>RINCON_B</UDN>", head + rest + "<UDN>uuid:X</UDN>",
                                 std::string("HTTP/1.1 404 Not Found\r\n\r\n<UDN>uuid:X</UDN>")}) {
    err.clear();
    CHECK(!read(bad) && uuid == "RINCON_A" && err == "no speaker ID from 10.0.0.7");
  }
  CHECK(!read("") && uuid == "RINCON_A" && !err.empty());
}

static void test_device_info() {
  const std::string head = "HTTP/1.1 200 OK\r\n\r\n";
  const std::string xml =
      "<root><device><modelName>Sonos Beam</modelName><modelNumber>S14</modelNumber><softwareVersion>85.0-64200</softwareVersion>"
      "<displayVersion>27.5</displayVersion><swGen>2</swGen><UDN>uuid:RINCON_A</UDN><roomName>Kitchen</roomName>"
      "<deviceList><device><UDN>uuid:RINCON_A_MS</UDN><serialNum>1</serialNum></device></deviceList></device></root>";
  DeviceInfo info;
  std::string err, request;
  CHECK(device_info(head + xml, info, &err, &request) && err.empty());
  CHECK(request == "10.0.0.7:1400 GET /xml/device_description.xml HTTP/1.1");
  CHECK(info.ip == "10.0.0.7" && info.uuid == "RINCON_A" && info.room == "Kitchen" && info.model == "Sonos Beam");
  CHECK(info.model_number == "S14" && info.software_version == "85.0-64200" && info.display_version == "27.5" && info.sw_gen == 2);

  DeviceInfo bad;
  CHECK(!device_info("HTTP/1.1 404 Not Found\r\n\r\n" + xml, bad, &err) && err == "HTTP 404" && bad.uuid.empty());
  CHECK(!device_info(head + "<html>a router</html>", bad, &err) && err == "bad device description");
  // Only a device inside of the player has an ID.
  CHECK(!device_info(head + "<device><deviceList><device><UDN>uuid:X</UDN></device></deviceList></device>", bad, &err));
  CHECK(err == "bad device description" && bad.uuid.empty());

  DeviceInfo old;
  CHECK(parse_device_description("<device><UDN>RINCON_B</UDN></device>", old) && old.uuid == "RINCON_B" && old.sw_gen == 0);
}

int main(int argc, char **argv) {
  Responder::no_network();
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
      {"mdns_cut_off", test_mdns_cut_off},
      {"mdns_counts", test_mdns_counts},
      {"mdns_lengths", test_mdns_lengths},
      {"mdns_pointers", test_mdns_pointers},
      {"mdns_any_byte", test_mdns_any_byte},
      {"merge", test_merge},
      {"ssdp_cut_off", test_ssdp_cut_off},
      {"mdns_search", test_mdns_search},
      {"ssdp_search", test_ssdp_search},
      {"search_parts", test_search_parts},
      {"discover", test_discover},
      {"search_in_real_time", test_search_in_real_time},
      {"listener", test_listener},
      {"listener_flood", test_listener_flood},
      {"listener_shares_port", test_listener_shares_port},
      {"listener_errors", test_listener_errors},
      {"no_socket", test_no_socket},
      {"device_info", test_device_info},
      {"speaker_uuid", test_speaker_uuid},
  };
  return run_tests(tests, argc > 1 ? argv[1] : nullptr);
}
