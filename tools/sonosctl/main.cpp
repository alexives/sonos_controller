// sonosctl: Mac test program for the Sonos core. Read calls and event
// subscriptions only, except `call`, which sends any action as given.
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <atomic>

#include "controller.h"
#include "discovery.h"
#include "gena.h"
#include "services.h"
#include "soap.h"
#include "topology.h"

using namespace sonos_core;

namespace {

volatile sig_atomic_t g_stop = 0;

void usage() {
  fprintf(stderr,
          "usage: sonosctl <command> [args]\n"
          "  discover [--ssdp]          find players (mDNS, or SSDP)\n"
          "  rooms [ip]                 groups and visible rooms, with households\n"
          "  state [ip]                 transport, track, volume per group\n"
          "  favorites [ip]             Sonos favorites\n"
          "  alarms [ip]                alarms and the running alarm\n"
          "  actions <ip> <Service>     actions the speaker's SCPD lists\n"
          "  events <seconds> [ip]      subscribe and print decoded events\n"
          "  watch <seconds>            run the controller; print changes and the UI state\n"
          "  alarmtest <room>                    CHANGES SPEAKERS: a temporary alarm, snoozed,\n"
          "                                      stopped and deleted; the room is restored\n"
          "  cmdtest <queue room> <room> <room2>   CHANGES SPEAKERS: runs every UI command\n"
          "                             once and restores the previous state\n"
          "  call <ip> <Service> <Action> [Name=Value...]   raw SOAP call\n"
          "With no ip, the first player that mDNS finds is used.\n");
}

std::string any_player(std::string ip_arg) {
  if (!ip_arg.empty())
    return ip_arg;
  std::string err;
  auto players = discover(2000, &err);
  if (players.empty()) {
    fprintf(stderr, "no players found%s%s\n", err.empty() ? "" : ": ", err.c_str());
    exit(1);
  }
  return players.front().ip;
}

bool load_topology(const std::string &ip, Topology &topo) {
  std::string err;
  if (!get_zone_group_state(ip, topo, &err)) {
    fprintf(stderr, "%s\n", err.c_str());
    return false;
  }
  return true;
}

int cmd_discover(bool ssdp) {
  std::string err;
  auto t0 = std::chrono::steady_clock::now();
  auto players = ssdp ? ssdp_discover(2000, &err) : mdns_discover(2000, &err);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  if (!err.empty())
    fprintf(stderr, "warning: %s\n", err.c_str());
  printf("%zu players by %s in %lld ms\n", players.size(), ssdp ? "SSDP" : "mDNS", static_cast<long long>(ms));
  for (const auto &p : players) {
    DeviceInfo info;
    std::string derr;
    if (read_device_info(p.ip, info, &derr)) {
      printf("  %-15s %-26s S%d %-6s %-20s %s\n", p.ip.c_str(), info.uuid.c_str(), info.sw_gen,
             info.display_version.c_str(), info.model.c_str(), info.room.c_str());
    } else {
      printf("  %-15s %-26s (%s)\n", p.ip.c_str(), p.uuid.c_str(), derr.c_str());
    }
    if (!p.household.empty())
      printf("                  household %s\n", p.household.c_str());
  }
  return players.empty() ? 1 : 0;
}

int cmd_rooms(const std::string &ip) {
  Topology topo;
  if (!load_topology(ip, topo))
    return 1;
  std::map<std::string, std::string> household;  // uuid -> household
  for (const auto &r : topo.rooms) {
    std::string h, err;
    household[r.uuid] = get_household_id(r.ip, h, &err) ? h : "(" + err + ")";
  }
  printf("%zu groups, %zu visible rooms, %zu hidden\n", topo.groups.size(), topo.rooms.size(), topo.hidden.size());
  for (const auto &g : topo.groups) {
    printf("group %s\n", g.id.c_str());
    for (const auto &m : g.members) {
      const Room *r = topo.room(m);
      printf("  %s %-22s %-15s %s  household %s", r->is_coordinator() ? "*" : " ", r->name.c_str(), r->ip.c_str(),
             r->uuid.c_str(), household[r->uuid].c_str());
      if (!r->satellites.empty())
        printf("  (+%zu bonded)", r->satellites.size());
      printf("\n");
    }
  }
  printf("hidden:");
  for (const auto &h : topo.hidden)
    printf(" %s", h.c_str());
  printf("\n");
  return 0;
}

int cmd_state(const std::string &ip) {
  Topology topo;
  if (!load_topology(ip, topo))
    return 1;
  for (const auto &g : topo.groups) {
    const Room *c = topo.room(g.coordinator);
    std::string err;
    TransportInfo ti;
    PositionInfo pi;
    MediaInfo mi;
    int gvol = -1;
    bool gmute = false, xfade = false;
    std::string mode;
    get_transport_info(c->ip, ti, &err);
    get_position_info(c->ip, pi, &err);
    get_media_info(c->ip, mi, &err);
    get_group_volume(c->ip, gvol, &err);
    get_group_mute(c->ip, gmute, &err);
    get_play_mode(c->ip, mode, &err);
    get_crossfade_mode(c->ip, xfade, &err);
    printf("%s: %s  group volume %d%s  %s  crossfade %s\n", c->name.c_str(), ti.state.c_str(), gvol,
           gmute ? " (muted)" : "", mode.c_str(), xfade ? "on" : "off");
    std::string title = !mi.meta.title.empty() && pi.meta.creator.empty() ? mi.meta.title : pi.meta.title;
    if (!pi.meta.stream_content.empty())
      printf("  now: %s\n", pi.meta.stream_content.c_str());
    if (!title.empty())
      printf("  title: %s%s%s\n", title.c_str(), pi.meta.creator.empty() ? "" : " - ",
             pi.meta.creator.c_str());
    if (!pi.meta.album_art.empty())
      printf("  art: %s\n", pi.meta.album_art.c_str());
    if (!pi.duration.empty() && pi.duration != "0:00:00")
      printf("  position: %s / %s\n", pi.rel_time.c_str(), pi.duration.c_str());
    for (const auto &m : g.members) {
      const Room *r = topo.room(m);
      int vol = -1;
      bool mute = false;
      get_volume(r->ip, vol, &err);
      get_mute(r->ip, mute, &err);
      printf("  - %-22s volume %d%s\n", r->name.c_str(), vol, mute ? " (muted)" : "");
    }
    if (!err.empty())
      printf("  last error: %s\n", err.c_str());
  }
  return 0;
}

int cmd_favorites(const std::string &ip) {
  Favorites favs;
  std::string err;
  if (!browse_favorites(ip, favs, &err)) {
    fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  printf("%zu of %d favorites, UpdateID %s\n", favs.items.size(), favs.total, favs.update_id.c_str());
  for (const auto &f : favs.items) {
    printf("  %-40s %-14s %-11s %s\n", f.title.c_str(), f.description.c_str(),
           favorite_plays_direct(f) ? "direct" : "queue", favorite_queue_uri(f).substr(0, 60).c_str());
  }
  return 0;
}

int cmd_alarms(const std::string &ip) {
  Topology topo;
  load_topology(ip, topo);
  Alarms alarms;
  std::string err;
  if (!list_alarms(ip, alarms, &err)) {
    fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  printf("%zu alarms, version %s\n", alarms.items.size(), alarms.version.c_str());
  for (const auto &a : alarms.items) {
    const Room *r = topo.room(a.room_uuid);
    printf("  #%-5s %s %-10s %s  %-20s vol %d  %s\n", a.id.c_str(), a.start_time.c_str(), a.recurrence.c_str(),
           a.enabled ? "on " : "off", r ? r->name.c_str() : a.room_uuid.c_str(), a.volume, a.play_mode.c_str());
  }
  for (const auto &g : topo.groups) {
    const Room *c = topo.room(g.coordinator);
    RunningAlarm ra;
    if (get_running_alarm(c->ip, ra, &err) && ra.running)
      printf("  RUNNING on %s: alarm %s since %s\n", c->name.c_str(), ra.alarm_id.c_str(),
             ra.logged_start_time.c_str());
  }
  return 0;
}

int cmd_actions(const std::string &ip, const std::string &service) {
  const ServiceInfo *svc = service_by_name(service);
  if (svc == nullptr) {
    fprintf(stderr, "unknown service %s\n", service.c_str());
    return 2;
  }
  std::vector<std::string> actions;
  std::string err;
  if (!get_actions(ip, static_cast<Service>(svc - &service_info(Service::AV_TRANSPORT)), actions, &err)) {
    fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  for (const auto &a : actions)
    printf("%s\n", a.c_str());
  return 0;
}

int cmd_events(int seconds, const std::string &ip) {
  Topology topo;
  if (!load_topology(ip, topo))
    return 1;
  std::map<std::string, std::string> name_by_ip;
  for (const auto &r : topo.rooms)
    name_by_ip[r.ip] = r.name;
  GenaClient gena;
  if (!gena.start()) {
    fprintf(stderr, "cannot open NOTIFY server\n");
    return 1;
  }
  printf("NOTIFY server on port %u\n", gena.port());
  auto sub = [&](const std::string &sip, Service s) {
    std::string err;
    if (!gena.subscribe(sip, s, &err))
      printf("subscribe %s %s failed: %s\n", name_by_ip[sip].c_str(), service_info(s).name, err.c_str());
  };
  for (const auto &g : topo.groups) {
    const Room *c = topo.room(g.coordinator);
    sub(c->ip, Service::AV_TRANSPORT);
    sub(c->ip, Service::GROUP_RENDERING_CONTROL);
  }
  sub(ip, Service::ZONE_GROUP_TOPOLOGY);
  sub(ip, Service::ALARM_CLOCK);
  printf("%zu subscriptions; listening for %d s (Ctrl-C ends early)\n", gena.count(), seconds);

  signal(SIGINT, [](int) { g_stop = 1; });
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  int events = 0;
  while (!g_stop && std::chrono::steady_clock::now() < end) {
    gena.poll(
        500,
        [&](const GenaEvent &ev) {
          events++;
          printf("[%s %s seq %u]", name_by_ip[ev.ip].c_str(), service_info(ev.service).name, ev.seq);
          if (!ev.last_change.empty()) {
            for (const auto &c : ev.last_change) {
              if (c.name == "CurrentTrackMetaData" || c.name == "AVTransportURIMetaData" ||
                  c.name == "NextTrackMetaData" || c.name == "EnqueuedTransportURIMetaData") {
                auto items = parse_didl(c.val);
                if (!items.empty() && (!items[0].title.empty() || !items[0].stream_content.empty()))
                  printf(" %s={%s%s%s}", c.name.c_str(), items[0].title.c_str(),
                         items[0].stream_content.empty() ? "" : " | ", items[0].stream_content.c_str());
                continue;
              }
              std::string v = c.val.size() > 60 ? c.val.substr(0, 60) + "..." : c.val;
              printf(" %s%s%s=%s", c.name.c_str(), c.channel.empty() ? "" : "/", c.channel.c_str(), v.c_str());
            }
          }
          for (const auto &p : ev.properties) {
            if (p.first == "LastChange")
              continue;
            if (p.first == "ZoneGroupState") {
              Topology t;
              parse_zone_group_state(p.second, t);
              printf(" ZoneGroupState={%zu groups, %zu rooms}", t.groups.size(), t.rooms.size());
              continue;
            }
            std::string v = p.second.size() > 60 ? p.second.substr(0, 60) + "..." : p.second;
            printf(" %s=%s", p.first.c_str(), v.c_str());
          }
          printf("\n");
          fflush(stdout);
        },
        [&](const std::string &lip, Service s) {
          printf("lost subscription %s %s\n", name_by_ip[lip].c_str(), service_info(s).name);
        });
  }
  printf("%d events; unsubscribing\n", events);
  gena.stop();
  return 0;
}

void print_group(const State &s, const GroupState &g) {
  printf("  group %-24s %-13s %-7s vol %3d%s%s%s\n", g.display_name.c_str(), play_state_name(g.play_state),
         source_name(g.source), g.group_volume, g.group_mute ? " muted" : "", g.group_volume_changeable ? "" : " fixed",
         g.subscribed ? "" : " (polled)");
  if (!g.title.empty() || !g.station.empty())
    printf("        %s%s%s%s%s\n", g.title.c_str(), g.artist.empty() ? "" : " - ", g.artist.c_str(),
           g.station.empty() ? "" : "  | station: ", g.station.c_str());
  if (!g.art_url.empty())
    printf("        art: %.70s\n", g.art_url.c_str());
  printf("        actions:%s%s%s%s%s%s  shuffle %s repeat %s crossfade %s  applies:%s%s%s%s\n",
         g.actions.play ? " play" : "", g.actions.pause ? " pause" : "", g.actions.stop ? " stop" : "",
         g.actions.next ? " next" : "", g.actions.previous ? " previous" : "", g.actions.seek ? " seek" : "",
         g.shuffle ? "on" : "off", repeat_name(g.repeat), g.crossfade ? "on" : "off",
         g.play_modes.shuffle ? " shuffle" : "", g.play_modes.repeat ? " repeat" : "",
         g.play_modes.repeat_one ? " repeat-one" : "", g.play_modes.crossfade ? " crossfade" : "");
  if (!g.playing_favorite.empty()) {
    const Favorite *f = s.favorite(g.playing_favorite);
    printf("        playing favorite: %s\n", f ? f->title.c_str() : g.playing_favorite.c_str());
  }
  if (g.alarm_running)
    printf("        ALARM %s at %s in %s%s\n", g.alarm.id.c_str(), g.alarm.start_time.c_str(),
           g.alarm.room_label.c_str(), g.snooze_running ? " (snoozed)" : "");
  for (const auto &m : g.members) {
    const RoomState *r = s.room(m);
    if (r == nullptr)
      continue;
    printf("        - %-22s vol %3d%s%s%s%s\n", r->label.c_str(), r->volume, r->mute ? " muted" : "",
           r->fixed_volume ? " FIXED VOLUME" : "", r->volume_available ? "" : " (no volume)",
           r->online ? "" : " OFFLINE");
  }
}

void print_state(const State &s) {
  printf("%zu rooms, %zu groups, %zu playable favorites, default room %s\n", s.rooms.size(), s.groups.size(),
         s.favorites.size(), s.default_room.empty() ? "(none)" : s.default_room.c_str());
  for (const auto &g : s.groups)
    print_group(s, g);
  if (!s.groups.empty()) {
    const GroupState &sel = s.groups.front();
    printf("  add speakers to %s:\n", sel.display_name.c_str());
    for (const auto &r : s.rooms) {
      Eligibility e = s.eligibility(r.uuid, sel.coordinator);
      if (e.listed)
        printf("        %-22s %s\n", r.label.c_str(), e.can_join ? "+ Add" : e.text.c_str());
    }
  }
  printf("  favorites:\n");
  for (const auto &f : s.favorites)
    printf("        %-6s %-36s %-12s %s\n", f.id.substr(f.id.find('/') + 1).c_str(), f.title.c_str(),
           f.description.c_str(), f.plays_direct ? "direct" : "queue");
}

int cmd_watch(int seconds) {
  ControllerConfig cfg;
  cfg.event_port = 0;
  Controller ctl(cfg);
  ctl.set_log([](LogLevel l, const char *msg) {
    static const char *names[] = {"E", "W", "I", "D"};
    if (l != LogLevel::DEBUG)
      printf("[%s] %s\n", names[static_cast<int>(l)], msg);
  });
  std::atomic<bool> run{true};
  std::thread worker([&] {
    ctl.start();
    while (run)
      ctl.step();
    ctl.stop();
  });
  signal(SIGINT, [](int) { g_stop = 1; });
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  std::map<std::string, int> counts;
  while (!g_stop && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto changes = ctl.take_changes();
    if (changes.empty())
      continue;
    State s = ctl.snapshot();
    for (const auto &c : changes) {
      counts[change_name(c.kind)]++;
      std::string what = c.id;
      if (c.kind == Change::GROUP || c.kind == Change::ALARM_STARTED || c.kind == Change::ALARM_ENDED) {
        const GroupState *g = s.group(c.id);
        if (g)
          what = g->display_name + ": " + play_state_name(g->play_state) + " " + source_name(g->source) + " vol " +
                 std::to_string(g->group_volume) + "  " + g->title;
      } else if (c.kind == Change::ROOM_VOLUME) {
        const RoomState *r = s.room(c.id);
        if (r)
          what = r->label + " vol " + std::to_string(r->volume) + (r->fixed_volume ? " fixed" : "");
      } else if (c.kind == Change::TOPOLOGY) {
        what = std::to_string(s.groups.size()) + " groups, " + std::to_string(s.rooms.size()) + " rooms";
      } else if (c.kind == Change::FAVORITES) {
        what = std::to_string(s.favorites.size()) + " playable favorites";
      }
      printf("change %-14s %s%s%s\n", change_name(c.kind), what.c_str(), c.text.empty() ? "" : "  ", c.text.c_str());
    }
    fflush(stdout);
  }
  printf("\nchange counts:");
  for (const auto &kv : counts)
    printf(" %s=%d", kv.first.c_str(), kv.second);
  printf("\n%u subscriptions\n", (unsigned) ctl.subscription_count());
  print_state(ctl.snapshot());
  run = false;
  worker.join();
  return 0;
}

// ---- cmdtest: every UI command once, against real speakers ----

struct Saved {
  std::string uuid, ip, uri, meta, mode;
  int volume = -1;
  bool crossfade = false;
  std::string state;
};

Saved save_room(const RoomState &r) {
  Saved s;
  s.uuid = r.uuid;
  s.ip = r.ip;
  MediaInfo mi;
  TransportInfo ti;
  get_volume(r.ip, s.volume, nullptr);
  get_play_mode(r.ip, s.mode, nullptr);
  get_crossfade_mode(r.ip, s.crossfade, nullptr);
  get_transport_info(r.ip, ti, nullptr);
  s.state = ti.state;
  SoapResult m = soap_call(r.ip, Service::AV_TRANSPORT, "GetMediaInfo", {{"InstanceID", "0"}});
  s.uri = m.get("CurrentURI");
  s.meta = m.get("CurrentURIMetaData");
  return s;
}

int g_cmd_fail = 0, g_cmd_pass = 0;

void expect(bool ok, const char *what) {
  printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
  fflush(stdout);
  (ok ? g_cmd_pass : g_cmd_fail)++;
}

template<typename F> bool wait_for(Controller &ctl, F pred, int ms = 8000) {
  auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    State s = ctl.snapshot();
    if (pred(s))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  return false;
}

const RoomState *by_label(const State &s, const std::string &label) {
  for (const auto &r : s.rooms)
    if (r.label == label || r.name == label)
      return &r;
  return nullptr;
}

int cmd_cmdtest(const std::string &qlabel, const std::string &alabel, const std::string &blabel) {
  ControllerConfig cfg;
  cfg.event_port = 0;
  Controller ctl(cfg);
  ctl.set_log([](LogLevel l, const char *msg) {
    if (l <= LogLevel::WARN)
      printf("  [log] %s\n", msg);
  });
  std::atomic<bool> run{true};
  std::thread worker([&] {
    ctl.start();
    while (run)
      ctl.step();
    ctl.stop();
  });
  std::vector<std::string> failures;
  if (!wait_for(ctl, [](const State &s) { return !s.favorites.empty() && !s.groups.empty(); }, 20000)) {
    printf("no state\n");
    run = false;
    worker.join();
    return 1;
  }
  State s0 = ctl.snapshot();
  const RoomState *q = by_label(s0, qlabel), *a = by_label(s0, alabel), *b = by_label(s0, blabel);
  if (!q || !a || !b || s0.group_of_room(q->uuid)->members.size() != 1 ||
      s0.group_of_room(a->uuid)->members.size() != 1 || s0.group_of_room(b->uuid)->members.size() != 1) {
    printf("each room must exist and be a group of its own\n");
    run = false;
    worker.join();
    return 2;
  }
  std::string Q = q->uuid, A = a->uuid, B = b->uuid;
  Saved sq = save_room(*q), sa = save_room(*a), sb = save_room(*b);
  printf("saved: %s %s vol %d | %s %s vol %d | %s %s vol %d\n", q->label.c_str(), sq.state.c_str(), sq.volume,
         a->label.c_str(), sa.state.c_str(), sa.volume, b->label.c_str(), sb.state.c_str(), sb.volume);
  auto grp = [](const State &s, const std::string &c) { return s.group(c); };

  // 1. Room volume (coalesced: three values, the last one wins).
  printf("room volume on %s\n", a->label.c_str());
  ctl.set_room_volume(A, 9);
  ctl.set_room_volume(A, 7);
  ctl.set_room_volume(A, 6);
  expect(wait_for(ctl, [&](const State &s) { return s.room(A)->volume == 6; }), "SetVolume: room volume 6 by event");
  ctl.set_room_volume(Q, 10);
  expect(wait_for(ctl, [&](const State &s) {
           for (const auto &c : ctl.take_changes())
             if (c.kind == Change::COMMAND_FAILED && c.id == Q)
               return true;
           return false;
         }, 2000),
         "SetVolume refused for the fixed-volume room");

  // 2. Join, group volume with ratio, Group all, Remove.
  printf("grouping\n");
  ctl.set_room_volume(B, 12);
  wait_for(ctl, [&](const State &s) { return s.room(B)->volume == 12; });
  ctl.join(B, A);
  expect(wait_for(ctl, [&](const State &s) { auto *g = grp(s, A); return g && g->members.size() == 2; }, 10000),
         "Join: B in A's group, 'A + 1'");
  expect(wait_for(ctl, [&](const State &s) { return s.group(B) == nullptr; }), "Join: B's old group is gone");
  // Right after a join the group volume still counts the coordinator only;
  // a snapshot taken then holds one room. Wait for the 6/12 average.
  expect(wait_for(ctl, [&](const State &s) { return grp(s, A)->group_volume == 9; }, 10000),
         "group volume is the member average (9) after the join");
  ctl.begin_group_volume(A);
  ctl.set_group_volume(A, 14);
  ctl.set_group_volume(A, 16);
  ctl.set_group_volume(A, 18);  // coalesced: 18 wins
  expect(wait_for(ctl, [&](const State &s) { return grp(s, A)->group_volume == 18; }), "SetGroupVolume: 18");
  wait_for(ctl, [&](const State &s) { return s.room(A)->volume > 6 && s.room(B)->volume > 12; }, 4000);
  {
    State s = ctl.snapshot();
    int va = s.room(A)->volume, vb = s.room(B)->volume;
    printf("    members now %d and %d\n", va, vb);
    expect(va > 6 && vb > 12 && vb > va, "both members rise and keep their order");
  }
  ctl.set_group_volume(A, 9);
  expect(wait_for(ctl, [&](const State &s) { return s.room(A)->volume == 6 && s.room(B)->volume == 12; }),
         "SetGroupVolume back to 9: members back to 6 and 12");
  // Group all with every other room hidden: only Q joins.
  for (const auto &r : s0.rooms)
    if (r.uuid != Q && r.uuid != A && r.uuid != B)
      ctl.set_room_hidden(r.uuid, true);
  ctl.group_all(A);
  expect(wait_for(ctl, [&](const State &s) { auto *g = grp(s, A); return g && g->members.size() == 3; }, 10000),
         "Group all: the fixed-volume room joins; hidden rooms do not");
  ctl.begin_group_volume(A);
  ctl.set_group_volume(A, 12);
  wait_for(ctl, [&](const State &s) { return grp(s, A)->group_volume == 12; }, 4000);
  {
    State s = ctl.snapshot();
    printf("    group %d: members %d %d %d\n", grp(s, A)->group_volume, s.room(A)->volume, s.room(B)->volume,
           s.room(Q)->volume);
    expect(s.room(Q)->volume == sq.volume, "fixed-volume member keeps its volume");
    expect(s.room(B)->volume > s.room(A)->volume, "variable members keep their order");
  }
  ctl.leave(A);
  expect(wait_for(ctl, [&](const State &s) {
           for (const auto &c : ctl.take_changes())
             if (c.kind == Change::COMMAND_FAILED && c.id == A)
               return true;
           return false;
         }, 2000),
         "Remove refused for the coordinator");
  ctl.leave(Q);
  ctl.leave(B);
  expect(wait_for(ctl, [&](const State &s) { return s.group(Q) && s.group(B) && grp(s, A)->members.size() == 1; },
                  12000),
         "Remove: both rooms are groups of their own again");
  for (const auto &r : s0.rooms)
    ctl.set_room_hidden(r.uuid, false);

  // 3. Direct favorite (radio) on A: play, stop.
  const Favorite *radio = nullptr, *album = nullptr;
  for (const auto &f : s0.favorites) {
    if (f.plays_direct && !radio && f.uri.find("x-sonosapi-stream:") == 0)
      radio = &f;
    if (!f.plays_direct && !album)
      album = &f;
  }
  ctl.set_room_volume(A, 4);
  wait_for(ctl, [&](const State &s) { return s.room(A)->volume == 4; });
  if (radio) {
    printf("favorite %s (direct) on %s\n", radio->title.c_str(), a->label.c_str());
    ctl.play_favorite(A, radio->id);
    expect(wait_for(ctl, [&](const State &s) {
             auto *g = grp(s, A);
             return g->play_state == PlayState::PLAYING && g->playing_favorite == radio->id;
           }, 15000),
           "PlayFavorite direct: playing, playing_favorite set");
    State s = ctl.snapshot();
    expect(grp(s, A)->source == Source::STREAM && !grp(s, A)->actions.next, "radio: stream source, no Next");
    ctl.stop_playback(A);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, A)->play_state == PlayState::STOPPED; }),
           "Stop: stopped");
  }

