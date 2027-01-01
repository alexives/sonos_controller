// One room and its group, for a device with little RAM: Controller::follow_room().
// Part of test_controller.cpp.

std::set<std::string> asked_since(Rig &r, const std::map<std::string, int> &before) {
  std::set<std::string> out;
  for (const auto &x : r.asked) {
    auto it = before.find(x.first);
    if (x.second != (it == before.end() ? 0 : it->second))
      out.insert(x.first);
  }
  return out;
}

int requests(Rig &r) {
  int n = 0;
  for (const auto &x : r.asked)
    n += x.second;
  return n;
}

void minutes(Rig &r, int count, const std::function<void()> &each = nullptr) {
  for (int s = 0; s < count * 60; s += 10) {
    r.advance(10000);
    r.step();
    if (each)
      each();
  }
}

Labels choices(Rig &r) {
  Labels out;
  for (const auto &x : r.ctl.room_choices().rooms)
    out.push_back(x.label);
  return out;
}

void byebye(Rig &r, const std::string &uuid) {
  SsdpNotify n;
  n.uuid = uuid;
  n.alive = false;
  ControllerTest::ssdp(r.ctl, n);
}

// 6 subscriptions for a room that plays alone, and 1 more for each other member.
void test_follow_subscriptions() {
  for (const std::string &room : {D, K, B, O}) {
    Rig r;
    r.ctl.follow_room(room);
    r.boot();
    const bool grouped = room == K || room == B;
    const State s = r.ctl.snapshot();
    CHECK(s.rooms.size() == (grouped ? 2 : 1) && s.groups.size() == 1 && s.room(room) != nullptr);
    CHECK(r.ctl.subscription_count() == (grouped ? 7 : 6) && r.net.subscriptions() == r.ctl.subscription_count());
    // All on the speakers of the group, the lists on the room itself.
    CHECK(r.count(room, "SUBSCRIBE") == (grouped ? (room == K ? 6 : 4) : 6));
    CHECK(ControllerTest::list_speaker(r.ctl, room == O ? H2 : H1) == r.net.get(room).ip);
    const RoomView v = r.ctl.view(room);
    CHECK(v.found && !v.not_found && v.members == (grouped ? 2 : 1) && v.group.subscribed && v.favorites_more == 0);
  }
}

// The room says the same as when all rooms are followed.
void test_follow_same_state() {
  RoomView all[2];
  for (bool follow : {false, true}) {
    Rig r;
    r.net.start_alarm(K, "11");
    if (follow)
      r.ctl.follow_room(B);
    r.boot();
    r.ctl.set_room_volume(B, 44);
    CHECK(r.until([](const State &s) { return known(s.room(B)).volume == 44; }));
    r.settle();
    r.net.play_track(K, 1);
    CHECK(r.until([](const State &s) { return known(s.group(K)).title == "Second & last"; }));
    all[follow] = r.ctl.view(B);
  }
  const RoomView &a = all[0], &b = all[1];
  CHECK(a.room.label == "Bath" && a.room.label == b.room.label && a.room.volume == b.room.volume && a.room.ip == b.room.ip);
  CHECK(a.group.display_name == b.group.display_name && a.group.artist == b.group.artist && a.members == b.members);
  CHECK(a.group.play_state == b.group.play_state && a.group.actions.next == b.group.actions.next);
  CHECK(a.group.alarm_running && b.group.alarm_running && b.group.alarm.start_time == "07:00:00");
  CHECK(a.group.alarm.room_label == "Bath" && b.group.alarm.room_label == "Bath");
  size_t own = 0;
  for (const auto &f : a.favorites)
    own += f.household_id == H1;
  CHECK(own == 6 && b.favorites.size() == 6 && b.favorites[0].title == "Radio One");
}

// Ten minutes: no request to a speaker outside the group, but one question
// for each speaker of the system: which inputs it has.
void test_follow_requests() {
  int total[2];
  for (bool follow : {false, true}) {
    Rig r(TwoHouseholds{16});
    if (follow)
      r.ctl.follow_room(r.uuids[0]);
    r.boot();
    const int start = requests(r);
    const auto before = r.asked;
    for (int i = 0; i < 40; i++)
      r.one();  // the rest of those
    if (follow) {
      auto others = asked_since(r, before);
      others.erase(r.net.get(r.uuids[0]).ip);
      CHECK(others.size() <= 15);
      for (int i = 1; i < 32; i++) {
        const auto calls = r.net.get(r.uuids[i]).calls;
        CHECK(i < 16 ? calls == (std::vector<std::string>{"description"})
                     : count_of(calls, "description") == (i == 16));  // the type of the other system
      }
    }
    const auto rest = r.asked;
    minutes(r, 10);
    total[follow] = requests(r) - start;
    printf("  %s: %d requests to start, %d in 10 minutes, %d subscriptions\n", follow ? "one room" : "all rooms", start,
           total[follow], static_cast<int>(r.ctl.subscription_count()));
    if (follow)
      CHECK(asked_since(r, rest) == (std::set<std::string>{r.net.get(r.uuids[0]).ip}) && r.ctl.subscription_count() == 6);
  }
  CHECK(total[1] * 10 < total[0]);
}

