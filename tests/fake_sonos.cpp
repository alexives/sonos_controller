#include "fake_sonos.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <utility>

// The tests of the core have it. A program with no core, and the UI tests, do not.
#if __has_include("http.h")
#include "http.h"
#endif

namespace fake {

namespace {

// The network that started last.
std::atomic<Network *> g_network{nullptr};
// A test connected, and the system can need a moment to hand that over: how many
// times event_can_come() still says yes, whatever the network does.
std::atomic<int> g_connecting{0};

const std::pair<const char *, const char *> EVENT_PATHS[] = {
    {"/MediaRenderer/AVTransport/Event", "AVTransport"},
    {"/MediaRenderer/RenderingControl/Event", "RenderingControl"},
    {"/MediaRenderer/GroupRenderingControl/Event", "GroupRenderingControl"},
    {"/MediaServer/ContentDirectory/Event", "ContentDirectory"},
    {"/AlarmClock/Event", "AlarmClock"},
    {"/DeviceProperties/Event", "DeviceProperties"},
    {"/ZoneGroupTopology/Event", "ZoneGroupTopology"},
    {"/AudioIn/Event", "AudioIn"},
};

std::string replace_all(std::string s, const std::string &from, const std::string &to) {
  for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size())
    s.replace(p, from.size(), to);
  return s;
}

std::string esc(std::string s) {
  s = replace_all(s, "&", "&amp;");
  s = replace_all(s, "<", "&lt;");
  s = replace_all(s, ">", "&gt;");
  return replace_all(s, "\"", "&quot;");
}

std::string unesc(std::string s) {
  s = replace_all(s, "&lt;", "<");
  s = replace_all(s, "&gt;", ">");
  s = replace_all(s, "&quot;", "\"");
  s = replace_all(s, "&apos;", "'");
  return replace_all(s, "&amp;", "&");
}

std::string arg(const std::string &body, const std::string &name) {
  size_t a = body.find("<" + name + ">");
  size_t b = body.find("</" + name + ">");
  if (a == std::string::npos || b == std::string::npos)
    return "";
  a += name.size() + 2;
  return unesc(body.substr(a, b - a));
}

std::string lower(std::string s) {
  for (auto &c : s)
    c = static_cast<char>(tolower(c));
  return s;
}

std::string didl(const std::string &inner) {
  return "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
         "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
         "xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" "
         "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">" +
         inner + "</DIDL-Lite>";
}

bool starts(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }

void set_timeout(int fd, int ms) {
  timeval tv{};
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// real time: the fake speakers send and try again in real time, as real ones
int64_t steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// ---- Sockets ----

int listen_on(const std::string &host, uint16_t &port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  const bool valid = inet_pton(AF_INET, host.c_str(), &a.sin_addr) == 1;  // else it would be every address
  socklen_t len = sizeof(a);
  int yes = 1;
  if (port != 0)
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (fd < 0 || !valid || ::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0 || ::listen(fd, 16) != 0 ||
      ::getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len) != 0)
    return -1;
  port = ntohs(a.sin_port);
  return fd;
}

int listen_local(uint16_t &port) {
  port = 0;
  return listen_on("127.0.0.1", port);
}

int connect_local(uint16_t port) {
  const int fd = connect_to("127.0.0.1", port);
  g_connecting = 200;  // asked once each millisecond: as long as one step of the controller waits
  return fd;
}

int connect_to(const std::string &host, uint16_t port, int timeout_ms) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  inet_pton(AF_INET, host.c_str(), &a.sin_addr);
  a.sin_port = htons(port);
  const int flags = fcntl(fd, F_GETFL, 0);
  if (timeout_ms > 0)
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  bool ok = ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0;
  if (!ok && timeout_ms > 0 && errno == EINPROGRESS) {
    pollfd p{fd, POLLOUT, 0};
    int err = 0;
    socklen_t len = sizeof(err);
    ok = ::poll(&p, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
  }
  if (!ok) {
    ::close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, flags);
  return fd;
}

bool send_text(int fd, const std::string &data) {
  for (size_t n = 0; n < data.size();) {
    ssize_t r = ::send(fd, data.data() + n, data.size() - n, 0);
    if (r <= 0)
      return false;
    n += static_cast<size_t>(r);
  }
  return true;
}

std::string read_all(int fd, int timeout_ms) {
  set_timeout(fd, timeout_ms);
  std::string out;
  char buf[2048];
  ssize_t n;
  while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0)
    out.append(buf, static_cast<size_t>(n));
  return out;
}

int Speaker::count(const std::string &action) const {
  return static_cast<int>(std::count(this->calls.begin(), this->calls.end(), action));
}

// ---- Setup ----

Network::Network() { signal(SIGPIPE, SIG_IGN); }

Network::~Network() {
  Network *self = this;
  g_network.compare_exchange_strong(self, nullptr);
  {
    std::lock_guard<std::mutex> g(this->lock_);
    this->stop_ = true;
  }
  this->wake_.notify_all();
  for (auto &s : this->servers_)
    if (s.second.thread.joinable())
      s.second.thread.join();
  for (auto &t : this->senders_)
    t.join();
  for (auto &s : this->servers_)
    ::close(s.second.fd);
}

Speaker &Network::add(const std::string &uuid, const std::string &ip, const std::string &name,
                      const std::string &household) {
  Speaker &s = this->speakers_[uuid];
  s.uuid = s.coordinator = uuid;
  s.ip = ip;
  s.name = name;
  s.household = household;
  const bool second = this->houses_.size() == 1;
  if (this->houses_.count(household) == 0)
    this->houses_[household].type = second ? 1 : 2;
  return s;
}

bool Network::event_can_come() {
  if (g_connecting > 0) {
    g_connecting--;
    return true;
  }
  Network *net = g_network;
  return net == nullptr || !net->idle();
}

void Network::set_type(const std::string &household, int type) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->houses_[household].type = type;
}

void Network::start() {
  g_network = this;
#if __has_include("http.h")
  sonos_core::event_can_come_for_test = event_can_come;
#endif
  for (auto &kv : this->speakers_) {
    Server &srv = this->servers_[kv.first];
    srv.port = kv.second.port;
    srv.fd = listen_on(this->options.listen_host, srv.port);
    if (srv.fd < 0)
      abort();
    srv.thread = std::thread([this, uuid = kv.first, fd = srv.fd] { this->serve_(uuid, fd); });
  }
  if (!this->options.parallel_events) {
    this->senders_.emplace_back([this] { this->send_loop_(""); });
    return;
  }
  for (auto &kv : this->speakers_)
    this->senders_.emplace_back([this, uuid = kv.first] { this->send_loop_(uuid); });
}

void Network::with(const std::string &uuid, const std::function<void(Speaker &)> &fn) {
  {
    std::lock_guard<std::mutex> g(this->lock_);
    fn(this->speakers_.at(uuid));
    this->houses_[this->speakers_.at(uuid).household];  // it can be in a new one, and still gets requests
  }
  this->wake_.notify_all();
}

Speaker Network::get(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->speakers_.at(uuid);
}

