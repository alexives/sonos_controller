// Parser tests. Inline samples always run, then the recorded speaker replies
// in each folder given: fixtures (private data removed) and replies (as
// recorded; they hold household data, so they are not committed).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "check.h"
#include "didl.h"
#include "discovery.h"
#include "gena.h"
#include "model.h"
#include "services.h"
#include "soap.h"
#include "topology.h"
#include "xml.h"

using namespace sonos_core;

static bool read_file(const std::string &path, std::string &out) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return false;
  std::stringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

static void test_xml() {
  CHECK(xml_unescape("a &lt;b&gt; &amp;amp; &#x1F373; &#233;") == "a <b> &amp; \xF0\x9F\x8D\xB3 \xC3\xA9");
  CHECK(xml_escape("<a href=\"x\">&'") == "&lt;a href=&quot;x&quot;&gt;&amp;&apos;");
  std::string doc = "<?xml version=\"1.0\"?><!-- c --><r:root a=\"1\"><x>one</x><y b='2'/><x><x>in</x></x></r:root>";
  XmlElement e;
  CHECK(xml_first(doc, "root", e));
  CHECK(e.attr("a") == "1");
  auto kids = xml_children(e.inner);
  CHECK(kids.size() == 3);
  CHECK(kids[0].name == "x" && kids[0].text() == "one");
  CHECK(kids[1].name == "y" && kids[1].attr("b") == "2" && kids[1].inner.empty());
  CHECK(kids[2].inner == "<x>in</x>");
  size_t pos = 0;
  int count = 0;
  while (xml_find(doc, "x", e, pos))
    count++;
  CHECK(count == 3);
}

static void test_soap() {
  const char *ok =
      "<s:Envelope><s:Body><u:GetVolumeResponse xmlns:u=\"x\"><CurrentVolume>15</CurrentVolume>"
      "</u:GetVolumeResponse></s:Body></s:Envelope>";
  SoapResult r;
  soap_parse_reply("GetVolume", 200, ok, r);
  CHECK(r.ok && r.get("CurrentVolume") == "15");
  const char *fault =
      "<s:Envelope><s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring>"
      "<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>800</errorCode></UPnPError>"
      "</detail></s:Fault></s:Body></s:Envelope>";
  SoapResult f;
  soap_parse_reply("GetRunningAlarmProperties", 500, fault, f);
  CHECK(!f.ok && f.upnp_error == 800);
  std::string env = soap_envelope(service_info(Service::RENDERING_CONTROL), "SetVolume", {{"DesiredVolume", "<5>"}});
  CHECK(env.find("<DesiredVolume>&lt;5&gt;</DesiredVolume>") != std::string::npos);
  CHECK(env.find("xmlns:u=\"urn:schemas-upnp-org:service:RenderingControl:1\"") != std::string::npos);
}

static void test_notify() {
  // A RenderingControl-style NOTIFY with an escaped LastChange.
  std::string body =
      "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property><LastChange>"
      "&lt;Event xmlns=&quot;urn:schemas-upnp-org:metadata-1-0/RCS/&quot;&gt;&lt;InstanceID val=&quot;0&quot;&gt;"
      "&lt;Volume channel=&quot;Master&quot; val=&quot;23&quot;/&gt;&lt;Volume channel=&quot;LF&quot; "
      "val=&quot;100&quot;/&gt;&lt;Mute channel=&quot;Master&quot; val=&quot;0&quot;/&gt;"
      "&lt;/InstanceID&gt;&lt;/Event&gt;</LastChange></e:property>"
      "<e:property><GroupVolume>40</GroupVolume></e:property></e:propertyset>";
  GenaEvent ev;
  parse_notify_body(body, ev);
  CHECK(ev.change("Volume", "Master") == "23");
  CHECK(ev.change("Volume", "LF") == "100");
  CHECK(ev.change("Mute") == "0");
  CHECK(ev.property("GroupVolume") == "40");
  // AVTransport: metadata is DIDL escaped twice.
  std::string av =
      "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property><LastChange>"
      "&lt;Event&gt;&lt;InstanceID val=&quot;0&quot;&gt;&lt;TransportState val=&quot;PLAYING&quot;/&gt;"
      "&lt;CurrentTrackMetaData val=&quot;&amp;lt;DIDL-Lite&amp;gt;&amp;lt;item id=&amp;quot;-1&amp;quot;&amp;gt;"
      "&amp;lt;dc:title&amp;gt;Song &amp;amp;amp; Dance&amp;lt;/dc:title&amp;gt;&amp;lt;/item&amp;gt;"
      "&amp;lt;/DIDL-Lite&amp;gt;&quot;/&gt;&lt;/InstanceID&gt;&lt;/Event&gt;</LastChange></e:property>"
      "</e:propertyset>";
  GenaEvent ev2;
  parse_notify_body(av, ev2);
  CHECK(ev2.change("TransportState") == "PLAYING");
  auto items = parse_didl(ev2.change("CurrentTrackMetaData"));
  CHECK(items.size() == 1 && items[0].title == "Song & Dance");
}