// No room is chosen: the rooms of the system that is on, and nothing else.
void test_follow_no_room() {
  Rig r;
  r.ctl.follow_room("");
  r.boot();
  CHECK(choices(r) == (Labels{"Bath", "Den", "Kitchen", "Living & Dining"}) && r.ctl.room_choices().known);
  CHECK(r.ctl.room_choices().more == 0 && r.ctl.room_choices().rooms[2].uuid == K);
  CHECK(r.ctl.snapshot().rooms.empty() && r.ctl.snapshot().favorites.empty() && r.ctl.subscription_count() == 0);
  const SonosSystems s = r.ctl.systems();
  CHECK(s[0].on && !s[1].on && s[1].household == H2 && s[1].rooms == 1 && s[1].names == (Labels{"Office"}));
  CHECK(!s[1].too_many);  // off for another reason
  const auto calls = r.net.take_calls();
  CHECK(count_of(calls, "GetTransportInfo") + count_of(calls, "Browse") + count_of(calls, "ListAlarms") == 0);
  // The other system.
  r.ctl.set_system_on(1, true);
  CHECK(!r.ctl.systems()[0].on && r.ctl.systems()[1].on);
  r.step();
  r.settle();
  CHECK(choices(r) == (Labels{"Office"}));
}

// The page is open: the list comes and stays current. Later it is gone.
void test_follow_choices() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  auto kept = [&] {
    std::lock_guard<std::mutex> g(ControllerTest::lock(r.ctl));
    return ControllerTest::choices(r.ctl).rooms.size();
  };
  CHECK(kept() == 0);
  CHECK(!r.ctl.room_choices().known);
  r.step();
  CHECK(choices(r).size() == 4);
  // A new name comes with an event.
  r.net.rename(B, "Attic");
  CHECK(r.until([&](const State &) { return choices(r)[0] == "Attic"; }));
  CHECK(r.ctl.snapshot().rooms.size() == 1);
  // The line about the other system is not older than a minute.
  r.net.rename(O, "Lab");
  for (int i = 0; i < 7; i++) {
    r.advance(10000);
    r.ctl.room_choices();
    r.step();
  }
  CHECK(r.ctl.systems()[1].names == (Labels{"Lab"}));
  // Nobody reads the page.
  const auto before = r.asked;
  minutes(r, 1);
  CHECK(kept() == 0 && asked_since(r, before) == (std::set<std::string>{"10.0.0.3"}));
}

// Three rooms in the S1 system. The Dial knows one speaker of it.
void other_home(fake::Network &net) {
  homes(net);
  net.add("RINCON_P2", "10.0.3.2", "Shed", HP);
  net.add("RINCON_P3", "10.0.3.3", "Yard", HP);
}

// The speaker that is known for the other system is gone when that one is
// chosen: the others give the rooms.
void test_follow_other_speaker_gone() {
  for (bool moved : {false, true}) {
    Rig r(other_home);
    find(r, {A1, A2, P1, "RINCON_P2", "RINCON_P3"});
    r.ctl.follow_room("");
    r.boot();
    CHECK(ControllerTest::list_speaker(r.ctl, HP) == "10.0.3.1" && r.ctl.systems()[1].rooms == 3);
    if (moved) {
      r.net.with(P1, [](fake::Speaker &s) { s.ip = "10.0.3.9"; });
      find(r, {A1, A2, P1, "RINCON_P2", "RINCON_P3"});
    } else {
      kill(r, {P1});
      find(r, {A1, A2, "RINCON_P2", "RINCON_P3"});
    }
    r.ctl.set_system_on(1, true);
    minutes(r, 1);
    CHECK(choices(r).size() >= 2 && ControllerTest::list_speaker(r.ctl, HP) != "10.0.3.1" && r.ctl.systems()[1].here);
  }
}

// The address of the system that is off belongs to a speaker of the other one now.
void test_follow_line_of_another() {
  Rig r(homes);
  find(r, {A1, A2, P1});
  r.ctl.follow_room(A1);
  r.boot();
  const SonosSystem was = r.ctl.systems()[1];
  CHECK(was.household == HP && was.type == 1 && !was.on && was.speakers == (Labels{P1}));
  r.net.with(P1, [](fake::Speaker &s) { s.ip = "10.0.3.9"; });
  r.net.with(A2, [](fake::Speaker &s) { s.ip = "10.0.3.1"; });
  find(r, {A1, A2, P1});
  for (int i = 0; i < 12; i++) {
    r.advance(10000);
    r.ctl.room_choices();
    r.step();
    const SonosSystem now = r.ctl.systems()[1];
    CHECK(now.type == 1 && now.speakers == was.speakers && now.names == was.names && !now.must_save(was));
  }
  CHECK(r.ctl.systems()[1].here && ControllerTest::list_speaker(r.ctl, HP) == "10.0.3.9" && shown(r) == (Labels{"Attic"}));
}

