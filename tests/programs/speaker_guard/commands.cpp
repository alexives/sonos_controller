// The guard of the test builds for real speakers (esphome/components/speaker_guard).
//
// The household: Kitchen and Bath are on the list, and the queue of Bath must
// stay. Den is not on the list. Office is on the list, in a group with Den.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <csignal>

#include "fake_sonos.h"
#include "guard.h"
#include "http.h"
#include "services.h"
#include "test.h"

using namespace sonos_core;

namespace {

const std::string K = "RINCON_K", B = "RINCON_B", D = "RINCON_D", O = "RINCON_O";
const std::string K_IP = "10.0.0.1", B_IP = "10.0.0.2", D_IP = "10.0.0.3", O_IP = "10.0.0.4";
const std::string LIST = K + "@" + K_IP + "," + B + "@" + B_IP + "," + O + "@" + O_IP;
const std::string RADIO = "x-sonosapi-stream:s1", ALBUM = "x-rincon-cpcontainer:album";

struct Rig {
  fake::Network net;
  Controller ctl;
  std::vector<std::string> refused, log;
  std::vector<ChangeEvent> changes;

  static ControllerConfig config() {
    ControllerConfig c;
    c.event_port = 0;
    c.listen_ssdp = false;
    return c;
  }

  explicit Rig(const std::string &speakers = LIST, const std::string &keep_queue = B) : ctl(config()) {
    signal(SIGPIPE, SIG_IGN);
    net.add(K, K_IP, "Kitchen", "Sonos_H");
    net.add(B, B_IP, "Bath", "Sonos_H");
    net.add(D, D_IP, "Den", "Sonos_H");
    net.add(O, O_IP, "Office", "Sonos_H").coordinator = D;
    for (const auto &u : {K, B, D})
      net.with(u, [&u](fake::Speaker &s) {
        s.uri = "x-rincon-queue:" + u + "#0";
        s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}, {"Second", "Bob", "LP", "x-sonos-http:2"}};
      });
    net.set_favorites("Sonos_H", {{"FV:2/1", "Radio", RADIO}, {"FV:2/2", "Album", ALBUM}});
    net.start();
    set_http_route_for_test([this](std::string &host, uint16_t &port) {
      port = this->net.port_of(host);
      host = "127.0.0.1";
      return port != 0;
    });
    ctl.set_callback_host("127.0.0.1");
    ctl.set_log([this](LogLevel, const char *m) { this->log.push_back(m); });
    ctl.set_discover_for_test([this] {
      std::vector<DiscoveredPlayer> out;
      for (const auto &p : this->net.alive())
        out.push_back({p.second, p.first, ""});
      return out;
    });
    SpeakerGuard(speakers, keep_queue).install(ctl, [this](const std::string &line) { this->refused.push_back(line); });
  }
  ~Rig() {
    ctl.stop();
    set_http_guard_for_test(nullptr);
    set_http_route_for_test(nullptr);
  }

  void group(const std::string &room, const std::string &coordinator) {
    net.with(room, [&](fake::Speaker &s) { s.coordinator = coordinator; });
  }
  // How many calls came to any speaker that can change something.
  int commands() {
    int n = 0;
    for (const auto &u : {K, B, D, O})
      for (const auto &c : net.get(u).calls)
        n += c.rfind("Get", 0) != 0 && c.rfind("List", 0) != 0 && c != "Browse" && c != "SUBSCRIBE" && c != "RENEW" &&
             c != "UNSUBSCRIBE" && c != "description";
    return n;
  }
  int count(const std::string &uuid, const std::string &action) { return net.get(uuid).count(action); }

  // A step, and the parts of a full read that are left after it.
  void step() {
    ctl.step();
    for (int i = 0; i < 1000 && ctl.parts_left_for_test(); i++)
      ctl.step();
    for (auto &c : ctl.take_changes())
      changes.push_back(c);
  }
  // real time: the long limit of a wait for an event
  void boot() {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
      step();
    } while ((ctl.snapshot().rooms.size() < 4 || !net.idle()) && std::chrono::steady_clock::now() < end);
    CHECK(ctl.snapshot().rooms.size() == 4);
    changes.clear();
  }
  std::vector<std::string> failures(const std::string &id) const {
    std::vector<std::string> out;
    for (const auto &c : changes)
      if (c.kind == Change::COMMAND_FAILED && c.id == id)
        out.push_back(c.text);
    return out;
  }
};

