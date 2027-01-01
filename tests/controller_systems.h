// Which Sonos systems the controller uses. Part of test_controller.cpp.

// More homes on the same network. A1 and A2: S2, two rooms. N1 and N2: another
// S2 system, for example of a neighbor. P1: S1, one room.
const std::string HA = "Sonos_A", HN = "Sonos_N", HP = "Sonos_P";
const std::string A1 = "RINCON_A1", A2 = "RINCON_A2", N1 = "RINCON_N1", N2 = "RINCON_N2", P1 = "RINCON_P1";

void homes(fake::Network &net) {
  net.add(A1, "10.0.1.1", "Attic", HA);
  net.add(A2, "10.0.1.2", "Bar", HA);
  net.add(P1, "10.0.3.1", "Porch", HP);
  net.add(N1, "10.0.2.1", "Nook", HN);
  net.add(N2, "10.0.2.2", "Study", HN);
  net.set_type(HA, 2);
  net.set_type(HN, 2);
  net.set_type(HP, 1);
}

// Only these players are found, in this order.
void find(Rig &r, const std::vector<std::string> &uuids) {
  std::vector<DiscoveredPlayer> out;
  for (const auto &u : uuids)
    out.push_back({r.net.get(u).ip, u, ""});
  r.ctl.set_discover_for_test([out] { return out; });
}

void search(Rig &r) {
  ControllerTest::discover(r.ctl);
  r.step();
  r.settle();
}

std::vector<std::string> shown(Rig &r) {
  std::vector<std::string> out;
  for (const auto &x : r.ctl.snapshot().rooms)
    out.push_back(x.label);
  return out;
}
using Labels = std::vector<std::string>;

int place_of(Controller &c, const std::string &household) {
  const SonosSystems s = c.systems();
  return s[0].household == household ? 0 : s[1].household == household ? 1 : -1;
}

void kill(Rig &r, const std::vector<std::string> &uuids, bool dead = true) {
  for (const auto &u : uuids)
    r.net.with(u, [&](fake::Speaker &s) { s.dead = dead; });
}

// What a device saves after its first start. One Rig at a time: they share the route.
SonosSystems first_start(const std::function<void(fake::Network &)> &fill, const std::vector<std::string> &found,
                         const ControllerConfig &c = Rig::config()) {
  Rig r(fill, c);
  find(r, found);
  r.boot();
  return r.ctl.systems();
}

// The first system of each type is used, and all of both are shown.
void test_systems_two_types() {
  Rig r(homes);
  find(r, {N1, A1, P1, A2, N2});
  r.boot();
  const SonosSystems s = r.ctl.systems();
  CHECK(s[0].household == HN && s[0].type == 2 && s[0].on && s[0].here && s[0].rooms == 2);
  CHECK(s[0].names == (Labels{"Nook", "Study"}) && s[0].speakers == (Labels{N1, N2}) && s[0].other_seen);
  CHECK(s[1].household == HP && s[1].type == 1 && s[1].on && s[1].here && s[1].rooms == 1 && !s[1].other_seen);
  CHECK(shown(r) == (Labels{"Nook", "Porch", "Study"}) && r.ctl.systems_settled());
  // The rooms of the third one were not read, and it is not asked again.
  CHECK(r.count(A1, "GetZoneGroupState") == 0 && r.count(A2, "GetZoneGroupState") == 0);
  const int asked = r.asked["10.0.1.1"] + r.asked["10.0.1.2"];
  CHECK(asked <= 3);
  r.changes.clear();
  search(r);
  CHECK(r.asked["10.0.1.1"] + r.asked["10.0.1.2"] == asked && !r.changed(Change::SYSTEMS, ""));
  // No ID of a system in the log.
  for (const auto &h : {HA, HN, HP})
    CHECK(!r.logged(h.c_str()));
}