// The page finds a system that came later.
void test_follow_page_searches() {
  Rig r(homes);
  find(r, {A1, A2});
  r.ctl.follow_room(A1);
  r.boot();
  find(r, {A1, A2, P1});
  minutes(r, 6);
  CHECK(place_of(r.ctl, HP) == -1);  // no search while the room answers
  r.ctl.room_choices();
  r.step();
  CHECK(place_of(r.ctl, HP) == 1 && !r.ctl.systems()[1].on && r.ctl.systems()[1].names == (Labels{"Porch"}));
  CHECK(r.ctl.view(A1).found && r.count(P1, "SUBSCRIBE") == 0);
}

// The group of the room changes: new ones are followed, old ones dropped.
void test_follow_group_changes() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.ctl.join(D, K);
  CHECK(r.until([](const State &s) { return s.room(D) != nullptr && s.room(D)->coordinator == K; }));
  r.settle();
  RoomView v = r.ctl.view(D);
  CHECK(v.members == 3 && v.group.coordinator == K && v.group.title == "First" && v.group.subscribed);
  CHECK(r.ctl.subscription_count() == 8 && r.net.subscriptions() == 8 && r.ctl.view(D).room.volume_available);
  CHECK(known(r.ctl.snapshot().room(B)).volume == 40);
  // The coordinator leaves: another room has the music.
  r.net.leave(K);
  CHECK(r.until([](const State &s) { return s.rooms.size() == 2; }));
  r.settle();
  v = r.ctl.view(D);
  CHECK(v.members == 2 && v.group.coordinator != K && v.group.title == "First" && r.net.subscriptions() == 7);
  const auto before = r.asked;
  minutes(r, 2);
  CHECK(asked_since(r, before).count("10.0.0.1") == 0);
  // A command for the group that the room is not in any more.
  r.changes.clear();
  r.ctl.pause(K);
  r.step();
  CHECK(!r.failure(K).empty() && r.count(K, "Pause") == 0);
}

// The group volume of before is not the one of the new group: none until it is read.
void test_follow_group_volume() {
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  CHECK(r.ctl.view(K).group.group_volume == 30);
  r.net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetGroupVolume";
    s.mute_events = true;
  });
  r.net.leave(B);
  ControllerTest::discover_soon(r.ctl);
  CHECK(r.until([](const State &s) { return s.rooms.size() == 1; }));
  CHECK(r.ctl.view(K).group.group_volume == -1 && r.ctl.view(K).group.title == "First");
  r.net.with(K, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  ControllerTest::discover_soon(r.ctl);
  CHECK(r.until([](const State &s) { return s.group(K) != nullptr && s.group(K)->group_volume == 20; }));
  // A new name is the same group.
  r.net.with(K, [](fake::Speaker &s) { s.fault = fake::Fault::UPNP; });
  r.net.rename(K, "Cookhouse");
  ControllerTest::discover_soon(r.ctl);
  CHECK(r.until([](const State &s) { return s.room(K) != nullptr && s.room(K)->label == "Cookhouse"; }));
  CHECK(r.ctl.view(K).group.group_volume == 20);
}

// The room list comes and no event with the new group volume: it is read.
void test_follow_group_volume_no_event() {
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  CHECK(r.ctl.view(K).group.group_volume == 30);
  r.net.with(K, [](fake::Speaker &s) { s.mute_events = true; });
  const int reads = r.count(K, "GetGroupVolume");
  r.net.leave(B);
  ControllerTest::new_list(r.ctl, H1);
  r.step();
  r.settle();
  CHECK(r.ctl.snapshot().rooms.size() == 1 && r.ctl.view(K).group.group_volume == 20);
  CHECK(r.count(K, "GetGroupVolume") == reads + 1);
}

// Another room is chosen, also one of the other system.
void test_follow_room_changes() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.ctl.follow_room(K);
  CHECK(!r.ctl.view(K).found);
  r.step();
  CHECK(r.ctl.view(K).found && r.ctl.view(K).group.title == "First" && !r.ctl.view(D).found);
  r.settle();
  CHECK(r.net.subscriptions() == 7 && r.ctl.subscription_count() == 7 && r.ctl.view(K).favorites.size() == 6);
  // The other system: first that one, with no room.
  r.ctl.follow_room("");
  r.ctl.set_system_on(1, true);
  r.step();
  r.settle();
  CHECK(r.ctl.snapshot().rooms.empty() && r.net.subscriptions() == 0 && choices(r) == (Labels{"Office"}));
  r.ctl.follow_room(O);
  r.step();
  r.settle();
  CHECK(r.ctl.view(O).found && r.net.subscriptions() == 6 && r.ctl.view(O).favorites.size() == 1);
  // At once, with no step in between.
  r.ctl.follow_room(D);
  r.step();
  r.settle();
  CHECK(r.ctl.view(D).found && r.ctl.systems()[0].on && !r.ctl.systems()[1].on && r.net.subscriptions() == 6);
}