static void test_topology_inline() {
  std::string zgs =
      "<ZoneGroupState><ZoneGroups>"
      "<ZoneGroup Coordinator=\"RINCON_A\" ID=\"RINCON_A:1\">"
      "<ZoneGroupMember UUID=\"RINCON_B\" Location=\"http://10.0.0.2:1400/xml/device_description.xml\" "
      "ZoneName=\"Den\"/>"
      "<ZoneGroupMember UUID=\"RINCON_A\" Location=\"http://10.0.0.1:1400/xml/device_description.xml\" "
      "ZoneName=\"Living\" HTSatChanMapSet=\"RINCON_A:LF,RF;RINCON_S:SW\">"
      "<Satellite UUID=\"RINCON_S\" Location=\"http://10.0.0.3:1400/x.xml\" ZoneName=\"Living\" Invisible=\"1\"/>"
      "</ZoneGroupMember>"
      "<ZoneGroupMember UUID=\"RINCON_R\" Location=\"http://10.0.0.4:1400/x.xml\" ZoneName=\"Den\" "
      "Invisible=\"1\" ChannelMapSet=\"RINCON_B:LF,LF;RINCON_R:RF,RF\"/>"
      "</ZoneGroup>"
      "<ZoneGroup Coordinator=\"RINCON_Z\" ID=\"RINCON_Z:2\"><ZoneGroupMember UUID=\"RINCON_Z\" "
      "Location=\"http://10.0.0.9:1400/x.xml\" ZoneName=\"Boost\" IsZoneBridge=\"1\"/></ZoneGroup>"
      "</ZoneGroups></ZoneGroupState>";
  Topology t;
  CHECK(parse_zone_group_state(zgs, t));
  CHECK(t.rooms.size() == 2);
  CHECK(t.groups.size() == 1);
  CHECK(t.groups[0].members.size() == 2 && t.groups[0].members[0] == "RINCON_A");
  const Room *living = t.room("RINCON_A");
  CHECK(living != nullptr && living->ip == "10.0.0.1" && living->satellites.size() == 1);
  CHECK(t.room("RINCON_S") == nullptr && t.room("RINCON_R") == nullptr && t.room("RINCON_Z") == nullptr);
  CHECK(t.hidden.size() == 3);
}

static void test_favorites_inline() {
  DidlItem radio;
  radio.uri = "x-sonosapi-stream:tunein%3a14195?sid=303";
  CHECK(favorite_plays_direct(radio));
  DidlItem shortcut;
  shortcut.res_md = "<DIDL-Lite><item id=\"1006206cplaylist%3Apl.1\"><dc:title>P</dc:title></item></DIDL-Lite>";
  CHECK(!favorite_plays_direct(shortcut));
  CHECK(favorite_queue_uri(shortcut) == "x-rincon-cpcontainer:1006206cplaylist%3Apl.1");
}

