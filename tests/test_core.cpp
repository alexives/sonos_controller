// Tests of the parsers and of the calls to a speaker. Inline samples and fake
// speakers always run, then the recorded speaker replies in each folder given: fixtures (private data removed) and replies (as
// recorded; they hold household data, so they are not committed).
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "clock.h"
#include "didl.h"
#include "discovery.h"
#include "fake_sonos.h"
#include "favorite_order.h"
#include "gena.h"
#include "http.h"
#include "inputs.h"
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
  CHECK(ev.take_property("GroupVolume") == "40" && ev.property("GroupVolume").empty());
  CHECK(ev.take_property("GroupMute").empty() && ev.property("GroupMute").empty());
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

static void test_gena_client() {
  GenaEvent ev;
  ev.properties = {{"A", "1"}};
  CHECK(ev.property("A") == "1" && ev.property("B").empty());

  // No request goes out in these two.
  GenaClient gena;
  std::string err;
  CHECK(!gena.subscribe("127.0.0.1", Service::AV_TRANSPORT, &err) && err == "NOTIFY server not started");
  CHECK(!gena.subscribe("127.0.0.1", Service::AV_TRANSPORT));
  CHECK(gena.start());
  gena.set_callback_host("0.0.0.0");
  CHECK(!gena.subscribe("127.0.0.1", Service::AV_TRANSPORT, &err) && err == "no local address for 127.0.0.1");
  CHECK(!gena.subscribe("127.0.0.1", Service::AV_TRANSPORT));
  CHECK(gena.count() == 0);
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

static void test_xml_entities() {
  // The last code point of each UTF-8 length, and the first of the next.
  CHECK(xml_unescape("&#127;&#128;") == "\x7F\xC2\x80");
  CHECK(xml_unescape("&#x7FF;&#x800;") == "\xDF\xBF\xE0\xA0\x80");
  CHECK(xml_unescape("&#XFFFF;&#x10000;") == "\xEF\xBF\xBF\xF0\x90\x80\x80");
  CHECK(xml_unescape("&quot;&apos;") == "\"'");
  // What is not a known entity stays as it is.
  CHECK(xml_unescape("a &nbsp; b & c &; d") == "a &nbsp; b & c &; d");
  CHECK(xml_unescape("&amp") == "&amp");
  // The semicolon is at most 10 places after the &.
  CHECK(xml_unescape("&#00000065;") == "A");
  CHECK(xml_unescape("&#000000065;") == "&#000000065;");
  CHECK(xml_unescape("&123456789;&lt;") == "&123456789;<");
}

// A view of the first `n` bytes in a buffer of that size, so that ASan sees a
// read past the end.
struct Cut {
  std::vector<char> bytes;
  Cut(const std::string &s, size_t n) : bytes(s.begin(), s.begin() + n) {}
  std::string_view view() const { return {this->bytes.data(), this->bytes.size()}; }
};

static void test_xml_broken() {
  const std::string doc =
      "<?xml?><!DOCTYPE d></stray><r a = \"1\" b='x&gt;y' junk c d= \"4\" =5 e=6 p:f=\"7\"><!-- <k/> --><![CDATA[a>bcd<k/>]]>"
      "<k>v &amp; w</k ><k/></r>";
  XmlElement e;
  CHECK(xml_first(doc, "r", e));
  CHECK((e.attrs == std::map<std::string, std::string>{{"a", "1"}, {"b", "x>y"}, {"d", "4"}, {"f", "7"}}));
  CHECK(e.attr("none").empty());
  // A comment and a CDATA section hide what is in them.
  size_t pos = 0;
  std::vector<std::string> found;
  XmlElement k;
  while (xml_find(doc, "k", k, pos))
    found.push_back(k.text());
  CHECK((found == std::vector<std::string>{"v & w", ""}));
  CHECK(xml_children(e.inner).size() == 2);

  // Cut off at each byte: the element is there only when its end tag is.
  const size_t complete = doc.size();
  for (size_t n = 0; n <= complete; n++) {
    const Cut cut(doc, n);
    XmlElement got;
    CHECK(xml_first(cut.view(), "r", got) == (n == complete));
    CHECK(xml_text(cut.view(), "r").empty() == (n != complete));
    std::vector<XmlElement> kids = xml_children(cut.view());
    CHECK(kids.size() == (n == complete ? 1u : 0u));
  }

  // Ends in the middle of a tag or of an attribute.
  for (const char *text : {"<", "< a>", "<a b=\"1>", "<a><", "<a></", "<a><b", "<a><b></b>", "<a><!-- </a>",
                           "<a><![CDATA[</a>", "<a><?x </a", "<!-- <a/>", "<![CDATA[<a/>", "<!x <a/",
                           "<a/", "<a x=\"1\"/"}) {
    const std::string s = text;
    const Cut cut(s, s.size());
    XmlElement got;
    CHECK(!xml_first(cut.view(), "a", got));
    CHECK(xml_children(cut.view()).empty());
  }
  // Attributes that stop early give what was complete before.
  for (const char *text : {"<a x=\"1\" y=/>", "<a x=\"1\" y= />", "<a x=\"1\" y />", "<a x=\"1\" y=z/>",
                           "<a x=\"1\" y z\"2\"/>"}) {
    XmlElement got;
    CHECK(xml_first(text, "a", got) && (got.attrs == std::map<std::string, std::string>{{"x", "1"}}));
  }
}

static std::string soap_body(const std::string &action, const std::string &inner) {
  return "<?xml version=\"1.0\"?><s:Envelope><s:Body><u:" + action + "Response xmlns:u=\"x\">" + inner + "</u:" +
         action + "Response></s:Body></s:Envelope>";
}

static std::string fault_body(const std::string &code, const std::string &description) {
  return "<s:Envelope><s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail>"
         "<UPnPError><errorCode>" + code + "</errorCode>" + description +
         "</UPnPError></detail></s:Fault></s:Body></s:Envelope>";
}

static void test_soap_broken() {
  for (Service s : {Service::AV_TRANSPORT, Service::RENDERING_CONTROL, Service::GROUP_RENDERING_CONTROL,
                    Service::CONTENT_DIRECTORY, Service::ALARM_CLOCK, Service::DEVICE_PROPERTIES,
                    Service::ZONE_GROUP_TOPOLOGY})
    CHECK(service_by_name(service_info(s).name) == &service_info(s));
  CHECK(service_by_name("AlarmClock") == &service_info(Service::ALARM_CLOCK));
  CHECK(service_by_name("alarmclock") == nullptr && service_by_name("") == nullptr);

  SoapResult r;
  soap_parse_reply("X", 500, fault_body("402", "<errorDescription>Invalid Args</errorDescription>"), r);
  CHECK(!r.ok && r.http_status == 500 && r.upnp_error == 402 && r.error == "HTTP 500, UPnP error 402: Invalid Args");
  SoapResult plain;
  soap_parse_reply("X", 500, fault_body("701", ""), plain);
  CHECK(plain.error == "HTTP 500, UPnP error 701: UPnPError");
  SoapResult empty;
  soap_parse_reply("X", 404, "", empty);
  CHECK(!empty.ok && empty.http_status == 404 && empty.upnp_error == 0 && empty.error == "HTTP 404");
  // A 200 with the reply of another action, or a good body with a bad status.
  SoapResult other;
  soap_parse_reply("GetMute", 200, soap_body("GetVolume", "<CurrentVolume>1</CurrentVolume>"), other);
  CHECK(!other.ok && other.out.empty() && other.error == "HTTP 200");
  SoapResult status;
  soap_parse_reply("GetVolume", 500, soap_body("GetVolume", "<CurrentVolume>1</CurrentVolume>"), status);
  CHECK(!status.ok && status.out.empty() && status.get("CurrentVolume").empty());

  // A good reply, cut off at each byte.
  const std::string good = soap_body("Get", "<A>1</A><B>x &amp; y</B><C/>");
  const size_t complete = good.find("</u:GetResponse>") + std::string("</u:GetResponse>").size();
  for (size_t n = 0; n <= good.size(); n++) {
    SoapResult got;
    soap_parse_reply("Get", 200, good.substr(0, n), got);
    CHECK(got.ok == (n >= complete));
    if (got.ok)
      CHECK(got.out.size() == 3 && got.get("A") == "1" && got.get("B") == "x & y" && got.get("C").empty());
    else
      CHECK(got.out.empty() && got.error == "HTTP 200");
  }
  // A fault, cut off at each byte: never part of an error code.
  const std::string fault = fault_body("800", "");
  for (size_t n = 0; n <= fault.size(); n++) {
    SoapResult got;
    soap_parse_reply("Get", 500, fault.substr(0, n), got);
    CHECK(!got.ok && (got.upnp_error == 0 || got.upnp_error == 800));
    CHECK(got.upnp_error == (n >= fault.find("</errorCode>") + 12 ? 800 : 0));
  }
}

static void test_didl_broken() {
  const std::string didl =
      "<DIDL-Lite><item id=\"i\" parentID=\"p\"><dc:title>T &amp; U</dc:title><upnp:class>c</upnp:class>"
      "<res protocolInfo=\"pi\">u:1</res><r:resMD>&lt;x/&gt;</r:resMD><upnp:albumArtURI>/a</upnp:albumArtURI>"
      "<r:description>d</r:description><r:type>t</r:type><dc:creator>cr</dc:creator><upnp:album>al</upnp:album>"
      "<r:streamContent>sc</r:streamContent><r:radioShowMd>rs</r:radioShowMd><other>o</other></item>"
      "<desc>not an item</desc><container id=\"j\"/></DIDL-Lite>";
  auto items = parse_didl(didl);
  CHECK(items.size() == 2);
  const DidlItem &i = items[0];
  CHECK(i.id == "i" && i.parent_id == "p" && i.title == "T & U" && i.upnp_class == "c" && i.uri == "u:1");
  CHECK(i.protocol_info == "pi" && i.res_md == "<x/>" && i.album_art == "/a" && i.description == "d");
  CHECK(i.type == "t" && i.creator == "cr" && i.album == "al" && i.stream_content == "sc" && i.radio_show == "rs");
  CHECK(items[1].id == "j" && items[1].title.empty() && items[1].uri.empty());
  // Without the DIDL-Lite element around them, the items are still read.
  CHECK(parse_didl("<item id=\"k\"/>").size() == 1);
  for (size_t n = 0; n < didl.size(); n++)
    CHECK(parse_didl(didl.substr(0, n)).empty());

  for (const char *uri : {"x-sonosapi-stream:", "x-sonosapi-radio:", "x-rincon-mp3radio:", "aac:", "hls-radio:",
                          "x-sonosapi-hls:", "x-rincon-stream:", "x-sonos-htastream:", "x-sonosapi-hls-static:"}) {
    DidlItem f;
    f.uri = std::string(uri) + "1";
    CHECK(favorite_plays_direct(f));
    f.uri = "x-other:" + f.uri;
    CHECK(!favorite_plays_direct(f));
  }
  for (const char *cls : {"object.item.audioItem.audioBook", "object.item.audioItem.audioBroadcast"}) {
    DidlItem f;
    f.res_md = std::string("<upnp:class>") + cls + "</upnp:class>";
    CHECK(favorite_plays_direct(f));
  }
}

static const char *const ALARM_LIST =
    "<Alarms><Other ID=\"0\"/><Alarm ID=\"5\" StartTime=\"07:15:00\" Duration=\"01:00:00\" Recurrence=\"ON_135\" "
    "Enabled=\"1\" RoomUUID=\"RINCON_A\" ProgramURI=\"x-rincon-buzzer:0\" ProgramMetaData=\"&lt;m/&gt;\" "
    "PlayMode=\"SHUFFLE\" Volume=\"25\" IncludeLinkedZones=\"1\"/><Alarm ID=\"6\"/></Alarms>";

static void test_parsers_cut() {
  std::vector<Alarm> alarms;
  const std::string list = ALARM_LIST;
  CHECK(parse_alarm_list(list, alarms) && alarms.size() == 2);
  const Alarm &a = alarms[0];
  CHECK(a.id == "5" && a.start_time == "07:15:00" && a.duration == "01:00:00" && a.recurrence == "ON_135");
  CHECK(a.enabled && a.room_uuid == "RINCON_A" && a.program_uri == "x-rincon-buzzer:0");
  CHECK(a.program_metadata == "<m/>" && a.play_mode == "SHUFFLE" && a.volume == 25 && a.include_linked_zones);
  CHECK(alarms[1].id == "6" && !alarms[1].enabled && alarms[1].volume == 0 && !alarms[1].include_linked_zones);
  // A list that is cut off empties what the caller had.
  for (size_t n = 0; n < list.size(); n++) {
    std::vector<Alarm> got(1);
    CHECK(!parse_alarm_list(list.substr(0, n), got) && got.empty());
  }
  CHECK(parse_alarm_list("<Alarms/>", alarms) && alarms.empty());

  const std::string scpd =
      "<scpd><actionList><action><name>Play</name><argumentList><argument><name>InstanceID</name></argument>"
      "</argumentList></action><other><name>No</name></other><action><name>Stop</name></action></actionList></scpd>";
  CHECK((parse_scpd_actions(scpd) == std::vector<std::string>{"Play", "Stop"}));
  for (size_t n = 0; n < scpd.find("</actionList>") + 13; n++)
    CHECK(parse_scpd_actions(scpd.substr(0, n)).empty());

  const std::string zgs =
      "<ZoneGroups><Other><ZoneGroupMember UUID=\"Q\"/></Other><ZoneGroup Coordinator=\"A\" ID=\"A:1\"><Other UUID=\"X\"/>"
      "<ZoneGroupMember UUID=\"B\" Location=\"nonsense\"><Other UUID=\"Y\"/></ZoneGroupMember>"
      "<ZoneGroupMember UUID=\"A\" BootSeq=\"9\"/></ZoneGroup></ZoneGroups>";
  Topology t;
  CHECK(parse_zone_group_state(zgs, t));
  CHECK(t.rooms.size() == 2 && t.hidden.empty() && t.groups.size() == 1);
  CHECK((t.groups[0].members == std::vector<std::string>{"A", "B"}));
  CHECK(t.room("B")->ip.empty() && t.room("B")->satellites.empty() && !t.room("B")->is_coordinator());
  CHECK(t.room("A")->boot_seq == "9" && t.room("A")->group_id == "A:1" && t.room("A")->is_coordinator());
  CHECK(t.group_of("B") == &t.groups[0] && t.group_of("Y") == nullptr && t.room("X") == nullptr);
  // A list that is cut off is refused, and empties what the caller had.
  for (size_t n = 0; n < zgs.size(); n++) {
    Topology got = t;
    CHECK(!parse_zone_group_state(zgs.substr(0, n), got) && got.rooms.empty() && got.groups.empty());
  }
}

static void test_model_edges() {
  CHECK(std::string(play_state_name(PlayState::STOPPED)) == "stopped");
  CHECK(std::string(play_state_name(PlayState::PLAYING)) == "playing");
  CHECK(std::string(play_state_name(PlayState::PAUSED)) == "paused");
  CHECK(std::string(play_state_name(PlayState::TRANSITIONING)) == "transitioning");
  CHECK(std::string(play_state_name(PlayState::UNKNOWN)) == "unknown");
  CHECK(std::string(source_name(Source::QUEUE)) == "queue");
  CHECK(std::string(source_name(Source::STREAM)) == "stream");
  CHECK(std::string(source_name(Source::LINE_IN)) == "line-in");
  CHECK(std::string(source_name(Source::TV)) == "tv");
  CHECK(std::string(source_name(Source::NONE)) == "none");
  CHECK(std::string(repeat_name(Repeat::ALL)) == "all");
  CHECK(std::string(repeat_name(Repeat::ONE)) == "one");
  CHECK(std::string(repeat_name(Repeat::OFF)) == "off");
  CHECK(parse_play_state("PAUSED") == PlayState::PAUSED);
  CHECK(parse_play_state("STOPPED") == PlayState::STOPPED);
  CHECK(parse_play_state("NO_MEDIA_PRESENT") == PlayState::STOPPED);
  CHECK(parse_play_state("") == PlayState::UNKNOWN);
  TransportActions seek = parse_transport_actions("Seek");
  CHECK(seek.seek && !seek.play);

  // UTF-8 of each length, then names that end in the middle of a character.
  CHECK(strip_emoji("\xC3\xA9 \xE2\x98\x95 b") == "\xC3\xA9 b");           // é ☕
  CHECK(strip_emoji("a \xE2\x8C\x9A \xE2\xAD\x90 b") == "a b");            // ⌚ ⭐
  CHECK(strip_emoji("1\xEF\xB8\x8F\xE2\x83\xA3") == "1");                  // keycap
  CHECK(strip_emoji("a\xF3\xA0\x81\xA7\xE2\x80\x8D" "b") == "ab");         // tag, joiner
  CHECK(strip_emoji("\tDen\t") == "Den");
  CHECK(strip_emoji("   ") == "   ");
  const std::string name = "A\xC3\xA9\xE2\x80\x99\xF0\x9F\x8D\xBA";
  CHECK(strip_emoji(name) == "A\xC3\xA9\xE2\x80\x99");
  for (size_t n = 1; n < name.size(); n++)
    CHECK(strip_emoji(name.substr(0, n)) == name.substr(0, std::min<size_t>(n, 6)) + (n > 6 ? name.substr(6, n - 6) : ""));

  CHECK(absolute_art_url("a.jpg", "10.0.0.1") == "http://10.0.0.1:1400/a.jpg");
  CHECK(absolute_art_url("/a.jpg", "").empty());
  CHECK(absolute_art_url("http://x/a.jpg", "") == "http://x/a.jpg");

  State s;
  CHECK(s.room("A") == nullptr && s.group("A") == nullptr && s.group_of_room("A") == nullptr);
  CHECK(s.favorite("A") == nullptr && s.favorites_for("A").empty());
  CHECK(!s.eligibility("A", "B").listed && s.eligibility("A", "B").reason == JoinReason::UNKNOWN);
  RoomState room;
  room.uuid = "A";
  room.household_id = "H";
  s.rooms = {room};
  CHECK(s.eligibility("A", "B").reason == JoinReason::UNKNOWN);  // no such group
  GroupState g;
  g.coordinator = "C";
  g.household_id = "H";
  g.display_name = "Gone";
  g.members = {"C"};
  s.groups = {g};
  CHECK(s.group("C") == &s.groups[0] && s.room("A") == &s.rooms[0]);
  Eligibility ok = s.eligibility("A", "C");
  CHECK(ok.listed && ok.can_join && ok.reason == JoinReason::OK && ok.text.empty());
  s.rooms[0].hidden = true;
  CHECK(s.eligibility("A", "C").reason == JoinReason::HIDDEN);
  s.rooms[0].hidden = false;
  s.rooms[0].household_id = "H2";
  CHECK(s.eligibility("A", "C").text == "Cannot group with Gone");  // the coordinator is not a room
  Favorite f;
  f.id = "FV:2/1";
  s.favorites = {f};
  CHECK(s.favorite("FV:2/1") == s.favorites.begin() && s.favorite("FV:2/2") == nullptr);

  // A member that is not a room sorts by its uuid; the same label too.
  RoomState one, two;
  one.uuid = "R2";
  two.uuid = "R1";
  one.label = two.label = "Same";
  GroupState m;
  m.coordinator = "Z";
  m.members = {"R2", "Z", "zz", "R1"};
  order_members(m, {one, two});
  CHECK((m.members == std::vector<std::string>{"Z", "R1", "R2", "zz"}));
  CHECK(m.display_name == "Z + 3");
}

// ---- Calls to a speaker ----

static const std::string IP = "10.0.0.1";

// A speaker that gives the reply that a test asks for, and keeps each request.
struct Scripted {
  struct Seen {
    std::string path, action, args;  // args: what is between the action's tags
  };
  std::function<std::string(const Seen &)> reply;  // the whole HTTP reply
  std::vector<Seen> seen;                          // read between calls only
  std::mutex lock;
  uint16_t port = 0;
  int fd;
  std::thread thread;

  static std::string http(int status, const std::string &body) {
    return "HTTP/1.1 " + std::to_string(status) + " X\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\n\r\n" + body;
  }
  static std::string ok(const Seen &rq, const std::string &inner) { return http(200, soap_body(rq.action, inner)); }

  Scripted() : fd(fake::listen_local(port)) {
    this->reply = [](const Seen &rq) { return ok(rq, ""); };
    this->thread = std::thread([this] { this->serve(); });
    set_http_route_for_test([p = this->port](std::string &host, uint16_t &port) {
      const bool known = host == IP;
      host = "127.0.0.1";
      port = p;
      return known;
    });
  }
  ~Scripted() {
    set_http_route_for_test(nullptr);
    ::shutdown(this->fd, SHUT_RDWR);
    const int wake = fake::connect_local(this->port);  // shutdown() does not end accept() on a Mac
    if (wake >= 0)
      ::close(wake);
    this->thread.join();
    ::close(this->fd);
  }
  void serve() {
    while (true) {
      const int client = ::accept(this->fd, nullptr, nullptr);
      if (client < 0)
        return;
      std::string in;
      size_t head = std::string::npos, length = 0;
      char buf[2048];
      while (head == std::string::npos || in.size() < head + 4 + length) {
        const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0)
          break;
        in.append(buf, static_cast<size_t>(n));
        if (head == std::string::npos && (head = in.find("\r\n\r\n")) != std::string::npos) {
          const size_t at = in.find("Content-Length: ");
          if (at < head)
            length = static_cast<size_t>(atoi(in.c_str() + at + 16));
        }
      }
      if (in.empty()) {  // the wake-up
        ::close(client);
        return;
      }
      Seen rq;
      rq.path = in.substr(in.find(' ') + 1, in.find(" HTTP/") - in.find(' ') - 1);
      const size_t hash = in.find('#');
      if (hash != std::string::npos)
        rq.action = in.substr(hash + 1, in.find('"', hash) - hash - 1);
      XmlElement el;
      const std::string body = head == std::string::npos ? "" : in.substr(head + 4);  // el.inner points into it
      if (!rq.action.empty() && xml_first(body, rq.action, el))
        rq.args = std::string(el.inner);
      std::string out;
      {
        std::lock_guard<std::mutex> g(this->lock);
        this->seen.push_back(rq);
        out = this->reply(rq);
      }
      fake::send_text(client, out);
      ::close(client);
    }
  }
};