// The ring turns when the new room shows, and the list for it is not read yet.
void test_follow_command_at_once() {
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  r.ctl.follow_room(B);
  CHECK(r.ctl.snapshot().room(B) != nullptr);  // it is in the group that shows
  r.ctl.set_room_volume(B, 42);
  r.ctl.set_room_volume(B, 44);
  r.step();
  r.settle();
  CHECK(r.net.get(B).volume == 44 && r.count(B, "SetVolume") == 1 && r.failure(B).empty());
  // One for the old room, which is in no list now, does not hold up the others.
  r.ctl.follow_room(D);
  r.ctl.pause(K);
  r.ctl.set_room_volume(D, 33);
  r.step();
  r.settle();
  CHECK(r.net.get(D).volume == 33 && r.count(K, "Pause") == 0);
  CHECK(r.failure(K).find("unknown speaker") != std::string::npos && r.failure(D).empty());
}

// No list comes: the command fails soon, and does not come later.
void test_follow_command_with_no_list() {
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  const int volume = r.net.get(B).volume;
  kill(r, {K, B, D, L});
  r.ctl.follow_room(B);
  r.ctl.set_room_volume(B, 42);
  r.one();
  CHECK(r.failure(B).empty());
  r.advance(4900);
  r.one();
  CHECK(r.failure(B).empty());
  r.advance(200);
  r.one();
  CHECK(r.failure(B).find("unknown speaker") != std::string::npos);
  for (const auto &u : {K, B, D, L})
    r.net.with(u, [](fake::Speaker &s) { s.dead = false; });
  minutes(r, 3);
  CHECK(r.ctl.view(B).found && r.net.get(B).volume == volume && r.count(B, "SetVolume") == 0);
}

// The room goes away and comes back, or restarts.
void test_follow_room_returns() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  kill(r, {D});
  byebye(r, D);
  CHECK(!r.ctl.view(D).room.online && r.ctl.view(D).found);
  minutes(r, 2);
  // Another speaker gives the lists in that time.
  const std::string spare = ControllerTest::list_speaker(r.ctl, H1);
  CHECK(!spare.empty() && spare != "10.0.0.3" && r.ctl.view(D).found && !r.ctl.view(D).not_found);
  r.net.with(D, [](fake::Speaker &s) {
    s.dead = false;
    s.uri = RADIO;
    s.state = "PLAYING";
  });
  r.net.reboot(D);
  CHECK(r.wait(120, [](const State &s) { return known(s.room(D)).online && known(s.group(D)).play_state == PlayState::PLAYING; }) > 0);
  r.settle();
  CHECK(ControllerTest::list_speaker(r.ctl, H1) == "10.0.0.3" && r.net.subscriptions() == 6 && r.ctl.subscription_count() == 6);
  // A restart with no byebye: only the room list says it.
  r.net.reboot(D);
  CHECK(r.net.subscriptions() == 0);
  minutes(r, 6);
  CHECK(r.net.subscriptions() == 6 && r.ctl.view(D).group.subscribed);
  const auto before = r.asked;
  minutes(r, 3);
  CHECK(asked_since(r, before) == (std::set<std::string>{"10.0.0.3"}));
}

// One of its first requests after the return gets no connection, each time
// another one: the room still gives its own lists and events some minutes later.
void test_follow_room_returns_badly() {
  for (int bad : {1, 4, 9}) {
    Rig r;
    r.ctl.follow_room(D);
    r.boot();
    kill(r, {D});
    byebye(r, D);
    minutes(r, 2);
    kill(r, {D}, false);
    r.net.reboot(D);
    int n = 0, before = r.asked["10.0.0.3"];
    r.on_request = [&] {
      n += r.asked["10.0.0.3"] != before;
      before = r.asked["10.0.0.3"];
      r.not_sent = n == bad ? "10.0.0.3" : "";
    };
    minutes(r, 6);
    r.settle();
    r.on_request = nullptr;
    CHECK(n > bad && r.ctl.view(D).room.online && r.ctl.view(D).group.subscribed);
    CHECK(ControllerTest::list_speaker(r.ctl, H1) == "10.0.0.3");
    CHECK(r.net.subscriptions() == 6 && r.ctl.subscription_count() == 6);
  }
}

// The speaker that gives the lists says byebye, and then a picture or an update
// holds the worker. Another speaker still takes its place at once.
void test_follow_hold_after_byebye() {
  for (int ms : {0, 3000}) {
    Rig r;
    r.ctl.follow_room(D);
    r.boot();
    CHECK(ControllerTest::list_speaker(r.ctl, H1) == r.net.get(D).ip);
    byebye(r, D);
    CHECK(!known(r.ctl.snapshot().room(D)).online);
    held_step(r, ms);
    const std::string now = ControllerTest::list_speaker(r.ctl, H1);
    CHECK(!now.empty() && now != r.net.get(D).ip);
  }
}

// The coordinator goes away, and the room is only a member.
void test_follow_coordinator_offline() {
  Rig r;
  r.ctl.follow_room(B);
  r.boot();
  kill(r, {K});
  byebye(r, K);
  r.step();
  const RoomView v = r.ctl.view(B);
  CHECK(v.found && v.room.online && !v.coordinator_online && v.members == 2 && v.group.title == "First");
  CHECK(ControllerTest::list_speaker(r.ctl, H1) == "10.0.0.2");
  r.ctl.set_room_volume(B, 12);
  CHECK(r.until([](const State &s) { return known(s.room(B)).volume == 12; }));
}