// A new system in each search: nothing grows, and the first one stays.
void test_systems_many() {
  constexpr int MANY = 30;
  auto id = [](int i) { return "RINCON_M" + std::to_string(i); };
  Rig r([&](fake::Network &net) {
    homes(net);
    for (int i = 0; i < MANY; i++) {
      const std::string home = "Sonos_M" + std::to_string(i);
      net.add(id(i), "10.0.9." + std::to_string(i + 1), "Room " + std::to_string(i), home);
      net.set_type(home, 2);
    }
  });
  find(r, {A1, A2});
  r.boot();
  const size_t kept = ControllerTest::kept(r.ctl), seen = ControllerTest::last_seen(r.ctl);
  for (int i = 0; i < MANY; i++) {
    find(r, {id(i), A1});
    search(r);
    CHECK(r.count(id(i), "GetZoneGroupState") == 0);
  }
  CHECK(shown(r) == (Labels{"Attic", "Bar"}) && ControllerTest::households(r.ctl) == 1);
  CHECK(ControllerTest::kept(r.ctl) == kept && ControllerTest::last_seen(r.ctl) == seen);
  CHECK(ControllerTest::known_players(r.ctl) == 2);
  // Later ones too, while the first one is not there.
  kill(r, {A1, A2});
  r.advance(300000);
  find(r, {id(0), id(1)});
  for (int i = 0; i < 3; i++)
    search(r);
  CHECK(place_of(r.ctl, HA) == 0 && !r.ctl.systems()[0].here && r.ctl.systems()[0].other_seen);
  CHECK(shown(r) == (Labels{"Attic", "Bar"}));
}

// After a restart the saved system keeps its place, whoever answers first and
// also when it does not answer at all.
void test_systems_saved_stays() {
  const SonosSystems saved = first_start(homes, {A1, A2});
  Rig r(homes);
  r.ctl.set_systems(saved);
  CHECK(r.ctl.systems_settled() && !r.ctl.systems()[0].here && r.ctl.systems()[0].rooms == 2);
  find(r, {N1, N2});
  r.boot();
  CHECK(shown(r).empty() && place_of(r.ctl, HA) == 0 && place_of(r.ctl, HN) == -1);
  CHECK(r.ctl.systems()[0].other_seen && !r.ctl.systems()[0].here);
  // Somebody is there, so the next search waits a moment.
  int searches = 0;
  std::vector<DiscoveredPlayer> all;
  for (const auto &u : {N1, N2, A2, A1})
    all.push_back({r.net.get(u).ip, u, ""});
  r.ctl.set_discover_for_test([&] {
    searches++;
    return all;
  });
  for (int i = 0; i < 4; i++) {
    r.step();
    CHECK(searches == 0);
    r.advance(1000);
  }
  r.advance(1000);
  r.step();
  r.settle();
  CHECK(searches == 1);
  CHECK(shown(r) == (Labels{"Attic", "Bar"}) && r.ctl.systems()[0].here && !r.ctl.systems()[0].must_save(saved[0]));
}

// An older version saved only the room: its system takes the place, also when
// another one of its type answered first.
void test_systems_default_room_first() {
  {
    Rig r(homes);
    r.ctl.set_default_room(A2);
    find(r, {N1, N2, A1, A2});
    r.boot();
    CHECK(shown(r) == (Labels{"Attic", "Bar"}) && r.ctl.systems_settled() && place_of(r.ctl, HN) == -1);
  }
  // The room was not found in the first search.
  Rig r(homes);
  r.ctl.set_default_room(A2);
  find(r, {N1, N2, P1});
  r.boot();
  CHECK(shown(r) == (Labels{"Nook", "Porch", "Study"}) && !r.ctl.systems_settled());
  find(r, {N1, N2, P1, A2});
  r.advance(30000);
  r.step();
  r.settle();
  CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}) && r.ctl.systems_settled());
  CHECK(place_of(r.ctl, HA) == 0 && place_of(r.ctl, HP) == 1 && place_of(r.ctl, HN) == -1);
  CHECK(r.net.subscriptions() == r.ctl.subscription_count());
}

// The default room is nowhere: after three searches, what is there counts.
void test_systems_default_room_missing() {
  Rig r(homes);
  r.ctl.set_default_room("RINCON_GONE");
  find(r, {A1});
  r.boot();
  CHECK(!r.ctl.systems_settled() && shown(r).size() == 2);
  r.advance(30000);
  r.step();
  CHECK(!r.ctl.systems_settled());
  r.changes.clear();
  r.advance(30000);
  r.step();
  CHECK(r.ctl.systems_settled() && r.changed(Change::SYSTEMS, ""));  // now it is saved
}

ControllerConfig limited(size_t rooms) {
  ControllerConfig c = Rig::config();
  c.max_rooms = rooms;
  return c;
}

