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
  if (cmd == "watch" && argc >= 3)
    return cmd_watch(atoi(argv[2]));
  if (cmd == "call")
    return cmd_call(argc, argv);
  usage();
  return 2;
}
