// Random things that happen in a home, on the fake speakers, and what the
// speakers then say is true. tests/test_chaos.cpp runs them against the
// Controller on this computer. Nothing here knows the controller, so that a
// program with the speakers for a real device can use both parts too:
//
//   chaos::Actions actions(net, uuids, seed);
//   actions.command = ...;            // optional, see Command
//   for (...) puts(actions.next().c_str());
//   actions.calm();                   // the faults stop
//   ... one full read of the device ...
//   chaos::differences(chaos::truth(net), <the same lines from the device>)
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "fake_sonos.h"

namespace chaos {

// What a person does at the device. `room` is any room: the command goes to
// the coordinator of its group, as on the screen.
struct Command {
  enum Kind { PLAY, PAUSE, STOP, NEXT, PREVIOUS, GROUP_DRAG, ROOM_DRAG, SHUFFLE, CROSSFADE, FAVORITE, JOIN, LEAVE,
              GROUP_ALL, SNOOZE, STOP_ALARM };
  Kind kind;
  std::string room;
  std::string other;         // JOIN: a room of the other group; FAVORITE: its id
  std::vector<int> volumes;  // GROUP_DRAG, ROOM_DRAG
  bool on = false;           // SHUFFLE, CROSSFADE
};

class Actions {
 public:
  // The same seed gives the same actions. When they meet the steps of the
  // controller is different each time.
  Actions(fake::Network &net, std::vector<std::string> uuids, uint64_t seed);
  ~Actions();

  // Each one can be empty: then that kind of action does nothing.
  std::function<void(const Command &)> command;
  // A speaker says in the network that it goes or comes.
  std::function<void(const std::string &uuid, const std::string &ip, bool alive)> ssdp;
  std::function<void(int64_t ms)> skip_time;  // the clock of the controller jumps
  // Speakers get other addresses. Not for a device that finds each speaker by
  // a fixed address.
  bool addresses = true;
  // The speakers that got another address since the last calm(). Until the
  // controller knows that, a command can reach the speaker that has the old one.
  std::set<std::string> moved;
  int slow_ms = 300;  // how long a slow message to the event port takes

  // Does one action and returns it as text.
  std::string next();
  // Every fault stops, and the speakers have power, except sometimes one.
  // Waits for the messages that are still on their way to the event port.
  std::string calm();
  // One change of each kind on every speaker with power, with no fault. A
  // device that is subscribed to all of them shows each one with no full read.
  void touch();
  // About half of the speakers with power get another address, and say so.
  void move();

  // For the fixed stories.
  void power_cut();       // every speaker loses its power at once
  void power_returns();
  void router_off();      // no speaker answers, and they keep running
  void router_returns();  // some speakers have another address now

 private:
  size_t pick_(size_t n) { return static_cast<size_t>(this->random_() % n); }  // the same on every system
  bool chance_(int percent) { return this->pick_(100) < static_cast<size_t>(percent); }
  const std::string &room_() { return this->uuids_[this->pick_(this->uuids_.size())]; }
  std::string name_(const std::string &uuid) const;  // short, for the log
  std::string home_(const std::string &uuid) { return this->net_.get(uuid).household; }
  std::string new_ip_(const std::string &uuid);
  std::vector<fake::Favorite> favorites_();
  std::vector<fake::Alarm> alarms_(const std::string &household);
  std::vector<fake::Track> songs_();
  void power_off_(const std::string &uuid, bool byebye);
  void power_on_(const std::string &uuid, bool alive);
  void clear_(const std::string &uuid);
  std::string normal_();
  std::string speaker_fault_();
  std::string event_fault_();
  std::string person_();
  std::string address_();
  std::string bad_message_();

  fake::Network &net_;
  const std::vector<std::string> uuids_;
  std::vector<std::string> households_;
  std::mt19937_64 random_;
  std::set<std::string> off_;
  int count_ = 0;  // makes each name, song and address a new one
  std::vector<std::thread> messages_;
};

// The state of a home as lines: "<uuid> volume" -> "20". An empty value
// means: the speakers do not say, because this one has no power.
using Lines = std::map<std::string, std::string>;
Lines truth(fake::Network &net, const std::vector<std::string> &uuids);
// "<uuid> volume: is 20, shown 30", for each line of `want` that is different.
std::vector<std::string> differences(const Lines &want, const Lines &have);
// How often each kind is in differences(): "volume 2, title 1".
std::string count_kinds(const std::vector<std::string> &differences);

}  // namespace chaos