// Both together have more rooms than the device can show: the second one
// starts as off, and cannot be switched on.
void test_systems_room_limit() {
  {
    Rig r(homes, limited(3));
    find(r, {A1, P1});
    r.boot();
    CHECK(shown(r).size() == 3 && r.ctl.systems()[1].on && !r.ctl.systems()[1].too_many);
  }
  {
    Rig r(homes, limited(2));
    find(r, {A1, P1});
    r.boot();
    SonosSystems s = r.ctl.systems();
    CHECK(shown(r) == (Labels{"Attic", "Bar"}) && s[0].on && !s[0].too_many);
    CHECK(s[1].household == HP && !s[1].on && s[1].too_many && s[1].rooms == 1 && s[1].names == (Labels{"Porch"}));
    CHECK(r.count(P1, "GetTransportInfo") == 0 && r.count(P1, "SUBSCRIBE") == 0);
    r.ctl.set_system_on(1, true);
    r.step();
    CHECK(!r.ctl.systems()[1].on && shown(r).size() == 2);
    r.ctl.set_system_on(0, false);  // the last one that is on
    r.step();
    CHECK(r.ctl.systems()[0].on && shown(r).size() == 2);
  }
  // The one with the default room is on, also if it is the second one.
  Rig q(homes, limited(2));
  q.ctl.set_default_room(P1);
  find(q, {A1, P1});
  q.boot();
  CHECK(shown(q) == (Labels{"Porch"}) && q.ctl.systems()[place_of(q.ctl, HP)].on);
}

// A system that is known stays on when it grows over the limit.
void test_systems_known_grows() {
  const SonosSystems saved = first_start(homes, {A1, P1}, limited(3));
  CHECK(saved[0].on && saved[1].on);
  Rig q([](fake::Network &net) {
    homes(net);
    net.add("RINCON_A3", "10.0.1.3", "Cellar", HA);
  }, limited(3));
  q.ctl.set_systems(saved);
  find(q, {A1, P1});
  q.boot();
  CHECK(shown(q).size() == 4 && q.ctl.systems()[0].on && q.ctl.systems()[1].on);
}

// One system with more rooms than the limit: it gives that many, and the
// default room is one of them.
void test_systems_large_one() {
  for (bool together : {false, true}) {
    auto fill = [&](fake::Network &net) {
      for (int i = 0; i < 12; i++) {
        const std::string u = "RINCON_G" + std::to_string(10 + i);
        net.add(u, "10.0.5." + std::to_string(i + 1), "Room " + std::to_string(10 + i), HA);
        if (together)
          net.with(u, [](fake::Speaker &s) { s.coordinator = "RINCON_G10"; });
      }
    };
    Rig r(fill, limited(4));
    r.ctl.set_default_room("RINCON_G21");
    r.boot();
    const State s = r.ctl.snapshot();
    CHECK(s.rooms.size() == 4 && s.room("RINCON_G21") != nullptr && r.ctl.systems()[0].rooms == 4);
    CHECK(s.groups.size() == (together ? 1 : 4) && s.group_of_room("RINCON_G21") != nullptr);
    if (together)
      CHECK(s.groups[0].members.size() == 4 && s.groups[0].members[0] == "RINCON_G10");
    CHECK(r.net.subscriptions() == (together ? 1 : 4) * 2 + 4 + 3);
    r.net.take_calls();
    search(r);
    CHECK(count_of(r.net.take_calls(), "GetHouseholdID") == 0);
  }
}

// Off: its rooms, favorites and subscriptions are gone, and only its line is read.
void test_systems_switch() {
  Rig r;
  r.boot();
  CHECK(place_of(r.ctl, H1) == 0 && place_of(r.ctl, H2) == 1);
  r.changes.clear();
  r.ctl.set_system_on(1, false);
  CHECK(!r.ctl.systems()[1].on && r.ctl.systems()[0].on);  // at once
  r.ctl.set_system_on(0, false);
  CHECK(r.ctl.systems()[0].on);  // one stays on
  r.settle();
  CHECK(shown(r).size() == 4 && r.room(O).uuid.empty() && r.changed(Change::SYSTEMS, "") && r.changed(Change::TOPOLOGY, ""));
  CHECK(r.ctl.snapshot().favorites.size() == 6 && r.net.subscriptions() == r.ctl.subscription_count());
  CHECK(r.net.subscriptions() == 3 * 2 + 4 + 3);
  CHECK(r.ctl.systems()[1].rooms == 1 && r.ctl.systems()[1].names == (Labels{"Office"}));
  const int before = r.asked["10.0.0.7"];
  for (int t = 0; t < 300; t += 10) {
    r.advance(10000);
    r.step();
  }
  // The search is answered by the known list, and that is read once.
  CHECK(r.asked["10.0.0.7"] == before + 1);
  r.ctl.set_default_room(O);
  r.ctl.set_system_on(1, true);
  r.step();
  r.settle();
  CHECK(shown(r).size() == 5 && r.group(O).subscribed && r.ctl.snapshot().favorites.size() == 7);
  CHECK(r.net.subscriptions() == r.ctl.subscription_count() && r.room(O).volume == r.net.get(O).volume);
  // The first place can go off too.
  r.ctl.set_system_on(0, false);
  r.settle();
  CHECK(shown(r) == (Labels{"Office"}) && r.ctl.snapshot().favorites.size() == 1);
  CHECK(ControllerTest::last_seen(r.ctl) == 1);
}

