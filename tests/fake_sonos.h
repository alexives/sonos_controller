// Fake Sonos speakers for the tests: each one is a small HTTP server on a
// free local port that answers SOAP calls, takes event subscriptions and
// sends NOTIFY messages, as the recorded speakers do (tests/replies).
//
//
// It shares no code with the core: a mistake in the core's XML or HTTP code
// must not cancel itself out here.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fake {

struct Track {
  std::string title, artist, album, uri;
};

struct Favorite {
  std::string id, title, uri, type = "instantPlay", res_md = "", description = "Radio";
  std::string art = "/getaa";  // empty: the favorite has no picture
};

struct Alarm {
  std::string id, start_time, room_uuid;
};

enum class Fault {
  NONE,
  UPNP,  // HTTP 500 with a UPnP error
  CUT,   // half of the reply, then the connection closes
  HANG,  // no reply until the fault goes away
};

struct Speaker {
  // Set before start().
  std::string uuid, ip, name, household;
  std::string pair_of;       // the hidden right half of this speaker
  std::string satellite_of;  // a surround or sub of this speaker
  bool fixed = false;        // fixed line-out volume
  int boot_seq = 33;

  int volume = 20;
  bool mute = false;
  std::string coordinator;  // own uuid when not grouped

  // Playback, on the coordinator.
  std::string state = "STOPPED";
  std::string uri, meta, enqueued_uri, enqueued_meta;
  std::vector<Track> queue;
  size_t track = 0;
  std::string play_mode = "NORMAL";
  bool crossfade = false;
  bool alarm = false, snooze = false;
  std::string alarm_id, snooze_duration, sleep_timer;
  std::map<std::string, int> eq;

  // Faults.
  bool dead = false;  // no connection at all
  Fault fault = Fault::NONE;
  std::string fault_action;  // only this action; empty: every action
  bool refuse_subscribe = false, refuse_renew = false, mute_events = false;

  std::vector<std::string> calls;  // actions, SUBSCRIBE (new ones only) and UNSUBSCRIBE, in order
  int count(const std::string &action) const;

  bool hidden() const { return !this->pair_of.empty() || !this->satellite_of.empty(); }
};

class Network {
 public:
  Network();
  ~Network();

  Speaker &add(const std::string &uuid, const std::string &ip, const std::string &name, const std::string &household);
  void start();

  // Reads or changes a speaker. No event goes out; send one with notify_*().
  void with(const std::string &uuid, const std::function<void(Speaker &)> &fn);
  Speaker get(const std::string &uuid);

  // The local port of a speaker's address, or 0 when it is dead or unknown.
  uint16_t port_of(const std::string &ip);
  // uuid and address of each speaker that is alive.
  std::vector<std::pair<std::string, std::string>> alive();

  void set_favorites(const std::string &household, std::vector<Favorite> favs);  // sends an event
  // Changes the favorites between the first and the second page of a read.
  void change_favorites_in_read(const std::string &household, std::vector<Favorite> favs);
  void set_alarms(const std::string &household, std::vector<Alarm> alarms);  // sends an event
  void start_alarm(const std::string &coordinator, const std::string &id);
  void end_alarm(const std::string &coordinator);
  void play_track(const std::string &coordinator, size_t index);  // as if the song changed
  void set_volume(const std::string &uuid, int volume);  // as the buttons on the speaker
  void rename(const std::string &uuid, const std::string &name);
  // It forgets its subscriptions and counts up BootSeq. No event goes out;
  // send_topology() tells the others.
  void reboot(const std::string &uuid);
  void send_topology(const std::string &household);
  void leave(const std::string &uuid);  // from another app; a coordinator hands its group on

  size_t subscriptions();
  bool idle();  // no event waits to go out

 private:
  struct Sub {
    std::string sid, uuid, service, host, path;
    uint16_t port;
    uint32_t seq;
  };
  struct Notify {
    std::string sid, body;
  };
  struct House {
    std::vector<Favorite> favorites, next_favorites;
    bool change_in_read = false;
    int favorites_version = 1;
    std::vector<Alarm> alarms;
    int alarms_version = 1;
  };
  struct Request {
    std::string method, path, body;
    std::map<std::string, std::string> headers;
  };
  struct Reply {
    int status = 200;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    Fault fault = Fault::NONE;
  };
  using Vars = std::vector<std::pair<std::string, std::string>>;
  struct Server {
    int fd = -1;
    uint16_t port = 0;
    std::thread thread;
  };

  void serve_(const std::string &uuid, int listen_fd);
  void handle_client_(const std::string &uuid, int fd);
  Reply handle_(Speaker &s, const Request &rq);
  Reply soap_(Speaker &s, const std::string &service, const std::string &action, const std::string &body);
  Reply subscribe_(Speaker &s, const std::string &service, const Request &rq);
  void send_loop_();

  Speaker &coord_(Speaker &s) { return this->speakers_.at(s.coordinator); }
  std::vector<Speaker *> members_(const std::string &coordinator);
  int group_volume_(const std::string &coordinator);
  void leave_(Speaker &s);
  std::string topology_(const std::string &household);
  std::string track_meta_(const Speaker &s);
  std::string actions_(const Speaker &s);
  void notify_(const Speaker &s, const std::string &service, const Vars &vars);
  void notify_change_(const Speaker &s, const std::string &service, const std::string &values);
  void notify_transport_(const Speaker &s);
  void notify_volume_(const Speaker &s);
  void notify_group_volume_(const std::string &coordinator);
  void notify_topology_(const std::string &household);
  void notify_house_(const std::string &household, const std::string &service);
  void initial_event_(Speaker &s, const std::string &service, const std::string &sid);
  Vars house_vars_(const Speaker &s, const std::string &service);
  std::string transport_values_(const Speaker &s);
  std::string volume_values_(const Speaker &s);

  std::mutex lock_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::map<std::string, Speaker> speakers_;
  std::map<std::string, Server> servers_;
  std::map<std::string, House> houses_;
  std::map<std::string, int> volume_snapshot_;  // speaker -> volume
  std::vector<Sub> subs_;
  std::deque<Notify> out_;
  std::string only_sid_;  // notify_() for one new subscriber
  bool sending_ = false;
  uint32_t next_sid_ = 1;
  std::thread sender_;
};

// Raw sockets, also for the HTTP tests.
int listen_local(uint16_t &port);  // on 127.0.0.1, a free port; -1 on failure
int connect_local(uint16_t port);
bool send_text(int fd, const std::string &data);
std::string read_all(int fd, int timeout_ms = 3000);  // to close or timeout

}  // namespace fake