// The room is in no list: after 30 s that is said. It comes back by itself.
void test_follow_not_found() {
  Rig r(homes);
  find(r, {A1, P1});
  r.ctl.follow_room("RINCON_X9");
  r.boot();
  CHECK(!r.ctl.view("RINCON_X9").found && !r.ctl.view("RINCON_X9").not_found);
  r.changes.clear();
  CHECK(r.wait(60, [](const State &s) { return s.room_not_found; }, 1) >= 29);
  CHECK(r.ctl.view("RINCON_X9").not_found && r.changed(Change::TOPOLOGY, "") && r.ctl.subscription_count() == 0);
  // Another room is chosen.
  r.ctl.follow_room(A2);
  CHECK(!r.ctl.view(A2).not_found);
  r.step();
  CHECK(r.ctl.view(A2).found && !r.ctl.view(A2).not_found);
}

// It was off when the device started, and is found when it is there.
void test_follow_found_later() {
  Rig r(homes);
  find(r, {A1});
  r.net.with(A2, [](fake::Speaker &s) { s.household = "Sonos_GONE"; });
  r.ctl.follow_room(A2);
  r.boot();
  CHECK(!r.ctl.view(A2).found);
  r.net.with(A2, [](fake::Speaker &s) { s.household = HA; });
  CHECK(r.wait(60, [&](const State &) { return r.ctl.view(A2).found; }) > 0);
}

// The saved system does not answer, and another one of its type is there: the
// room cannot be found, and the other system does not take the place.
void test_follow_other_system_seen() {
  const SonosSystems saved = first_start(homes, {A1, A2});
  Rig r(homes);
  r.ctl.set_systems(saved);
  r.ctl.follow_room(A1);
  find(r, {});
  r.boot();
  minutes(r, 2);
  CHECK(!r.ctl.view(A1).not_found);  // nobody is there: the network can be down
  find(r, {N1});
  minutes(r, 2);
  CHECK(r.ctl.view(A1).not_found && place_of(r.ctl, HA) == 0 && r.ctl.systems()[0].other_seen);
  find(r, {N1, A1});
  minutes(r, 1);
  CHECK(r.ctl.view(A1).found && !r.ctl.view(A1).not_found);
}

// A new name does not lose the room.
void test_follow_renamed() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.net.rename(D, "Library");
  CHECK(r.until([&](const State &) { return r.ctl.view(D).room.label == "Library"; }));
  CHECK(r.net.subscriptions() == 6);
}

// The room becomes the hidden half of a pair, or a part of a home theater set:
// the visible room is shown, also in a group with a third one.
void test_follow_bonded() {
  for (bool pair : {true, false}) {
    Rig r;
    r.ctl.follow_room(L);
    r.net.with(L, [](fake::Speaker &s) { s.fixed = false; });
    r.boot();
    CHECK(r.ctl.view(L).room.uuid == L);
    r.net.with(L, [&](fake::Speaker &s) { (pair ? s.pair_of : s.satellite_of) = B; });
    r.net.with("RINCON_L2", [&](fake::Speaker &s) { s.satellite_of = K; });
    r.net.send_topology(H1);
    CHECK(r.until([&](const State &) { return r.ctl.view(L).room.uuid == B; }));
    r.settle();
    const RoomView v = r.ctl.view(L);
    CHECK(v.found && v.room.label == "Bath" && v.members == 2 && v.group.coordinator == K && v.group.title == "First");
    CHECK(r.net.subscriptions() == 7 && ControllerTest::list_speaker(r.ctl, H1) == "10.0.0.2");
    // Apart again.
    r.net.with(L, [&](fake::Speaker &s) { s.pair_of = s.satellite_of = ""; });
    r.net.send_topology(H1);
    CHECK(r.until([&](const State &) { return r.ctl.view(L).room.uuid == L; }));
    r.settle();
    CHECK(r.ctl.view(L).members == 1 && r.net.subscriptions() == 6);
  }
}

// The room gets a new address, and a speaker of the other system gets the old one.
void test_follow_address_taken() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.ip = "10.0.0.8"; });
  r.net.with(O, [](fake::Speaker &s) { s.ip = "10.0.0.3"; });
  r.advance(300000);
  r.step();
  const int paused = r.count(O, "Pause");
  r.ctl.pause(D);
  CHECK(r.wait(120, [&](const State &) { return r.ctl.view(D).found && r.ctl.view(D).room.ip == "10.0.0.8"; }) >= 0);
  CHECK(r.wait(60, [&](const State &) { return r.ctl.view(D).room.online; }) >= 0);
  r.settle();
  const RoomView v = r.ctl.view(D);
  CHECK(v.room.label == "Den" && r.count(O, "Pause") == paused && r.ctl.systems()[0].household == H1);
  CHECK(ControllerTest::list_speaker(r.ctl, H1) == "10.0.0.8");
  CHECK(r.ctl.subscription_count() == 6 && r.ctl.systems()[0].type == 2);
}