// Its speakers do not answer: two of them are told that the subscriptions end.
void test_systems_switch_silent() {
  Rig r(TwoHouseholds{10});
  r.boot();
  const std::string home = r.net.get(r.uuids[0]).household;
  int place = place_of(r.ctl, home);
  std::map<std::string, int> before;
  for (int i = 0; i < 10; i++) {
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
    before[r.net.get(r.uuids[i]).ip] = r.asked[r.net.get(r.uuids[i]).ip];
  }
  r.ctl.set_system_on(place, false);
  r.step();
  r.settle();
  int asked = 0, players = 0;
  for (const auto &x : before) {
    asked += r.asked[x.first] - x.second;
    players += r.asked[x.first] != x.second;
  }
  CHECK(shown(r).size() == 10 && asked <= 3 && players <= 3);
  CHECK(r.ctl.subscription_count() == 10 * 3 + 3);
}

// Forget: the next one takes the place. Then the first one again.
void test_systems_forget() {
  Rig r(homes);
  find(r, {A1, A2, N1, N2, P1});
  r.boot();
  CHECK(place_of(r.ctl, HA) == 0 && place_of(r.ctl, HP) == 1);
  r.ctl.forget_system(0);
  CHECK(r.ctl.systems()[0].household.empty() && r.ctl.systems()[0].forgotten == system_hash(HA));
  r.step();
  r.settle();
  CHECK(shown(r) == (Labels{"Nook", "Porch", "Study"}) && place_of(r.ctl, HN) == 0);
  CHECK(r.ctl.systems()[0].forgotten == 0);  // another one has the place: the mark is gone
  r.ctl.forget_system(0);
  r.step();
  r.settle();
  CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}) && r.net.subscriptions() == r.ctl.subscription_count());
}

// Nobody takes the place: the forgotten one stays away until "use again".
void test_systems_forget_other() {
  SonosSystems saved;
  {
    Rig r(homes);
    find(r, {A1, A2, P1});
    r.boot();
    r.ctl.set_system_on(1, false);
    r.step();
    r.ctl.forget_system(0);
    CHECK(r.ctl.systems()[1].on);  // the one that is left is on
    r.step();
    r.settle();
    CHECK(shown(r) == (Labels{"Porch"}) && place_of(r.ctl, HA) == -1);
    search(r);
    CHECK(shown(r) == (Labels{"Porch"}));
    saved = r.ctl.systems();
  }
  // Also after a restart.
  Rig q(homes);
  q.ctl.set_systems(saved);
  find(q, {A1, A2, P1});
  q.boot();
  CHECK(shown(q) == (Labels{"Porch"}));
  q.ctl.use_system_again(1 - place_of(q.ctl, HP));
  q.step();
  q.settle();
  CHECK(shown(q) == (Labels{"Attic", "Bar", "Porch"}));
}

// A factory reset gives the same speakers a new ID, with no default room to
// say it: the saved speakers do, after a restart too.
void test_systems_new_id() {
  const SonosSystems saved = first_start(homes, {A1, A2, P1});
  auto reset = [](fake::Network &net) {
    homes(net);
    net.with(A1, [](fake::Speaker &s) { s.household = "Sonos_NEW"; });
    net.with(A2, [](fake::Speaker &s) { s.household = "Sonos_NEW"; });
    net.add("RINCON_X", "10.0.8.1", "X", "Sonos_NEW");
    net.set_type("Sonos_NEW", 2);
  };
  Rig q(reset);
  q.ctl.set_systems(saved);
  find(q, {N1, N2, A1, A2, P1});  // and a neighbor
  q.boot();
  CHECK(place_of(q.ctl, "Sonos_NEW") == 0 && place_of(q.ctl, HA) == -1 && place_of(q.ctl, HN) == -1);
  CHECK(shown(q) == (Labels{"Attic", "Bar", "Porch", "X"}));
}