uint16_t Network::port_of(const std::string &ip) {
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &s : this->speakers_)
    if (s.second.ip == ip)
      return s.second.dead ? 0 : this->servers_.at(s.first).port;
  return 0;
}

std::vector<std::pair<std::string, std::string>> Network::alive() {
  std::lock_guard<std::mutex> g(this->lock_);
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto &s : this->speakers_)
    if (!s.second.dead)
      out.emplace_back(s.first, s.second.ip);
  return out;
}

size_t Network::subscriptions() {
  std::lock_guard<std::mutex> g(this->lock_);
  this->drop_ended_();
  return this->subs_.size();
}

std::vector<std::string> Network::take_calls() {
  std::lock_guard<std::mutex> g(this->lock_);
  return std::exchange(this->calls_, {});
}

std::string Network::sid_of(const std::string &uuid, const std::string &service) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->drop_ended_();
  for (const auto &s : this->subs_)
    if (s.uuid == uuid && (service.empty() || s.service == service))
      return s.sid;
  return "";
}

bool Network::idle() {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->out_.empty() && this->sending_ == 0;
}

Stats Network::take_stats() {
  std::lock_guard<std::mutex> g(this->lock_);
  return std::exchange(this->stats_, Stats{});
}

// ---- Changes that a person or another app makes ----

void Network::set_favorites(const std::string &household, std::vector<Favorite> favs) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->houses_[household].favorites = std::move(favs);
  this->houses_[household].favorites_version++;
  this->notify_house_(household, "ContentDirectory");
}

void Network::change_favorites_in_read(const std::string &household, std::vector<Favorite> favs) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->houses_[household].next_favorites = std::move(favs);
  this->houses_[household].change_in_read = true;
}

void Network::set_alarms(const std::string &household, std::vector<Alarm> alarms) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->houses_[household].alarms = std::move(alarms);
  this->houses_[household].alarms_version++;
  this->notify_house_(household, "AlarmClock");
}

void Network::start_alarm(const std::string &coordinator, const std::string &id) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(coordinator);
  s.alarm = true;
  s.alarm_id = id;
  s.state = "PLAYING";
  this->notify_change_(s, "AVTransport", "<r:AlarmRunning val=\"1\"/>");
  this->notify_transport_(s);
}

void Network::snooze(const std::string &coordinator) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(coordinator);
  if (!s.alarm)
    return;
  s.snooze = true;
  s.state = "STOPPED";
  this->notify_change_(s, "AVTransport", "<r:SnoozeRunning val=\"1\"/>");
  this->notify_transport_(s);
}

void Network::end_alarm(const std::string &coordinator) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(coordinator);
  s.alarm = s.snooze = false;
  s.state = "STOPPED";
  this->notify_change_(s, "AVTransport", "<r:AlarmRunning val=\"0\"/><r:SnoozeRunning val=\"0\"/>");
  this->notify_transport_(s);
}

void Network::play_track(const std::string &coordinator, size_t index) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(coordinator);
  s.track = index;
  s.state = "PLAYING";
  this->notify_transport_(s);
}

void Network::set_volume(const std::string &uuid, int volume) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(uuid);
  s.volume = volume;
  this->notify_volume_(s);
  this->notify_group_volume_(s.coordinator);
}

void Network::rename(const std::string &uuid, const std::string &name) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->speakers_.at(uuid).name = name;
  this->notify_topology_(this->speakers_.at(uuid).household);
}

void Network::name_input(const std::string &uuid, const std::string &name, const std::string &connected) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(uuid);
  s.input_name = name;
  s.line_in_connected = connected;
  this->notify_(s, "AudioIn", this->house_vars_(s, "AudioIn"));
}

void Network::leave(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->leave_(this->speakers_.at(uuid));
}

void Network::join(const std::string &uuid, const std::string &to) {
  std::lock_guard<std::mutex> g(this->lock_);
  const std::string coordinator = this->speakers_.at(to).coordinator;
  if (this->speakers_.at(uuid).coordinator != coordinator)
    this->join_(this->speakers_.at(uuid), coordinator);
}

void Network::set_mute(const std::string &uuid, bool mute) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(uuid);
  s.mute = mute;
  this->notify_volume_(s);
  this->notify_group_volume_(s.coordinator);
}

void Network::play_queue(const std::string &uuid, std::vector<Track> queue, size_t index) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->coord_(this->speakers_.at(uuid));
  s.uri = "x-rincon-queue:" + s.uuid + "#0";
  s.meta = s.enqueued_uri = s.enqueued_meta = "";
  s.queue = std::move(queue);
  s.track = index;
  s.state = "PLAYING";
  this->notify_transport_(s);
}

void Network::drop_ended_() {
  std::vector<Sub> ended;
  for (const auto &s : this->subs_)
    if (this->ended_(s))
      ended.push_back(s);
  auto goes = [&](const Sub &s) {
    return std::any_of(ended.begin(), ended.end(), [&](const Sub &e) {
      return e.sid == s.sid ||
             (this->options.end_takes_others && e.uuid == s.uuid && e.host == s.host && e.port == s.port);
    });
  };
  this->subs_.erase(std::remove_if(this->subs_.begin(), this->subs_.end(), goes), this->subs_.end());
}
void Network::forget_subscriptions_(const std::string &uuid) {
  this->subs_.erase(
      std::remove_if(this->subs_.begin(), this->subs_.end(), [&](const Sub &s) { return s.uuid == uuid; }),
      this->subs_.end());
}

void Network::reboot(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->forget_subscriptions_(uuid);
  this->speakers_.at(uuid).boot_seq++;
}

void Network::power_off(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->forget_subscriptions_(uuid);
  this->speakers_.at(uuid).dead = true;
}

void Network::power_on(const std::string &uuid) {
  std::lock_guard<std::mutex> g(this->lock_);
  Speaker &s = this->speakers_.at(uuid);
  s.dead = s.alarm = s.snooze = false;
  s.state = "STOPPED";
  s.boot_seq++;
  this->wake_.notify_all();  // a request that came before the power went ends now
}

void Network::set_ip(const std::string &uuid, const std::string &ip) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->speakers_.at(uuid).ip = ip;
}

void Network::swap_ips(const std::string &a, const std::string &b) {
  std::lock_guard<std::mutex> g(this->lock_);
  std::swap(this->speakers_.at(a).ip, this->speakers_.at(b).ip);
}

std::vector<Favorite> Network::favorites(const std::string &household) {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->houses_.at(household).favorites;
}

std::vector<Alarm> Network::alarms(const std::string &household) {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->houses_.at(household).alarms;
}

bool Network::event_address(std::string &host, uint16_t &port) {
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &s : this->subs_) {
    if (this->ended_(s))
      continue;
    host = s.host;
    port = s.port;
    return true;
  }
  return false;
}

void Network::send_topology(const std::string &household) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->notify_topology_(household);
}

