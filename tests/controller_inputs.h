// The line-in and TV inputs of the speakers: Controller, inputs.cpp.
// Part of test_controller.cpp.

const std::string LINE_IN = "x-rincon-stream:", TV = "x-sonos-htastream:";

// Den has a turntable, Living & Dining is a soundbar with a line-in too, and
// Office, in the other system, has a line-in with the name from the factory.
void give_inputs(fake::Network &net) {
  net.with(D, [](fake::Speaker &s) {
    s.line_in = true;
    s.input_name = "Turntable";
    s.model = "Sonos Move";
  });
  net.with(L, [](fake::Speaker &s) { s.line_in = s.tv = true; });
  net.with(O, [](fake::Speaker &s) { s.line_in = true; });
}

// Until every speaker was asked that is due. Changes stay in r.changes.
void ask_all(Rig &r) {
  for (int i = 0; i < 400 && (ControllerTest::asks_inputs(r.ctl) || i < 3); i++)
    r.one();
  r.settle();
}

void boot_inputs(Rig &r) {
  r.boot();
  ask_all(r);
}

// "title/description" of what this group can play.
Labels rows(Rig &r, const std::string &coordinator) {
  Labels out;
  for (const auto &row : r.ctl.snapshot().inputs_for(coordinator))
    out.push_back(row.title() + "/" + row.description());
  return out;
}
Labels titles(Rig &r, const std::string &coordinator) {
  Labels out;
  for (const auto &row : r.ctl.snapshot().inputs_for(coordinator))
    out.push_back(row.title());
  return out;
}
std::vector<std::string> since(Rig &r, const std::string &uuid) {
  std::vector<std::string> out;
  r.net.with(uuid, [&out](fake::Speaker &s) { out.swap(s.calls); });
  return out;
}
// Changes of the inputs only: they name no household.
int input_changes(const Rig &r) {
  return static_cast<int>(std::count_if(r.changes.begin(), r.changes.end(), [](const ChangeEvent &c) {
    return c.kind == Change::FAVORITES && c.id.empty();
  }));
}

void test_inputs_rows() {
  for (bool follow : {false, true}) {
    Rig r;
    give_inputs(r.net);
    if (follow)
      r.ctl.follow_room(K);
    boot_inputs(r);
    const Labels both{"Turntable/Line-in \xC2\xB7 Den", "Living & Dining/Line-in"};
    CHECK(rows(r, K) == both && r.ctl.snapshot().inputs.size() == (follow ? 2 : 3));
    const State s = r.ctl.snapshot();
    CHECK(s.inputs_for(K)[0].id() == LINE_IN + D && s.inputs_for(K)[1].uri() == LINE_IN + L);
    CHECK(s.inputs_for("RINCON_NONE").empty());
    const RoomView v = r.ctl.view(B);
    CHECK(v.inputs.size() == 2 && v.inputs[0].title() == "Turntable" && v.favorites_more == 0);
    // One question for each room, and none for the parts of a room.
    for (const auto &u : {K, B, D, L})
      CHECK(r.count(u, "description") == 1);
    CHECK(r.count("RINCON_D2", "description") + r.count("RINCON_L2", "description") == 0);
    CHECK(r.count(D, "GetAudioInputAttributes") == 1 && r.count(K, "GetAudioInputAttributes") == 0);
    CHECK(r.count(O, "description") == (follow ? 1 : 2));  // and once for its type
    if (follow)
      continue;
    CHECK(rows(r, L) == (Labels{both[0], both[1], "TV/Living & Dining"}));
    CHECK(rows(r, O) == (Labels{"Office/Line-in"}));  // the other system has its own
    // The TV goes with the group that the soundbar leads.
    r.ctl.join(L, K);
    CHECK(r.until([](const State &x) { return x.group(L) == nullptr; }));
    CHECK(rows(r, K) == both);
    r.ctl.leave(L);
    CHECK(r.until([](const State &x) { return x.group(L) != nullptr; }));
    r.ctl.join(D, L);
    CHECK(r.until([](const State &x) { return x.group(D) == nullptr; }));
    CHECK(titles(r, L).size() == 3 && titles(r, L)[2] == "TV");
    // Hidden on the settings page: its line-in has a switch of its own.
    r.ctl.set_room_hidden(D, true);
    CHECK(titles(r, K).size() == 2);
    // A full read asks nobody again.
    const int asked = r.count(D, "description") + r.count(K, "description");
    r.advance(300000);
    r.step();
    ask_all(r);
    CHECK(r.count(D, "description") + r.count(K, "description") == asked);
  }
  Rig none;
  boot_inputs(none);
  CHECK(none.ctl.snapshot().inputs.empty() && rows(none, K).empty() && input_changes(none) == 0);
}

