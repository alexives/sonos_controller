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
  std::string art = "";  // the full address of its picture; empty: see Options::art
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

// What happens to an event on its way. A real speaker waits 15 s for a reply,
// then sends the event again (tools/event_wait.py), so TWICE is what a lost
// reply does.
enum class EventFault {
  NONE,
  LATE,       // Options::event_late_ms later, and the ones after it wait for it
  OVERTAKEN,  // the same, but the ones after it do not wait: an old event after a new one
  LOST,
  TWICE,      // the same event again, with the same number
};

struct Speaker {
  // Set before start().
  std::string uuid, ip, name, household;
  std::string pair_of;       // the hidden right half of this speaker
  std::string satellite_of;  // a surround or sub of this speaker
  bool fixed = false;        // fixed line-out volume
  // Inputs. As seen on real speakers on 2026-12-31: a Move has the service for
  // a line-in too, and nothing says that a cable is in it.
  bool line_in = false, tv = false;
  std::string input_name = "Audio Component";
  std::string line_in_connected;  // sent in events, if not empty; no real speaker is known to do it
  std::string model = "Sonos Beam";
  bool refuse_input_events = false;
  int input_events_refused = 0;
  std::string described_as;  // another uuid in its description
  int boot_seq = 33;

  int volume = 20;
  bool mute = false;
  std::string coordinator;  // own uuid when not grouped
  uint16_t port = 0;        // set before start(); 0: a free one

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
  std::string grant;  // the TIMEOUT it answers; empty: the one that was asked for
  EventFault event_fault = EventFault::NONE;
  int faulty_events = 0;  // so many events from now on have event_fault

  std::vector<std::string> calls;  // actions, SUBSCRIBE (new ones only), RENEW and UNSUBSCRIBE, in order
  int asked_volume = -1, asked_group_volume = -1;  // the last values that SetVolume and SetGroupVolume gave
  int count(const std::string &action) const;

  bool hidden() const { return !this->pair_of.empty() || !this->satellite_of.empty(); }
};

// How the network behaves. Set before start().
struct Options {
  // A room list with every attribute, and an event with every other value: as
  // large as the ones of a real speaker.
  bool full_topology = false;
  // Each speaker sends its own events, one after the other, at the same time
  // as the other speakers. False: one speaker at a time, for every speaker.
  bool parallel_events = false;
  int event_timeout_ms = 2000;  // for the connection, and again for the reply; then the event is lost
  // A Mac resets a connection when too many wait to be accepted. The chip
  // (lwIP) ignores it, and the speaker's system tries again after 1, 2, 4 s.
  // True: a reset connection is tried again at those times.
  bool retry_reset = false;
  int retry_ms = 1000;  // the first of those times
  // A real speaker sends an event again 4 s after it gave up (seen
  // 2026-12-30; not known: how often, and if later events wait for it. Here:
  // once, and they wait). 0: no second try.
  int resend_after_ms = 0;
  int event_late_ms = 100;      // EventFault::LATE and OVERTAKEN
  int hang_ms = 0;              // Fault::HANG closes the connection after this time; 0: when the fault goes away
  int reply_delay_ms = 0;       // before each reply
  bool art = true;              // songs and favorites have a picture (which no fake speaker serves)
                                // false: only favorites with a full address have one
  std::string listen_host = "127.0.0.1";  // where the speakers listen
  // Milliseconds. With it, a subscription ends when its time is over and
  // nobody renewed it. Without it, it never ends.
  std::function<int64_t()> clock;
  // When a subscription ends because its time is over, the speaker also drops
  // the others that send to the same address and port: a device that started
  // again loses its new ones together with the old ones. Seen on real speakers
  // on 2026-12-31; the cause is not proved.
  bool end_takes_others = false;
};

struct Stats {
  size_t requests = 0;
  size_t events = 0, lost = 0;       // sent, and those of them with no reply
  size_t retried = 0;                // connections tried again (retry_reset)
  size_t resent = 0;                 // events sent a second time (resend_after_ms)
  size_t largest_event = 0;          // body, bytes
  size_t largest_reply = 0;          // body, bytes
  int64_t longest_event_ms = 0;      // from the connection to the reply
  int64_t first_subscribe_ms = 0, last_subscribe_ms = 0;  // steady clock; new ones only
};

class Network {
 public:
  Network();
  ~Network();

  Options options;

