// Tests of the mDNS and SSDP packet parsers. No packet reaches the network.
#include <algorithm>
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

static void parse(MdnsRecords &recs, int count, const std::string &records, const std::string &from = "10.0.0.9") {
  // A copy of the exact size, so that ASan sees a read past the end.
  const std::string s = be16(0) + be16(0x8400) + be16(0) + be16(count) + be16(0) + be16(0) + records;
  std::vector<uint8_t> pkt(s.begin(), s.end());
  parse_mdns(pkt.data(), pkt.size(), from, recs);
}

// A name of `size` characters, in labels of 49 at most.
static std::string long_name(size_t size) {
  std::string s(size, 'a');
  for (size_t i = 49; i + 1 < size; i += 50)
    s[i] = '.';
  return s;
}

static void test_answer() {
  const std::string inst = "RINCON_347E5CAAAAAA01400@Kitchen." + SERVICE;
  MdnsRecords r;
  parse(r, 3, ptr(inst) + srv(inst, "sonos-1.local") + addr("sonos-1.local", 7));
  CHECK(r.instances.size() == 1 && r.instances[0].name == inst && r.instances[0].from == "10.0.0.9");
  CHECK(r.srv_target[inst] == "sonos-1.local");
  CHECK(r.a["sonos-1.local"] == "10.0.0.7");

  // The answer to the second query changes nothing, and a new address wins.
  const size_t bytes = r.bytes;
  parse(r, 3, ptr(inst) + srv(inst, "sonos-1.local") + addr("sonos-1.local", 8));
  CHECK(r.instances.size() == 1 && r.bytes == bytes);
  CHECK(r.a["sonos-1.local"] == "10.0.0.8");
}

static void test_name_length() {
  MdnsRecords r;
  parse(r, 1, ptr(long_name(253)));
  CHECK(r.instances.size() == 1 && r.instances[0].name.size() == 253);
  parse(r, 1, ptr(long_name(254)));
  CHECK(r.instances.size() == 1);
}

// 64 players, each in its own packet, with the longest room names.
static void test_64_players_fit() {
  MdnsRecords r;
  for (int i = 0; i < 64; i++) {
    const std::string id = std::to_string(100 + i);
    const std::string inst = "RINCON_347E5CAAA" + id + "01400@" + std::string(32, 'r') + "." + SERVICE;
    const std::string host = "Sonos-347E5CAAA" + id + ".local";
    parse(r, 3, ptr(inst) + srv(inst, host) + addr(host, i));
  }
  CHECK(r.instances.size() == 64 && r.srv_target.size() == 64 && r.a.size() == 64);
}

static void test_limits() {
  MdnsRecords many;
  for (int i = 0; i < 1000; i++)
    parse(many, 1, ptr("p" + std::to_string(i)));
  CHECK(many.instances.size() == MdnsRecords::MAX_INSTANCES);

  // Each kind of record alone reaches the limit on bytes, and stays under it.
  for (int kind = 0; kind < 3; kind++) {
    MdnsRecords r;
    for (int i = 0; i < 1000; i++) {
      const std::string name = std::to_string(1000 + i) + "." + long_name(240);
      parse(r, 1, kind == 0 ? ptr(name) : kind == 1 ? srv(name, long_name(253)) : addr(name, 1));
    }
    size_t text = 0;
    for (const auto &i : r.instances)
      text += i.name.size() + i.from.size();
    for (const auto *m : {&r.srv_target, &r.a})
      for (const auto &kv : *m)
        text += kv.first.size() + kv.second.size();
    CHECK(text > MdnsRecords::MAX_BYTES / 2 && text <= MdnsRecords::MAX_BYTES);
    CHECK(r.bytes >= text && r.bytes <= MdnsRecords::MAX_BYTES);
  }

  // A longer value for a known name counts too.
  MdnsRecords grow;
  for (int i = 0; i < 300; i++)
    parse(grow, 1, srv("n" + std::to_string(i), "h"));
  for (int i = 0; i < 300; i++)
    parse(grow, 1, srv("n" + std::to_string(i), long_name(253)));
  size_t text = 0;
  for (const auto &kv : grow.srv_target)
    text += kv.first.size() + kv.second.size();
  CHECK(text <= MdnsRecords::MAX_BYTES && grow.bytes <= MdnsRecords::MAX_BYTES);
}