void test_inputs_play() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  since(r, K);
  r.ctl.play_favorite(K, LINE_IN + D);
  CHECK(r.until([](const State &s) { return known(s.group(K)).source == Source::LINE_IN && known(s.group(K)).play_state == PlayState::PLAYING; }));
  const auto calls = since(r, K);
  CHECK(count_of(calls, "SetAVTransportURI") == 1 && count_of(calls, "Play") == 1);
  CHECK(count_of(calls, "RemoveAllTracksFromQueue") + count_of(calls, "AddURIToQueue") + count_of(calls, "Seek") == 0);
  CHECK(r.net.get(K).queue.size() == 2 && r.net.get(K).uri == LINE_IN + D && r.net.get(K).meta.empty());
  CHECK(r.net.get(B).coordinator == K);
  // The mark, and the name of the input in a room that is not its own.
  CHECK(r.group(K).playing_favorite == LINE_IN + D && r.group(K).station == "Turntable");
  CHECK(r.group(D).playing_favorite.empty());
  r.changes.clear();
  r.net.name_input(D, "Record player");
  CHECK(r.until([](const State &s) { return known(s.group(K)).station == "Record player"; }));
  CHECK(r.changed(Change::GROUP, K) && !r.changed(Change::GROUP, L));

  r.ctl.play_favorite(L, TV + L + ":spdif");
  CHECK(r.until([](const State &s) { return known(s.group(L)).source == Source::TV; }));
  CHECK(r.group(L).playing_favorite == TV + L + ":spdif" && r.group(L).station.empty());
  // A favorite after it.
  r.ctl.play_favorite(K, "FV:2/1");
  CHECK(r.until([](const State &s) { return known(s.group(K)).playing_favorite == "FV:2/1"; }));
}

void test_inputs_play_refused() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  auto fails = [&](const std::string &c, const std::string &id) {
    r.changes.clear();
    r.ctl.play_favorite(c, id);
    r.step();
    r.settle();
    return r.failure(c);
  };
  // Not for this group: nothing goes out.
  for (const auto &id : {LINE_IN + O, TV + L + ":spdif", LINE_IN + B, TV + D + ":spdif", LINE_IN + "RINCON_X"}) {
    since(r, K);
    CHECK(fails(K, id) == "PlayInput: this group cannot play that input now");
    CHECK(count_of(since(r, K), "SetAVTransportURI") == 0);
  }
  auto fault = [&](const std::string &uuid, fake::Fault f, const char *action) {
    r.net.with(uuid, [&](fake::Speaker &s) {
      s.fault = f;
      s.fault_action = action;
    });
  };
  // The room refuses it. The speaker with the input is asked if it still has one.
  fault(K, fake::Fault::UPNP, "SetAVTransportURI");
  const int asked = r.count(D, "description");
  CHECK(fails(K, LINE_IN + D).find("SetAVTransportURI: HTTP 500, UPnP error 501") != std::string::npos);
  ask_all(r);
  CHECK(r.count(D, "description") == asked + 1 && r.group(K).title == "First");
  fault(K, fake::Fault::UPNP, "Play");
  CHECK(fails(K, LINE_IN + D).find("Play: ") != std::string::npos);
  // The sound of a TV starts by itself, so this is no failure. No answer is one.
  const std::string tv = TV + L + ":spdif";
  fault(L, fake::Fault::UPNP, "Play");
  CHECK(fails(L, tv).empty() && r.net.get(L).uri == tv);
  fault(L, fake::Fault::CUT, "Play");
  CHECK(fails(L, tv).find("Play: ") != std::string::npos);
  fault(L, fake::Fault::UPNP, "SetAVTransportURI");
  CHECK(fails(L, tv).find("SetAVTransportURI: ") != std::string::npos);
}