std::vector<std::string> add_large(Network &net, int players, int households) {
  std::vector<std::string> uuids;
  for (int h = 1; h <= households; h++) {
    const std::string house = "Sonos_S" + std::to_string(h);
    for (int i = 1; i <= players; i++) {
      char uuid[32], name[32];
      snprintf(uuid, sizeof(uuid), "RINCON_5CAAFD%02X%04X01400", h, i);
      snprintf(name, sizeof(name), "S%d Living Room %02d", h, i);
      auto &s = net.add(uuid, "10.0." + std::to_string(h) + "." + std::to_string(i), name, house);
      s.uri = std::string("x-rincon-queue:") + uuid + "#0";
      s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}, {"Second", "Bob", "LP", "x-sonos-http:2"}};
      uuids.push_back(uuid);
    }
    std::vector<Favorite> favs;
    for (int f = 1; f <= 20; f++)
      favs.push_back({"FV:2/" + std::to_string(f), "Radio " + std::to_string(f), "x-sonosapi-stream:s" + std::to_string(f)});
    net.set_favorites(house, favs);
  }
  return uuids;
}

// ---- State ----

std::vector<Speaker *> Network::members_(const std::string &coordinator) {
  std::vector<Speaker *> out;
  for (auto &s : this->speakers_)
    if (!s.second.hidden() && s.second.coordinator == coordinator)
      out.push_back(&s.second);
  return out;
}

int Network::group_volume_(const std::string &coordinator) {
  int sum = 0, n = 0;
  for (const Speaker *m : this->members_(coordinator)) {
    sum += m->volume;
    n++;
  }
  return n ? sum / n : 0;
}

void Network::leave_(Speaker &s) {
  std::string rest = s.coordinator;  // the group that stays
  auto members = this->members_(s.coordinator);
  if (s.coordinator == s.uuid && members.size() > 1) {
    // The music stays with the others: one of them takes over.
    Speaker *heir = members[0] == &s ? members[1] : members[0];
    heir->state = s.state;
    heir->uri = replace_all(s.uri, s.uuid, heir->uuid);
    heir->meta = s.meta;
    heir->queue = s.queue;
    heir->track = s.track;
    heir->enqueued_uri = s.enqueued_uri;
    heir->enqueued_meta = s.enqueued_meta;
    for (Speaker *m : members)
      if (m != &s)
        m->coordinator = heir->uuid;
    this->notify_transport_(*heir);
    rest = heir->uuid;
  }
  s.coordinator = s.uuid;
  s.state = "STOPPED";
  s.uri = "x-rincon-queue:" + s.uuid + "#0";
  s.meta = s.enqueued_uri = s.enqueued_meta = "";
  s.queue.clear();
  this->notify_topology_(s.household);
  this->notify_transport_(s);
  this->notify_group_volume_(s.uuid);
  if (rest != s.uuid)
    this->notify_group_volume_(rest);
}

void Network::join_(Speaker &s, const std::string &coordinator) {
  std::string to = coordinator;
  if (this->members_(s.coordinator).size() > 1)
    this->leave_(s);
  s.coordinator = this->speakers_.at(to).coordinator;  // leave_() can give the group to another one
  s.uri.clear();
  s.meta = s.enqueued_uri = s.enqueued_meta = "";
  s.queue.clear();
  this->notify_topology_(s.household);
  this->notify_group_volume_(s.coordinator);
}

std::string Network::topology_(const std::string &household) {
  // The rest of what a player of today sends, with values of the usual length.
  const std::string rest =
      !this->options.full_topology
          ? ""
          : " MinCompatibleVersion=\"84.0-00000\" LegacyCompatibleVersion=\"58.0-00000\" TVConfigurationError=\"0\" "
            "HdmiCecAvailable=\"0\" ConnectionType=\"1\" ChannelFreq=\"5180\" BehindWifiExtender=\"0\" "
            "WifiEnabled=\"1\" EthLink=\"0\" Orientation=\"0\" RoomCalibrationState=\"4\" SecureRegState=\"3\" "
            "VoiceConfigState=\"0\" MicEnabled=\"0\" HeadphoneSwapActive=\"0\" AirPlayEnabled=\"1\" "
            "LineInActiveMask=\"0\" MoreInfo=\"\" SSLPort=\"1443\" HHSSLPort=\"1843\"";
  const int type = this->houses_.at(household).type;
  const std::string gen = type != 0 ? " SWGen=\"" + std::to_string(type) + "\"" : "";
  auto member = [&rest, &gen](const Speaker &s, const char *tag, const std::string &more, const std::string &inner) {
    return std::string("<") + tag + " UUID=\"" + s.uuid + "\" Location=\"http://" + s.ip +
           ":1400/xml/device_description.xml\" ZoneName=\"" + esc(s.name) +
           "\" Icon=\"\" Configuration=\"1\" SoftwareVersion=\"85.0-64200\"" + gen + more +
           " BootSeq=\"" + std::to_string(s.boot_seq) + "\" WirelessMode=\"1\" IdleState=\"1\"" + rest +
           (inner.empty() ? "/>" : ">" + inner + "</" + tag + ">");
  };
  // Hidden, and the list does not say which room it belongs to.
  std::string alone;
  for (const auto &o : this->speakers_)
    if (o.second.household == household && !o.second.pair_of.empty() && !this->speakers_.count(o.second.pair_of))
      alone += member(o.second, "ZoneGroupMember", " Invisible=\"1\"", "");
  std::string out = "<ZoneGroupState><ZoneGroups>";
  for (const auto &kv : this->speakers_) {
    const Speaker &c = kv.second;
    if (c.household != household || c.hidden() || c.coordinator != c.uuid)
      continue;
    out += "<ZoneGroup Coordinator=\"" + c.uuid + "\" ID=\"" + c.uuid + ":1\">";
    for (const Speaker *m : this->members_(c.uuid)) {
      std::string inner, more, pairs;
      for (const auto &o : this->speakers_) {
        if (o.second.satellite_of == m->uuid)
          inner += member(o.second, "Satellite", " Invisible=\"1\"", "");
        if (o.second.pair_of == m->uuid)
          pairs = m->uuid + ":LF,LF;" + o.first + ":RF,RF";
      }
      if (!pairs.empty())
        more = " ChannelMapSet=\"" + pairs + "\"";
      out += member(*m, "ZoneGroupMember", more, inner);
      for (const auto &o : this->speakers_)
        if (o.second.pair_of == m->uuid)
          out += member(o.second, "ZoneGroupMember", " Invisible=\"1\"" + more, "");
    }
    out += alone;
    alone.clear();
    out += "</ZoneGroup>";
  }
  return out + "</ZoneGroups><VanishedDevices></VanishedDevices></ZoneGroupState>";
}