static void test_commands() {
  Scripted sp;
  const std::string av = "/MediaRenderer/AVTransport/Control";
  const std::string rc = "/MediaRenderer/RenderingControl/Control";
  const std::string grc = "/MediaRenderer/GroupRenderingControl/Control";
  const std::string i = "<InstanceID>0</InstanceID>";
  const std::string master = i + "<Channel>Master</Channel>";
  Alarm alarm;
  alarm.id = "5";
  alarm.start_time = "07:15:00";
  alarm.duration = "01:00:00";
  alarm.recurrence = "DAILY";
  alarm.enabled = true;
  alarm.room_uuid = "RINCON_A";
  alarm.program_uri = "x-rincon-buzzer:0";
  alarm.program_metadata = "<m/>";
  alarm.play_mode = "NORMAL";
  alarm.volume = 25;
  const std::string alarm_args =
      "<ID>5</ID><StartLocalTime>07:15:00</StartLocalTime><Duration>01:00:00</Duration><Recurrence>DAILY</Recurrence>"
      "<Enabled>1</Enabled><RoomUUID>RINCON_A</RoomUUID><ProgramURI>x-rincon-buzzer:0</ProgramURI>"
      "<ProgramMetaData>&lt;m/&gt;</ProgramMetaData><PlayMode>NORMAL</PlayMode><Volume>25</Volume>"
      "<IncludeLinkedZones>0</IncludeLinkedZones>";

  struct Command {
    std::function<bool(std::string *)> run;
    std::string path, action, args;
  };
  const std::vector<Command> commands = {
      {[](std::string *e) { return join_group(IP, "RINCON_B", e); }, av, "SetAVTransportURI",
       i + "<CurrentURI>x-rincon:RINCON_B</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>"},
      {[](std::string *e) { return leave_group(IP, e); }, av, "BecomeCoordinatorOfStandaloneGroup", i},
      {[](std::string *e) { return play(IP, e); }, av, "Play", i + "<Speed>1</Speed>"},
      {[](std::string *e) { return pause(IP, e); }, av, "Pause", i},
      {[](std::string *e) { return stop(IP, e); }, av, "Stop", i},
      {[](std::string *e) { return next_track(IP, e); }, av, "Next", i},
      {[](std::string *e) { return previous_track(IP, e); }, av, "Previous", i},
      {[](std::string *e) { return seek(IP, "0:01:02", e); }, av, "Seek",
       i + "<Unit>REL_TIME</Unit><Target>0:01:02</Target>"},
      {[](std::string *e) { return snapshot_group_volume(IP, e); }, grc, "SnapshotGroupVolume", i},
      {[](std::string *e) { return set_group_volume(IP, 101, e); }, grc, "SetGroupVolume",
       i + "<DesiredVolume>100</DesiredVolume>"},
      {[](std::string *e) { return set_group_volume(IP, -1, e); }, grc, "SetGroupVolume",
       i + "<DesiredVolume>0</DesiredVolume>"},
      {[](std::string *e) { return set_group_mute(IP, true, e); }, grc, "SetGroupMute",
       i + "<DesiredMute>1</DesiredMute>"},
      {[](std::string *e) { return set_group_mute(IP, false, e); }, grc, "SetGroupMute",
       i + "<DesiredMute>0</DesiredMute>"},
      {[](std::string *e) { return set_volume(IP, 101, e); }, rc, "SetVolume",
       master + "<DesiredVolume>100</DesiredVolume>"},
      {[](std::string *e) { return set_volume(IP, -1, e); }, rc, "SetVolume",
       master + "<DesiredVolume>0</DesiredVolume>"},
      {[](std::string *e) { return set_mute(IP, true, e); }, rc, "SetMute", master + "<DesiredMute>1</DesiredMute>"},
      {[](std::string *e) { return set_mute(IP, false, e); }, rc, "SetMute", master + "<DesiredMute>0</DesiredMute>"},
      {[](std::string *e) { return snooze_alarm(IP, "00:10:00", e); }, av, "SnoozeAlarm",
       i + "<Duration>00:10:00</Duration>"},
      {[&](std::string *e) { return update_alarm(IP, alarm, e); }, "/AlarmClock/Control", "UpdateAlarm", alarm_args},
      {[](std::string *e) { return set_crossfade_mode(IP, true, e); }, av, "SetCrossfadeMode",
       i + "<CrossfadeMode>1</CrossfadeMode>"},
      {[](std::string *e) { return set_crossfade_mode(IP, false, e); }, av, "SetCrossfadeMode",
       i + "<CrossfadeMode>0</CrossfadeMode>"},
      {[](std::string *e) { return set_play_mode(IP, "SHUFFLE", e); }, av, "SetPlayMode",
       i + "<NewPlayMode>SHUFFLE</NewPlayMode>"},
      {[](std::string *e) { return set_sleep_timer(IP, "01:00:00", e); }, av, "ConfigureSleepTimer",
       i + "<NewSleepTimerDuration>01:00:00</NewSleepTimerDuration>"},
      {[](std::string *e) { return set_eq(IP, "DialogLevel", -2, e); }, rc, "SetEQ",
       i + "<EQType>DialogLevel</EQType><DesiredValue>-2</DesiredValue>"},
  };
  for (const Command &c : commands) {
    sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
    sp.seen.clear();
    std::string error = "none";
    CHECK(c.run(&error) && error == "none");
    CHECK(sp.seen.size() == 1 && sp.seen[0].path == c.path && sp.seen[0].action == c.action);
    CHECK(!sp.seen.empty() && sp.seen[0].args == c.args);
    sp.reply = [](const Scripted::Seen &) { return Scripted::http(500, fault_body("701", "")); };
    CHECK(!c.run(&error) && error == c.action + ": HTTP 500, UPnP error 701: UPnPError");
    CHECK(!c.run(nullptr));
  }
  // The other value of each switch of an alarm.
  alarm.enabled = false;
  alarm.include_linked_zones = true;
  sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
  CHECK(update_alarm(IP, alarm));
  CHECK(sp.seen.back().args.find("<Enabled>0</Enabled>") != std::string::npos);
  CHECK(sp.seen.back().args.find("<IncludeLinkedZones>1</IncludeLinkedZones>") != std::string::npos);
}