void test_inputs_same_as_favorite() {
  Rig r;
  give_inputs(r.net);
  r.net.set_favorites(H1, {{"FV:2/1", "My records", LINE_IN + D}});
  r.net.set_favorites(H2, {{"FV:2/1", "Not here", LINE_IN + L}});
  boot_inputs(r);
  CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  r.ctl.play_favorite(K, "FV:2/1");
  CHECK(r.until([](const State &s) { return known(s.group(K)).source == Source::LINE_IN; }));
  CHECK(r.group(K).playing_favorite == "FV:2/1" && r.net.get(K).queue.size() == 2);
}

// Some speakers get a line-in with an adapter. Whether they have the service
// only while it is plugged in is not known: both must work.
void test_inputs_adapter() {
  Rig r;
  boot_inputs(r);
  CHECK(titles(r, K).empty());
  auto plug = [&](bool in) { r.net.with(D, [in](fake::Speaker &s) { s.line_in = in; }); };
  auto restart = [&] {
    r.net.reboot(D);
    r.net.send_topology(H1);
    r.settle();
    ask_all(r);
  };
  plug(true);
  ask_all(r);
  CHECK(titles(r, K).empty() && r.count(D, "description") == 1);
  restart();
  CHECK(titles(r, K) == (Labels{"Den"}) && r.count(D, "description") == 2 && r.count(K, "description") == 1);
  plug(false);
  restart();
  CHECK(titles(r, K).empty() && r.ctl.snapshot().inputs.empty());
  // With no restart it takes up to 6 hours.
  plug(true);
  const int asked = r.count(D, "description");
  r.advance(6 * 3600000 - 60000);
  r.step();
  ask_all(r);
  CHECK(r.count(D, "description") == asked);
  r.advance(120000);
  r.step();
  ask_all(r);
  CHECK(r.count(D, "description") == asked + 1 && titles(r, K) == (Labels{"Den"}));
}

// The router gives a speaker another address: it is asked there, with no restart.
void test_inputs_new_address() {
  for (bool follow : {false, true}) {
    Rig r;
    give_inputs(r.net);
    if (follow)
      r.ctl.follow_room(K);
    boot_inputs(r);
    r.net.with(D, [](fake::Speaker &s) { s.line_in = false; });
    r.net.set_ip(D, "10.0.0.33");
    r.net.send_topology(H1);
    r.settle();
    ask_all(r);
    CHECK(r.count(D, "description") == 2 && r.count(L, "description") == 1);
    CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  }
}

// It moves to the other system after the first of its two questions.
void test_inputs_change_between_questions() {
  Rig r;
  give_inputs(r.net);
  for (int i = 0; i < 2000 && r.count(D, "description") == 0; i++)
    r.one();
  CHECK(r.count(D, "description") == 1 && r.count(D, "GetAudioInputAttributes") == 0);
  ControllerTest::list_moved(r.ctl, D, H2);
  r.one();
  CHECK(r.count(D, "description") == 2 && r.count(D, "GetAudioInputAttributes") == 0);
  ask_all(r);
  const State s = r.ctl.snapshot();
  CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  CHECK(std::any_of(s.inputs.begin(), s.inputs.end(),
                    [](const auto &i) { return i->uuid == D && i->household == system_hash(H2); }));
}