std::string Network::track_meta_(const Speaker &s) {
  if (s.track < s.queue.size() && starts(s.uri, "x-rincon-queue:")) {
    const Track &t = s.queue[s.track];
    return didl("<item id=\"-1\" parentID=\"-1\" restricted=\"true\"><res protocolInfo=\"http:*:audio/mp4:*\">" +
                esc(t.uri) + "</res><r:streamContent></r:streamContent>" +
                (!t.art.empty()        ? "<upnp:albumArtURI>" + esc(t.art) + "</upnp:albumArtURI>"
                 : this->options.art ? "<upnp:albumArtURI>/getaa?s=1&amp;u=" + esc(t.uri) + "</upnp:albumArtURI>"
                                       : "") +
                "<dc:title>" + esc(t.title) +
                "</dc:title><upnp:class>object.item.audioItem.musicTrack</upnp:class><dc:creator>" + esc(t.artist) +
                "</dc:creator><upnp:album>" + esc(t.album) + "</upnp:album></item>");
  }
  if (!s.uri.empty() && !starts(s.uri, "x-rincon"))
    return didl("<item id=\"-1\" parentID=\"-1\" restricted=\"true\"><res protocolInfo=\"sonos.com-http:*:*:*\">" +
                esc(s.uri) + "</res><r:streamContent></r:streamContent><dc:title>stream.mp3</dc:title>"
                "<upnp:class>object.item</upnp:class></item>");
  return "";
}

std::string Network::actions_(const Speaker &s) {
  if (!starts(s.uri, "x-rincon-queue:"))
    return "Set, Stop, Play";
  std::string a = "Set, Stop, Pause, Play, X_DLNA_SeekTime";
  if (s.track + 1 < s.queue.size())
    a += ", Next";
  if (s.track > 0)
    a += ", Previous";
  return a + ", X_DLNA_SeekTrackNr";
}

// ---- Events ----

std::string Network::transport_values_(const Speaker &s) {
  auto v = [](const char *name, const std::string &val) {
    return std::string("<") + name + " val=\"" + esc(val) + "\"/>";
  };
  return v("TransportState", s.state) + v("CurrentPlayMode", s.play_mode) +
         v("CurrentCrossfadeMode", s.crossfade ? "1" : "0") + v("AVTransportURI", s.uri) +
         v("AVTransportURIMetaData", s.meta) + v("CurrentTrackMetaData", this->track_meta_(s)) +
         v("r:EnqueuedTransportURI", s.enqueued_uri) + v("r:EnqueuedTransportURIMetaData", s.enqueued_meta) +
         v("CurrentTransportActions", this->actions_(s)) +
         v("r:CurrentValidPlayModes",
           starts(s.uri, "x-rincon-queue:") ? "SHUFFLE,REPEAT,REPEATONE,CROSSFADE" : "");
}

std::string Network::volume_values_(const Speaker &s) {
  return "<Volume channel=\"Master\" val=\"" + std::to_string(s.volume) +
         "\"/><Volume channel=\"LF\" val=\"100\"/><Volume channel=\"RF\" val=\"100\"/><Mute channel=\"Master\" val=\"" +
         (s.mute ? "1" : "0") + "\"/><OutputFixed val=\"" + (s.fixed ? "1" : "0") + "\"/>";
}

Network::Vars Network::house_vars_(const Speaker &s, const std::string &service) {
  const House &h = this->houses_.at(s.household);
  if (service == "ZoneGroupTopology") {
    if (!this->options.full_topology)
      return {{"ZoneGroupState", this->topology_(s.household)}};
    // The other values have a fixed size (seen 2026-12-30, 11 players).
    return {{"ZoneGroupState", this->topology_(s.household)},
            {"ThirdPartyMediaServersX", "2:" + std::string(4184, 'x')},
            {"AvailableSoftwareUpdate", std::string(517, 'x')},
            {"AlarmRunSequence", s.uuid + ":1:0"},
            {"ZoneGroupName", s.name},
            {"ZoneGroupID", s.coordinator + ":1"},
            {"ZonePlayerUUIDsInGroup", s.uuid},
            {"MuseHouseholdId", s.household},
            {"AreasUpdateID", s.uuid + ",1"},
            {"SourceAreasUpdateID", ""},
            {"NetsettingsUpdateID", "1"}};
  }
  if (service == "AlarmClock")
    return {{"AlarmListVersion", s.household + ":" + std::to_string(h.alarms_version)}};
  if (service == "ContentDirectory")
    return {{"FavoritesUpdateID", s.uuid + "," + std::to_string(h.favorites_version)}};
  if (service == "AudioIn") {
    Vars out = {{"AudioInputName", s.input_name}, {"Icon", "AudioComponent"}, {"LeftLineInLevel", "1"}, {"RightLineInLevel", "1"}};
    if (!s.line_in_connected.empty())
      out.emplace_back("LineInConnected", s.line_in_connected);
    return out;
  }
  return {};
}

void Network::notify_(const Speaker &s, const std::string &service, const Vars &vars) {
  if (s.mute_events)
    return;
  this->drop_ended_();
  std::string body = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">";
  for (const auto &v : vars)
    body += "<e:property><" + v.first + ">" + esc(v.second) + "</" + v.first + "></e:property>";
  body += "</e:propertyset>";
  Speaker &from = this->speakers_.at(s.uuid);
  for (auto &sub : this->subs_) {
    if (sub.uuid != s.uuid || sub.service != service || this->ended_(sub) ||
         (!this->only_sid_.empty() && this->only_sid_ != sub.sid))
      continue;
    Notify n{sub.sid, body, sub.uuid, sub.seq++};  // a lost event has a number too
    const EventFault fault = from.faulty_events > 0 ? from.event_fault : EventFault::NONE;
    from.faulty_events -= from.faulty_events > 0;
    if (fault == EventFault::LOST)
      continue;
    if (fault == EventFault::LATE || fault == EventFault::OVERTAKEN)
      // real time: the fake speakers send and try again in real time, as real ones
      n.not_before = steady_ms() + this->options.event_late_ms;
    n.overtaken = fault == EventFault::OVERTAKEN;
    n.twice = fault == EventFault::TWICE;
    this->out_.push_back(std::move(n));
  }
  this->wake_.notify_all();
}

void Network::notify_change_(const Speaker &s, const std::string &service, const std::string &values) {
  const char *ns = service == "AVTransport" ? "AVT" : "RCS";
  this->notify_(s, service,
                {{"LastChange", std::string("<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/") + ns +
                                    "/\" xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\"><InstanceID "
                                    "val=\"0\">" + values + "</InstanceID></Event>"}});
}

void Network::notify_transport_(const Speaker &s) {
  this->notify_change_(s, "AVTransport", this->transport_values_(s));
}

void Network::notify_volume_(const Speaker &s) {
  this->notify_change_(s, "RenderingControl", this->volume_values_(s));
}

void Network::notify_group_volume_(const std::string &coordinator) {
  bool mute = true, fixed = true;
  for (const Speaker *m : this->members_(coordinator)) {
    mute &= m->mute;
    fixed &= m->fixed;
  }
  this->notify_(this->speakers_.at(coordinator), "GroupRenderingControl",
                {{"GroupVolume", std::to_string(this->group_volume_(coordinator))},
                 {"GroupMute", mute ? "1" : "0"},
                 {"GroupVolumeChangeable", fixed ? "0" : "1"}});
}