  // 4. Queue favorite on Q: play, pause, play, next, previous, play mode, crossfade.
  if (album) {
    printf("favorite %s (queue) on %s\n", album->title.c_str(), q->label.c_str());
    ctl.play_favorite(Q, album->id);
    expect(wait_for(ctl, [&](const State &s) {
             auto *g = grp(s, Q);
             return g->play_state == PlayState::PLAYING && g->source == Source::QUEUE;
           }, 15000),
           "PlayFavorite queue: playing from the queue");
    expect(wait_for(ctl, [&](const State &s) {
             auto &a = grp(s, Q)->actions;
             return a.next && a.pause && !a.previous;
           }),
           "queue, first track: Next and Pause allowed, no Previous");
    State s = ctl.snapshot();
    auto *g = grp(s, Q);
    printf("    now: %s - %s\n", g->title.c_str(), g->artist.c_str());
    std::string first = g->title;
    ctl.next(Q);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->title != first && !grp(s, Q)->title.empty(); }),
           "Next: another track");
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->actions.previous; }),
           "second track: Previous allowed");
    ctl.previous(Q);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->title == first; }), "Previous: first track again");
    ctl.pause(Q);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->play_state == PlayState::PAUSED; }), "Pause: paused");
    ctl.play(Q);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->play_state == PlayState::PLAYING; }), "Play: playing");
    ctl.set_play_mode(Q, true, Repeat::ALL);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->shuffle && grp(s, Q)->repeat == Repeat::ALL; }),
           "SetPlayMode: shuffle + repeat all");
    ctl.set_play_mode(Q, false, Repeat::ONE);
    expect(wait_for(ctl, [&](const State &s) { return !grp(s, Q)->shuffle && grp(s, Q)->repeat == Repeat::ONE; }),
           "SetPlayMode: repeat one");
    ctl.set_crossfade(Q, !sq.crossfade);
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->crossfade == !sq.crossfade; }), "SetCrossfadeMode");
    ctl.stop_alarm(Q);  // the alarm Stop is the same Stop call
    expect(wait_for(ctl, [&](const State &s) { return grp(s, Q)->play_state == PlayState::STOPPED; }),
           "Stop (alarm overlay call): stopped");
  }

  // 5. Restore.
  printf("restore\n");
  run = false;
  worker.join();
  auto restore = [](const Saved &sv, bool clear_queue) {
    stop(sv.ip, nullptr);
    if (clear_queue)
      soap_call(sv.ip, Service::AV_TRANSPORT, "RemoveAllTracksFromQueue", {{"InstanceID", "0"}});
    if (!sv.uri.empty())
      soap_call(sv.ip, Service::AV_TRANSPORT, "SetAVTransportURI",
                {{"InstanceID", "0"}, {"CurrentURI", sv.uri}, {"CurrentURIMetaData", sv.meta}});
    if (!sv.mode.empty())
      set_play_mode(sv.ip, sv.mode, nullptr);
    set_crossfade_mode(sv.ip, sv.crossfade, nullptr);
    if (sv.volume >= 0)
      set_volume(sv.ip, sv.volume, nullptr);
  };
  restore(sq, true);
  restore(sa, false);
  restore(sb, false);
  std::this_thread::sleep_for(std::chrono::seconds(2));
  Saved rq, ra, rb;
  for (auto *p : {&sq, &sa, &sb}) {
    Saved now;
    RoomState r;
    r.uuid = p->uuid;
    r.ip = p->ip;
    now = save_room(r);
    bool same = now.volume == p->volume && now.mode == p->mode && now.crossfade == p->crossfade &&
                (p->uri.empty() || now.uri == p->uri) && now.state == p->state;
    printf("    %s: state %s vol %d mode %s uri %.50s\n", p->ip.c_str(), now.state.c_str(), now.volume,
           now.mode.c_str(), now.uri.c_str());
    expect(same, "restored state, volume, play mode, crossfade and source");
  }
  printf("%d passed, %d failed\n", g_cmd_pass, g_cmd_fail);
  return g_cmd_fail == 0 ? 0 : 1;
}