DidlItem favorite(const std::string &uri) {
  DidlItem f;
  f.id = "FV:2/1";
  f.title = "Favorite";
  f.uri = uri;
  return f;
}

using Send = std::function<bool(const std::string &ip, std::string *error)>;

struct Command {
  const char *action;  // the first one that it sends
  Send send;
};

// Those that a permitted speaker gets. `own`: its ID, `to`: a group to join.
std::vector<Command> permitted(const std::string &own, const std::string &to) {
  return {
      {"Play", [](auto &ip, auto *e) { return play(ip, e); }},
      {"Pause", [](auto &ip, auto *e) { return pause(ip, e); }},
      {"Stop", [](auto &ip, auto *e) { return stop(ip, e); }},
      {"Next", [](auto &ip, auto *e) { return next_track(ip, e); }},
      {"Previous", [](auto &ip, auto *e) { return previous_track(ip, e); }},
      {"Seek", [](auto &ip, auto *e) { return seek(ip, "0:00:01", e); }},
      {"SetPlayMode", [](auto &ip, auto *e) { return set_play_mode(ip, "SHUFFLE", e); }},
      {"SetCrossfadeMode", [](auto &ip, auto *e) { return set_crossfade_mode(ip, true, e); }},
      {"SnoozeAlarm", [](auto &ip, auto *e) { return snooze_alarm(ip, "00:10:00", e); }},
      {"SetVolume", [](auto &ip, auto *e) { return set_volume(ip, 1, e); }},
      {"SetVolume", [](auto &ip, auto *e) { return set_volume(ip, 0, e); }},
      {"SetMute", [](auto &ip, auto *e) { return set_mute(ip, true, e); }},
      {"SetAVTransportURI", [own](auto &ip, auto *e) { return play_favorite(ip, own, favorite(RADIO), e); }},
      {"RemoveAllTracksFromQueue", [own](auto &ip, auto *e) { return play_favorite(ip, own, favorite(ALBUM), e); }},
      {"SetAVTransportURI", [to](auto &ip, auto *e) { return join_group(ip, to, e); }},
      {"BecomeCoordinatorOfStandaloneGroup", [](auto &ip, auto *e) { return leave_group(ip, e); }},
  };
}

// Those that no speaker gets.
std::vector<Command> never() {
  Alarm alarm;
  alarm.id = "1";
  alarm.volume = 1;
  return {
      {"SetVolume", [](auto &ip, auto *e) { return set_volume(ip, 2, e); }},
      {"SetVolume", [](auto &ip, auto *e) { return set_volume(ip, 100, e); }},
      {"SetMute", [](auto &ip, auto *e) { return set_mute(ip, false, e); }},
      {"SnapshotGroupVolume", [](auto &ip, auto *e) { return snapshot_group_volume(ip, e); }},
      {"SetGroupVolume", [](auto &ip, auto *e) { return set_group_volume(ip, 1, e); }},
      {"SetGroupVolume", [](auto &ip, auto *e) { return set_group_volume(ip, 0, e); }},
      {"SetGroupMute", [](auto &ip, auto *e) { return set_group_mute(ip, true, e); }},
      {"SetGroupMute", [](auto &ip, auto *e) { return set_group_mute(ip, false, e); }},
      {"UpdateAlarm", [alarm](auto &ip, auto *e) { return update_alarm(ip, alarm, e); }},
      {"SetEQ", [](auto &ip, auto *e) { return set_eq(ip, "NightMode", 1, e); }},
      {"ConfigureSleepTimer", [](auto &ip, auto *e) { return set_sleep_timer(ip, "01:00:00", e); }},
  };
}