// Each read call: what it gets from a reply, from a reply with no fields,
// from an error, and that an error leaves the caller's value as it was.
static std::string member(const std::string &uuid, const std::string &name, const std::string &more = "",
                          const std::string &inner = "");

static void test_reads() {
  Scripted sp;
  const std::string meta = "<TrackMetaData>&lt;item id=\"1\"&gt;&lt;dc:title&gt;Song&lt;/dc:title&gt;&lt;/item&gt;"
                           "</TrackMetaData>";
  const std::string reply =
      "<CurrentHouseholdID>Sonos_H</CurrentHouseholdID><CurrentTransportState>PLAYING</CurrentTransportState>"
      "<CurrentTransportStatus>OK</CurrentTransportStatus><Track>3</Track><TrackDuration>0:03:21</TrackDuration>"
      "<RelTime>0:00:05</RelTime><TrackURI>x:1</TrackURI>" + meta +
      "<CurrentURI>x-rincon:RINCON_B</CurrentURI><CurrentURIMetaData>NOT_IMPLEMENTED</CurrentURIMetaData>"
      "<CurrentVolume>37</CurrentVolume><CurrentMute>1</CurrentMute><CurrentFixed>1</CurrentFixed>"
      "<Actions>Play, Stop</Actions><CrossfadeMode>1</CrossfadeMode><PlayMode>SHUFFLE</PlayMode>"
      "<RemainingSleepTimerDuration>00:09:00</RemainingSleepTimerDuration><CurrentValue>-4</CurrentValue>"
      "<AlarmID>5</AlarmID><GroupID>G:1</GroupID><LoggedStartTime>07:00:00</LoggedStartTime>";

  std::string household = "old", actions = "old", mode = "old", timer = "old";
  TransportInfo transport;
  PositionInfo position;
  MediaInfo media;
  int group_volume = -1, volume = -1, eq = 99;
  bool group_mute = false, mute = false, fixed = false, crossfade = false;
  struct Read {
    std::string action;
    std::function<bool(std::string *)> run;
  };
  const std::vector<Read> reads = {
      {"GetHouseholdID", [&](std::string *e) { return get_household_id(IP, household, e); }},
      {"GetTransportInfo", [&](std::string *e) { return get_transport_info(IP, transport, e); }},
      {"GetPositionInfo", [&](std::string *e) { return get_position_info(IP, position, e); }},
      {"GetMediaInfo", [&](std::string *e) { return get_media_info(IP, media, e); }},
      {"GetGroupVolume", [&](std::string *e) { return get_group_volume(IP, group_volume, e); }},
      {"GetGroupMute", [&](std::string *e) { return get_group_mute(IP, group_mute, e); }},
      {"GetVolume", [&](std::string *e) { return get_volume(IP, volume, e); }},
      {"GetMute", [&](std::string *e) { return get_mute(IP, mute, e); }},
      {"GetOutputFixed", [&](std::string *e) { return get_output_fixed(IP, fixed, e); }},
      {"GetCurrentTransportActions", [&](std::string *e) { return get_transport_actions(IP, actions, e); }},
      {"GetCrossfadeMode", [&](std::string *e) { return get_crossfade_mode(IP, crossfade, e); }},
      {"GetTransportSettings", [&](std::string *e) { return get_play_mode(IP, mode, e); }},
      {"GetRemainingSleepTimerDuration", [&](std::string *e) { return get_sleep_timer(IP, timer, e); }},
      {"GetEQ", [&](std::string *e) { return get_eq(IP, "NightMode", eq, e); }},
  };

  // Errors first: every value stays as it was.
  const std::string cut = Scripted::http(200, soap_body("X", reply));
  const std::vector<std::pair<std::string, std::string>> bad = {
      {Scripted::http(500, fault_body("402", "")), "HTTP 500, UPnP error 402: UPnPError"},
      {cut.substr(0, cut.size() / 2), "body cut short"},
      {Scripted::http(200, "<html>not SOAP</html>"), "HTTP 200"},
  };
  for (const auto &b : bad) {
    sp.reply = [&b](const Scripted::Seen &) { return b.first; };
    for (const Read &r : reads) {
      std::string error;
      CHECK(!r.run(&error) && error == r.action + ": " + b.second);
      CHECK(!r.run(nullptr));
    }
    CHECK(household == "old" && actions == "old" && mode == "old" && timer == "old" && transport.state.empty());
    CHECK(position.track == 0 && media.uri.empty() && group_volume == -1 && volume == -1 && eq == 99);
    CHECK(!group_mute && !mute && !fixed && !crossfade);
  }

  sp.reply = [&reply](const Scripted::Seen &rq) { return Scripted::ok(rq, reply); };
  sp.seen.clear();
  for (const Read &r : reads) {
    std::string error;
    CHECK(r.run(&error) && error.empty());
    CHECK(sp.seen.back().action == r.action);
  }
  CHECK(sp.seen.back().args == "<InstanceID>0</InstanceID><EQType>NightMode</EQType>");
  CHECK(household == "Sonos_H" && transport.state == "PLAYING" && transport.status == "OK");
  CHECK(position.track == 3 && position.duration == "0:03:21" && position.rel_time == "0:00:05");
  CHECK(position.uri == "x:1" && position.meta.id == "1" && position.meta.title == "Song");
  CHECK(media.uri == "x-rincon:RINCON_B" && media.meta.id.empty() && media.meta.title.empty());
  CHECK(group_volume == 37 && volume == 37 && group_mute && mute && fixed && crossfade);
  CHECK(actions == "Play, Stop" && mode == "SHUFFLE" && timer == "00:09:00" && eq == -4);

  // A reply with no fields: the call succeeds, and every value is empty.
  sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
  for (const Read &r : reads)
    CHECK(r.run(nullptr));
  CHECK(household.empty() && transport.state.empty() && transport.status.empty() && actions.empty());
  CHECK(position.track == 0 && position.uri.empty() && position.meta.title.empty() && media.uri.empty());
  CHECK(group_volume == 0 && volume == 0 && eq == 0 && !group_mute && !mute && !fixed && !crossfade);
  CHECK(mode.empty() && timer.empty());

  // Metadata that holds no item.
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<TrackMetaData>&lt;DIDL-Lite&gt;&lt;/DIDL-Lite&gt;</TrackMetaData>");
  };
  position.meta.title = "old";
  CHECK(get_position_info(IP, position) && position.meta.title.empty());

  // The running alarm: error 800 means that none runs.
  RunningAlarm running;
  std::string error;
  sp.reply = [&reply](const Scripted::Seen &rq) { return Scripted::ok(rq, reply); };
  CHECK(get_running_alarm(IP, running) && running.running && running.alarm_id == "5" && running.group_id == "G:1" &&
        running.logged_start_time == "07:00:00");
  sp.reply = [](const Scripted::Seen &) { return Scripted::http(500, fault_body("800", "")); };
  CHECK(get_running_alarm(IP, running, &error) && !running.running && running.alarm_id.empty() && error.empty());
  sp.reply = [](const Scripted::Seen &) { return Scripted::http(500, fault_body("801", "")); };
  CHECK(!get_running_alarm(IP, running, &error) && !running.running &&
        error == "GetRunningAlarmProperties: HTTP 500, UPnP error 801: UPnPError");
  CHECK(!get_running_alarm(IP, running));

  // The room list.
  Topology t;
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<ZoneGroupState>&lt;ZoneGroups&gt;&lt;/ZoneGroups&gt;</ZoneGroupState>");
  };
  CHECK(get_zone_group_state(IP, t, &error) && t.rooms.empty());
  sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
  CHECK(!get_zone_group_state(IP, t, &error) && error == "GetZoneGroupState: no ZoneGroups in reply");
  CHECK(!get_zone_group_state(IP, t));
  sp.reply = [](const Scripted::Seen &) { return Scripted::http(500, fault_body("501", "")); };
  CHECK(!get_zone_group_state(IP, t, &error) && error == "GetZoneGroupState: HTTP 500, UPnP error 501: UPnPError");
  CHECK(!get_zone_group_state(IP, t));

  // The same through the reader of one room.
  auto reader = [] { return std::make_shared<RoomListReader>(RoomListReader::Options{"RIN_A", false, nullptr, nullptr}); };
  CHECK(!get_zone_group_state(IP, reader(), &error) &&
        error == "GetZoneGroupState: HTTP 500, UPnP error 501: UPnPError");
  sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
  CHECK(!get_zone_group_state(IP, reader(), &error) && error == "GetZoneGroupState: no ZoneGroups in reply");
  CHECK(!get_zone_group_state("10.9.9.9", reader(), &error) && error.rfind("GetZoneGroupState: ", 0) == 0);
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<ZoneGroupState>" +
                                xml_escape("<ZoneGroups><ZoneGroup Coordinator=\"RIN_A\">" + member("RIN_A", "A") +
                                           "</ZoneGroup></ZoneGroups>") +
                                "</ZoneGroupState>");
  };
  auto one = reader();
  CHECK(get_zone_group_state(IP, one) && one->host == "RIN_A" && one->list.rooms.size() == 1);

  // A household ID that no real speaker has.
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<CurrentHouseholdID>" + std::string(253, 'h') + "</CurrentHouseholdID>");
  };
  CHECK(get_household_id(IP, household, &error) && household.size() == 253);
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<CurrentHouseholdID>" + std::string(254, 'x') + "</CurrentHouseholdID>");
  };
  CHECK(!get_household_id(IP, household, &error) && household[0] == 'h' && error == "GetHouseholdID: the ID is too long");
  CHECK(!get_household_id(IP, household));

  // The alarm list.
  Alarms alarms;
  sp.reply = [](const Scripted::Seen &rq) {
    return Scripted::ok(rq, "<CurrentAlarmList>" + xml_escape(ALARM_LIST) +
                                "</CurrentAlarmList><CurrentAlarmListVersion>RINCON_A:7</CurrentAlarmListVersion>");
  };
  CHECK(list_alarms(IP, alarms) && alarms.version == "RINCON_A:7" && alarms.items.size() == 2);
  // All fields: update_alarm() sends them back.
  CHECK(!alarms.items[0].program_uri.empty() && !alarms.items[0].duration.empty());
  Alarms times;
  CHECK(list_alarm_times(IP, times) && times.version == "RINCON_A:7" && times.items.size() == 2);
  for (size_t i = 0; i < 2; i++) {
    const Alarm &x = times.items[i], &y = alarms.items[i];
    CHECK(x.id == y.id && x.start_time == y.start_time && x.room_uuid == y.room_uuid && !x.id.empty());
    CHECK(x.program_uri.empty() && x.program_metadata.empty() && x.duration.empty());
  }
  sp.reply = [](const Scripted::Seen &rq) { return Scripted::ok(rq, ""); };
  CHECK(!list_alarms(IP, alarms, &error) && error == "ListAlarms: no Alarms in reply" && alarms.items.empty());
  CHECK(!list_alarms(IP, alarms));
  sp.reply = [](const Scripted::Seen &) { return Scripted::http(500, fault_body("501", "")); };
  CHECK(!list_alarms(IP, alarms, &error) && error == "ListAlarms: HTTP 500, UPnP error 501: UPnPError");

  // The service description: a plain GET.
  std::vector<std::string> names = {"old"};
  sp.reply = [](const Scripted::Seen &) { return Scripted::http(404, "no"); };
  CHECK(!get_actions(IP, Service::ALARM_CLOCK, names, &error) && error == "HTTP 404");
  CHECK(!get_actions(IP, Service::ALARM_CLOCK, names) && names.size() == 1);
  sp.reply = [](const Scripted::Seen &) {
    return Scripted::http(200, "<actionList><action><name>ListAlarms</name></action></actionList>");
  };
  CHECK(get_actions(IP, Service::ALARM_CLOCK, names) && (names == std::vector<std::string>{"ListAlarms"}));
  CHECK(sp.seen.back().path == "/xml/AlarmClock1.xml");
  CHECK(!get_actions("10.9.9.9", Service::ALARM_CLOCK, names, &error) && !error.empty() && names.size() == 1);
}