// A speaker that a device with one room does not follow, and that does not answer.
void test_inputs_silent() {
  Rig r;
  give_inputs(r.net);
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.ctl.follow_room(K);
  boot_inputs(r);
  const std::string ip = "10.0.0.3";
  CHECK(titles(r, K) == (Labels{"Living & Dining"}) && r.asked[ip] == 1);
  // After 1, 5 and 30 minutes, and then every 30.
  int seen = r.asked[ip];
  for (int m : {1, 5, 30, 30, 30}) {
    r.advance(m * 60000 - 5000);
    for (int i = 0; i < 6; i++)
      r.one();
    CHECK(r.asked[ip] == seen);
    r.advance(6000);
    for (int i = 0; i < 6; i++)
      r.one();
    CHECK(r.asked[ip] == ++seen);
  }
  // It says that it is there. Not right after a question: any device can say so.
  r.net.with(D, [](fake::Speaker &s) { s.dead = false; });
  SsdpNotify n;
  n.uuid = D;
  n.ip = ip;
  n.alive = true;
  ControllerTest::ssdp(r.ctl, n);
  r.one();
  CHECK(r.asked[ip] == seen);
  r.advance(21000);
  ask_all(r);
  CHECK(titles(r, K) == (Labels{"Turntable", "Living & Dining"}));
  // From one that answered, it changes nothing.
  const int asked = r.asked[ip];
  ControllerTest::ssdp(r.ctl, n);
  ask_all(r);
  CHECK(r.asked[ip] == asked);
  // It loses its power: the line-in goes with the first question that it does not answer.
  r.net.with(D, [](fake::Speaker &s) { s.dead = true; });
  r.changes.clear();
  r.ctl.play_favorite(K, LINE_IN + D);
  r.step();
  ask_all(r);
  CHECK(!r.failure(K).empty() && titles(r, K) == (Labels{"Living & Dining"}));
  CHECK(r.ctl.snapshot().all_inputs().size() == 3);  // it keeps its place on the settings page
}

// Each silent speaker holds the worker, so there is time between them.
void test_inputs_silent_gap() {
  Rig r(TwoHouseholds{8});
  for (int i = 2; i < 8; i++)
    r.net.with(r.uuids[i], [](fake::Speaker &s) { s.dead = true; });
  r.net.with(r.uuids[1], [](fake::Speaker &s) { s.line_in = true; });
  r.ctl.follow_room(r.uuids[0]);
  boot_inputs(r);
  for (int i = 0; i < 40; i++)
    r.one();
  auto asked = [&] {
    int n = 0;
    for (int i = 2; i < 8; i++)
      n += r.asked[r.net.get(r.uuids[i]).ip];
    return n;
  };
  // The first question of each one does not wait. After that they do.
  CHECK(asked() == 6 && titles(r, r.uuids[0]).size() == 1);
  r.advance(61000);
  for (int i = 0; i < 20; i++)
    r.one();
  CHECK(asked() == 7);
  r.advance(21000);
  for (int i = 0; i < 20; i++)
    r.one();
  CHECK(asked() == 8);
}

// Any device can say goodbye for a speaker.
void test_inputs_goodbye() {
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room(K);
  boot_inputs(r);
  r.changes.clear();
  byebye(r, D);
  r.one();
  CHECK(titles(r, K) == (Labels{"Living & Dining"}) && input_changes(r) == 1 && r.count(D, "description") == 1);
  r.advance(61000);
  r.step();
  ask_all(r);
  CHECK(titles(r, K).size() == 2 && r.count(D, "description") == 2);
  byebye(r, "RINCON_NOBODY");
  // A device that follows all rooms knows it from the room itself.
  Rig all;
  give_inputs(all.net);
  boot_inputs(all);
  byebye(all, D);
  CHECK(titles(all, K) == (Labels{"Living & Dining"}));
}