static void test_model() {
  // Transport actions as the speakers send them (measured 2026-12-20).
  TransportActions radio = parse_transport_actions("Set, Stop, Play");
  CHECK(radio.play && radio.stop && !radio.pause && !radio.next && !radio.previous && !radio.seek);
  TransportActions queue =
      parse_transport_actions("Set, Stop, Pause, Play, X_DLNA_SeekTime, Next, Previous, X_DLNA_SeekTrackNr");
  CHECK(queue.play && queue.pause && queue.next && queue.previous && queue.seek);
  TransportActions none = parse_transport_actions("Set");
  CHECK(!none.play && !none.pause && !none.stop);

  // Play modes: every Sonos value round trips.
  for (const char *m : {"NORMAL", "SHUFFLE", "SHUFFLE_NOREPEAT", "REPEAT_ALL", "REPEAT_ONE", "SHUFFLE_REPEAT_ONE"}) {
    bool sh;
    Repeat rp;
    parse_play_mode(m, sh, rp);
    CHECK(make_play_mode(sh, rp) == m);
  }
  bool sh;
  Repeat rp;
  parse_play_mode("SHUFFLE", sh, rp);
  CHECK(sh && rp == Repeat::ALL);
  parse_play_mode("REPEAT_ONE", sh, rp);
  CHECK(!sh && rp == Repeat::ONE);

  PlayModeSupport v = parse_valid_play_modes("SHUFFLE,REPEAT,REPEATONE,CROSSFADE");
  CHECK(v.shuffle && v.repeat && v.repeat_one && v.crossfade);
  v = parse_valid_play_modes("CROSSFADE");
  CHECK(!v.shuffle && !v.repeat && v.crossfade);
  v = parse_valid_play_modes("");
  CHECK(!v.shuffle && !v.crossfade);
  CHECK(play_mode_support_for(Source::QUEUE).shuffle && !play_mode_support_for(Source::STREAM).shuffle);

  CHECK(classify_source("") == Source::NONE);
  CHECK(classify_source("x-rincon-queue:RINCON_000E58AAAAAA01400#0") == Source::QUEUE);
  CHECK(classify_source("x-sonosapi-stream:tunein%3a14195?sid=303&flags=8232&sn=28") == Source::STREAM);
  CHECK(classify_source("x-sonosapi-radio:radio%3ara.1?sid=204") == Source::STREAM);
  CHECK(classify_source("x-sonos-htastream:RINCON_C43875AAAAAA01400:spdif") == Source::TV);
  CHECK(classify_source("x-rincon-stream:RINCON_48A6B8AAAAAA01400") == Source::LINE_IN);
  CHECK(classify_source("x-sonos-vli:RINCON_1:2,spotify:abc") == Source::STREAM);

  CHECK(parse_play_state("PAUSED_PLAYBACK") == PlayState::PAUSED);
  CHECK(parse_play_state("PLAYING") == PlayState::PLAYING);
  CHECK(parse_play_state("TRANSITIONING") == PlayState::TRANSITIONING);

  CHECK(strip_emoji("\xF0\x9F\x8D\xB3 Kitchen") == "Kitchen");                // 🍳
  CHECK(strip_emoji("\xF0\x9F\x9B\x8B\xEF\xB8\x8F Living Room") == "Living Room");  // 🛋️
  CHECK(strip_emoji("Shut up, it's fun \xF0\x9F\x8D\xBA") == "Shut up, it's fun");
  CHECK(strip_emoji("Caf\xC3\xA9 Kids\xE2\x80\x99") == "Caf\xC3\xA9 Kids\xE2\x80\x99");  // é and ’ stay
  CHECK(strip_emoji("\xF0\x9F\x8D\xB3") == "\xF0\x9F\x8D\xB3");  // nothing left: unchanged

  CHECK(absolute_art_url("/getaa?s=1&u=x", "192.168.1.10") == "http://192.168.1.10:1400/getaa?s=1&u=x");
  CHECK(absolute_art_url("https://is1-ssl.mzstatic.com/a.jpg", "192.168.1.10") == "https://is1-ssl.mzstatic.com/a.jpg");
  CHECK(absolute_art_url("", "192.168.1.10").empty());

  DidlItem instant, shortcut, untyped;
  instant.id = "FV:2/377";
  instant.type = "instantPlay";
  instant.uri = "x-sonosapi-stream:tunein%3a14195?sid=303&flags=8232&sn=28";
  shortcut.id = "FV:2/400";
  shortcut.type = "shortcut";
  untyped.id = "FV:2/401";
  untyped.uri = "x-rincon-cpcontainer:1006206c";
  CHECK(favorite_is_playable(instant) && !favorite_is_playable(shortcut) && favorite_is_playable(untyped));
  std::vector<DidlItem> favs = {shortcut, instant, untyped};
  CHECK(match_favorite(favs, instant.uri, "") == "FV:2/377");
  CHECK(match_favorite(favs, "x-rincon-queue:RINCON_1#0", untyped.uri) == "FV:2/401");
  CHECK(match_favorite(favs, "x-rincon-queue:RINCON_1#0", "").empty());
}