// ---- alarmtest: SnoozeAlarm and the alarm Stop, with a temporary alarm ----
//
// Makes a one-time alarm about 70 s ahead in <room> (volume 5, the Sonos
// chime), waits for the controller to see it start, snoozes it through the
// controller, stops it, deletes the alarm and restores the room.

int cmd_alarmtest(const std::string &label) {
  ControllerConfig cfg;
  cfg.event_port = 0;
  Controller ctl(cfg);
  ctl.set_log([](LogLevel l, const char *msg) {
    if (l <= LogLevel::WARN || strstr(msg, "Alarm event") != nullptr || strstr(msg, "Snooze") != nullptr)
      printf("  [log] %s\n", msg);
  });
  std::atomic<bool> run{true};
  std::thread worker([&] {
    ctl.start();
    while (run)
      ctl.step();
    ctl.stop();
  });
  auto finish = [&](int code) {
    run = false;
    worker.join();
    printf("%d passed, %d failed\n", g_cmd_pass, g_cmd_fail);
    return code;
  };
  if (!wait_for(ctl, [](const State &s) { return !s.groups.empty() && s.version > 0; }, 20000)) {
    printf("no state\n");
    return finish(1);
  }
  State s0 = ctl.snapshot();
  const RoomState *room = by_label(s0, label);
  if (room == nullptr || !room->is_coordinator || s0.group(room->uuid)->members.size() != 1) {
    printf("%s must be a room on its own\n", label.c_str());
    return finish(1);
  }
  const std::string uuid = room->uuid, ip = room->ip;
  Saved saved = save_room(*room);
  SoapResult pos0 = soap_call(ip, Service::AV_TRANSPORT, "GetPositionInfo", {{"InstanceID", "0"}});
  const std::string track = pos0.get("Track"), rel = pos0.get("RelTime");
  printf("saved %s: state %s vol %d mode %s track %s at %s\n", label.c_str(), saved.state.c_str(), saved.volume,
         saved.mode.c_str(), track.c_str(), rel.c_str());

  SoapResult now = soap_call(ip, Service::ALARM_CLOCK, "GetTimeNow", {});
  std::string local = now.get("CurrentLocalTime");  // "2026-12-20 15:02:33"
  int h = 0, m = 0, sec = 0;
  if (sscanf(local.c_str() + (local.size() > 10 ? 11 : 0), "%d:%d:%d", &h, &m, &sec) != 3) {
    printf("no speaker time: %s\n", local.c_str());
    return finish(1);
  }
  int t = (h * 3600 + m * 60 + sec + 70) % 86400;
  char start[16];
  snprintf(start, sizeof start, "%02d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
  SoapResult made = soap_call(ip, Service::ALARM_CLOCK, "CreateAlarm",
                              {{"StartLocalTime", start}, {"Duration", "00:05:00"}, {"Recurrence", "ONCE"},
                               {"Enabled", "1"}, {"RoomUUID", uuid}, {"ProgramURI", "x-rincon-buzzer:0"},
                               {"ProgramMetaData", ""}, {"PlayMode", "NORMAL"}, {"Volume", "5"},
                               {"IncludeLinkedZones", "0"}});
  std::string id = made.get("AssignedID");
  expect(made.ok && !id.empty(), "CreateAlarm (temporary, volume 5)");
  if (id.empty())
    return finish(1);
  printf("alarm #%s at %s (speaker time %s)\n", id.c_str(), start, local.c_str());

  auto grp = [&](const State &s) { return s.group(uuid); };
  bool rang = wait_for(ctl, [&](const State &s) { auto *g = grp(s); return g && g->alarm_running; }, 150000);
  expect(rang, "alarm_running seen by the controller");
  if (rang) {
    State s = ctl.snapshot();
    expect(grp(s)->alarm.id == id, "alarm info names the temporary alarm");
    printf("ALARM UP\n");
    fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(25));  // time for a panel screenshot
    ctl.snooze_alarm(uuid, 9);
    // The speaker keeps AlarmRunning at 1 while snoozed.
    expect(wait_for(ctl, [&](const State &s) { auto *g = grp(s); return g && g->snooze_running; }, 15000),
           "SnoozeAlarm: snooze_running");
    printf("SNOOZED\n");
    fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(15));  // time for the panel to close its overlay
    ctl.stop_alarm(uuid);
    std::this_thread::sleep_for(std::chrono::seconds(3));
  }
  SoapResult gone = soap_call(ip, Service::ALARM_CLOCK, "DestroyAlarm", {{"ID", id}});
  expect(gone.ok, "DestroyAlarm (the temporary alarm)");
  expect(wait_for(ctl, [&](const State &s) { auto *g = grp(s); return g && !g->alarm_running && !g->snooze_running; }, 15000),
         "no alarm or snooze left");

  run = false;
  worker.join();
  stop(ip, nullptr);
  if (!saved.uri.empty())
    soap_call(ip, Service::AV_TRANSPORT, "SetAVTransportURI",
              {{"InstanceID", "0"}, {"CurrentURI", saved.uri}, {"CurrentURIMetaData", saved.meta}});
  if (!saved.mode.empty())
    set_play_mode(ip, saved.mode, nullptr);
  set_crossfade_mode(ip, saved.crossfade, nullptr);
  if (saved.volume >= 0)
    set_volume(ip, saved.volume, nullptr);
  if (saved.uri.rfind("x-rincon-queue:", 0) == 0 && !track.empty() && track != "0") {
    soap_call(ip, Service::AV_TRANSPORT, "Seek", {{"InstanceID", "0"}, {"Unit", "TRACK_NR"}, {"Target", track}});
    if (!rel.empty() && rel != "NOT_IMPLEMENTED")
      soap_call(ip, Service::AV_TRANSPORT, "Seek", {{"InstanceID", "0"}, {"Unit", "REL_TIME"}, {"Target", rel}});
  }
  if (saved.state == "PLAYING")
    soap_call(ip, Service::AV_TRANSPORT, "Play", {{"InstanceID", "0"}, {"Speed", "1"}});
  std::this_thread::sleep_for(std::chrono::seconds(3));
  RoomState r;
  r.uuid = uuid;
  r.ip = ip;
  Saved after = save_room(r);
  SoapResult pos1 = soap_call(ip, Service::AV_TRANSPORT, "GetPositionInfo", {{"InstanceID", "0"}});
  printf("    %s: state %s vol %d mode %s track %s at %s\n", ip.c_str(), after.state.c_str(), after.volume,
         after.mode.c_str(), pos1.get("Track").c_str(), pos1.get("RelTime").c_str());
  expect(pos1.get("Track") == track, "same queue track");
  expect(after.volume == saved.volume && after.mode == saved.mode && after.crossfade == saved.crossfade &&
             (saved.uri.empty() || after.uri == saved.uri) && after.state == saved.state,
         "restored state, volume, play mode, crossfade and source");
  SoapResult list = soap_call(ip, Service::ALARM_CLOCK, "ListAlarms", {});
  expect(list.get("CurrentAlarmList").find("ID=\"" + id + "\"") == std::string::npos, "alarm list no longer has it");
  printf("%d passed, %d failed\n", g_cmd_pass, g_cmd_fail);
  return g_cmd_fail == 0 ? 0 : 1;
}