// The followed room itself is in a new system of the same type: that one
// takes the place, also while the old one is still there.
void test_follow_room_moves() {
  Rig r(homes);
  find(r, {A1, A2, N1, N2});
  r.ctl.follow_room(A1);
  r.boot();
  CHECK(place_of(r.ctl, HA) == 0);
  r.net.with(A1, [](fake::Speaker &s) { s.household = HN; });
  r.advance(299000);
  CHECK(r.wait(30, [&](const State &) { return place_of(r.ctl, HN) == 0 && r.ctl.view(A1).room.online && r.ctl.view(A1).found; }) >= 0);
  r.settle();
  CHECK(place_of(r.ctl, HA) == -1 && r.ctl.view(A1).room.household_id == HN && r.net.subscriptions() == 6);
}

// All speakers of its system get a new ID and keep their rooms: the room works
// all the time, and after a restart the new system has the place.
void test_follow_new_id() {
  auto change = [](fake::Network &net) {
    for (const auto &u : {A1, A2})
      net.with(u, [](fake::Speaker &s) { s.household = "Sonos_NEW"; });
    net.set_type("Sonos_NEW", 2);
  };
  SonosSystems saved;
  {
    Rig r(homes);
    r.ctl.follow_room(A1);
    find(r, {A1, A2, P1});
    r.boot();
    CHECK(shown(r) == (Labels{"Attic"}) && place_of(r.ctl, HA) == 0);
    change(r.net);
    for (int i = 0; i < 3; i++) {
      r.advance(300000);
      search(r);
      CHECK(shown(r) == (Labels{"Attic"}) && r.room(A1).online);
    }
    r.ctl.set_room_volume(A1, 33);
    r.settle();
    CHECK(r.net.get(A1).volume == 33 && r.room(A1).volume == 33);
    saved = r.ctl.systems();
  }
  Rig q([&](fake::Network &net) {
    homes(net);
    change(net);
  });
  q.ctl.set_systems(saved);
  q.ctl.follow_room(A1);
  find(q, {N1, A2, A1, P1});
  q.boot();
  CHECK(shown(q) == (Labels{"Attic"}) && place_of(q.ctl, "Sonos_NEW") == 0 && place_of(q.ctl, HA) == -1);
}

// The favorites are read in full only when they changed.
void test_follow_favorites() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  auto pages = [&] { return r.count(D, "Browse"); };
  const int full = pages();
  CHECK(full == 2);
  const Favorite *list = r.ctl.snapshot().favorites.begin();
  ControllerTest::discover(r.ctl);
  r.step();
  CHECK(pages() == full + 1 && r.ctl.snapshot().favorites.begin() == list);
  auto more = favorites();
  more.push_back({"FV:2/9", "Nine", "x-sonosapi-stream:s9"});
  r.net.set_favorites(H1, more);
  CHECK(r.until([](const State &s) { return s.favorites.size() == 7; }));
  r.settle();
  CHECK(pages() == full + 3);
  // Also without a change once an hour.
  r.advance(3600000);
  ControllerTest::discover(r.ctl);
  r.step();
  r.settle();
  CHECK(pages() >= full + 5);
}

// A read that fails keeps the old list, and the next one gets the new one.
void test_follow_favorites_fail() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.net.with(D, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "Browse";
  });
  auto more = favorites();
  more.push_back({"FV:2/9", "Nine", "x-sonosapi-stream:s9"});
  const int before = r.count(D, "Browse");
  r.net.set_favorites(H1, more);
  CHECK(r.until([&](const State &) { return r.count(D, "Browse") > before; }));
  r.settle();
  CHECK(r.ctl.view(D).favorites.size() == 6);
  r.net.with(D, [](fake::Speaker &s) { s.fault = fake::Fault::NONE; });
  ControllerTest::discover_soon(r.ctl);
  r.step();
  CHECK(r.ctl.view(D).favorites.size() == 7);
}

// The room is the hidden half of a pair, and its other half is not known: that
// is no guess.
void test_follow_no_partner() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.net.with(D, [](fake::Speaker &s) { s.pair_of = "RINCON_NONE"; });
  r.net.send_topology(H1);
  CHECK(r.until([&](const State &) { return !r.ctl.view(D).found; }));
  CHECK(r.wait(60, [&](const State &) { return r.ctl.view(D).not_found; }) > 0);
  r.net.with(D, [](fake::Speaker &s) { s.pair_of = ""; });
  CHECK(r.wait(60, [&](const State &) { return r.ctl.view(D).found; }) > 0);
}

// The room has no power and is in no list, and another speaker of its system
// has its address.
void test_follow_address_taken_by_own() {
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.net.with("RINCON_D2", [](fake::Speaker &s) { s.household = "Sonos_GONE"; s.dead = true; });
  r.net.with(D, [](fake::Speaker &s) { s.household = "Sonos_GONE"; s.dead = true; s.ip = "10.0.0.9"; });
  r.net.with(L, [](fake::Speaker &s) { s.ip = "10.0.0.3"; });
  ControllerTest::discover_soon(r.ctl);
  r.step();
  r.settle();
  CHECK(r.ctl.view(D).found && !r.ctl.view(D).room.online);
  r.ctl.pause(D);
  r.ctl.set_room_volume(D, 33);
  r.step();
  CHECK(r.count(L, "Pause") + r.count(L, "SetVolume") == 0);
  r.net.with(D, [](fake::Speaker &s) { s.household = H1; s.dead = false; });
  CHECK(r.wait(120, [&](const State &) { return r.ctl.view(D).found && r.ctl.view(D).room.online; }) > 0);
  CHECK(r.ctl.view(D).room.ip == "10.0.0.9");
}

