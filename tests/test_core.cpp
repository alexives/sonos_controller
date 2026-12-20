// Parser tests. Inline samples always run; recorded speaker replies in the
// folder given as argv[1] run when present (they hold household data, so
// they are not committed).
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "didl.h"
#include "discovery.h"
#include "gena.h"
#include "services.h"
#include "soap.h"
#include "topology.h"
#include "xml.h"

using namespace sonos_core;

static int g_fail = 0, g_pass = 0;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (cond) {                                                        \
      g_pass++;                                                        \
    } else {                                                           \
      g_fail++;                                                        \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                  \
  } while (0)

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
    for (const auto &f : favs)
      CHECK(!f.title.empty() && !favorite_queue_uri(f).empty());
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
  test_favorites_inline();
  if (argc > 1)
    test_recorded(argv[1]);
  printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