bool contains(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

// It is refused for this reason, it is in the log, and no command arrives.
void check_refused(Rig &r, const Send &send, const std::string &ip, const char *why) {
  const size_t logged = r.refused.size();
  const int before = r.commands();
  std::string error;
  CHECK(!send(ip, &error));
  CHECK(contains(error, "refused by the speaker guard") && contains(error, why));
  if (!contains(error, why))
    fprintf(stderr, "  for %s: %s\n", ip.c_str(), error.c_str());
  CHECK(r.commands() == before);
  CHECK(r.refused.size() == logged + 1 && contains(r.refused.back(), why) && contains(r.refused.back(), ip.c_str()));
}

std::string envelope(const std::string &inner) { return "<s:Envelope><s:Body>" + inner + "</s:Body></s:Envelope>"; }

const std::string AVT = "urn:schemas-upnp-org:service:AVTransport:1", AVT_PATH = "/MediaRenderer/AVTransport/Control";

std::string check_soap(const SpeakerGuard &g, const std::string &header_action, const std::string &body,
                       const std::string &path = AVT_PATH, uint16_t port = 1400) {
  return g.check(K_IP, port, "POST", path, {{"SOAPACTION", "\"" + AVT + "#" + header_action + "\""}}, body);
}

}  // namespace

TEST(commands_to_a_listed_speaker) {
  for (const auto &c : permitted(K, B)) {
    Rig r;
    std::string error;
    c.send(K_IP, &error);  // the speaker can have its own reason to say no
    CHECK(!contains(error, "guard"));
    CHECK(r.count(K, c.action) == 1 && r.refused.empty());
    if (r.count(K, c.action) != 1)
      fprintf(stderr, "  %s: %s\n", c.action, error.c_str());
  }
  Rig r;
  for (const auto &c : never())
    check_refused(r, c.send, K_IP, "");
}

TEST(commands_to_another_speaker) {
  Rig r;
  for (const auto &c : permitted(D, K))
    check_refused(r, c.send, D_IP, "10.0.0.3 is not on the list");
  for (const auto &c : never())
    check_refused(r, c.send, D_IP, "");
  CHECK(r.commands() == 0);
}

TEST(what_arrives_at_a_listed_speaker) {
  Rig r;
  CHECK(set_volume(K_IP, 1) && r.net.get(K).volume == 1);
  CHECK(set_mute(K_IP, true) && r.net.get(K).mute);
  CHECK(play_favorite(K_IP, K, favorite(ALBUM)));
  CHECK(r.net.get(K).state == "PLAYING" && r.count(K, "AddURIToQueue") == 1 && r.count(K, "Seek") == 1);
  CHECK(join_group(K_IP, B) && r.net.get(K).coordinator == B);
  CHECK(leave_group(K_IP) && r.net.get(K).coordinator == K);
  CHECK(r.refused.empty());
}

TEST(reasons) {
  Rig r;
  check_refused(r, [](auto &ip, auto *e) { return set_volume(ip, 2, e); }, K_IP, "volume 2 is above 1");
  check_refused(r, [](auto &ip, auto *e) { return set_mute(ip, false, e); }, K_IP, "mute off");
  check_refused(r, [](auto &ip, auto *e) { return set_group_volume(ip, 1, e); }, K_IP, "SetGroupVolume is not permitted");
  check_refused(r, [](auto &ip, auto *e) { return set_eq(ip, "NightMode", 1, e); }, K_IP, "SetEQ is not known");
  // Changes by a step, which the controller does not use today.
  check_refused(r, [](auto &ip, auto *e) {
    auto s = soap_call(ip, Service::GROUP_RENDERING_CONTROL, "SetRelativeGroupVolume", {{"InstanceID", "0"}, {"Adjustment", "1"}});
    *e = s.error;
    return s.ok;
  }, K_IP, "SetRelativeGroupVolume is not permitted");
  check_refused(r, [](auto &ip, auto *e) {
    auto s = soap_call(ip, Service::RENDERING_CONTROL, "SetRelativeVolume", {{"InstanceID", "0"}, {"Adjustment", "1"}});
    *e = s.error;
    return s.ok;
  }, K_IP, "SetRelativeVolume is not known");
}