// A speaker that is in no room list keeps its entry for 6 hours, also when it
// says goodbye or that it is there.
void test_inputs_not_listed() {
  for (bool follow : {false, true})
    for (bool alive : {false, true}) {
      Rig r;
      give_inputs(r.net);
      if (follow)
        r.ctl.follow_room(K);
      boot_inputs(r);
      const size_t all = r.ctl.snapshot().all_inputs().size();
      if (alive)
        byebye(r, D);  // silent from now on
      r.net.with(D, [](fake::Speaker &s) { s.household = "Sonos_AWAY"; });
      r.net.send_topology(H1);
      r.settle();
      if (alive) {
        SsdpNotify n;
        n.uuid = D;
        n.ip = r.net.get(D).ip;
        n.alive = true;
        ControllerTest::ssdp(r.ctl, n);
      } else {
        byebye(r, D);
      }
      minutes(r, 2);
      ask_all(r);
      const State s = r.ctl.snapshot();
      CHECK(s.room(D) == nullptr && s.all_inputs().size() == all);
      // Back in the list, it is asked at once.
      r.net.with(D, [](fake::Speaker &s) { s.household = H1; });
      r.net.send_topology(H1);
      r.settle();
      ask_all(r);
      CHECK(titles(r, K).size() == 2);
    }
}

void test_inputs_bad_answer() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  auto fault = [&](fake::Fault f, const char *action) {
    r.net.with(D, [&](fake::Speaker &s) {
      s.line_in = f == fake::Fault::NONE;  // it says less than before
      s.fault = f;
      s.fault_action = action;
    });
    r.net.reboot(D);
    r.net.send_topology(H1);
    r.settle();
    ask_all(r);
  };
  // What is known stays.
  fault(fake::Fault::CUT, "description");
  CHECK(titles(r, K).size() == 2);
  fault(fake::Fault::UPNP, "description");
  CHECK(titles(r, K).size() == 2);
  // Another speaker has this address now.
  r.net.with(D, [](fake::Speaker &s) { s.described_as = "RINCON_OTHER"; });
  fault(fake::Fault::NONE, "");
  CHECK(titles(r, K).size() == 2 && r.logged("another speaker is at this address"));
  // Only the name cannot be read: the old one stays, and a new one has the name of the room.
  r.net.with(D, [](fake::Speaker &s) { s.described_as.clear(); });
  fault(fake::Fault::NONE, "");
  r.net.with(D, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "GetAudioInputAttributes";
  });
  r.net.reboot(D);
  r.net.send_topology(H1);
  r.settle();
  ask_all(r);
  CHECK(titles(r, K)[0] == "Turntable");
}

void test_inputs_room_lists() {
  for (bool follow : {false, true}) {
    Rig r;
    give_inputs(r.net);
    if (follow)
      r.ctl.follow_room(K);
    boot_inputs(r);
    auto list = [&] {
      r.net.send_topology(H1);
      r.settle();
      ask_all(r);
    };
    // A new name of the room, with no question.
    r.net.rename(D, "\xF0\x9F\x8D\xB3 Studio");
    r.settle();
    ask_all(r);
    CHECK(rows(r, K)[1] == "Turntable/Line-in \xC2\xB7 Studio" && r.count(D, "description") == 1);
    // It is not in the list, as after a power cut, and then again.
    r.net.with(D, [](fake::Speaker &s) { s.household = "Sonos_AWAY"; });
    list();
    CHECK(titles(r, K) == (Labels{"Living & Dining"}) && r.ctl.snapshot().all_inputs().size() == (follow ? 3 : 4));
    r.net.with(D, [](fake::Speaker &s) { s.household = H1; });
    list();
    CHECK(titles(r, K).size() == 2 && r.count(D, "description") == 2);
    // Away for hours: nobody waits for it.
    r.net.with(D, [](fake::Speaker &s) { s.household = "Sonos_AWAY"; });
    list();
    r.advance(6 * 3600000 + 1000);
    r.step();
    ask_all(r);
    CHECK(r.ctl.snapshot().all_inputs().size() == (follow ? 2 : 3));
    // A surround of the soundbar now.
    r.net.with(D, [](fake::Speaker &s) { s.household = H1; });
    list();
    CHECK(titles(r, K).size() == 2);
    r.net.with(D, [](fake::Speaker &s) { s.satellite_of = L; });
    list();
    CHECK(titles(r, K) == (Labels{"Living & Dining"}) && r.ctl.snapshot().all_inputs().size() == (follow ? 2 : 3));
    r.net.with(D, [](fake::Speaker &s) { s.satellite_of.clear(); });
    list();
    CHECK(titles(r, K).size() == 2);
    // A list that cannot be read takes nothing away.
    r.net.with(K, [](fake::Speaker &s) {
      s.fault = fake::Fault::CUT;
      s.fault_action = "GetZoneGroupState";
    });
    ControllerTest::discover_soon(r.ctl);
    r.step();
    ask_all(r);
    CHECK(titles(r, K).size() == 2);
  }
}