int cmd_call(int argc, char **argv) {
  if (argc < 5) {
    usage();
    return 2;
  }
  const ServiceInfo *svc = service_by_name(argv[3]);
  if (svc == nullptr) {
    fprintf(stderr, "unknown service %s\n", argv[3]);
    return 2;
  }
  Args args;
  for (int i = 5; i < argc; i++) {
    std::string a = argv[i];
    size_t eq = a.find('=');
    args.emplace_back(a.substr(0, eq), eq == std::string::npos ? "" : a.substr(eq + 1));
  }
  SoapResult r = soap_call(argv[2], static_cast<Service>(svc - &service_info(Service::AV_TRANSPORT)), argv[4], args);
  if (!r.ok) {
    printf("error: %s\n", r.error.c_str());
    return 1;
  }
  for (const auto &kv : r.out)
    printf("%s = %s\n", kv.first.c_str(), kv.second.c_str());
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    usage();
    return 2;
  }
  std::string cmd = argv[1];
  std::string arg2 = argc > 2 ? argv[2] : "";
  if (cmd == "discover")
    return cmd_discover(arg2 == "--ssdp");
  if (cmd == "rooms")
    return cmd_rooms(any_player(arg2));
  if (cmd == "state")
    return cmd_state(any_player(arg2));
  if (cmd == "favorites")
    return cmd_favorites(any_player(arg2));
  if (cmd == "alarms")
    return cmd_alarms(any_player(arg2));
  if (cmd == "actions" && argc >= 4)
    return cmd_actions(argv[2], argv[3]);
  if (cmd == "events" && argc >= 3)
    return cmd_events(atoi(argv[2]), any_player(argc > 3 ? argv[3] : ""));
  if (cmd == "cmdtest" && argc >= 5)
    return cmd_cmdtest(argv[2], argv[3], argv[4]);
  if (cmd == "alarmtest" && argc >= 3)
    return cmd_alarmtest(argv[2]);
  if (cmd == "watch" && argc >= 3)
    return cmd_watch(atoi(argv[2]));
  if (cmd == "call")
    return cmd_call(argc, argv);
  usage();
  return 2;
}