// ---- Short of RAM ----

// The free RAM and the largest block, as a device would say it.
std::atomic<size_t> g_free{1 << 20}, g_largest{1 << 20};
struct Ram {
  Ram() {
    all();
    memory_for_test = [](size_t block, size_t total) { return block < g_largest && total < g_free; };
  }
  ~Ram() { memory_for_test = nullptr; }
  static void set(size_t largest, size_t free) {
    g_largest = largest;
    g_free = free;
  }
  static void all() { set(1 << 20, 1 << 20); }
};

// Each step in the approved order, and all of it back. The room works all the time.
void test_follow_gives_up() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  r.ctl.room_choices();
  r.step();
  CHECK(r.ctl.given_up() == GiveUp::NOTHING && choices(r).size() == 4);
  std::vector<GiveUp> steps;
  auto works = [&] {
    static int volume = 5;
    volume = volume % 50 + 1;
    r.ctl.set_room_volume(K, volume);
    const RoomView v = r.ctl.view(K);
    return r.until([&](const State &s) { return s.room(K) != nullptr && s.room(K)->volume == volume; }) && v.found &&
           v.members == 2 && v.group.title == "First" && v.group.coordinator == K;
  };
  Ram::set(6000, 14000);
  ControllerTest::discover_soon(r.ctl);
  for (int i = 0; i < 12; i++) {
    r.ctl.room_choices();
    r.step();
    if (steps.empty() || steps.back() != r.ctl.given_up())
      steps.push_back(r.ctl.given_up());
    CHECK(works());
    r.advance(1000);
  }
  CHECK(steps.front() == GiveUp::ALBUM_ART && steps.back() == GiveUp::GROUP_ROOMS);
  for (size_t i = 1; i < steps.size(); i++)
    CHECK(steps[i] > steps[i - 1]);
  r.settle();
  CHECK(r.ctl.view(K).favorites_more > 0 && r.ctl.view(K).favorites.size() + r.ctl.view(K).favorites_more == 6);
  // Only the coordinator is left, and the count.
  CHECK(r.ctl.snapshot().rooms.size() == 1 && r.ctl.view(K).members == 2 && r.net.subscriptions() == 6);
  CHECK(r.ctl.view(K).group.display_name == "Kitchen + 1");
  Ram::all();
  r.advance(61000);
  r.step();
  r.settle();
  CHECK(r.ctl.given_up() == GiveUp::NOTHING && works() && r.ctl.view(K).favorites.size() == 6);
  CHECK(r.ctl.view(K).favorites_more == 0 && r.ctl.snapshot().rooms.size() == 2 && r.net.subscriptions() == 7);
  r.ctl.room_choices();
  r.step();
  CHECK(choices(r).size() == 4);
}

// The same from the start.
void test_follow_short_at_start() {
  Ram ram;
  Ram::set(3000, 5000);
  Rig r(TwoHouseholds{16});
  const std::string room = r.uuids[3];
  r.ctl.follow_room(room);
  int waited = 0;
  for (; !r.ctl.view(room).found && waited < 60; waited++) {
    r.step();
    r.advance(1000);
  }
  r.settle();
  CHECK(waited <= 15 && r.ctl.view(room).found && r.ctl.view(room).group.subscribed);
  CHECK(r.ctl.given_up() == GiveUp::GROUP_ROOMS);
  r.ctl.play(room);
  CHECK(r.until([&](const State &s) { return known(s.group(room)).play_state == PlayState::PLAYING; }));
  Ram::all();
  r.advance(61000);
  r.step();
  CHECK(r.ctl.given_up() == GiveUp::NOTHING);
}

// No room is chosen: the choice shows what fits, and says that there is more.
void test_follow_choice_short() {
  Ram ram;
  Ram::set(8 * sizeof(RoomChoice) + 316, 5000);  // eight rooms
  Rig r(24);
  r.ctl.follow_room("");
  for (int i = 0; i < 20; i++) {
    r.step();
    r.advance(1000);
  }
  const RoomChoices c = r.ctl.room_choices();
  CHECK(c.known && c.more > 0 && !c.rooms.empty() && c.rooms.size() + c.more == 24);
  Ram::all();
  r.advance(61000);
  r.step();
  r.step();
  CHECK(r.ctl.room_choices().more == 0 && r.ctl.room_choices().rooms.size() == 24);
}

// The RAM of a picture that loads comes back by itself: nothing is given up
// for 40 s. A read of the room that fails counts at once.
void test_follow_picture_loads() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.ctl.set_picture_loads(true);
  Ram::set(6000, 14000);
  ControllerTest::discover_soon(r.ctl);
  for (int i = 0; i < 38; i++) {
    r.step();
    r.advance(1000);
  }
  CHECK(r.ctl.given_up() == GiveUp::NOTHING);
  for (int i = 0; i < 4; i++) {
    r.step();
    r.advance(1000);
  }
  CHECK(r.ctl.given_up() != GiveUp::NOTHING);
}