static void test_state_rules() {
  State s;
  auto room = [](const char *uuid, const char *label, const char *hh) {
    RoomState r;
    r.uuid = uuid;
    r.name = r.label = label;
    r.household_id = hh;
    return r;
  };
  s.rooms = {room("K", "Kitchen", "H1"), room("B", "Bath", "H1"), room("D", "Den", "H1"),
             room("O", "Office", "H2"), room("Z", "Zed", "H1"), room("X", "Attic", "H1")};
  s.rooms[3].online = true;
  s.rooms[4].online = false;
  s.rooms[5].hidden = true;
  GroupState g;
  g.coordinator = "K";
  g.household_id = "H1";
  g.members = {"D", "K", "B"};
  order_members(g, s.rooms);
  CHECK(g.members.size() == 3 && g.members[0] == "K" && g.members[1] == "B" && g.members[2] == "D");
  CHECK(g.display_name == "Kitchen + 2");
  GroupState solo;
  solo.coordinator = "O";
  solo.household_id = "H2";
  solo.members = {"O"};
  order_members(solo, s.rooms);
  CHECK(solo.display_name == "Office");
  s.groups = {g, solo};

  CHECK(!s.eligibility("B", "K").listed);  // already in the group
  CHECK(s.eligibility("B", "K").reason == JoinReason::IN_GROUP);
  Eligibility other = s.eligibility("O", "K");
  CHECK(other.listed && !other.can_join && other.text == "Cannot group with Kitchen");
  Eligibility off = s.eligibility("Z", "K");
  CHECK(off.listed && !off.can_join && off.text == "Offline");
  CHECK(!s.eligibility("X", "K").listed);  // hidden
  Eligibility ok = s.eligibility("K", "O");
  CHECK(ok.listed && !ok.can_join && ok.reason == JoinReason::OTHER_HOUSEHOLD && ok.text == "Cannot group with Office");
  CHECK(s.group_of_room("D") != nullptr && s.group_of_room("D")->coordinator == "K");

  Favorite f1, f2;
  f1.id = "FV:2/1";
  f1.household_id = "H1";
  f2.id = "FV:2/2";
  f2.household_id = "H2";
  s.favorites = {f1, f2};
  auto fk = s.favorites_for("K");
  CHECK(fk.size() == 1 && fk[0]->id == "FV:2/1");

  // A copy of the state shares the favorites: no second list in RAM. A new
  // list does not change the copy.
  State copy = s;
  CHECK(copy.favorites.size() == 2 && copy.favorites.begin() == s.favorites.begin());
  s.favorites = FavoriteList(std::vector<Favorite>{f2});
  CHECK(copy.favorites.size() == 2 && copy.favorites[0].id == "FV:2/1" && s.favorites.size() == 1);
  FavoriteList none;
  CHECK(none.empty() && none.begin() == none.end());

  // The same station in two households: only the group's own one matches.
  Favorite a, b;
  a.id = "FV:2/7";
  a.household_id = "H2";
  a.uri = b.uri = "x-sonosapi-stream:s1";
  b.id = "FV:2/9";
  b.household_id = "H1";
  FavoriteList both = {a, b};
  CHECK(match_favorite(both, a.uri, "", [](const Favorite &f) { return f.household_id == "H1"; }) == "FV:2/9");

  DidlItem item;
  item.id = "FV:2/3";
  item.title = "Station";
  item.uri = "x-sonosapi-stream:s2";
  item.res_md = "<DIDL-Lite/>";
  item.album_art = "/getaa?x";
  Favorite made = make_favorite(std::move(item), "H1");
  CHECK(made.id == "FV:2/3" && made.household_id == "H1" && made.title == "Station" && made.plays_direct &&
        made.res_md == "<DIDL-Lite/>" && made.album_art_uri == "/getaa?x");
}