  // The first household is S2, the second S1, and each other one S2.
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
  void set_type(const std::string &household, int type);  // 1 or 2: S1 or S2; 0: its speakers do not say it
  void set_alarms(const std::string &household, std::vector<Alarm> alarms);  // sends an event
  void start_alarm(const std::string &coordinator, const std::string &id);
  void end_alarm(const std::string &coordinator);
  void snooze(const std::string &coordinator);  // as the button on the speaker; only while an alarm runs
  void play_track(const std::string &coordinator, size_t index);  // as if the song changed
  void set_volume(const std::string &uuid, int volume);  // as the buttons on the speaker
  void rename(const std::string &uuid, const std::string &name);
  // As in the Sonos app; sends an event. `connected`: "", "0" or "1".
  void name_input(const std::string &uuid, const std::string &name, const std::string &connected = "");
  // It forgets its subscriptions and counts up BootSeq. No event goes out;
  // send_topology() tells the others.
  void reboot(const std::string &uuid);
  void send_topology(const std::string &household);
  void leave(const std::string &uuid);  // from another app; a coordinator hands its group on
  void join(const std::string &uuid, const std::string &to);  // the group of `to`, from another app
  void set_mute(const std::string &uuid, bool mute);
  // A new queue for the group of this speaker, which plays the song `index`.
  void play_queue(const std::string &uuid, std::vector<Track> queue, size_t index);
  // No answer and no event from now on. It forgets its subscriptions.
  void power_off(const std::string &uuid);
  // It starts again, stopped, and in the same group. No event goes out, as with reboot().
  void power_on(const std::string &uuid);
  // The addresses that a router gives. The speakers keep their subscriptions.
  // No event goes out; send_topology() tells the others.
  void set_ip(const std::string &uuid, const std::string &ip);
  void swap_ips(const std::string &a, const std::string &b);

  std::vector<Favorite> favorites(const std::string &household);
  std::vector<Alarm> alarms(const std::string &household);
  // Where the events go, from any subscription. False: there is none.
  bool event_address(std::string &host, uint16_t &port);

  size_t subscriptions();  // without the ones that ended
  // Of one subscription on it, for this service ("AVTransport"; empty: any). Empty: none.
  std::string sid_of(const std::string &uuid, const std::string &service = "");
  // `calls` of all speakers in one list, in order, since the last call.
  std::vector<std::string> take_calls();
  Stats take_stats();  // since the last call
  bool idle();  // no event waits to go out
  // False when the network that started last is idle: the event server of the
  // core then does not wait (sonos/http.h).
  static bool event_can_come();

 private:
  struct Sub {
    std::string sid, uuid, service, host, path;
    uint16_t port;
    uint32_t seq;
    int64_t ends_ms;  // on Options::clock
  };
  struct Notify {
    std::string sid, body, uuid;
    uint32_t seq;
    int64_t not_before = 0;  // steady clock
    bool overtaken = false;  // later events do not wait for it
    bool twice = false;
  };
  struct House {
    int type = 2;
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
  void send_loop_(const std::string &uuid);  // the events of this speaker; empty: of all
  // The next event that send_loop_() can send now, or the end of out_; `due`
  // is then the time of the first one that is late.
  std::deque<Notify>::iterator next_event_(const std::string &uuid, int64_t &due);

  void called_(Speaker &s, const std::string &action);
  bool ended_(const Sub &s) const { return this->options.clock && this->options.clock() >= s.ends_ms; }
  void drop_ended_();
  Speaker &coord_(Speaker &s) { return this->speakers_.at(s.coordinator); }
  std::vector<Speaker *> members_(const std::string &coordinator);
  int group_volume_(const std::string &coordinator);
  void leave_(Speaker &s);
  void join_(Speaker &s, const std::string &coordinator);
  void forget_subscriptions_(const std::string &uuid);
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
  std::vector<std::string> calls_;
  std::deque<Notify> out_;
  std::string only_sid_;  // notify_() for one new subscriber
  int sending_ = 0;
  Stats stats_;
  uint32_t next_sid_ = 1;
  std::vector<std::thread> senders_;
};

// Raw sockets, also for the HTTP tests.
int listen_on(const std::string &host, uint16_t &port);  // port 0: a free one; -1 on failure
int listen_local(uint16_t &port);                        // on 127.0.0.1, a free port
int connect_to(const std::string &host, uint16_t port, int timeout_ms = 0);  // 0: the limit of the system
int connect_local(uint16_t port);

// Households "Sonos_S1", "Sonos_S2" and so on, with `players` rooms each at
// 10.0.<household>.<player>, one song each and 20 favorites. Before start().
// Returns the uuids.
std::vector<std::string> add_large(Network &net, int players, int households = 2);
bool send_text(int fd, const std::string &data);
std::string read_all(int fd, int timeout_ms = 3000);  // to close or timeout

}  // namespace fake