// What came back did not last: it comes back later each time.
void test_follow_back_later() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  std::vector<int> waits;
  for (int round = 0; round < 6; round++) {
    Ram::set(6000, 14000);
    ControllerTest::discover_soon(r.ctl);
    CHECK(r.wait(20, [&](const State &) { return r.ctl.given_up() != GiveUp::NOTHING; }, 1) > 0);
    Ram::all();
    waits.push_back(r.wait(1200, [&](const State &) { return r.ctl.given_up() == GiveUp::NOTHING; }, 10));
  }
  CHECK(waits[0] >= 55 && waits[0] <= 65 && waits[1] >= 110 && waits[1] <= 130 && waits[2] >= 230 && waits[2] <= 250);
  CHECK(waits[4] >= 590 && waits[4] <= 610 && waits[5] <= 610);
}

// The title does not fit: the rest of the group is read, and the title later.
void test_follow_title_short() {
  Rig r;
  r.net.with(D, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + D + "#0";
    s.queue = {{std::string(9000, 'T'), "Ann", "LP", "x-sonos-http:1"}};
    s.state = "PLAYING";
  });
  r.ctl.follow_room(D);
  ShortOfMemory ram(8300);
  r.step();
  CHECK(r.ctl.view(D).found && r.ctl.view(D).group.play_state == PlayState::PLAYING);
  CHECK(r.ctl.view(D).group.group_volume == 20 && r.ctl.view(D).group.actions.pause);
  ram.over();
  r.advance(6000);
  r.step();
  r.settle();
  CHECK(r.ctl.view(D).group.title.size() == 9000);
}

// More favorites than fit, while a picture loads: nothing is given up, and all
// of them come after it.
void test_follow_favorites_and_picture() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.ctl.set_picture_loads(true);
  std::vector<fake::Favorite> many;
  for (int i = 0; i < 20; i++)
    many.push_back({"FV:2/" + std::to_string(i), "Fav " + std::to_string(i), "x-sonosapi-stream:s" + std::to_string(i)});
  Ram::set(8 * sizeof(Favorite) + 1, 1 << 20);
  r.net.set_favorites(H1, many);
  CHECK(r.until([&](const State &) { return r.ctl.view(D).favorites.size() == 8; }));
  CHECK(r.ctl.view(D).favorites_more == 12 && r.ctl.given_up() == GiveUp::NOTHING);
  Ram::all();
  r.ctl.set_picture_loads(false);
  r.advance(6000);
  r.step();
  r.step();
  CHECK(r.ctl.view(D).favorites.size() == 20 && r.ctl.view(D).favorites_more == 0);
}

// The list does not fit beside the old one, and its read takes too long: what
// fits is shown, the rest is counted, and no read follows at once.
void test_follow_slow_favorites() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(D);
  r.boot();
  r.answer_ms = 700;
  // One refusal: the first ones do not fit until the old list is gone.
  static std::atomic<int> refused;
  refused = 0;
  memory_for_test = [](size_t block, size_t) { return block != 12 * sizeof(Favorite) || refused++ > 0; };
  r.net.set_favorites(H1, favorites_from(0, 250));
  CHECK(r.until([&](const State &) { return r.ctl.view(D).favorites_more > 0; }));
  const size_t n = r.ctl.view(D).favorites.size();
  CHECK(refused > 1 && n > 8 && n + r.ctl.view(D).favorites_more == 250 && r.logged("takes too long"));
  r.answer_ms = 0;
  const int reads = r.count(D, "Browse");
  r.advance(6000);
  r.step();
  r.settle();
  CHECK(r.count(D, "Browse") == reads && r.ctl.view(D).favorites.size() == n);
  // The next one that is fast enough has all.
  r.net.set_favorites(H1, favorites_from(0, 250));
  CHECK(r.until([&](const State &) { return r.ctl.view(D).favorites.size() == 250 && r.ctl.view(D).favorites_more == 0; }));
}

// Only a part of the RAM is there again: only the last steps come back.
void test_follow_back_in_part() {
  Ram ram;
  Rig r;
  r.ctl.follow_room(K);
  r.boot();
  Ram::set(6000, 14000);
  for (int i = 0; i < 12; i++) {
    ControllerTest::discover_soon(r.ctl);
    r.step();
    r.advance(1000);
  }
  CHECK(r.ctl.given_up() == GiveUp::GROUP_ROOMS);
  // Not enough for one step.
  Ram::set(1 << 20, 17 * 1024);
  r.advance(61000);
  r.step();
  CHECK(r.ctl.given_up() == GiveUp::GROUP_ROOMS);
  // Enough for the rooms and the favorites, not for the pictures.
  Ram::set(1 << 20, 80 * 1024);
  r.advance(61000);
  r.step();
  r.settle();
  const GiveUp now = r.ctl.given_up();
  CHECK(now == GiveUp::FAVORITE_ART || now == GiveUp::ALBUM_ART);
  CHECK(r.ctl.view(K).favorites.size() == 6 && r.ctl.snapshot().rooms.size() == 2);
}