// The favorites are read in pages. The numbers in the reply decide the next
// page.
static void test_favorite_pages() {
  Scripted sp;
  // One item in each reply, with the given numbers; an error after 20 calls.
  auto pages = [&sp](std::function<std::string(int call)> numbers) {
    sp.seen.clear();
    sp.reply = [&sp, numbers](const Scripted::Seen &rq) {
      const int call = static_cast<int>(sp.seen.size()) - 1;
      if (call >= 20)
        return Scripted::http(500, fault_body("501", ""));
      return Scripted::ok(rq, "<Result>&lt;item id=\"" + std::to_string(call) + "\"/&gt;</Result>" + numbers(call));
    };
  };
  auto numbers = [](const std::string &returned, const std::string &total, const std::string &update = "1") {
    return "<NumberReturned>" + returned + "</NumberReturned><TotalMatches>" + total + "</TotalMatches><UpdateID>" +
           update + "</UpdateID>";
  };
  Favorites f;
  auto ids = [&f] {
    std::string s;
    for (const auto &i : f.items)
      s += i.id + " ";
    return s;
  };

  pages([&](int) { return numbers("1", "3"); });
  CHECK(browse_favorites(IP, f) && ids() == "0 1 2 " && f.total == 3 && f.update_id == "1");
  CHECK(sp.seen.size() == 3 && sp.seen[2].args.find("<StartingIndex>2</StartingIndex>") != std::string::npos);
  for (const char *returned : {"0", "-1", "-2147483648", "", "junk"}) {
    pages([&](int) { return numbers(returned, "10"); });
    CHECK(browse_favorites(IP, f) && ids() == "0 " && sp.seen.size() == 1);
  }
  // No more than 1000 are asked for, however many the reply announces.
  for (const char *returned : {"500", "2147483647"}) {
    pages([&](int) { return numbers(returned, "2147483647"); });
    CHECK(browse_favorites(IP, f) && sp.seen.size() == (std::string(returned) == "500" ? 2u : 1u));
  }
  // The largest count, on a page after the first.
  pages([&](int call) { return numbers(call == 0 ? "1" : "2147483647", "2147483647"); });
  CHECK(browse_favorites(IP, f) && sp.seen.size() == 2);
  pages([&](int) { return numbers("999", "2000"); });
  CHECK(browse_favorites(IP, f) && sp.seen.size() == 2);
  // The list changes once: the read starts over, and the caller has one copy.
  pages([&](int call) { return numbers("1", "2", call == 0 ? "1" : "2"); });
  CHECK(browse_favorites(IP, f) && ids() == "2 3 " && f.update_id == "2" && sp.seen.size() == 4);
  // It changes at each page: the read ends after 3 new starts.
  pages([&](int call) { return numbers("1", "2", std::to_string(call)); });
  CHECK(browse_favorites(IP, f) && ids() == "6 7 " && sp.seen.size() == 8);
  // The caller looks at the first page only.
  pages([&](int) { return numbers("1", "3", "7"); });
  int items = 0, all = 0;
  std::string id;
  auto look = [&](bool on) {
    return browse_favorites(IP, [&](int, DidlItem &&) { items++; }, nullptr, nullptr, nullptr,
                            [&, on](int total, const std::string &update) {
                              all += total;
                              id = update;
                              return on;
                            });
  };
  CHECK(look(false) && items == 0 && all == 3 && id == "7" && sp.seen.size() == 1);
  CHECK(look(true) && items == 3 && all == 6 && sp.seen.size() == 4);
  // A list with no end, one favorite in each page: the read gives up.
  sp.reply = [&](const Scripted::Seen &rq) { return Scripted::ok(rq, numbers("1", "1000")); };
  std::string endless;
  sp.seen.clear();
  CHECK(!browse_favorites(IP, f, &endless) && sp.seen.size() == 250 && endless == "Browse: the list does not end");
  // 1000 favorites in full pages are read to the end.
  sp.reply = [&](const Scripted::Seen &rq) { return Scripted::ok(rq, numbers("5", "1000")); };
  sp.seen.clear();
  CHECK(browse_favorites(IP, f) && sp.seen.size() == 200);
  // Slow pages: a large list that ends within 30 s, and one that does not.
  static std::atomic<int64_t> now{0};
  now = 0;
  clock_for_test = [] { return now.load(); };
  for (int page_ms : {149, 1000}) {
    sp.reply = [&](const Scripted::Seen &rq) {
      now += page_ms;
      return Scripted::ok(rq, numbers("5", "1000"));
    };
    sp.seen.clear();
    CHECK(browse_favorites(IP, f, &endless) == (page_ms == 149) && sp.seen.size() == (page_ms == 149 ? 200u : 30u));
  }
  clock_for_test = nullptr;
  // A failed page.
  pages([&](int) { return numbers("1", "100"); });
  std::string error;
  int total = -1;
  CHECK(!browse_favorites(IP, [](int, DidlItem &&) {}, &error, &total) && total == -1);
  CHECK(error == "Browse: HTTP 500, UPnP error 501: UPnPError");
}