void test_inputs_other_system() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  CHECK(titles(r, O) == (Labels{"Office"}));
  // Its system is off: its input goes, and comes back with it.
  r.ctl.set_system_on(1, false);
  r.step();
  ask_all(r);
  CHECK(r.ctl.snapshot().all_inputs().size() == 3 && titles(r, K).size() == 2);
  r.ctl.set_system_on(1, true);
  r.step();
  ask_all(r);
  CHECK(titles(r, O) == (Labels{"Office"}));
  // The speaker moves to the other system.
  r.net.with(D, [](fake::Speaker &s) { s.household = H2; });
  r.net.send_topology(H1);
  r.net.send_topology(H2);
  r.settle();
  ask_all(r);
  CHECK(titles(r, K) == (Labels{"Living & Dining"}) && titles(r, O) == (Labels{"Turntable", "Office"}));
}

void test_inputs_events() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  CHECK(r.net.sid_of(D, "AudioIn") != "" && r.net.sid_of(L, "AudioIn") != "" && r.net.sid_of(K, "AudioIn") == "");
  const int asked = r.count(D, "GetAudioInputAttributes");
  r.net.name_input(D, "Tape");
  r.settle();
  r.one();
  CHECK(titles(r, K)[0] == "Tape" && r.count(D, "GetAudioInputAttributes") == asked);
  // No speaker is known to say this, but one that does is believed.
  r.net.name_input(D, "Tape", "0");
  r.settle();
  CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  // A new read does not know it. No event says it again: the subscription stays.
  const std::string sid = r.net.sid_of(D, "AudioIn");
  r.net.with(D, [](fake::Speaker &s) { s.mute_events = true; });
  minutes(r, 6 * 60 + 1);
  ask_all(r);
  CHECK(r.net.sid_of(D, "AudioIn") == sid && r.count(D, "GetAudioInputAttributes") == asked + 1);
  CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  r.net.with(D, [](fake::Speaker &s) { s.mute_events = false; });
  r.net.name_input(D, "Tape", "1");
  r.settle();
  CHECK(titles(r, K).size() == 2);
  // The loss of these events does not send the group to the poll.
  r.net.with(D, [](fake::Speaker &s) { s.refuse_renew = true; });
  r.advance(1145 * 1000);
  for (int i = 0; i < 100; i++)
    r.one();
  CHECK(r.logged("Lost the AudioIn subscription"));
}

void test_inputs_events_refused() {
  Rig r;
  give_inputs(r.net);
  r.net.with(D, [](fake::Speaker &s) { s.refuse_input_events = true; });
  boot_inputs(r);
  auto tries = [&] { return r.net.get(D).input_events_refused; };
  CHECK(tries() == 1 && titles(r, K).size() == 2 && r.group(D).subscribed);
  minutes(r, 5);
  CHECK(tries() == 1 && !r.logged("subscriptions failed"));
  // The next read of its inputs tries again. The rest of its events do not wait for it.
  r.net.reboot(D);
  r.net.send_topology(H1);
  r.settle();
  ask_all(r);
  minutes(r, 2);
  CHECK(tries() >= 2 && tries() <= 3 && r.group(D).subscribed && r.logged("Den: subscribed and read again"));
}