static std::string ssdp_reply(const std::string &host, const std::string &uuid, const std::string &household) {
  return "HTTP/1.1 200 OK\r\nLOCATION: http://" + host + ":1400/xml/device_description.xml\r\n" +
         "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\nUSN: uuid:" + uuid +
         "::urn:schemas-upnp-org:device:ZonePlayer:1\r\n" +
         (household.empty() ? "" : "X-RINCON-HOUSEHOLD: " + household + "\r\n") + "\r\n";
}

static size_t text_size(const std::vector<DiscoveredPlayer> &players) {
  size_t n = 0;
  for (const auto &p : players)
    n += p.ip.size() + p.uuid.size() + p.household.size();
  return n;
}

static void test_ssdp_reply() {
  std::vector<DiscoveredPlayer> p;
  parse_ssdp_reply(ssdp_reply("10.0.0.7", "RINCON_347E5CAAAAAA01400", ""), "10.0.0.9", p);
  CHECK(p.size() == 1 && p[0].ip == "10.0.0.7" && p[0].uuid == "RINCON_347E5CAAAAAA01400" && p[0].household.empty());
  // A second reply from the player adds what the first did not say.
  parse_ssdp_reply(ssdp_reply("10.0.0.7", "RINCON_347E5CAAAAAA01400", "Sonos_H1"), "10.0.0.9", p);
  CHECK(p.size() == 1 && p[0].household == "Sonos_H1");
  parse_ssdp_reply("HTTP/1.1 200 OK\r\nST: ZonePlayer", "10.0.0.9", p);  // cut off: no LOCATION
  CHECK(p.size() == 2 && p[1].ip == "10.0.0.9" && p[1].uuid.empty());
  parse_ssdp_reply("HTTP/1.1 200 OK\r\nLOCATION: http://10.0.0.5/\r\nST: upnp:rootdevice\r\n\r\n", "10.0.0.5", p);
  CHECK(p.size() == 2);
}

static void test_ssdp_limits() {
  const std::string ok(253, 'x'), longer(254, 'x');
  std::vector<DiscoveredPlayer> p;
  parse_ssdp_reply(ssdp_reply(ok, ok, ok), "10.0.0.9", p);
  CHECK(p.size() == 1);
  parse_ssdp_reply(ssdp_reply(longer, "u", "h"), "10.0.0.9", p);
  parse_ssdp_reply(ssdp_reply("a", longer, "h"), "10.0.0.9", p);
  parse_ssdp_reply(ssdp_reply("a", "u", longer), "10.0.0.9", p);
  CHECK(p.size() == 1);

  // 64 players fit; past the limit only new players are ignored.
  p.clear();
  for (int i = 0; i < 1000; i++) {
    parse_ssdp_reply(ssdp_reply("p" + std::to_string(i), "RINCON_347E5CAAAAAA01400", ""), "10.0.0.9", p);
    CHECK(i >= 64 || p.size() == static_cast<size_t>(i) + 1);
  }
  CHECK(p.size() == MdnsRecords::MAX_INSTANCES);
  parse_ssdp_reply(ssdp_reply("p0", "u", "Sonos_H1"), "10.0.0.9", p);
  CHECK(p[0].household == "Sonos_H1");

  // The limit on bytes, for new players and for what a known one adds.
  std::vector<DiscoveredPlayer> big, grow;
  for (int i = 0; i < 1000; i++)
    parse_ssdp_reply(ssdp_reply("p" + std::to_string(i), ok, ok), "10.0.0.9", big);
  CHECK(text_size(big) > MdnsRecords::MAX_BYTES / 2 && text_size(big) <= MdnsRecords::MAX_BYTES);
  for (int i = 0; i < 120; i++)
    parse_ssdp_reply(ssdp_reply("p" + std::to_string(i), "", ""), "10.0.0.9", grow);
  for (int i = 0; i < 120; i++)
    parse_ssdp_reply(ssdp_reply("p" + std::to_string(i), ok, ok), "10.0.0.9", grow);
  CHECK(grow.size() == 120 && text_size(grow) <= MdnsRecords::MAX_BYTES);
}

int main(int argc, char **argv) {
  const Test tests[] = {
      {"mdns_answer", test_answer},
      {"mdns_name_length", test_name_length},
      {"mdns_64_players_fit", test_64_players_fit},
      {"mdns_limits", test_limits},
      {"ssdp_reply", test_ssdp_reply},
      {"ssdp_limits", test_ssdp_limits},
  };
  return run_tests(tests, argc > 1 ? argv[1] : nullptr);
}