// play_favorite() against fake speakers: what plays at the end, and that a
// failed step ends the call.
// What a speaker has, from its device description.
static void test_inputs_reader() {
  auto read = [](const std::string &xml, size_t piece) {
    InputsReader r;
    for (size_t at = 0; at < xml.size(); at += piece)
      r.add(xml.substr(at, piece));
    return r;
  };
  auto service = [](const std::string &type) { return "<service><serviceType>" + type + "</serviceType></service>"; };
  const std::string head = "<?xml version=\"1.0\" ?>\n<root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device>"
                           "<deviceType>urn:schemas-upnp-org:device:ZonePlayer:1</deviceType>"
                           "<UDN>uuid:RINCON_A</UDN>\n<roomName>Tom &amp; Ann</roomName>";
  const std::string parts = "<deviceList><device><UDN>uuid:RINCON_A_MR</UDN><roomName>x</roomName><serviceList>" +
                            service("urn:schemas-upnp-org:service:AVTransport:1") + "</serviceList></device></deviceList>";
  const std::string line_in = service("urn:schemas-upnp-org:service:AudioIn:1"),
                    tv = service("urn:schemas-upnp-org:service:HTControl:1"),
                    other = service("urn:schemas-upnp-org:service:VirtualLineIn:1");
  const std::string end = "</device></root>";
  for (size_t piece : {1, 7, 1460}) {
    const auto both = read(head + "<serviceList>" + line_in + other + tv + "</serviceList>" + parts + end, piece);
    CHECK(both.complete() && both.found.line_in && both.found.tv);
    CHECK(both.found.uuid == "RINCON_A" && both.found.room == "Tom & Ann");
    const auto none = read(head + "<serviceList>" + other + "</serviceList>" + parts + end, piece);
    CHECK(none.complete() && !none.found.line_in && !none.found.tv);
    // The names of the other devices, also when they come first.
    const auto swapped = read("<root><device>" + parts + head.substr(head.find("<UDN>")) + tv + end, piece);
    CHECK(swapped.found.uuid == "RINCON_A" && swapped.found.room == "Tom & Ann" && swapped.found.tv && !swapped.found.line_in);
  }
  const std::string whole = head + line_in + parts + end;
  for (size_t n = 0; n < whole.size(); n++)
    CHECK(!read(whole.substr(0, n), 100).complete());
  // Text with no end takes no memory.
  const auto long_text = read("<root><device><UDN>" + std::string(100000, 'x') + "</UDN></device></root>", 1000);
  CHECK(long_text.complete() && long_text.found.uuid.size() == 256);
  std::string real;
  CHECK(read_file("fixtures/device_description.xml", real));
  const auto fixture = read(real, 1000);
  DeviceInfo info;
  CHECK(parse_device_description(real, info));
  CHECK(fixture.complete() && fixture.found.tv && !fixture.found.line_in);
  CHECK(fixture.found.uuid == info.uuid && fixture.found.room == info.room);
}