TEST(reads_of_every_speaker) {
  Rig r("", "");  // also with no list
  for (const auto &ip : {K_IP, D_IP}) {
    std::string s, error;
    int n = 0;
    bool b = false;
    Topology t;
    TransportInfo transport;
    PositionInfo position;
    MediaInfo media;
    Favorites favorites;
    Alarms alarms;
    RunningAlarm running;
    CHECK(get_household_id(ip, s) && s == "Sonos_H");
    CHECK(get_zone_group_state(ip, t) && t.rooms.size() == 4);
    CHECK(get_transport_info(ip, transport) && transport.state == "STOPPED");
    CHECK(get_position_info(ip, position) && position.track == 1);
    CHECK(get_media_info(ip, media) && !media.uri.empty());
    CHECK(get_group_volume(ip, n) && get_group_mute(ip, b));
    CHECK(get_volume(ip, n) && n == 20 && get_mute(ip, b) && get_output_fixed(ip, b));
    CHECK(get_eq(ip, "NightMode", n));
    CHECK(browse_favorites(ip, favorites) && favorites.items.size() == 2);
    CHECK(list_alarms(ip, alarms));
    CHECK(get_running_alarm(ip, running) && !running.running);
    // The fake speaker does not need to know these: the guard lets them go.
    get_transport_actions(ip, s, &error);
    CHECK(!contains(error, "guard"));
    get_crossfade_mode(ip, b, &error);
    CHECK(!contains(error, "guard"));
    get_play_mode(ip, s, &error);
    CHECK(!contains(error, "guard"));
    get_sleep_timer(ip, s, &error);
    CHECK(!contains(error, "guard"));
    std::vector<std::string> actions;
    get_actions(ip, Service::AV_TRANSPORT, actions, &error);
    CHECK(!contains(error, "guard"));
  }
  CHECK(r.refused.empty());
}

TEST(joins) {
  Rig r;
  auto join = [](const std::string &to) -> Send { return [to](auto &ip, auto *e) { return join_group(ip, to, e); }; };
  check_refused(r, join(K), D_IP, "10.0.0.3 is not on the list");
  check_refused(r, join(D), K_IP, "RINCON_D, which is not on the list");
  // Office is on the list, but its group has Den.
  check_refused(r, join(O), K_IP, "a join to a group with a speaker that is not on the list");
  check_refused(r, join("RINCON_GONE"), K_IP, "RINCON_GONE, which is not on the list");
  check_refused(r, join(""), K_IP, "which is not on the list");
  // It can leave that group and join another one.
  CHECK(leave_group(O_IP) && r.net.get(O).coordinator == O);
  CHECK(join_group(O_IP, K) && r.net.get(O).coordinator == K);
  CHECK(r.net.get(D).coordinator == D);
}

TEST(inputs) {
  Rig r;
  for (const auto &u : {K, B, D, O})
    r.net.with(u, [](fake::Speaker &s) { s.line_in = s.tv = true; });
  auto input = [](const std::string &uri) -> Send { return [uri](auto &ip, auto *e) { return play_input(ip, uri, e); }; };
  const std::string line_in = "x-rincon-stream:", tv = "x-sonos-htastream:";
  check_refused(r, input(line_in + D), K_IP, "the line-in of RINCON_D, which is not on the list");
  check_refused(r, input(line_in), K_IP, "which is not on the list");
  check_refused(r, input(line_in + B + "0"), K_IP, "which is not on the list");
  check_refused(r, input(tv + B + ":spdif"), K_IP, "a TV that is not the one of 10.0.0.1");
  check_refused(r, input(tv + K), K_IP, "a TV that is not the one of 10.0.0.1");
  check_refused(r, input(tv + K + ":spdif2"), K_IP, "a TV that is not the one of 10.0.0.1");
  check_refused(r, input(line_in + K), D_IP, "10.0.0.3 is not on the list");
  // Bath keeps its source and its queue, Office plays for Den too.
  check_refused(r, input(line_in + K), B_IP, "the source of 10.0.0.2 must stay");
  check_refused(r, input(tv + B + ":spdif"), B_IP, "the source of 10.0.0.2 must stay");
  r.group(O, O);
  r.group(D, O);
  check_refused(r, input(line_in + K), O_IP, "its group has a speaker that is not on the list");
  CHECK(play_input(K_IP, line_in + B) && r.net.get(K).uri == line_in + B);
  CHECK(play_input(K_IP, line_in + K) && r.net.get(K).uri == line_in + K && r.net.get(K).queue.size() == 2);
  CHECK(play_input(K_IP, tv + K + ":spdif") && r.net.get(K).uri == tv + K + ":spdif");
  // Its name: read from every speaker, changed on none.
  std::string name;
  CHECK(get_line_in_name(D_IP, name) && name == "Audio Component");
  check_refused(r, [](auto &ip, auto *e) {
    auto s = soap_call(ip, Service::AUDIO_IN, "SetAudioInputAttributes", {{"DesiredName", "x"}});
    *e = s.error;
    return s.ok;
  }, K_IP, "SetAudioInputAttributes is not permitted");
}