// An event that comes after a newer one says nothing.
void test_inputs_old_event() {
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  auto event = [&](uint32_t seq, const std::string &name, const std::string &connected) {
    send_event(r, D, "AudioIn", seq,
               "<AudioInputName>" + name + "</AudioInputName><LineInConnected>" + connected + "</LineInConnected>");
    r.step();
  };
  event(9, "New", "1");
  CHECK(titles(r, K) == (Labels{"New", "Living & Dining"}));
  event(8, "Old", "0");
  CHECK(titles(r, K) == (Labels{"New", "Living & Dining"}));
  event(10, "Newest", "0");
  event(7, "Old", "1");
  CHECK(titles(r, K) == (Labels{"Living & Dining"}));
  event(11, "Last", "1");
  CHECK(titles(r, K) == (Labels{"Last", "Living & Dining"}));
}

// "Not connected" goes with the events: nothing would say that the cable is back.
void test_inputs_events_end() {
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room(D);
  boot_inputs(r);
  r.net.name_input(D, "Tape", "0");
  r.settle();
  minutes(r, 1);
  CHECK(r.net.sid_of(D, "AudioIn") != "" && titles(r, D) == (Labels{"Living & Dining"}));
  r.ctl.follow_room(K);
  r.step();
  minutes(r, 1);
  CHECK(r.net.sid_of(D, "AudioIn") == "" && titles(r, K) == (Labels{"Tape", "Living & Dining"}));
}

// Only from the speakers of the group.
void test_inputs_events_one_room() {
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room(K);
  boot_inputs(r);
  CHECK(r.net.sid_of(D) == "" && r.net.sid_of(L) == "" && r.ctl.subscription_count() == 7);
  r.ctl.follow_room(D);
  r.step();
  ask_all(r);
  minutes(r, 1);
  CHECK(r.net.sid_of(D, "AudioIn") != "" && r.net.sid_of(L) == "" && r.ctl.subscription_count() == 7);
}

void test_inputs_names() {
  const std::string flame = "\xF0\x9F\x94\xA5";
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"Tom & \"Ann\" <b>", "Tom & \"Ann\" <b>"},
      {flame + " Tape", "Tape"},
      {flame, "Den"},
      {"", "Den"},
      {"Audio Component", "Den"},
      {std::string(200, 'x'), std::string(64, 'x')},
      {std::string(63, 'x') + "\xC3\xA9", std::string(63, 'x')},  // no half character
  };
  Rig r;
  give_inputs(r.net);
  boot_inputs(r);
  for (const auto &c : cases) {
    // In an answer, and in an event.
    r.net.with(D, [&](fake::Speaker &s) { s.input_name = c.first; });
    r.net.reboot(D);
    r.net.send_topology(H1);
    r.settle();
    ask_all(r);
    const auto now = r.ctl.snapshot().inputs_for(K);
    CHECK(now.size() == 2 && (now[0].title() == c.second || now[1].title() == c.second));
  }
  r.net.name_input(D, "Tape <2>");
  r.settle();
  CHECK(titles(r, K)[0] == "Tape <2>");
}

// Each change builds the open favorites page again.
void test_inputs_changes() {
  Rig r(TwoHouseholds{32});
  for (const auto &u : r.uuids)
    r.net.with(u, [](fake::Speaker &s) { s.line_in = true; });
  int told = 0;
  size_t most = 0;
  for (int i = 0; i < 400; i++) {
    r.advance(100);
    r.one();
    told = input_changes(r);
    most = std::max(most, r.ctl.snapshot().inputs.size());
  }
  CHECK(most == 64 && r.ctl.snapshot().inputs_for(r.uuids[0]).size() == 32);
  printf("  64 inputs: %d changes\n", told);
  CHECK(told >= 1 && told <= 4);
  // All of them again, with nothing new.
  r.changes.clear();
  for (int i = 0; i < 64; i++)
    if (i % 32 != 0)  // these two say it
      r.net.reboot(r.uuids[i]);
  r.net.send_topology("Sonos_S1");
  r.net.send_topology("Sonos_S2");
  r.settle();
  ask_all(r);
  CHECK(r.count(r.uuids[40], "description") == 2 && input_changes(r) == 0);
}