void Network::notify_house_(const std::string &household, const std::string &service) {
  for (const auto &s : this->speakers_)
    if (s.second.household == household)
      this->notify_(s.second, service, this->house_vars_(s.second, service));
}

void Network::notify_topology_(const std::string &household) { this->notify_house_(household, "ZoneGroupTopology"); }

void Network::initial_event_(Speaker &s, const std::string &service, const std::string &sid) {
  this->only_sid_ = sid;
  if (service == "AVTransport") {
    this->notify_change_(s, service, this->transport_values_(s) + "<r:AlarmRunning val=\"" + (s.alarm ? "1" : "0") +
                                         "\"/><r:SnoozeRunning val=\"" + (s.snooze ? "1" : "0") + "\"/>");
  } else if (service == "RenderingControl") {
    this->notify_volume_(s);
  } else if (service == "GroupRenderingControl") {
    this->notify_group_volume_(s.coordinator);
  } else {
    this->notify_(s, service, this->house_vars_(s, service));
  }
  this->only_sid_.clear();
}

std::deque<Network::Notify>::iterator Network::next_event_(const std::string &uuid, int64_t &due) {
  // real time: the fake speakers send and try again in real time, as real ones
  const int64_t now = steady_ms();
  std::vector<std::string> wait;  // subscriptions with a late event before this one
  for (auto it = this->out_.begin(); it != this->out_.end(); ++it) {
    if (!uuid.empty() && it->uuid != uuid)
      continue;
    if (it->not_before > now) {
      due = due == 0 ? it->not_before : std::min(due, it->not_before);
      if (!it->overtaken)
        wait.push_back(it->sid);
    } else if (std::find(wait.begin(), wait.end(), it->sid) == wait.end()) {
      return it;
    }
  }
  return this->out_.end();
}

// Threads of their own send the events, so that a speaker's own replies never
// wait for the controller to read an event.
// real time: the fake speakers send and try again in real time, as real ones
void Network::send_loop_(const std::string &uuid) {
  std::unique_lock<std::mutex> g(this->lock_);
  while (true) {
    int64_t due = 0;
    if (this->stop_)
      return;
    auto next = this->next_event_(uuid, due);
    if (next == this->out_.end()) {
      if (due == 0)
        this->wake_.wait(g);
      else
        this->wake_.wait_for(g, std::chrono::milliseconds(std::max<int64_t>(1, due - steady_ms())));
      continue;
    }
    Notify n = std::move(*next);
    this->out_.erase(next);
    auto sub = std::find_if(this->subs_.begin(), this->subs_.end(), [&](const Sub &s) { return s.sid == n.sid; });
    if (sub == this->subs_.end() || this->ended_(*sub))
      continue;
    this->sending_++;
    std::string msg = "NOTIFY " + sub->path + " HTTP/1.1\r\nHOST: " + sub->host + ":" + std::to_string(sub->port) +
                      "\r\nCONTENT-TYPE: text/xml\r\nNT: upnp:event\r\nNTS: upnp:propchange\r\nSID: " + sub->sid +
                      "\r\nSEQ: " + std::to_string(n.seq) + "\r\nCONTENT-LENGTH: " +
                      std::to_string(n.body.size()) + "\r\nConnection: close\r\n\r\n" + n.body;
    const uint16_t port = sub->port;
    const std::string host = sub->host;
    g.unlock();
    std::string reply;
    const int64_t t0 = steady_ms();
    size_t retried = 0, resent = 0;
    int64_t begin = t0;  // of this try
    for (int64_t wait = this->options.retry_ms;; wait *= 2, retried++) {
      const int64_t tried = steady_ms();
      int fd = connect_to(host, port, this->options.event_timeout_ms);
      if (fd >= 0) {
        set_timeout(fd, this->options.event_timeout_ms);
        if (send_text(fd, msg))
          reply = read_all(fd, this->options.event_timeout_ms);
        ::close(fd);
      }
      // Not by errno: a reset can also look like a failed connect or a close.
      const bool reset = reply.empty() && steady_ms() - tried < this->options.event_timeout_ms;
      auto pause = [&](int64_t ms) {  // false: the network stops
        g.lock();
        const bool stop = this->wake_.wait_for(g, std::chrono::milliseconds(ms), [this] { return this->stop_; });
        g.unlock();
        return !stop;
      };
      if (reset && this->options.retry_reset && steady_ms() - begin + wait <= this->options.event_timeout_ms) {
        if (!pause(wait))
          break;
        continue;
      }
      if (!reply.empty() || this->options.resend_after_ms == 0 || resent > 0)
        break;
      // It gives up when its time is over, not at the last reset.
      if (!pause(std::max<int64_t>(0, begin + this->options.event_timeout_ms - steady_ms()) +
                 this->options.resend_after_ms))
        break;
      resent++;
      begin = steady_ms();
      wait = this->options.retry_ms / 2;  // the loop doubles it
    }
    const int64_t took = steady_ms() - t0;
    g.lock();
    if (n.twice) {
      n.twice = false;
      n.not_before = 0;
      this->out_.push_front(n);
    }
    this->sending_--;
    this->stats_.events++;
    this->stats_.largest_event = std::max(this->stats_.largest_event, n.body.size());
    this->stats_.longest_event_ms = std::max(this->stats_.longest_event_ms, took);
    this->stats_.retried += retried - resent;
    this->stats_.resent += resent;
    // 412: a device that restarted does not know this subscription.
    this->stats_.lost += reply.find(" 200 ") == std::string::npos && reply.find(" 412 ") == std::string::npos;
    if (reply.find(" 412 ") != std::string::npos)
      this->subs_.erase(std::remove_if(this->subs_.begin(), this->subs_.end(),
                                       [&](const Sub &s) { return s.sid == n.sid; }),
                        this->subs_.end());
  }
}

// ---- Requests ----

void Network::serve_(const std::string &uuid, int listen_fd) {
  while (true) {
    {
      std::lock_guard<std::mutex> g(this->lock_);
      if (this->stop_)
        return;
    }
    fd_set r;
    FD_ZERO(&r);
    FD_SET(listen_fd, &r);
    timeval tv{};
    tv.tv_usec = 20000;
    if (select(listen_fd + 1, &r, nullptr, nullptr, &tv) <= 0)
      continue;
    int fd = ::accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
      continue;
    this->handle_client_(uuid, fd);
    ::close(fd);
  }
}