TEST(group_with_another_speaker) {
  Rig r;
  r.group(O, O);
  r.group(D, O);  // Office is on the list, and Den plays what it plays
  for (const char *action : {"Play", "Pause", "Stop", "Next", "Previous", "Seek", "SetPlayMode", "SetCrossfadeMode",
                             "SnoozeAlarm", "RemoveAllTracksFromQueue"})
    for (const auto &c : permitted(O, K))
      if (std::string(action) == c.action)
        check_refused(r, c.send, O_IP, "its group has a speaker that is not on the list");
  check_refused(r, [](auto &ip, auto *e) { return play_favorite(ip, O, favorite(RADIO), e); }, O_IP, "its group has");
  // Its own volume changes nothing for Den.
  CHECK(set_volume(O_IP, 1) && r.net.get(O).volume == 1 && r.net.get(D).volume == 20);
  // If it goes, Den gets its music and its queue.
  check_refused(r, [](auto &ip, auto *e) { return leave_group(ip, e); }, O_IP, "its group has a speaker that is not");
  check_refused(r, [](auto &ip, auto *e) { return join_group(ip, K, e); }, O_IP, "its group has a speaker that is not");
  CHECK(r.net.get(D).coordinator == O && r.net.get(D).queue.size() == 2);
  // As a member it changes nothing for Den.
  r.group(D, D);
  r.group(O, D);
  CHECK(join_group(O_IP, K) && r.net.get(O).coordinator == K && r.net.get(D).coordinator == D);
}

// Bath is in the group of Kitchen, and would get the queue of Kitchen.
TEST(queue_of_another_member_must_stay) {
  Rig r;
  r.group(O, O);
  r.group(B, K);
  r.net.with(K, [](fake::Speaker &s) { s.queue.resize(1); });
  check_refused(r, [](auto &ip, auto *e) { return leave_group(ip, e); }, K_IP, "the queue of RINCON_B, in its group, must stay");
  check_refused(r, [](auto &ip, auto *e) { return join_group(ip, O, e); }, K_IP, "the queue of RINCON_B, in its group, must stay");
  CHECK(r.net.get(B).queue.size() == 2 && r.net.get(B).coordinator == K);
  // With other rooms on the list in its group, it can go.
  r.group(B, B);
  r.group(O, K);
  CHECK(leave_group(K_IP) && r.net.get(K).coordinator == K && r.net.get(O).coordinator == O);
}

// "No answer" would make the room offline after some seconds.
TEST(refusal_says_nothing_about_the_speaker) {
  Rig r;
  HttpResponse resp;
  resp.outcome = HttpOutcome::ANSWER;
  CHECK(!http_request(K_IP, 1400, "GET", "/reboot", {}, "", resp) && resp.outcome == HttpOutcome::NOT_SENT);
}