static void test_input_rows() {
  Input i;
  i.uuid = "RINCON_A";
  i.room = "Den";
  CHECK(i.uri(false) == "x-rincon-stream:RINCON_A" && i.uri(true) == "x-sonos-htastream:RINCON_A:spdif");
  CHECK(classify_source(i.uri(false)) == Source::LINE_IN && classify_source(i.uri(true)) == Source::TV);
  auto row = [&](bool tv) { return FavoriteRow{nullptr, std::make_shared<const Input>(i), tv}; };
  CHECK(row(false).title() == "Den" && row(false).description() == "Line-in" && row(false).id() == i.uri(false));
  CHECK(row(true).title() == "TV" && row(true).description() == "Den" && row(true).id() == i.uri(true));
  i.name = "Tape";
  CHECK(row(false).title() == "Tape" && row(false).description() == "Line-in \xC2\xB7 Den" && row(true).title() == "TV");
  i.name = "Den";
  CHECK(row(false).title() == "Den" && row(false).description() == "Line-in");
  i.name = i.room = "";
  CHECK(row(false).title() == "Line-in");
  Favorite f;
  f.id = "FV:2/1";
  f.uri = "x:1";
  f.title = "Radio";
  f.description = "TuneIn";
  const FavoriteRow favorite{&f, nullptr, false};
  CHECK(favorite.id() == "FV:2/1" && favorite.uri() == "x:1" && favorite.title() == "Radio" && favorite.description() == "TuneIn");
}