void Network::handle_client_(const std::string &uuid, int fd) {
  set_timeout(fd, 3000);
  std::string buf;
  char chunk[4096];
  size_t head = std::string::npos, want = 0;
  Request rq;
  while (true) {
    if (head == std::string::npos && (head = buf.find("\r\n\r\n")) != std::string::npos) {
      size_t eol = buf.find("\r\n");
      std::string first = buf.substr(0, eol);
      size_t a = first.find(' '), b = first.rfind(' ');
      rq.method = first.substr(0, a);
      rq.path = first.substr(a + 1, b - a - 1);
      for (size_t p = eol + 2; p < head;) {
        size_t e = buf.find("\r\n", p), c = buf.find(": ", p);
        rq.headers[lower(buf.substr(p, c - p))] = buf.substr(c + 2, e - c - 2);
        p = e + 2;
      }
      want = static_cast<size_t>(atoi(rq.headers["content-length"].c_str()));
    }
    if (head != std::string::npos && buf.size() >= head + 4 + want)
      break;
    ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
    if (n <= 0)
      return;
    buf.append(chunk, static_cast<size_t>(n));
  }
  rq.body = buf.substr(head + 4, want);
  if (this->options.reply_delay_ms > 0)
    // real time: a slow speaker, on purpose
    std::this_thread::sleep_for(std::chrono::milliseconds(this->options.reply_delay_ms));

  Reply rp;
  {
    std::unique_lock<std::mutex> g(this->lock_);
    Speaker &s = this->speakers_.at(uuid);
    if (s.dead) {  // a device in the real network connects anyway: no answer
      this->wake_.wait(g, [&] { return this->stop_ || !s.dead; });
      return;
    }
    rp = this->handle_(s, rq);
    this->stats_.requests++;
    this->stats_.largest_reply = std::max(this->stats_.largest_reply, rp.body.size());
    if (rp.fault == Fault::HANG) {
      auto over = [&] { return this->stop_ || s.fault != Fault::HANG; };
      if (this->options.hang_ms > 0)
        this->wake_.wait_for(g, std::chrono::milliseconds(this->options.hang_ms), over);
      else
        this->wake_.wait(g, over);
      return;
    }
  }
  std::string msg = "HTTP/1.1 " + std::to_string(rp.status) + (rp.status == 200 ? " OK" : " Error") +
                    "\r\nCONTENT-LENGTH: " + std::to_string(rp.body.size()) +
                    "\r\nCONTENT-TYPE: text/xml; charset=\"utf-8\"\r\nServer: Linux UPnP/1.0 Sonos/85.0-64200 "
                    "(ZPS14)\r\n";
  for (const auto &h : rp.headers)
    msg += h.first + ": " + h.second + "\r\n";
  msg += "Connection: close\r\n\r\n";
  msg += rp.fault == Fault::CUT ? rp.body.substr(0, rp.body.size() / 2) : rp.body;
  send_text(fd, msg);
}

Network::Reply Network::handle_(Speaker &s, const Request &rq) {
  Reply rp;
  if (rq.method == "GET") {
    if (rq.path == "/xml/device_description.xml") {
      this->called_(s, "description");
      if (s.fault == Fault::UPNP && s.fault_action == "description") {
        rp.status = 500;
        return rp;
      }
      const int type = this->houses_.at(s.household).type;
      auto service = [](const std::string &name) {
        return "<service><serviceType>urn:schemas-upnp-org:service:" + name + ":1</serviceType><controlURL>/" + name +
               "/Control</controlURL></service>";
      };
      const std::string gen = type != 0 ? "<swGen>" + std::to_string(type) + "</swGen>" : "";
      rp.body = "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device><modelNumber>S14"
                "</modelNumber><modelName>" + s.model + "</modelName><softwareVersion>85.0-64200</softwareVersion>" +
                gen + "<UDN>uuid:" + (s.described_as.empty() ? s.uuid : s.described_as) + "</UDN><displayVersion>27.5</displayVersion><roomName>" +
                esc(s.name) + "</roomName><serviceList>" + (s.line_in ? service("AudioIn") : "") +
                service("DeviceProperties") + (s.tv ? service("HTControl") : "") +
                "</serviceList><deviceList><device><friendlyName>Media Server</friendlyName><UDN>uuid:" + s.uuid +
                "_MS</UDN><roomName>Not this one</roomName><serviceList>" + service("ContentDirectory") +
                "</serviceList></device></deviceList></device></root>";
      if (s.fault_action == "description")
        rp.fault = s.fault;
    } else if (rq.path == "/xml/AVTransport1.xml") {
      rp.body = "<?xml version=\"1.0\"?><scpd><actionList><action><name>Play</name></action><action><name>Pause"
                "</name></action></actionList></scpd>";
    } else {
      rp.status = 404;
    }
    return rp;
  }
  if (rq.method == "SUBSCRIBE" || rq.method == "UNSUBSCRIBE") {
    for (const auto &p : EVENT_PATHS)
      if (rq.path == p.first && (p.second != std::string("AudioIn") || s.line_in))
        return this->subscribe_(s, p.second, rq);
    rp.status = 404;
    return rp;
  }
  // SOAPACTION: "urn:schemas-upnp-org:service:AVTransport:1#Play"
  auto h = rq.headers.find("soapaction");
  std::string sa = h == rq.headers.end() ? "" : h->second;
  size_t svc = sa.find(":service:"), hash = sa.find('#');
  if (rq.method != "POST" || svc == std::string::npos || hash == std::string::npos) {
    rp.status = 400;
    return rp;
  }
  std::string service = sa.substr(svc + 9, hash - svc - 11);
  std::string action = sa.substr(hash + 1, sa.size() - hash - 2);
  this->called_(s, action);
  bool faulty = s.fault != Fault::NONE && (s.fault_action.empty() || s.fault_action == action);
  if (faulty && s.fault == Fault::HANG) {
    rp.fault = Fault::HANG;
    return rp;
  }
  if (faulty && s.fault == Fault::UPNP) {
    rp.status = 501;
  } else {
    rp = this->soap_(s, service, action, rq.body);
    if (faulty)
      rp.fault = s.fault;
  }
  const std::string open = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                           "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>";
  if (rp.status == 200) {
    rp.body = open + "<u:" + action + "Response xmlns:u=\"urn:schemas-upnp-org:service:" + service + ":1\">" +
              rp.body + "</u:" + action + "Response></s:Body></s:Envelope>";
  } else {  // soap_() gives the UPnP error as the status
    rp.body = open + "<s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError "
              "xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>" + std::to_string(rp.status) +
              "</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
    rp.status = 500;
  }
  return rp;
}

void Network::called_(Speaker &s, const std::string &action) {
  s.calls.push_back(action);
  this->calls_.push_back(action);
}