static void test_ssdp_notify() {
  SsdpNotify n;
  std::string alive =
      "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nCACHE-CONTROL: max-age = 1800\r\n"
      "LOCATION: http://192.168.1.10:1400/xml/device_description.xml\r\nNT: upnp:rootdevice\r\n"
      "NTS: ssdp:alive\r\nSERVER: Linux UPnP/1.0 Sonos/85.0-64200 (ZPS14)\r\n"
      "USN: uuid:RINCON_347E5CAAAAAA01400::upnp:rootdevice\r\nX-RINCON-HOUSEHOLD: Sonos_H1\r\n\r\n";
  CHECK(parse_ssdp_notify(alive, n));
  CHECK(n.alive && n.uuid == "RINCON_347E5CAAAAAA01400" && n.ip == "192.168.1.10" && n.household == "Sonos_H1");
  std::string bye =
      "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNT: upnp:rootdevice\r\nNTS: ssdp:byebye\r\n"
      "USN: uuid:RINCON_347E5CAAAAAA01400::upnp:rootdevice\r\n\r\n";
  CHECK(parse_ssdp_notify(bye, n) && !n.alive && n.uuid == "RINCON_347E5CAAAAAA01400");
  std::string other =
      "NOTIFY * HTTP/1.1\r\nNTS: ssdp:alive\r\nUSN: uuid:2f402f80-da50-11e1-9b23::upnp:rootdevice\r\n\r\n";
  CHECK(!parse_ssdp_notify(other, n));
  CHECK(!parse_ssdp_notify("M-SEARCH * HTTP/1.1\r\nST: ssdp:all\r\n\r\n", n));
}

static bool same(const Topology &a, const Topology &b) {
  auto text = [](const Topology &t) {
    std::string s;
    for (const auto &r : t.rooms) {
      s += r.uuid + "|" + r.name + "|" + r.ip + "|" + r.group_id + "|" + r.coordinator + "|" + r.boot_seq;
      for (const auto &sat : r.satellites)
        s += "|" + sat;
      s += "\n";
    }
    for (const auto &g : t.groups) {
      s += g.id + "|" + g.coordinator;
      for (const auto &m : g.members)
        s += "|" + m;
      s += "\n";
    }
    for (const auto &h : t.hidden)
      s += h + "\n";
    return s;
  };
  return text(a) == text(b);
}

static Topology topology_of(const std::string &reply) {
  SoapResult r;
  soap_parse_reply("GetZoneGroupState", 200, reply, r);
  Topology t;
  CHECK(r.ok && parse_zone_group_state(r.get("ZoneGroupState"), t));
  return t;
}

// The body through the filter, in pieces of `size` bytes after a first one of `first`.
static std::string filtered(const std::string &body, size_t first, size_t size) {
  BodyFilter filter = zone_group_filter();
  std::string out;
  for (size_t pos = 0, n = first; pos < body.size(); pos += n, n = size) {
    std::string piece = body.substr(pos, n);
    filter(piece);
    out += piece;
  }
  return out;
}

static void test_zone_group_filter() {
  auto all = [](const std::string &s) { return filtered(s, s.size(), s.size()); };
  // Kept and dropped attributes, both kinds of quotes, a value with a quote in it.
  CHECK(all("<Z a=\"1\">&lt;M UUID=&quot;A&quot; Icon=&quot;x y=&amp;quot;z&quot; ZoneName=&quot;D &amp;quot;n&quot; "
            "MoreInfo=&quot;&quot;/&gt;</Z>") ==
        "<Z a=\"1\">&lt;M UUID=&quot;A&quot; ZoneName=&quot;D &amp;quot;n&quot;/&gt;</Z>");
  CHECK(all("&lt;M Icon='a\"b' ID=\"c'd\" BootSeq=&apos;7&apos; MyUUID=\"8\"&gt;") ==
        "&lt;M ID=\"c'd\" BootSeq=&apos;7&apos;&gt;");
  // Nothing to drop: no change.
  for (const char *text : {"<a Icon=\"1\"/>", "Icon=&quot;1&quot; &lt;/M&gt; Icon=&quot;1&quot;", "&lt;M Icon /&gt;",
                           "&lt;M Icon=5&gt; a", "&lt;M  a &amp; b&gt;", "a & b &#38; &unknownname; c"})
    CHECK(all(text) == text);
  // A value with no end: the next real tag is not lost.
  CHECK(all("&lt;M Icon=&quot;1</Z><b/>") == "&lt;M</Z><b/>");
  CHECK(all("&lt;M Icon=&quot;1 & 2</Z><b/>") == "&lt;M</Z><b/>");
}