static void test_play_favorite() {
  fake::Network net;
  net.add("RINCON_A", IP, "Den", "Sonos_H");
  net.start();
  set_http_route_for_test([&net](std::string &host, uint16_t &port) {
    port = net.port_of(host);
    host = "127.0.0.1";
    return port != 0;
  });
  // The calls since the last one.
  auto calls = [&net] {
    std::vector<std::string> out = net.get("RINCON_A").calls;
    net.with("RINCON_A", [](fake::Speaker &s) { s.calls.clear(); });
    return out;
  };
  auto fail_at = [&net](const std::string &action) {
    net.with("RINCON_A", [&action](fake::Speaker &s) {
      s.fault = action.empty() ? fake::Fault::NONE : fake::Fault::UPNP;
      s.fault_action = action;
    });
  };
  using Calls = std::vector<std::string>;
  std::string error;

  DidlItem radio;
  radio.uri = "x-sonosapi-stream:s1";
  radio.res_md = "<DIDL-Lite/>";
  CHECK(play_favorite(IP, "RINCON_A", radio, &error) && error.empty());
  CHECK((calls() == Calls{"SetAVTransportURI", "Play"}));
  fake::Speaker s = net.get("RINCON_A");
  CHECK(s.uri == radio.uri && s.meta == radio.res_md && s.state == "PLAYING");
  fail_at("SetAVTransportURI");
  CHECK(!play_favorite(IP, "RINCON_A", radio, &error) && (calls() == Calls{"SetAVTransportURI"}));
  CHECK(error == "SetAVTransportURI: HTTP 500, UPnP error 501: UPnPError");

  DidlItem list;
  list.uri = "x-rincon-cpcontainer:1006206c";
  const Calls all = {"RemoveAllTracksFromQueue", "AddURIToQueue", "SetAVTransportURI", "Seek", "Play"};
  for (size_t step = 0; step < all.size(); step++) {
    fail_at(all[step]);
    CHECK(!play_favorite(IP, "RINCON_A", list, &error) && error.rfind(all[step] + ": ", 0) == 0);
    CHECK((calls() == Calls(all.begin(), all.begin() + step + 1)));
  }
  fail_at("");
  CHECK(play_favorite(IP, "RINCON_A", list) && calls() == all);
  s = net.get("RINCON_A");
  CHECK(s.uri == "x-rincon-queue:RINCON_A#0" && s.enqueued_uri == list.uri && s.state == "PLAYING");

  // A shortcut takes the URI from its target, or makes one from its id.
  DidlItem shortcut;
  shortcut.title = "Mix";
  shortcut.res_md = "<DIDL-Lite><item id=\"i\"><res>x-target:1</res></item></DIDL-Lite>";
  CHECK(favorite_queue_uri(shortcut) == "x-target:1");
  CHECK(favorite_queue_uri(list) == list.uri);
  for (const char *md : {"", "NOT_IMPLEMENTED", "<DIDL-Lite/>", "<DIDL-Lite><item/></DIDL-Lite>", "<DIDL-Lite><item"}) {
    shortcut.res_md = md;
    error.clear();
    CHECK(favorite_queue_uri(shortcut).empty());
    CHECK(!play_favorite(IP, "RINCON_A", shortcut, &error) && error == "favorite has no playable URI: Mix");
    CHECK(!play_favorite(IP, "RINCON_A", shortcut));
    CHECK(calls().empty());
  }
  set_http_route_for_test(nullptr);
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

// Reads a room list through RoomListReader, in pieces of this size.
static std::shared_ptr<RoomListReader> read_list(const std::string &xml, RoomListReader::Options o, size_t size) {
  auto reader = std::make_shared<RoomListReader>(std::move(o));
  BodyFilter filter = RoomListReader::filter(reader);
  const std::string body = "<Z><ZoneGroupState>" + xml_escape(xml) + "</ZoneGroupState></Z>";
  std::string left;
  for (size_t at = 0; at < body.size(); at += size) {
    std::string piece = body.substr(at, size);
    filter(piece);
    left += piece;
  }
  CHECK(!reader->complete() || left.size() < 200 || size > 1000);
  return reader;
}

static std::string member(const std::string &uuid, const std::string &name, const std::string &more,
                          const std::string &inner) {
  return "<ZoneGroupMember UUID=\"" + uuid + "\" Location=\"http://10.0.0.9:1400/x.xml\" ZoneName=\"" + name +
         "\" BootSeq=\"7\" SWGen=\"1\"" + more + (inner.empty() ? "/>" : ">" + inner + "</ZoneGroupMember>");
}

static void test_room_list_reader() {
  const std::string pair = " ChannelMapSet=\"RIN_D:LF,LF;RIN_D2:RF,RF\"";
  const std::string xml =
      "<ZoneGroupState><ZoneGroups><ZoneGroup Coordinator=\"RIN_A\" ID=\"RIN_A:1\">" +
      member("RIN_B", "B &amp; &gt; C") + member("RIN_A", "A") + member("RIN_C", "C") + member("RIN_E", "E") +
      "</ZoneGroup><ZoneGroup Coordinator=\"RIN_K\" ID=\"RIN_K:1\">" + member("RIN_K", "K") +
      member("RIN_D2", "D", " Invisible=\"1\"" + pair) + member("RIN_D", "D", pair) +
      member("RIN_L", "L", " HTSatChanMapSet=\"RIN_L:LF,RF;RIN_S:SW\"",
             "<Satellite UUID=\"RIN_S\" ZoneName=\"L\" Invisible=\"1\"/>") +
      member("RIN_X", "X", " Invisible=\"1\"") + "</ZoneGroup><ZoneGroup Coordinator=\"RIN_Z\" ID=\"RIN_Z:1\">" +
      member("RIN_Z", "Boost", " IsZoneBridge=\"1\"") +
      "</ZoneGroup></ZoneGroups><VanishedDevices><Device UUID=\"RIN_V\"/></VanishedDevices></ZoneGroupState>";
  for (size_t size : {1, 3, 64, 100000}) {
    std::vector<std::string> rooms, others;
    auto each = [&](const Room &r, bool visible) { (visible ? rooms : others).push_back(r.uuid); };
    auto b = read_list(xml, {"RIN_B", false, nullptr, each}, size);
    CHECK(b->complete() && b->host == "RIN_B" && b->visible_rooms == 7 && b->list.type == 1);
    CHECK(rooms == (std::vector<std::string>{"RIN_B", "RIN_A", "RIN_C", "RIN_E", "RIN_K", "RIN_D", "RIN_L"}));
    CHECK(others == (std::vector<std::string>{"RIN_D2", "RIN_S", "RIN_X", "RIN_Z"}));
    CHECK(b->list.groups.size() == 1 && b->list.rooms.size() == 4 && b->list.groups[0].more == 0);
    CHECK(b->list.groups[0].id == "RIN_A:1" && b->list.groups[0].coordinator == "RIN_A");
    CHECK(b->list.groups[0].members == (std::vector<std::string>{"RIN_A", "RIN_B", "RIN_C", "RIN_E"}));
    const Room *r = b->list.room("RIN_B");
    CHECK(r != nullptr && r->name == "B & > C" && r->ip == "10.0.0.9" && r->boot_seq == "7" &&
          r->coordinator == "RIN_A" && r->group_id == "RIN_A:1");
  }
  auto read = [&](const std::string &room, bool few = false) {
    return read_list(xml, {room, few, [](const std::string &u) { return u == "RIN_E"; }, nullptr}, 50);
  };
  // Short of RAM: the room, its coordinator, and the number of the others that are not hidden.
  auto few = read("RIN_B", true);
  CHECK(few->list.groups[0].members == (std::vector<std::string>{"RIN_A", "RIN_B"}) && few->list.rooms.size() == 2);
  CHECK(few->list.groups[0].more == 1);
  // The other half of a pair, and a sub: the visible room that they belong to.
  for (bool some : {false, true}) {
    auto half = read("RIN_D2", some), sub = read("RIN_S", some);
    CHECK(half->host == "RIN_D" && half->list.room("RIN_D") != nullptr && half->list.groups[0].coordinator == "RIN_K");
    CHECK(sub->host == "RIN_L" && sub->list.room("RIN_L") != nullptr && sub->list.room("RIN_K") != nullptr);
  }
  // Not clear to which one, or not there at all.
  for (const char *room : {"RIN_X", "RIN_Z", "RIN_V", "RIN_", ""}) {
    auto none = read(room);
    CHECK(none->complete() && none->host.empty() && none->list.rooms.empty() && none->list.groups.empty());
  }
  CHECK(!read_list(xml.substr(0, xml.find("</ZoneGroups>")), {"RIN_B", false, nullptr, nullptr}, 50)->complete());
  CHECK(!read_list("<a/>", {"RIN_B", false, nullptr, nullptr}, 50)->complete());
  CHECK(read_list("<ZoneGroups/>", {"RIN_B", false, nullptr, nullptr}, 50)->complete());
  // A tag with no end is not kept, and an ID that is too long is no room.
  CHECK(read_list("<ZoneGroups><ZoneGroup ID=\"" + std::string(9000, 'x'), {"RIN_B", false, nullptr, nullptr}, 50)
            ->list.groups.empty());
  CHECK(read_list("<ZoneGroups><ZoneGroup>" + member(std::string(64, 'x'), "Long") + "</ZoneGroup></ZoneGroups>",
                  {"", false, nullptr, nullptr}, 50)
            ->visible_rooms == 0);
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
    CHECK(t.type == 2);
    // The reader keeps the same group, with the same rooms.
    for (const auto &room : t.rooms) {
      auto reader = std::make_shared<RoomListReader>(RoomListReader::Options{room.uuid, false, nullptr, nullptr});
      BodyFilter filter = RoomListReader::filter(reader);
      for (size_t at = 0; at < s.size(); at += 1000) {
        std::string piece = s.substr(at, 1000);
        filter(piece);
      }
      const Group *g = t.group_of(room.uuid);
      CHECK(reader->complete() && reader->host == room.uuid && reader->list.type == 2);
      CHECK(reader->visible_rooms == static_cast<int>(t.rooms.size()));
      CHECK(reader->list.groups.size() == 1 && reader->list.groups[0].members == g->members);
      CHECK(reader->list.rooms.size() == g->members.size() && reader->list.room(room.uuid)->name == room.name);
    }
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

static std::vector<uint32_t> keys_of(const FavoriteOrder &order) {
  std::vector<uint32_t> out;
  for (const auto &p : order.places())
    out.push_back(p.key);
  return out;
}

static std::vector<uint32_t> numbers(uint32_t from, uint32_t to) {
  std::vector<uint32_t> out;
  for (uint32_t i = from; i < to; i++)
    out.push_back(i);
  return out;
}

static void test_favorite_order() {
  using Keys = std::vector<uint32_t>;
  FavoriteOrder order;
  auto sorted = [&order](Keys list) {
    order.sort(list, [](uint32_t k) { return k; });
    return list;
  };
  // None of its own: as in Sonos.
  CHECK(order.empty() && sorted({3, 1, 2}) == Keys({3, 1, 2}));

  CHECK(order.set({3, 1, 2}, {1, 2, 3}));
  CHECK(!order.empty() && sorted({1, 2, 3}) == Keys({3, 1, 2}));
  CHECK(!order.set({3, 1, 2}, {1, 2, 3}));
  // New ones go to the end, as they come. Two with one key stay together.
  CHECK(sorted({9, 1, 8, 2, 3, 7}) == Keys({3, 1, 2, 9, 8, 7}));
  CHECK(sorted({1, 3, 1}) == Keys({3, 1, 1}) && sorted({}).empty() && sorted({2}) == Keys({2}));
  {
    std::vector<std::pair<uint32_t, char>> same = {{9, 'a'}, {1, 'b'}, {9, 'c'}, {1, 'd'}, {3, 'e'}};
    order.sort(same, [](const auto &p) { return p.first; });
    std::string text;
    for (const auto &p : same)
      text += p.second;
    CHECK(text == "ebdac");
  }

  // Those that the request does not name stay behind the one before them.
  CHECK(order.set({1, 2, 3, 4, 5}, {1, 2, 3, 4, 5}));
  CHECK(order.set({5, 1, 4}, {1, 4, 5}));  // 2 and 3 are away
  CHECK(keys_of(order) == Keys({5, 1, 2, 3, 4}));
  CHECK(order.set({4, 5}, {4, 5}));
  CHECK(keys_of(order) == Keys({4, 5, 1, 2, 3}));
  // The first one has none before it.
  CHECK(order.set({3, 5, 2}, {2, 3, 5}) && keys_of(order) == Keys({4, 3, 5, 1, 2}));
  // The same for one that is there, but that an old page does not know.
  order.clear();
  CHECK(order.set({1, 2, 3, 4}, {1, 2, 3, 4}) && order.set({4, 1, 3}, {1, 2, 3, 4}));
  CHECK(keys_of(order) == Keys({4, 1, 2, 3}));
  order.clear();
  CHECK(order.empty() && order.set({1}, {}));

  // With no room: first the ones that were away longest.
  order.clear();
  const size_t max = FavoriteOrder::MAX;
  CHECK(order.set(numbers(0, max), numbers(0, max)));
  CHECK(order.places().size() == max);
  Keys known = numbers(0, max);
  known.erase(known.begin() + 100);  // 100 goes away first
  Keys wanted = known;
  std::swap(wanted[0], wanted[1]);
  CHECK(order.set(wanted, known));
  known.erase(known.begin() + 10);  // then 10
  wanted = known;
  CHECK(order.set(wanted, known));
  CHECK(order.places().size() == max && keys_of(order)[100] == 100 && keys_of(order)[10] == 10);
  known.push_back(1000);
  wanted = known;
  CHECK(order.set(wanted, known));
  Keys now = keys_of(order);
  auto has = [&now](uint32_t k) { return std::count(now.begin(), now.end(), k) == 1; };
  CHECK(now.size() == max && !has(100) && has(10) && now[10] == 10 && has(1000));
  known.push_back(1001);
  CHECK(order.set(known, known));
  now = keys_of(order);
  CHECK(now.size() == max && !has(10) && has(1000) && has(1001));
  // All of them are there: the last ones get no place.
  known.insert(known.begin(), 2000);
  wanted = known;
  wanted.pop_back();
  CHECK(wanted.size() == max && order.set(wanted, known));
  now = keys_of(order);
  CHECK(now.size() == max && now[0] == 2000 && has(1000) && !has(1001));
  // In a longer list one can leave the places. It must not come back to its old one.
  order.clear();
  known = numbers(0, 300);
  CHECK(order.set(numbers(0, max), known));
  wanted = numbers(0, max + 1);
  wanted.erase(wanted.begin() + 10);  // moved down to 280
  CHECK(order.set(wanted, known) && keys_of(order) == wanted);
  CHECK(sorted(known)[max] == 10 && sorted(known)[10] == 11);
  // Two that went away at the same time: the last one goes.
  order.clear();
  CHECK(order.set(numbers(0, max), numbers(0, max)));
  known = numbers(2, max);
  known.push_back(3000);
  wanted = known;
  CHECK(wanted.size() == max - 1 && order.set(wanted, known));
  now = keys_of(order);
  CHECK(now.size() == max && has(0) && !has(1) && has(3000));
  // One that came back is as new as the others.
  order.clear();
  CHECK(order.set({1, 2, 3}, {2, 3}) && order.set({1, 3, 2}, {3}));
  CHECK(order.places()[0].missed == 2 && order.places()[1].missed == 0 && order.places()[2].missed == 1);
  CHECK(order.set({2, 1, 3}, {1, 2, 3}));
  for (const auto &p : order.places())
    CHECK(p.missed == 0);
  for (int i = 0; i < 300; i++)
    order.set(i % 2 ? Keys{1, 2} : Keys{2, 1}, {});
  CHECK(order.places()[0].missed == 255);  // the count does not start over

  // What was saved.
  FavoriteOrder saved;
  saved.load({{5, 0}, {4, 9}, {5, 3}, {6, 0}});
  CHECK(keys_of(saved) == Keys({5, 4, 6}) && saved.places()[1].missed == 9);
  std::vector<FavoriteOrder::Place> many;
  for (uint32_t k : numbers(0, max + 5))
    many.push_back({k, 0});
  saved.load(many);
  CHECK(saved.places().size() == max && keys_of(saved).back() == max - 1);
  saved.load({});
  CHECK(saved.empty());
}

int main(int argc, char **argv) {
  test_xml();
  test_xml_entities();
  test_xml_broken();
  test_soap();
  test_soap_broken();
  test_didl_broken();
  test_parsers_cut();
  test_notify();
  test_gena_client();
  test_topology_inline();
  test_zone_group_filter();
  test_room_list_reader();
  test_favorites_inline();
  test_model();
  test_state_rules();
  test_favorite_order();
  test_model_edges();
  test_commands();
  test_reads();
  test_favorite_pages();
  test_play_favorite();
  test_inputs_reader();
  test_input_rows();
  test_ssdp_notify();
  for (int i = 1; i < argc; i++)
    test_recorded(argv[i]);
  return test_result();
}