TEST(queue_that_must_stay) {
  Rig r;
  auto queue = [&r] { return r.net.get(B).queue.size(); };
  check_refused(r, [](auto &ip, auto *e) { return play_favorite(ip, B, favorite(ALBUM), e); }, B_IP, "the queue of 10.0.0.2 must stay");
  check_refused(r, [](auto &ip, auto *e) { return play_favorite(ip, B, favorite(RADIO), e); }, B_IP, "the source of 10.0.0.2 must stay");
  check_refused(r, [](auto &ip, auto *e) { return join_group(ip, K, e); }, B_IP, "must stay");
  check_refused(r, [](auto &ip, auto *e) {
    auto s = soap_call(ip, Service::AV_TRANSPORT, "AddURIToQueue", {{"InstanceID", "0"}, {"EnqueuedURI", "x"}});
    *e = s.error;
    return s.ok;
  }, B_IP, "must stay");
  // The rest is as for the others: also its own queue as the source.
  CHECK(play(B_IP) && pause(B_IP) && set_volume(B_IP, 1));
  CHECK(soap_call(B_IP, Service::AV_TRANSPORT, "SetAVTransportURI",
                  {{"InstanceID", "0"}, {"CurrentURI", "x-rincon-queue:" + B + "#0"}, {"CurrentURIMetaData", ""}}).ok);
  // With Kitchen in its group, Kitchen would take the queue.
  CHECK(join_group(K_IP, B));
  check_refused(r, [](auto &ip, auto *e) { return leave_group(ip, e); }, B_IP, "must stay");
  CHECK(leave_group(K_IP));  // a member
  CHECK(queue() == 2);
}

// The address of a listed speaker can move to another one.
TEST(address_of_another_speaker) {
  Rig r(K + "@" + D_IP + "," + B + "@" + B_IP, "none");
  check_refused(r, [](auto &ip, auto *e) { return play(ip, e); }, D_IP, "10.0.0.3 is not the address of RINCON_K now");
  check_refused(r, [](auto &ip, auto *e) { return play(ip, e); }, K_IP, "is not on the list");
  Rig gone(O + "X@" + K_IP, "none");
  check_refused(gone, [](auto &ip, auto *e) { return play(ip, e); }, K_IP, "is not the address of RINCON_OX now");
}

TEST(speaker_cannot_be_checked) {
  Rig r;
  r.net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetZoneGroupState";
  });
  check_refused(r, [](auto &ip, auto *e) { return play(ip, e); }, K_IP, "cannot check the speaker");
}

TEST(lists) {
  struct Case {
    std::string speakers, keep_queue;
    size_t permitted;
    const char *error;
  };
  const std::string K1 = K + "@" + K_IP, B1 = B + "@" + B_IP;
  for (const Case &c : std::vector<Case>{
           {K1, "none", 1, ""},
           {K1 + "," + B1, B, 2, ""},
           {K1 + "," + B1, B + "," + K, 2, ""},
           {"", "", 0, "empty"},
           {"", "none", 0, "empty"},
           {K1, "", 0, "keep_queue"},  // forgotten: "none" says that it is on purpose
           {K1, B, 0, "keep_queue"},
           {K1 + "," + B1, B + ",", 0, "keep_queue"},
           {K1 + "," + B1, B + ", " + K, 0, "keep_queue"},
           {K1 + ",", "none", 0, "not <ID>@<address>"},
           {"," + K1, "none", 0, "not <ID>@<address>"},
           {K1 + ", " + B1, "none", 0, "not <ID>@<address>"},
           {K1 + " " + B1, "none", 0, "not <ID>@<address>"},
           {K, "none", 0, "not <ID>@<address>"},
           {K_IP, "none", 0, "not <ID>@<address>"},
           {K_IP + "@" + K, "none", 0, "not <ID>@<address>"},
           {K + "@kitchen.local", "none", 0, "not <ID>@<address>"},
           {K + "@10.0.0", "none", 0, "not <ID>@<address>"},
           {K + "@10.0.0.256", "none", 0, "not <ID>@<address>"},
           {K1 + "," + B + "@10.0.0", "none", 0, "not <ID>@<address>"},
           {K + "@10.0.0.1.2", "none", 0, "not <ID>@<address>"},
           {K + "@10.0..1", "none", 0, "not <ID>@<address>"},
           {K + "@10.0.0.", "none", 0, "not <ID>@<address>"},
           {K + "@010.0.0.1", "none", 0, "not <ID>@<address>"},
           {K + "@0xa.0.0.1", "none", 0, "not <ID>@<address>"},
           {K + "@10.0.0.0001", "none", 0, "not <ID>@<address>"},
           {K1 + " or more", "none", 0, "not <ID>@<address>"},
           {K + "@255.0.10.249", "none", 1, ""},
           {K1 + ":1400", "none", 0, "not <ID>@<address>"},
           {"RINCON_@" + K_IP, "none", 0, "not <ID>@<address>"},
           {"rincon_k@" + K_IP, "none", 0, "not <ID>@<address>"},
           {"*", "none", 0, "not <ID>@<address>"},
           {K1 + "," + K + "@" + B_IP, "none", 0, "twice"},
           {K1 + "," + B + "@" + K_IP, "none", 0, "twice"},
       }) {
    const SpeakerGuard g(c.speakers, c.keep_queue);
    const bool ok = g.permitted() == c.permitted && g.error().empty() == (c.permitted > 0) && contains(g.error(), c.error);
    CHECK(ok);
    if (!ok)
      fprintf(stderr, "  \"%s\" \"%s\": %zu, %s\n", c.speakers.c_str(), c.keep_queue.c_str(), g.permitted(), g.error().c_str());
  }
}