// The same while the controller runs, and in two parts: each room shows
// once, and in the end all of them do.
void test_systems_new_id_while_on() {
  std::vector<std::string> all;
  Labels names;
  for (int i = 0; i < 6; i++) {
    all.push_back("RINCON_W" + std::to_string(i));
    names.push_back("Room " + std::to_string(i));
  }
  Rig r([&](fake::Network &net) {
    for (size_t i = 0; i < all.size(); i++)
      net.add(all[i], "10.0.6." + std::to_string(i + 1), names[i], HA);
    net.set_type(HA, 2);
  });
  find(r, all);
  r.boot();
  CHECK(shown(r) == names && r.ctl.systems()[0].speakers.size() == 4);
  auto move = [&](size_t from, size_t to) {
    for (size_t i = from; i < to; i++)
      r.net.with(all[i], [](fake::Speaker &s) { s.household = "Sonos_NEW"; });
    r.net.set_type("Sonos_NEW", 2);
    for (int i = 0; i < 3; i++) {
      r.advance(300000);
      search(r);
    }
  };
  // The system that is there keeps its place. Its lists come from a speaker of it.
  move(0, 2);
  CHECK(shown(r) == Labels(names.begin() + 2, names.end()) && place_of(r.ctl, HA) == 0);
  CHECK(r.ctl.systems()[0].other_seen && ControllerTest::list_speaker(r.ctl, HA) != "10.0.6.1");
  move(2, 6);
  // The same rooms again. Which ID they are kept under does not show.
  CHECK(shown(r) == names && ControllerTest::households(r.ctl) == 1 && r.ctl.systems()[0].here);
  CHECK(r.net.subscriptions() == r.ctl.subscription_count());
  r.ctl.set_room_volume(all[0], 33);
  r.settle();
  CHECK(r.net.get(all[0]).volume == 33 && r.room(all[0]).volume == 33);
}

// One speaker went to a neighbor, and another one still names the old system:
// that keeps its place.
void test_systems_new_id_seen_first() {
  const SonosSystems saved = first_start(homes, {A1, A2, P1});
  Rig q([](fake::Network &net) {
    homes(net);
    net.with(A1, [](fake::Speaker &s) { s.household = HN; });
  });
  q.ctl.set_systems(saved);
  find(q, {A1, N1, A2, P1});
  q.boot();
  CHECK(place_of(q.ctl, HA) == 0 && shown(q) == (Labels{"Bar", "Porch"}));
}

// A speaker moved from one system to the other, and it was the one that gave
// the lists of the first.
void test_systems_player_moves() {
  Rig r(homes);
  find(r, {A1, A2, P1});
  r.boot();
  CHECK(ControllerTest::list_speaker(r.ctl, HA) == "10.0.1.1" && ControllerTest::household_of(r.ctl, A1) == HA);
  r.net.with(A1, [](fake::Speaker &s) { s.household = HP; });
  r.advance(300000);
  r.step();
  for (int i = 0; i < 3; i++) {
    r.advance(6000);
    r.step();
    r.settle();
  }
  CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}));
  CHECK(r.room(A1).household_id == HP && r.room(A2).household_id == HA && ControllerTest::household_of(r.ctl, A1) == HP);
  CHECK(r.ctl.systems()[0].type == 2 && r.ctl.systems()[1].type == 1);
}

// Neither the list nor the description says a type: S1. No answer: nothing is
// decided, and the next search asks again.
void test_systems_type() {
  {
    Rig r(homes);
    r.net.set_type(HP, 0);
    find(r, {P1});
    r.boot();
    // Once for the type, and once for its inputs.
    CHECK(r.ctl.systems()[0].type == 1 && r.count(P1, "description") == 2);
  }
  Rig q(homes);
  q.net.with(P1, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "description";
  });
  find(q, {A1, P1});
  q.boot();
  CHECK(shown(q) == (Labels{"Attic", "Bar"}) && place_of(q.ctl, HP) == -1 && q.count(P1, "description") > 0);
  q.net.with(P1, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  search(q);
  CHECK(shown(q) == (Labels{"Attic", "Bar", "Porch"}) && q.ctl.systems()[1].type == 1);
}