Network::Reply Network::subscribe_(Speaker &s, const std::string &service, const Request &rq) {
  Reply rp;
  this->drop_ended_();  // they would stay in the list
  auto header = [&](const char *n) {
    auto it = rq.headers.find(n);
    return it == rq.headers.end() ? std::string() : it->second;
  };
  std::string sid = header("sid");
  auto sub = std::find_if(this->subs_.begin(), this->subs_.end(),
                          [&](const Sub &x) { return x.sid == sid && x.uuid == s.uuid; });
  if (rq.method == "UNSUBSCRIBE") {
    this->called_(s, "UNSUBSCRIBE");
    if (s.fault == Fault::HANG && s.fault_action == "UNSUBSCRIBE") {
      rp.fault = Fault::HANG;
      return rp;
    }
    if (sub == this->subs_.end())
      rp.status = 412;
    else
      this->subs_.erase(sub);
    return rp;
  }
  // "Second-1200"
  const std::string timeout = s.grant.empty() ? header("timeout") : s.grant;
  const size_t dash = timeout.find('-');
  const int64_t ends_ms = (this->options.clock ? this->options.clock() : 0) +
                          (dash == std::string::npos ? 1200 : atoi(timeout.c_str() + dash + 1)) * int64_t{1000};
  if (!sid.empty()) {
    this->called_(s, "RENEW");
    if (sub == this->subs_.end() || s.refuse_renew) {
      if (sub != this->subs_.end())
        this->subs_.erase(sub);
      rp.status = 412;
      return rp;
    }
    sub->ends_ms = ends_ms;
  } else {
    this->called_(s, "SUBSCRIBE");
    if (service == "AudioIn" && s.refuse_input_events) {
      s.input_events_refused++;
      rp.status = 503;
      return rp;
    }
    if (s.refuse_subscribe) {
      rp.status = 503;
      return rp;
    }
    // CALLBACK: <http://127.0.0.1:50000/notify/1>
    std::string cb = header("callback");
    size_t colon = cb.rfind(':'), slash = cb.find('/', 9);
    if (!starts(cb, "<http://") || header("nt") != "upnp:event" || slash == std::string::npos) {
      rp.status = 412;
      return rp;
    }
    sid = "uuid:" + s.uuid + "_sub" + std::to_string(this->next_sid_++);
    this->subs_.push_back({sid, s.uuid, service, cb.substr(8, colon - 8), cb.substr(slash, cb.size() - slash - 1),
                           static_cast<uint16_t>(atoi(cb.c_str() + colon + 1)), 0, ends_ms});
    // real time: the fake speakers send and try again in real time, as real ones
    this->stats_.last_subscribe_ms = steady_ms();
    if (this->stats_.first_subscribe_ms == 0)
      this->stats_.first_subscribe_ms = this->stats_.last_subscribe_ms;
    this->initial_event_(s, service, sid);
  }
  rp.headers = {{"SID", sid}, {"TIMEOUT", timeout}};
  return rp;
}