TEST(list_with_an_error_permits_nothing) {
  for (const auto &list : {std::string(), LIST + ",oops", LIST + ","}) {
    Rig r(list, "none");
    for (const auto &c : permitted(K, B))
      check_refused(r, c.send, K_IP, "10.0.0.1 is not on the list");
    CHECK(r.commands() == 0);
  }
}

TEST(requests_that_are_not_clear) {
  Rig r;
  const SpeakerGuard g(LIST, B);
  const std::string play_it = envelope("<u:Play xmlns:u=\"" + AVT + "\"><InstanceID>0</InstanceID></u:Play>");
  CHECK(check_soap(g, "Play", play_it).empty());
  CHECK(contains(check_soap(g, "Play", play_it, AVT_PATH, 1401), "not on the list"));
  // A read in the header and a command in the body, and the other way round.
  CHECK(contains(check_soap(g, "GetVolume", play_it), "Play is not known"));
  CHECK(contains(check_soap(g, "GetTransportInfo", play_it), "Play is not known"));
  CHECK(contains(check_soap(g, "Play", envelope("<u:GetTransportInfo/>")), "GetTransportInfo is not known"));
  CHECK(contains(check_soap(g, "Play", play_it, "/MediaRenderer/RenderingControl/Control"), "Play is not known"));
  CHECK(contains(check_soap(g, "DelegateGroupCoordinationTo", envelope("<u:DelegateGroupCoordinationTo/>")),
                 "DelegateGroupCoordinationTo is not known"));
  for (const auto &body : {std::string(), std::string("Play"), envelope(""), envelope("<u:GetTransportInfo/><u:Play/>")})
    CHECK(contains(check_soap(g, "GetTransportInfo", body), "not a clear command"));
  CHECK(contains(g.check(K_IP, 1400, "POST", AVT_PATH, {}, play_it), "not a clear command"));
  // The same value two times: which one counts?
  const std::string volume = envelope("<u:SetVolume><DesiredVolume>1</DesiredVolume><DesiredVolume>90</DesiredVolume></u:SetVolume>");
  CHECK(contains(g.check(K_IP, 1400, "POST", "/MediaRenderer/RenderingControl/Control",
                         {{"SOAPACTION", "\"urn:schemas-upnp-org:service:RenderingControl:1#SetVolume\""}}, volume),
                 "not a clear command"));
  for (const char *value : {"", "-1", "01", "1 ", "10", "x"})
    CHECK(contains(g.check(K_IP, 1400, "POST", "/MediaRenderer/RenderingControl/Control",
                           {{"SOAPACTION", "\"urn:schemas-upnp-org:service:RenderingControl:1#SetVolume\""}},
                           envelope(std::string("<u:SetVolume><DesiredVolume>") + value + "</DesiredVolume></u:SetVolume>")),
                   "is above 1"));
}

TEST(other_methods) {
  const SpeakerGuard g(LIST, B);
  for (const char *method : {"SUBSCRIBE", "UNSUBSCRIBE"})
    CHECK(g.check(D_IP, 1400, method, "/MediaRenderer/AVTransport/Event", {}, "").empty());
  CHECK(g.check(D_IP, 1400, "GET", "/xml/device_description.xml", {}, "").empty());
  CHECK(contains(g.check(K_IP, 1400, "GET", "/reboot", {}, ""), "GET /reboot is not known"));
  CHECK(contains(g.check(K_IP, 1400, "PUT", "/xml/device_description.xml", {}, ""), "is not known"));
}