// The known S1 system becomes S2: the place, the switch and the ID stay.
void test_systems_type_changes() {
  Rig r(homes);
  find(r, {A1, P1});
  r.boot();
  r.net.set_type(HP, 2);
  r.changes.clear();
  search(r);
  CHECK(place_of(r.ctl, HP) == 1 && r.ctl.systems()[1].type == 2 && r.ctl.systems()[1].on);
  CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}) && r.changed(Change::SYSTEMS, ""));
}

// A speaker with no ID for its system, or one that is too long.
void test_systems_bad_id() {
  const std::string longest(253, 'x'), too_long(254, 'x');
  {
    Rig r([&](fake::Network &net) {
      net.add("RINCON_1", "10.0.7.1", "One", "");
      net.add("RINCON_2", "10.0.7.2", "Two", too_long);
    });
    r.boot();
    CHECK(shown(r).empty() && r.ctl.systems()[0].household.empty());
  }
  Rig q([&](fake::Network &net) { net.add("RINCON_3", "10.0.7.3", "Three", longest); });
  q.boot();
  CHECK(shown(q) == (Labels{"Three"}) && q.ctl.systems()[0].household == longest);
}

// A search message names a system that the speaker at the address is not in.
void test_systems_wrong_household() {
  Rig r(homes);
  r.ctl.set_discover_for_test([] {
    return std::vector<DiscoveredPlayer>{{"10.0.3.1", "", "Sonos_FAKE"}, {"10.0.1.1", A1, "Sonos_FAKE"}};
  });
  r.boot();
  for (int i = 0; i < 2; i++) {
    CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}) && place_of(r.ctl, "Sonos_FAKE") == -1);
    CHECK(place_of(r.ctl, HP) == 0 && place_of(r.ctl, HA) == 1 && ControllerTest::households(r.ctl) == 2);
    search(r);
  }
}

// Players that do not answer take 10 s of one search at most. The rest is
// asked one at a time after that, and the one that waited longest comes first.
void test_systems_lookup_time() {
  Rig r(homes);
  find(r, {A1, A2});
  r.boot();
  r.silence_ms = 4000;
  r.ctl.set_discover_for_test([] {
    std::vector<DiscoveredPlayer> out;
    for (int i = 0; i < 6; i++)
      out.push_back({"10.9.0." + std::to_string(i), "RINCON_X" + std::to_string(i), ""});
    out.push_back({"10.0.1.1", A1, ""});
    out.push_back({"10.0.3.1", P1, ""});
    return out;
  });
  auto asked = [&] {
    int n = 0;
    for (int i = 0; i < 6; i++)
      n += r.asked["10.9.0." + std::to_string(i)];
    return n;
  };
  ControllerTest::discover(r.ctl);
  r.step();
  CHECK(asked() == 3 && !r.ctl.parts_left_for_test());
  const int64_t start = g_now;
  int turns = 0;
  for (; shown(r).size() < 3 && turns < 60; turns++) {
    r.advance(5000);
    r.step();
  }
  // Players 3 to 5, and then the real one.
  CHECK(shown(r).size() == 3 && asked() == 6 && g_now - start < 120000);
  // Both systems are here: nobody else is asked.
  search(r);
  CHECK(asked() == 6);
  // Commands do not wait for the late ones.
  r.ctl.set_room_volume(A1, 7);
  r.one();
  CHECK(r.net.get(A1).volume == 7);
}

// The same name in both systems: the label says in which one it is.
void test_systems_labels() {
  {
    Rig r([](fake::Network &net) {
      homes(net);
      net.with(P1, [](fake::Speaker &s) { s.name = "Bar"; });
    });
    find(r, {A1, P1});
    r.boot();
    CHECK(shown(r) == (Labels{"Attic", "Bar S1", "Bar S2"}));
    CHECK(r.room(P1).label == "Bar S1" && r.room(P1).name == "Bar" && r.group(A2).display_name == "Bar S2");
    r.ctl.set_system_on(1, false);
    r.step();
    CHECK(shown(r) == (Labels{"Attic", "Bar"}));
  }
  // Two of the same name in one system stay as they are.
  Rig q([](fake::Network &net) {
    homes(net);
    net.with(A1, [](fake::Speaker &s) { s.name = "Bar"; });
  });
  find(q, {A1, P1});
  q.boot();
  CHECK(shown(q) == (Labels{"Bar", "Bar", "Porch"}));
}