// Another room of the same system asks nobody again.
void test_inputs_room_to_follow() {
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room("");
  boot_inputs(r);
  CHECK(r.count(D, "description") == 0 && r.ctl.snapshot().inputs.empty());
  r.ctl.follow_room(K);
  r.step();
  ask_all(r);
  CHECK(titles(r, K).size() == 2);
  r.ctl.follow_room(L);
  r.step();
  ask_all(r);
  CHECK(titles(r, L) == (Labels{"Turntable", "Living & Dining", "TV"}));
  for (const auto &u : {K, B, D, L})
    CHECK(r.count(u, "description") == 1);
  // The other system, and its room.
  r.ctl.set_system_on(1, true);
  r.ctl.follow_room(O);
  r.step();
  ask_all(r);
  CHECK(titles(r, O) == (Labels{"Office"}) && r.ctl.snapshot().inputs.size() == 1);
}

void test_inputs_ram() {
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room(K);
  // No room for an input, and enough for all else.
  memory_for_test = [](size_t block, size_t) { return block != 512; };
  boot_inputs(r);
  CHECK(titles(r, K).empty() && r.ctl.view(K).favorites_more == 2 && r.ctl.view(K).favorites.size() == 6);
  CHECK(r.ctl.given_up() == GiveUp::NOTHING);  // it is not worth the pictures
  memory_for_test = nullptr;
  r.advance(301000);
  r.step();
  ask_all(r);
  CHECK(titles(r, K).size() == 2 && r.ctl.view(K).favorites_more == 0);
}

// One that did not fit, and is no room any more, is not counted.
void test_inputs_ram_of_a_gone_speaker() {
  for (bool surround : {false, true}) {
    Rig r;
    give_inputs(r.net);
    r.ctl.follow_room(K);
    memory_for_test = [](size_t block, size_t) { return block != 512; };
    boot_inputs(r);
    CHECK(r.ctl.view(K).favorites_more == 2);
    r.net.with(D, [&](fake::Speaker &s) { (surround ? s.satellite_of : s.household) = surround ? L : "Sonos_AWAY"; });
    r.net.send_topology(H1);
    r.settle();
    ask_all(r);
    if (!surround) {
      r.advance(6 * 3600000 + 1000);
      r.step();
      ask_all(r);
    }
    CHECK(r.ctl.view(K).favorites_more == 1);
    memory_for_test = nullptr;
  }
}

// The inputs go with the list of the favorites, and come back with it.
void test_inputs_given_up() {
  Ram ram;
  Rig r;
  give_inputs(r.net);
  r.ctl.follow_room(K);
  boot_inputs(r);
  CHECK(titles(r, K).size() == 2 && !r.ctl.view(K).list_short);
  Ram::set(6000, 14000);
  ControllerTest::discover_soon(r.ctl);
  for (int i = 0; i < 12 && r.ctl.given_up() < GiveUp::FAVORITES; i++) {
    CHECK(titles(r, K).size() == 2);
    r.step();
    r.advance(1000);
  }
  ask_all(r);
  const RoomView v = r.ctl.view(K);
  CHECK(r.ctl.given_up() >= GiveUp::FAVORITES && titles(r, K).empty() && v.favorites.size() + v.favorites_more == 8);
  CHECK(v.list_short);
  // Only those with an input were asked again.
  CHECK(r.count(D, "description") == 2 && r.count(L, "description") == 2 && r.count(B, "description") == 1);
  Ram::all();
  r.advance(61000);
  r.step();
  ask_all(r);
  CHECK(r.ctl.given_up() == GiveUp::NOTHING && titles(r, K).size() == 2 && r.ctl.view(K).favorites_more == 0);
  CHECK(!r.ctl.view(K).list_short);
}