Network::Reply Network::soap_(Speaker &s, const std::string &service, const std::string &action,
                              const std::string &body) {
  Reply rp;
  auto a = [&](const char *name) { return arg(body, name); };
  auto ok = [&](const Vars &out) {
    for (const auto &v : out)
      rp.body += "<" + v.first + ">" + esc(v.second) + "</" + v.first + ">";
    return rp;
  };
  auto fault = [&](int code) {
    rp.status = code;
    return rp;
  };
  const House &house = this->houses_.at(s.household);
  const std::string call = service + "." + action;

  if (call == "DeviceProperties.GetHouseholdID")
    return ok({{"CurrentHouseholdID", s.household}});
  if (call == "ZoneGroupTopology.GetZoneGroupState")
    return ok({{"ZoneGroupState", this->topology_(s.household)}});

  if (call == "AudioIn.GetAudioInputAttributes" && s.line_in)
    return ok({{"CurrentName", s.input_name}, {"CurrentIcon", "AudioComponent"}});

  if (service == "RenderingControl") {
    if (action == "GetVolume")
      return ok({{"CurrentVolume", std::to_string(s.volume)}});
    if (action == "GetMute")
      return ok({{"CurrentMute", s.mute ? "1" : "0"}});
    if (action == "GetOutputFixed")
      return ok({{"CurrentFixed", s.fixed ? "1" : "0"}});
    if (action == "GetEQ")
      return ok({{"CurrentValue", std::to_string(s.eq[a("EQType")])}});
    if (action == "SetEQ") {
      s.eq[a("EQType")] = atoi(a("DesiredValue").c_str());
      return ok({});
    }
    if (action == "SetVolume" || action == "SetMute") {
      if (action == "SetVolume")
        s.volume = s.asked_volume = atoi(a("DesiredVolume").c_str());
      else
        s.mute = a("DesiredMute") == "1";
      this->notify_volume_(s);
      this->notify_group_volume_(s.coordinator);
      return ok({});
    }
  }

  if (service == "GroupRenderingControl") {
    if (s.coordinator != s.uuid)
      return fault(701);
    auto members = this->members_(s.uuid);
    if (action == "GetGroupVolume")
      return ok({{"CurrentVolume", std::to_string(this->group_volume_(s.uuid))}});
    if (action == "GetGroupMute") {
      bool all = true;
      for (const Speaker *m : members)
        all &= m->mute;
      return ok({{"CurrentMute", all ? "1" : "0"}});
    }
    if (action == "SnapshotGroupVolume") {
      for (const Speaker *m : members)
        this->volume_snapshot_[m->uuid] = m->volume;
      return ok({});
    }
    if (action == "SetGroupVolume" || action == "SetGroupMute") {
      int want = atoi(a("DesiredVolume").c_str()), sum = 0;
      if (action == "SetGroupVolume")
        s.asked_group_volume = want;
      for (Speaker *m : members) {
        if (!this->volume_snapshot_.count(m->uuid))
          this->volume_snapshot_[m->uuid] = m->volume;
        sum += this->volume_snapshot_[m->uuid];
      }
      for (Speaker *m : members) {
        if (action == "SetGroupMute")
          m->mute = a("DesiredMute") == "1";
        else
          m->volume = sum == 0 ? want
                               : std::min(100, this->volume_snapshot_[m->uuid] * want * static_cast<int>(members.size()) / sum);
        this->notify_volume_(*m);
      }
      this->notify_group_volume_(s.uuid);
      return ok({});
    }
  }

  if (call == "ContentDirectory.Browse") {
    House &h = this->houses_.at(s.household);
    size_t from = static_cast<size_t>(atoi(a("StartingIndex").c_str()));
    size_t n = static_cast<size_t>(atoi(a("RequestedCount").c_str())), returned = 0;
    if (a("ObjectID") != "FV:2")
      return fault(701);
    if (from > 0 && h.change_in_read) {
      h.change_in_read = false;
      h.favorites = h.next_favorites;
      h.favorites_version++;
    }
    std::string items;
    for (size_t i = from; i < h.favorites.size() && returned < n; i++, returned++) {
      const Favorite &f = h.favorites[i];
      items += "<item id=\"" + f.id + "\" parentID=\"FV:2\" restricted=\"false\"><dc:title>" + esc(f.title) +
               "</dc:title><upnp:class>object.itemobject.item.sonos-favorite</upnp:class><r:ordinal>" +
               std::to_string(i) + "</r:ordinal>" +
               (f.uri.empty() ? "" : "<res protocolInfo=\"sonos.com-http:*:*:*\">" + esc(f.uri) + "</res>") +
               (f.art.empty() || (!this->options.art && f.art[0] == '/') ? ""
                                                    : "<upnp:albumArtURI>" + esc(f.art) + "?f=" + f.id + "</upnp:albumArtURI>") +
               "<r:type>" + f.type +
               "</r:type><r:description>" + esc(f.description) + "</r:description><r:resMD>" + esc(f.res_md) +
               "</r:resMD></item>";
    }
    return ok({{"Result", didl(items)},
               {"NumberReturned", std::to_string(returned)},
               {"TotalMatches", std::to_string(h.favorites.size())},
               {"UpdateID", std::to_string(h.favorites_version)}});
  }

  if (call == "AlarmClock.ListAlarms") {
    std::string list = "<Alarms>";
    for (const auto &al : house.alarms)
      list += "<Alarm ID=\"" + al.id + "\" StartTime=\"" + al.start_time +
              "\" Duration=\"01:00:00\" Recurrence=\"DAILY\" Enabled=\"1\" RoomUUID=\"" + al.room_uuid +
              "\" ProgramURI=\"x-rincon-buzzer:0\" ProgramMetaData=\"\" PlayMode=\"SHUFFLE\" Volume=\"25\" "
              "IncludeLinkedZones=\"0\"/>";
    return ok({{"CurrentAlarmList", list + "</Alarms>"},
               {"CurrentAlarmListVersion", s.household + ":" + std::to_string(house.alarms_version)}});
  }
  if (call == "AlarmClock.UpdateAlarm") {
    House &h = this->houses_.at(s.household);
    for (auto &al : h.alarms) {
      if (al.id != a("ID"))
        continue;
      al.start_time = a("StartLocalTime");
      h.alarms_version++;
      this->notify_house_(s.household, "AlarmClock");
      return ok({});
    }
    return fault(801);
  }

  if (service != "AVTransport")
    return fault(401);

  if (action == "GetMediaInfo")
    return ok({{"NrTracks", std::to_string(s.queue.size())},
               {"CurrentURI", s.coordinator == s.uuid ? s.uri : "x-rincon:" + s.coordinator},
               {"CurrentURIMetaData", s.meta},
               {"PlayMedium", "NETWORK"}});
  if (action == "SetAVTransportURI") {
    std::string uri = a("CurrentURI");
    if (starts(uri, "x-rincon:")) {
      auto to = this->speakers_.find(uri.substr(9));
      if (to == this->speakers_.end() || to->second.household != s.household)
        return fault(402);
      this->join_(s, to->first);
      return ok({});
    }
    if (starts(uri, "x-rincon-stream:")) {
      auto from = this->speakers_.find(uri.substr(16));
      if (from == this->speakers_.end() || from->second.household != s.household || !from->second.line_in ||
          from->second.dead)
        return fault(714);
    }
    if (starts(uri, "x-sonos-htastream:") && (!s.tv || uri != "x-sonos-htastream:" + s.uuid + ":spdif"))
      return fault(714);
    s.uri = uri;
    s.meta = a("CurrentURIMetaData");
    if (!starts(uri, "x-rincon-queue:"))
      s.enqueued_uri = s.enqueued_meta = "";
    s.state = "STOPPED";
    this->notify_transport_(s);
    return ok({});
  }
  if (action == "BecomeCoordinatorOfStandaloneGroup") {
    this->leave_(s);
    return ok({});
  }
  if (action == "GetTransportInfo")
    return ok({{"CurrentTransportState", s.state}, {"CurrentTransportStatus", "OK"}, {"CurrentSpeed", "1"}});
  if (action == "GetPositionInfo") {
    std::string meta = this->track_meta_(s);
    return ok({{"Track", std::to_string(s.track + 1)},
               {"TrackDuration", "0:03:21"},
               {"TrackMetaData", meta.empty() ? "NOT_IMPLEMENTED" : meta},
               {"TrackURI", s.uri},
               {"RelTime", "0:00:05"}});
  }

  // Only a coordinator takes what follows.
  if (s.coordinator != s.uuid)
    return fault(701);
  const bool queue = starts(s.uri, "x-rincon-queue:");
  if (action == "GetTransportSettings")
    return ok({{"PlayMode", s.play_mode}, {"RecQualityMode", "NOT_IMPLEMENTED"}});
  if (action == "GetCrossfadeMode")
    return ok({{"CrossfadeMode", s.crossfade ? "1" : "0"}});
  if (action == "GetCurrentTransportActions")
    return ok({{"Actions", this->actions_(s)}});
  if (action == "GetRemainingSleepTimerDuration")
    return ok({{"RemainingSleepTimerDuration", s.sleep_timer}, {"CurrentSleepTimerGeneration", "1"}});
  if (action == "ConfigureSleepTimer") {
    s.sleep_timer = a("NewSleepTimerDuration");
    return ok({});
  }
  if (action == "GetRunningAlarmProperties") {
    if (!s.alarm)
      return fault(800);
    return ok({{"AlarmID", s.alarm_id}, {"GroupID", s.uuid + ":1"}, {"LoggedStartTime", "2026-12-20 07:00:00"}});
  }
  if (action == "Play") {
    if (s.uri.empty() || (queue && s.queue.empty()))
      return fault(701);
    s.state = "PLAYING";
  } else if (action == "Pause") {
    if (s.state != "PLAYING" || !queue)
      return fault(701);
    s.state = "PAUSED_PLAYBACK";
  } else if (action == "Stop") {
    s.state = "STOPPED";
    if (s.alarm) {
      s.alarm = s.snooze = false;
      this->notify_change_(s, "AVTransport", "<r:AlarmRunning val=\"0\"/><r:SnoozeRunning val=\"0\"/>");
    }
  } else if (action == "Next") {
    if (!queue || s.track + 1 >= s.queue.size())
      return fault(711);
    s.track++;
  } else if (action == "Previous") {
    if (!queue || s.track == 0)
      return fault(711);
    s.track--;
  } else if (action == "Seek") {
    if (a("Unit") == "TRACK_NR") {
      size_t t = static_cast<size_t>(atoi(a("Target").c_str()));
      if (t < 1 || t > s.queue.size())
        return fault(711);
      s.track = t - 1;
    }
  } else if (action == "RemoveAllTracksFromQueue") {
    s.queue.clear();
    s.track = 0;
  } else if (action == "AddURIToQueue") {
    s.enqueued_uri = a("EnqueuedURI");
    s.enqueued_meta = a("EnqueuedURIMetaData");
    for (const char *n : {"One", "Two", "Three"})
      s.queue.push_back({std::string("Song ") + n, "Band", "Album", std::string("x-sonos-http:song") + n});
    ok({{"FirstTrackNumberEnqueued", "1"}, {"NumTracksAdded", "3"}, {"NewQueueLength", "3"}});
  } else if (action == "SetPlayMode") {
    if (!queue)
      return fault(712);
    s.play_mode = a("NewPlayMode");
  } else if (action == "SetCrossfadeMode") {
    s.crossfade = a("CrossfadeMode") == "1";
  } else if (action == "SnoozeAlarm") {
    if (!s.alarm)
      return fault(701);
    // A snooze leaves AlarmRunning at 1 (seen 2026-12-20).
    s.snooze = true;
    s.snooze_duration = a("Duration");
    s.state = "STOPPED";
    this->notify_change_(s, "AVTransport", "<r:SnoozeRunning val=\"1\"/>");
    this->notify_transport_(s);
    return rp;
  } else {
    return fault(401);
  }
  this->notify_transport_(s);
  return rp;
}

}  // namespace fake