// The speaker that gives the lists goes away between two full reads: another
// one gives them, and its events come.
void test_systems_speaker_replaced() {
  Rig r(homes);
  find(r, {A1, A2});
  r.boot();
  CHECK(ControllerTest::list_speaker(r.ctl, HA) == "10.0.1.1");
  kill(r, {A1});
  SsdpNotify bye;
  bye.uuid = A1;
  bye.alive = false;
  ControllerTest::ssdp(r.ctl, bye);
  r.step();
  r.settle();
  CHECK(ControllerTest::list_speaker(r.ctl, HA) == "10.0.1.2");
  r.net.rename(A2, "Hall");
  CHECK(r.until([](const State &s) { return known(s.room(A2)).label == "Hall"; }));
}

// Four speakers of a system are saved. One that has no power stays saved, and
// the count and the names alone are no reason to write.
void test_systems_saved_speakers() {
  Rig r([](fake::Network &net) {
    for (int i = 0; i < 6; i++)
      net.add("RINCON_Z" + std::to_string(i), "10.0.6." + std::to_string(i + 1), "Z" + std::to_string(i), HA);
  });
  r.boot();
  const SonosSystem was = r.ctl.systems()[0];
  CHECK(was.speakers == (Labels{"RINCON_Z0", "RINCON_Z1", "RINCON_Z2", "RINCON_Z3"}) && was.rooms == 6);
  r.net.rename("RINCON_Z0", "A room");
  r.net.send_topology(HA);
  r.settle();
  r.net.with("RINCON_Z1", [](fake::Speaker &s) { s.household = "Sonos_GONE"; s.dead = true; });
  search(r);
  const SonosSystem now = r.ctl.systems()[0];
  CHECK(now.rooms == 5 && now.names == (Labels{"A room", "Z2"}) && now.speakers == was.speakers && !now.must_save(was));
}

// The next search goes on with those that waited longest.
void test_systems_lookup_order() {
  Rig r(homes);
  find(r, {A1, A2});
  r.boot();
  r.silence_ms = 4000;
  r.ctl.set_discover_for_test([] {
    std::vector<DiscoveredPlayer> out{{"10.0.1.1", A1, ""}};
    for (int i = 0; i < 6; i++)
      out.push_back({"10.9.0." + std::to_string(i), "RINCON_X" + std::to_string(i), ""});
    return out;
  });
  auto asked = [&] {
    std::string all;
    for (int i = 0; i < 6; i++)
      all += std::to_string(r.asked["10.9.0." + std::to_string(i)]);
    return all;
  };
  for (const char *want : {"111000", "111111", "222111", "222222"}) {
    ControllerTest::discover(r.ctl);
    r.step();
    CHECK(asked() == want);
  }
}

// What the settings page asks for can be late: it changes nothing then.
void test_systems_switch_late() {
  Rig r(homes);
  find(r, {A1, A2});
  r.boot();
  r.ctl.forget_system(2);
  r.ctl.forget_system(1);
  r.ctl.use_system_again(1);
  r.ctl.set_system_on(1, true);
  r.step();
  CHECK(shown(r) == (Labels{"Attic", "Bar"}) && r.ctl.systems()[1].household.empty() && r.ctl.systems()[1].forgotten == 0);
  // The second one was for the system that is forgotten by then.
  r.ctl.forget_system(0);
  r.ctl.forget_system(0);
  r.ctl.set_system_on(0, true);
  find(r, {N1});
  r.step();
  r.settle();
  search(r);
  CHECK(place_of(r.ctl, HN) == 1 && shown(r) == (Labels{"Nook", "Study"}));
}

// Both places have a system of the same type since one of them got an update.
// One of the other type finds no place.
void test_systems_no_place() {
  Rig r([](fake::Network &net) {
    homes(net);
    net.add("RINCON_Q", "10.0.4.1", "Quiet", "Sonos_Q");
    net.set_type("Sonos_Q", 1);
  });
  find(r, {A1, P1});
  r.boot();
  r.net.set_type(HP, 2);
  search(r);
  CHECK(r.ctl.systems()[1].type == 2);
  // The search asks nobody while both are here.
  kill(r, {P1});
  find(r, {A1, "RINCON_Q"});
  r.advance(300000);
  for (int i = 0; i < 3; i++)
    search(r);
  CHECK(place_of(r.ctl, "Sonos_Q") == -1 && place_of(r.ctl, HP) == 1 && r.room("RINCON_Q").uuid.empty());
}

