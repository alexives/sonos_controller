#include "chaos.h"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

namespace chaos {

namespace {

// real time: the threads of this test act while the controller works
void pause_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::string join(const std::vector<std::string> &parts) {
  std::string out;
  for (const auto &p : parts)
    out += (out.empty() ? "" : ",") + p;
  return out;
}

// The events of a speaker that cannot reach the network.
void cut_off(fake::Speaker &s) {
  s.dead = true;
  s.event_fault = fake::EventFault::LOST;
  s.faulty_events = 1 << 30;
}

}  // namespace

Actions::Actions(fake::Network &net, std::vector<std::string> uuids, uint64_t seed)
    : net_(net), uuids_(std::move(uuids)), random_(seed) {
  std::set<std::string> households;
  for (const auto &u : this->uuids_)
    households.insert(net.get(u).household);
  this->households_.assign(households.begin(), households.end());
  for (const auto &h : this->households_)
    net.set_favorites(h, this->favorites_());
}

Actions::~Actions() {
  for (auto &t : this->messages_)
    t.join();
}

// The place in the list: names, addresses and coordinators change.
std::string Actions::name_(const std::string &uuid) const {
  const auto it = std::find(this->uuids_.begin(), this->uuids_.end(), uuid);
  return "#" + std::to_string(it - this->uuids_.begin() + 1);
}

std::string Actions::new_ip_(const std::string &uuid) {
  const auto house = std::find(this->households_.begin(), this->households_.end(), this->home_(uuid));
  this->count_++;
  return "10." + std::to_string(1 + this->count_ / 250) + "." + std::to_string(house - this->households_.begin() + 1) +
         "." + std::to_string(this->count_ % 250 + 1);
}

std::vector<fake::Favorite> Actions::favorites_() {
  std::vector<fake::Favorite> out;
  const size_t n = 2 + this->pick_(8);
  this->count_++;
  for (size_t i = 1; i <= n; i++) {
    const std::string id = std::to_string(i), title = "Radio " + id + " of list " + std::to_string(this->count_);
    fake::Favorite f{"FV:2/" + id, title, "x-sonosapi-stream:s" + id};
    if (i % 3 == 0)
      f.uri = "x-rincon-cpcontainer:album" + id;  // plays from the queue
    if (i % 5 == 0)
      f = {"FV:2/" + id, title, "", "shortcut"};  // no device shows it
    f.res_md = "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><item id=\"1\" parentID=\"0\"><dc:title>" +
               title + "</dc:title></item></DIDL-Lite>";
    out.push_back(f);
  }
  return out;
}

std::vector<fake::Alarm> Actions::alarms_(const std::string &household) {
  std::vector<fake::Alarm> out;
  std::vector<std::string> rooms;
  for (const auto &u : this->uuids_)
    if (this->home_(u) == household)
      rooms.push_back(u);
  const size_t n = this->pick_(4);
  for (size_t i = 1; i <= n; i++)
    out.push_back({std::to_string(i), "0" + std::to_string(this->pick_(10)) + ":15:00", rooms[this->pick_(rooms.size())]});
  return out;
}

std::vector<fake::Track> Actions::songs_() {
  std::vector<fake::Track> out;
  const std::string n = std::to_string(++this->count_);
  for (const char *part : {"a", "b", "c"})
    out.push_back({"Song " + n + part, "Band " + n, "Album " + n, "x-sonos-http:" + n + part});
  return out;
}

void Actions::power_off_(const std::string &uuid, bool byebye) {
  this->off_.insert(uuid);
  this->net_.power_off(uuid);
  if (byebye && this->ssdp)
    this->ssdp(uuid, this->net_.get(uuid).ip, false);
}

void Actions::power_on_(const std::string &uuid, bool alive) {
  this->off_.erase(uuid);
  this->net_.power_on(uuid);
  this->net_.send_topology(this->home_(uuid));
  if (alive && this->ssdp)
    this->ssdp(uuid, this->net_.get(uuid).ip, true);
}

void Actions::clear_(const std::string &uuid) {
  this->net_.with(uuid, [](fake::Speaker &s) {
    s.fault = fake::Fault::NONE;
    s.refuse_subscribe = s.refuse_renew = false;
    s.event_fault = fake::EventFault::NONE;
    s.faulty_events = 0;
  });
}

std::string Actions::next() {
  const size_t kind = this->pick_(100);
  if (kind < 40)
    return this->normal_();
  if (kind < 54)
    return this->speaker_fault_();
  if (kind < 64)
    return this->event_fault_();
  if (kind < 86)
    return this->person_();
  if (kind < 90)
    return this->address_();
  if (kind < 93)
    return this->bad_message_();
  // Mostly a few seconds. Sometimes to the next full read, or to the time
  // when the subscriptions are renewed.
  const size_t far = this->pick_(20);
  const int64_t seconds = far == 0 ? 1141 : far < 3 ? 301 : 1 + static_cast<int64_t>(this->pick_(30));
  if (this->skip_time)
    this->skip_time(seconds * 1000);
  return "time: " + std::to_string(seconds) + " s";
}

std::string Actions::normal_() {
  const std::string u = this->room_(), who = this->name_(u);
  switch (this->pick_(17)) {
    case 16:
      this->net_.snooze(this->net_.get(u).coordinator);
      return "snooze: group of " + who;
    case 0: {
      const std::string to = this->room_();
      if (this->home_(to) != this->home_(u))
        return "join: other household";
      this->net_.join(u, to);
      return "join: " + who + " to " + this->name_(to);
    }
    case 1:
    case 2:
      this->net_.leave(u);
      return "leave: " + who;
    case 3: {
      const std::string name = "Room " + std::to_string(++this->count_) + " & more";
      this->net_.rename(u, name);
      return "name: " + who + " is " + name;
    }
    case 4:
      this->net_.set_favorites(this->home_(u), this->favorites_());
      return "favorites: " + this->home_(u);
    case 5:
      this->net_.set_alarms(this->home_(u), this->alarms_(this->home_(u)));
      return "alarms: " + this->home_(u);
    case 6: {
      const std::string id = std::to_string(1 + this->pick_(4));
      const std::string c = this->net_.get(u).coordinator;
      this->net_.start_alarm(c, id);
      return "alarm " + id + " starts: group of " + who;
    }
    case 7:
      this->net_.end_alarm(this->net_.get(u).coordinator);
      return "alarm ends: group of " + who;
    case 8: {
      const bool mute = this->chance_(50);
      this->net_.set_mute(u, mute);
      return std::string(mute ? "mute: " : "not mute: ") + who;
    }
    case 9:
    case 10:
    case 11: {
      const int volume = static_cast<int>(this->pick_(101));
      this->net_.set_volume(u, volume);
      return "volume: " + who + " " + std::to_string(volume);
    }
    default: {
      const size_t index = this->pick_(3);
      auto songs = this->songs_();
      const std::string title = songs[index].title;
      this->net_.play_queue(u, std::move(songs), index);
      return "song: group of " + who + " " + title;
    }
  }
}

std::string Actions::speaker_fault_() {
  const std::string u = this->room_(), who = this->name_(u);
  const size_t what = this->pick_(14);
  const bool tell = this->chance_(50);
  if (what < 2) {
    this->power_off_(u, tell);
    return "power off: " + who + (tell ? " with byebye" : "");
  }
  if (what < 5) {
    if (this->off_.empty())
      return "power on: none is off";
    auto it = this->off_.begin();
    std::advance(it, static_cast<long>(this->pick_(this->off_.size())));
    const std::string on = *it;
    this->power_on_(on, tell);
    return "power on: " + this->name_(on) + (tell ? " with alive" : "");
  }
  if (what < 7) {
    this->net_.reboot(u);
    if (tell)
      this->net_.send_topology(this->home_(u));
    return "restart: " + who + (tell ? "" : ", nobody says so");
  }
  if (what < 11) {
    static const fake::Fault FAULTS[] = {fake::Fault::UPNP, fake::Fault::CUT, fake::Fault::HANG};
    static const char *const NAMES[] = {"UPnP errors", "half replies", "no replies"};
    static const char *const ONLY[] = {"", "", "GetVolume", "GetMediaInfo", "GetZoneGroupState", "Browse", "Pause", "Play",
                                       "GetRunningAlarmProperties"};
    const size_t f = this->pick_(3);
    const std::string only = ONLY[this->pick_(9)];
    this->net_.with(u, [&](fake::Speaker &s) {
      s.fault = FAULTS[f];
      s.fault_action = only;
    });
    return std::string(NAMES[f]) + ": " + who + " " + only;
  }
  if (what < 12) {
    this->net_.with(u, [&](fake::Speaker &s) { (tell ? s.refuse_subscribe : s.refuse_renew) = true; });
    return std::string(tell ? "refuses subscriptions: " : "refuses renewals: ") + who;
  }
  for (const auto &x : this->uuids_)
    if (!this->off_.count(x))
      this->clear_(x);
  return "no more faults";
}

std::string Actions::event_fault_() {
  static const fake::EventFault FAULTS[] = {fake::EventFault::LATE, fake::EventFault::OVERTAKEN,
                                            fake::EventFault::LOST, fake::EventFault::TWICE};
  static const char *const NAMES[] = {"late", "overtaken", "lost", "sent twice"};
  const std::string u = this->room_();
  const size_t f = this->pick_(4);
  const int n = 1 + static_cast<int>(this->pick_(4));
  this->net_.with(u, [&](fake::Speaker &s) {
    s.event_fault = FAULTS[f];
    s.faulty_events = n;
  });
  return "the next " + std::to_string(n) + " events of " + this->name_(u) + ": " + NAMES[f];
}

std::string Actions::person_() {
  static const std::pair<Command::Kind, const char *> KINDS[] = {
      {Command::PLAY, "play"},           {Command::PAUSE, "pause"},          {Command::PAUSE, "pause"},
      {Command::STOP, "stop"},           {Command::NEXT, "next"},            {Command::PREVIOUS, "previous"},
      {Command::GROUP_DRAG, "group drag"}, {Command::GROUP_DRAG, "group drag"}, {Command::ROOM_DRAG, "room drag"},
      {Command::ROOM_DRAG, "room drag"}, {Command::SHUFFLE, "shuffle"},      {Command::CROSSFADE, "crossfade"},
      {Command::FAVORITE, "favorite"},   {Command::FAVORITE, "favorite"},    {Command::JOIN, "join"},
      {Command::JOIN, "join"},           {Command::LEAVE, "leave"},          {Command::GROUP_ALL, "group all"},
      {Command::SNOOZE, "snooze"},       {Command::STOP_ALARM, "stop alarm"}};
  const auto &kind = KINDS[this->pick_(sizeof(KINDS) / sizeof(KINDS[0]))];
  Command c{kind.first, this->room_(), "", {}, this->chance_(50)};
  std::string text = std::string("person: ") + kind.second + " " + this->name_(c.room);
  if (c.kind == Command::JOIN) {
    c.other = this->room_();
    text += " to " + this->name_(c.other);
  } else if (c.kind == Command::FAVORITE) {
    c.other = "FV:2/" + std::to_string(1 + this->pick_(6));
    text += " " + c.other;
  } else if (c.kind == Command::GROUP_DRAG || c.kind == Command::ROOM_DRAG) {
    const size_t n = 1 + this->pick_(8);
    for (size_t i = 0; i < n; i++)
      c.volumes.push_back(static_cast<int>(this->pick_(101)));
    text += " to " + std::to_string(c.volumes.back()) + " in " + std::to_string(n);
  }
  if (this->command)
    this->command(c);
  return text;
}

std::string Actions::address_() {
  const std::string a = this->room_(), b = this->room_();
  const bool swap = this->chance_(50), restart = this->chance_(50), tell = this->chance_(70);
  const std::string ip = this->new_ip_(a);
  if (!this->addresses)
    return "address: not here";
  std::string text;
  if (swap && a != b) {
    this->net_.swap_ips(a, b);
    this->moved.insert(b);
    text = "address: " + this->name_(a) + " and " + this->name_(b) + " swap";
  } else {
    this->net_.set_ip(a, ip);
    text = "address: " + this->name_(a) + " has " + ip;
  }
  this->moved.insert(a);
  if (restart) {
    this->net_.reboot(a);
    text += ", " + this->name_(a) + " restarts";
  }
  if (tell) {
    this->net_.send_topology(this->home_(a));
    if (this->home_(b) != this->home_(a))
      this->net_.send_topology(this->home_(b));
  }
  return text + (tell ? "" : ", nobody says so");
}

std::string Actions::bad_message_() {
  static const char *const NAMES[] = {"slow", "cut off", "too large", "too large in pieces", "no HTTP", "wrong method",
                                      "endless header"};
  const size_t kind = this->pick_(sizeof(NAMES) / sizeof(NAMES[0]));
  const std::string text = std::string("bad message to the event port: ") + NAMES[kind];
  std::string host;
  uint16_t port = 0;
  if (!this->net_.event_address(host, port))
    return text + " (no port known)";
  this->messages_.emplace_back([kind, host, port, slow = this->slow_ms] {
    const std::string head = "NOTIFY /notify/1 HTTP/1.1\r\nSID: uuid:nobody\r\n", body(3000, 'x');
    const int fd = fake::connect_to(host, port, 1000);
    if (fd < 0)
      return;
    switch (kind) {
      case 0:
        fake::send_text(fd, head + "Content-Length: 10\r\n\r\n");
        for (int i = 0; i < 10; i++) {
          // real time: the threads of this test act while the controller works
          pause_ms(slow / 10);
          if (!fake::send_text(fd, "x"))
            break;
        }
        break;
      case 1:
        fake::send_text(fd, head + "Content-Length: 5000\r\n\r\n" + body);
        break;
      case 2:
        fake::send_text(fd, head + "Content-Length: 999999999\r\n\r\n" + body);
        break;
      case 3:
        fake::send_text(fd, head + "Transfer-Encoding: chunked\r\n\r\nFFFFFFF0\r\n" + body);
        break;
      case 4:
        fake::send_text(fd, std::string("\0\r\n\r\n\xFF\xFE", 7));
        break;
      case 5:
        fake::send_text(fd, "DELETE /notify/1 HTTP/1.1\r\n\r\n");
        break;
      default:
        fake::send_text(fd, head + "X: ");
        for (int i = 0; i < 20 && fake::send_text(fd, body); i++) {
        }
    }
    ::close(fd);
  });
  return text;
}

std::string Actions::calm() {
  for (auto &t : this->messages_)
    t.join();
  this->messages_.clear();
  const std::string stays = !this->off_.empty() && this->chance_(50) ? *this->off_.begin() : "";
  for (const auto &u : this->uuids_)
    this->clear_(u);
  const std::set<std::string> off = this->off_;
  for (const auto &u : off)
    if (u != stays)
      this->power_on_(u, false);
  return stays.empty() ? "the faults stop" : "the faults stop, " + this->name_(stays) + " stays off";
}

void Actions::touch() {
  for (const auto &u : this->uuids_) {
    if (this->off_.count(u))
      continue;
    const fake::Speaker s = this->net_.get(u);
    const std::string alarm = std::to_string(1 + this->pick_(4));
    const bool rings = this->chance_(50), snoozed = this->chance_(50);
    auto songs = this->songs_();  // also when it is not used: the numbers of the next names must not differ
    this->net_.set_volume(u, (s.volume + 7) % 101);
    this->net_.set_mute(u, !s.mute);
    if (s.coordinator != u)
      continue;
    if (s.alarm)
      this->net_.end_alarm(u);
    if (rings)
      this->net_.start_alarm(u, alarm);
    if (snoozed)
      this->net_.snooze(u);
    this->net_.play_queue(u, std::move(songs), 1);
  }
  for (const auto &h : this->households_) {
    this->net_.set_favorites(h, this->favorites_());
    this->net_.set_alarms(h, this->alarms_(h));
    for (const auto &u : this->uuids_)
      if (this->home_(u) == h) {
        this->net_.rename(u, "Room " + std::to_string(++this->count_));
        break;
      }
  }
}

void Actions::move() {
  for (const auto &u : this->uuids_) {
    const std::string ip = this->new_ip_(u);
    if (this->addresses && this->chance_(50) && !this->off_.count(u))
      this->net_.set_ip(u, ip);
  }
  for (const auto &h : this->households_)
    this->net_.send_topology(h);
}

void Actions::power_cut() {
  for (const auto &u : this->uuids_)
    this->power_off_(u, false);
}

void Actions::power_returns() {
  const std::set<std::string> off = this->off_;
  for (const auto &u : off)
    this->power_on_(u, this->chance_(50));
}

void Actions::router_off() {
  for (const auto &u : this->uuids_)
    this->net_.with(u, cut_off);
}

void Actions::router_returns() {
  for (const auto &u : this->uuids_) {
    if (this->addresses && this->chance_(40)) {
      this->net_.set_ip(u, this->new_ip_(u));
      this->moved.insert(u);
    }
    this->clear_(u);
    this->net_.with(u, [](fake::Speaker &s) { s.dead = false; });
  }
  for (const auto &h : this->households_)
    this->net_.send_topology(h);
}

// ---- The comparison ----

Lines truth(fake::Network &net, const std::vector<std::string> &uuids) {
  Lines out;
  std::map<std::string, fake::Speaker> all;
  std::map<std::string, std::vector<std::string>> members;  // by coordinator
  std::set<std::string> households;
  for (const auto &u : uuids) {
    all[u] = net.get(u);
    members[all[u].coordinator].push_back(u);
    households.insert(all[u].household);
  }
  std::vector<std::string> rooms, groups;
  for (const auto &kv : all) {
    const fake::Speaker &s = kv.second;
    const std::string id = kv.first + " ";
    rooms.push_back(kv.first);
    out[id + "name"] = s.name;
    out[id + "address"] = s.ip;
    out[id + "household"] = s.household;
    out[id + "coordinator"] = s.coordinator;
    out[id + "online"] = s.dead ? "0" : "1";
    if (!s.dead) {
      out[id + "volume"] = std::to_string(s.volume);
      out[id + "mute"] = s.mute ? "1" : "0";
    }
  }
  for (auto &kv : members) {
    const fake::Speaker &c = all.at(kv.first);
    const std::string id = kv.first + " group ";
    groups.push_back(kv.first);
    std::sort(kv.second.begin(), kv.second.end());
    out[id + "members"] = join(kv.second);
    if (c.dead)
      continue;
    int sum = 0;
    bool mute = true;
    for (const auto &m : kv.second) {
      sum += all.at(m).volume;
      mute &= all.at(m).mute;
    }
    out[id + "volume"] = std::to_string(sum / static_cast<int>(kv.second.size()));
    out[id + "mute"] = mute ? "1" : "0";
    out[id + "state"] = c.state;
    const bool queue = c.uri.rfind("x-rincon-queue:", 0) == 0;
    const bool song = queue && c.track < c.queue.size();
    std::string station;
    const size_t a = c.meta.find("<dc:title>"), b = c.meta.find("</dc:title>");
    if (a != std::string::npos && b != std::string::npos)
      station = c.meta.substr(a + 10, b - a - 10);
    out[id + "title"] = song ? c.queue[c.track].title : queue ? "" : station;
    out[id + "artist"] = song ? c.queue[c.track].artist : "";
    out[id + "album"] = song ? c.queue[c.track].album : "";
    out[id + "shuffle"] = c.play_mode;
    out[id + "crossfade"] = c.crossfade ? "1" : "0";
    out[id + "alarm"] = c.alarm ? c.alarm_id : "";
    out[id + "snooze"] = c.alarm && c.snooze ? "1" : "0";
  }
  out["all rooms"] = join(rooms);
  out["all groups"] = join(groups);
  for (const auto &h : households) {
    std::vector<std::string> favorites, alarms;
    for (const auto &f : net.favorites(h))
      if (f.type == "instantPlay")
        favorites.push_back(f.id + "=" + f.title);
    for (const auto &a : net.alarms(h))
      alarms.push_back(a.id + "=" + a.start_time + "@" + a.room_uuid);
    out[h + " favorites"] = join(favorites);
    out[h + " alarms"] = join(alarms);
  }
  return out;
}

std::vector<std::string> differences(const Lines &want, const Lines &have) {
  std::vector<std::string> out;
  for (const auto &kv : want) {
    auto it = have.find(kv.first);
    if (it == have.end())
      out.push_back(kv.first + ": is \"" + kv.second + "\", not shown");
    else if (it->second != kv.second)
      out.push_back(kv.first + ": is \"" + kv.second + "\", shown \"" + it->second + "\"");
  }
  return out;
}

std::string count_kinds(const std::vector<std::string> &differences) {
  std::map<std::string, int> kinds;
  for (const auto &d : differences) {
    const size_t a = d.find(' ');
    kinds[d.substr(a + 1, d.find(':') - a - 1)]++;
  }
  std::string out;
  for (const auto &k : kinds)
    out += (out.empty() ? "" : ", ") + k.first + " " + std::to_string(k.second);
  return out;
}

}  // namespace chaos