// ---- The real controller ----

TEST(controller_reads_everything) {
  Rig r;
  r.boot();
  const State s = r.ctl.snapshot();
  CHECK(s.groups.size() == 3 && s.favorites.size() == 2 && s.room(D)->online && s.room(D)->volume == 20);
  CHECK(r.net.subscriptions() == 3 * 2 + 4 + 3);
  CHECK(r.refused.empty() && r.commands() == 0);
}

// Every command of the controller, to a speaker that is not on the list.
TEST(controller_to_another_speaker) {
  Rig r;
  r.boot();
  r.ctl.play(D);
  r.ctl.pause(D);
  r.ctl.stop_playback(D);
  r.ctl.next(D);
  r.ctl.previous(D);
  r.ctl.begin_group_volume(D);
  r.ctl.set_group_volume(D, 1);
  r.ctl.set_room_volume(D, 1);
  r.ctl.set_play_mode(D, true, Repeat::ALL);
  r.ctl.set_crossfade(D, true);
  r.ctl.join(D, K);
  r.ctl.join(K, D);
  r.ctl.play_favorite(D, "FV:2/1");
  r.ctl.play_favorite(D, "FV:2/2");
  r.ctl.snooze_alarm(D);
  r.ctl.stop_alarm(D);
  r.group(O, O);
  r.net.send_topology("Sonos_H");
  r.boot();
  r.ctl.leave(D);
  r.step();
  CHECK(r.refused.size() == 17 && r.commands() == 0);
  CHECK(r.ctl.snapshot().room(D)->online && r.net.get(D).volume == 20);
}

TEST(controller_to_a_listed_speaker) {
  Rig r;
  r.boot();
  r.ctl.play(K);
  r.ctl.pause(K);
  r.ctl.next(K);
  r.ctl.previous(K);
  r.ctl.set_play_mode(K, true, Repeat::ALL);
  r.ctl.set_crossfade(K, true);
  r.ctl.set_room_volume(K, 1);
  r.ctl.play_favorite(K, "FV:2/2");
  r.ctl.stop_playback(K);
  r.ctl.join(K, B);
  r.step();
  r.ctl.leave(K);
  r.step();
  CHECK(r.refused.empty());
  for (const char *action : {"Pause", "Next", "Previous", "SetPlayMode", "SetCrossfadeMode", "SetVolume",
                             "RemoveAllTracksFromQueue", "AddURIToQueue", "Stop", "BecomeCoordinatorOfStandaloneGroup"})
    CHECK(r.count(K, action) == 1);
  CHECK(r.count(K, "Play") == 2 && r.count(K, "SetAVTransportURI") == 2);
  CHECK(r.net.get(K).volume == 1);
  // Nobody else got one.
  CHECK(r.commands() == 15);  // and one Seek
}

// The screen gets what any failed command gives, and the room stays online.
TEST(controller_shows_a_refusal) {
  Rig r;
  r.boot();
  r.ctl.set_room_volume(K, 30);
  r.step();
  const auto failed = r.failures(K);
  CHECK(failed.size() == 1 && failed[0] == "SetVolume: SetVolume: refused by the speaker guard: volume 30 is above 1");
  CHECK(r.ctl.snapshot().room(K)->online && r.ctl.snapshot().room(K)->volume == 20 && r.net.get(K).volume == 20);
  r.ctl.set_group_volume(K, 1);
  r.ctl.begin_group_volume(K);
  r.step();
  CHECK(r.failures(K).size() == 3 && r.commands() == 0);
}

TEST(controller_group_all) {
  Rig r;
  r.boot();
  r.ctl.group_all(K);
  r.step();
  const auto failed = r.failures(K);
  CHECK(failed.size() == 1 && failed[0] == "GroupAll: refused by the speaker guard: Group all is not permitted");
  // Not even the rooms on the list.
  CHECK(r.commands() == 0 && r.net.get(B).coordinator == B && r.net.get(O).coordinator == D);
  CHECK(std::any_of(r.log.begin(), r.log.end(), [](const std::string &l) { return contains(l, "Group all is not permitted"); }));
}