// The default room is found late, in a system that has no room beside the
// other one: that goes off.
void test_systems_room_limit_late() {
  Rig r(homes, limited(2));
  CHECK(r.ctl.max_rooms() == 2);
  r.ctl.set_default_room(P1);
  find(r, {A1});
  r.boot();
  CHECK(shown(r) == (Labels{"Attic", "Bar"}));
  find(r, {A1, P1});
  r.advance(30000);
  search(r);
  CHECK(shown(r) == (Labels{"Porch"}) && r.ctl.systems()[place_of(r.ctl, HP)].on && !r.ctl.systems()[place_of(r.ctl, HA)].on);
  CHECK(r.net.subscriptions() == r.ctl.subscription_count() && r.net.subscriptions() == 6);
}

// The list looks like that of another system, but the speaker does not say
// whose it is: nothing changes until it does.
void test_systems_type_changes_silent() {
  Rig r(homes);
  find(r, {P1});
  r.boot();
  r.net.set_type(HP, 2);
  r.net.with(P1, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetHouseholdID";
  });
  search(r);
  CHECK(r.ctl.systems()[0].type == 1 && shown(r) == (Labels{"Porch"}));
  r.net.with(P1, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  search(r);
  CHECK(r.ctl.systems()[0].type == 2 && shown(r) == (Labels{"Porch"}));
}

// The only speaker of a system moves to the other one.
void test_systems_last_player_moves() {
  Rig r(homes);
  find(r, {P1, A1, A2});
  r.boot();
  CHECK(place_of(r.ctl, HP) == 0 && r.room(P1).household_id == HP);
  r.net.with(P1, [](fake::Speaker &s) { s.household = HA; });
  r.advance(300000);
  r.step();
  for (int i = 0; i < 3; i++) {
    r.advance(6000);
    r.step();
    r.settle();
  }
  CHECK(r.room(P1).household_id == HA && ControllerTest::household_of(r.ctl, P1) == HA);
  CHECK(shown(r) == (Labels{"Attic", "Bar", "Porch"}) && r.net.subscriptions() == r.ctl.subscription_count());
}

// A system that is off does not answer: its line stays as it was.
void test_systems_off_silent() {
  Rig r(homes);
  find(r, {A1, P1});
  r.boot();
  r.ctl.set_system_on(1, false);
  r.step();
  r.net.with(P1, [](fake::Speaker &s) {
    s.name = "Deck";
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetZoneGroupState";
  });
  search(r);
  CHECK(r.ctl.systems()[1].names == (Labels{"Porch"}) && r.ctl.systems()[1].rooms == 1 && !r.ctl.systems()[1].on);
  r.net.with(P1, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  search(r);
  CHECK(r.ctl.systems()[1].names == (Labels{"Deck"}));
}

// The first system: its type is not known because the speaker does not say it,
// or it has no room that can show. Neither takes a place.
void test_systems_first_is_bad() {
  {
    Rig r(homes);
    r.net.set_type(HP, 0);
    r.net.with(P1, [](fake::Speaker &s) {
      s.fault = fake::Fault::UPNP;
      s.fault_action = "description";
    });
    find(r, {P1});
    r.boot();
    CHECK(shown(r).empty() && place_of(r.ctl, HP) == -1 && r.count(P1, "description") > 0);
    r.net.with(P1, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
    search(r);
    CHECK(shown(r) == (Labels{"Porch"}) && r.ctl.systems()[0].type == 1);
  }
  Rig q([](fake::Network &net) {
    homes(net);
    net.add("RINCON_H", "10.0.4.1", "Hidden", "Sonos_Q").pair_of = "RINCON_NONE";
  });
  find(q, {"RINCON_H"});
  q.boot();
  CHECK(shown(q).empty() && place_of(q.ctl, "Sonos_Q") == -1);
  find(q, {"RINCON_H", A1});
  search(q);
  CHECK(shown(q) == (Labels{"Attic", "Bar"}) && place_of(q.ctl, HA) == 0);
}