static void test_recorded_filter(const std::string &reply) {
  const Topology want = topology_of(reply);
  const std::string small = filtered(reply, reply.size(), reply.size());
  CHECK(small.size() < reply.size() / 2 && same(topology_of(small), want));
  for (const char *name : {"SoftwareVersion", "MoreInfo", "Icon", "HTSatChanMapSet"})
    CHECK(small.find(name) == std::string::npos);
  // However the network cuts it, the result is the same.
  for (size_t size = 1; size <= 64; size++)
    CHECK(filtered(reply, size, size) == small);
  for (size_t first = 0; first <= 4000; first++)
    if (filtered(reply.substr(0, 4000), first, 4000) != filtered(reply.substr(0, 4000), 4000, 4000)) {
      CHECK(!"the same for each place of the cut");
      break;
    }
}

static void test_recorded(const std::string &dir) {
  std::string s;
  int files = 0;
  if (read_file(dir + "/zgs.xml", s)) {
    files++;
    SoapResult r;
    soap_parse_reply("GetZoneGroupState", 200, s, r);
    Topology t;
    CHECK(r.ok && parse_zone_group_state(r.get("ZoneGroupState"), t));
    CHECK(!t.rooms.empty());
    test_recorded_filter(s);
    for (const auto &room : t.rooms)
      CHECK(!room.uuid.empty() && !room.ip.empty() && !room.name.empty());
  }
  if (read_file(dir + "/alarms.xml", s)) {
    files++;
    SoapResult r;
    soap_parse_reply("ListAlarms", 200, s, r);
    std::vector<Alarm> alarms;
    CHECK(r.ok && parse_alarm_list(r.get("CurrentAlarmList"), alarms));
    for (const auto &a : alarms)
      CHECK(!a.id.empty() && a.start_time.size() == 8 && !a.room_uuid.empty());
  }
  if (read_file(dir + "/favorites.xml", s)) {
    files++;
    SoapResult r;
    soap_parse_reply("Browse", 200, s, r);
    auto favs = parse_didl(r.get("Result"));
    CHECK(r.ok && static_cast<int>(favs.size()) == atoi(r.get("NumberReturned").c_str()));
    int playable = 0, shortcuts = 0;
    for (const auto &f : favs) {
      CHECK(!f.title.empty() && !favorite_queue_uri(f).empty());
      playable += favorite_is_playable(f);
      shortcuts += f.type == "shortcut";
      if (favorite_is_playable(f) && !f.uri.empty())
        CHECK(match_favorite(favs, f.uri, "") == f.id);
    }
    CHECK(playable + shortcuts == static_cast<int>(favs.size()));
    printf("favorites: %d playable, %d shortcut\n", playable, shortcuts);
  }
  if (read_file(dir + "/position.xml", s)) {
    files++;
    SoapResult r;
    soap_parse_reply("GetPositionInfo", 200, s, r);
    CHECK(r.ok && !r.get("Track").empty());
  }
  if (read_file(dir + "/device_description.xml", s)) {
    files++;
    DeviceInfo info;
    CHECK(parse_device_description(s, info));
    CHECK(info.uuid.rfind("RINCON_", 0) == 0 && !info.model.empty() && info.sw_gen > 0);
  }
  if (read_file(dir + "/scpd_avtransport.xml", s)) {
    files++;
    auto actions = parse_scpd_actions(s);
    bool has_play = false;
    for (const auto &a : actions)
      has_play |= a == "Play";
    CHECK(has_play);
  }
  printf("recorded replies: %d files\n", files);
}

int main(int argc, char **argv) {
  test_xml();
  test_soap();
  test_notify();
  test_topology_inline();
  test_zone_group_filter();
  test_favorites_inline();
  test_model();
  test_state_rules();
  test_ssdp_notify();
  for (int i = 1; i < argc; i++)
    test_recorded(argv[i]);
  return test_result();
}
