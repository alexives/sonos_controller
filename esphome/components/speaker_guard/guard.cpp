#include "guard.h"

#include <algorithm>
#include <map>

#include "esphome/components/sonos/http.h"
#include "esphome/components/sonos/services.h"
#include "esphome/components/sonos/soap.h"
#include "esphome/components/sonos/xml.h"

namespace sonos_core {

namespace {

enum class Kind : uint8_t {
  UNKNOWN,   // not in the table: refused for every speaker
  READ,      // changes nothing
  PLAYBACK,  // changes what the whole group plays
  QUEUE,     // the same, and changes the queue
  SOURCE,    // SetAVTransportURI: a join, or another source
  LEAVE,
  VOLUME,
  MUTE,
  NEVER,  // known, and refused for every speaker
};

struct Rule {
  Service service;
  const char *action;
  Kind kind;
};

const Rule RULES[] = {
    {Service::DEVICE_PROPERTIES, "GetHouseholdID", Kind::READ},
    {Service::ZONE_GROUP_TOPOLOGY, "GetZoneGroupState", Kind::READ},
    {Service::CONTENT_DIRECTORY, "Browse", Kind::READ},
    {Service::ALARM_CLOCK, "ListAlarms", Kind::READ},
    {Service::ALARM_CLOCK, "UpdateAlarm", Kind::NEVER},
    {Service::AV_TRANSPORT, "GetTransportInfo", Kind::READ},
    {Service::AV_TRANSPORT, "GetPositionInfo", Kind::READ},
    {Service::AV_TRANSPORT, "GetMediaInfo", Kind::READ},
    {Service::AV_TRANSPORT, "GetCurrentTransportActions", Kind::READ},
    {Service::AV_TRANSPORT, "GetCrossfadeMode", Kind::READ},
    {Service::AV_TRANSPORT, "GetTransportSettings", Kind::READ},
    {Service::AV_TRANSPORT, "GetRemainingSleepTimerDuration", Kind::READ},
    {Service::AV_TRANSPORT, "GetRunningAlarmProperties", Kind::READ},
    {Service::AV_TRANSPORT, "Play", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "Pause", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "Stop", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "Next", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "Previous", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "Seek", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "SetPlayMode", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "SetCrossfadeMode", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "SnoozeAlarm", Kind::PLAYBACK},
    {Service::AV_TRANSPORT, "RemoveAllTracksFromQueue", Kind::QUEUE},
    {Service::AV_TRANSPORT, "AddURIToQueue", Kind::QUEUE},
    {Service::AV_TRANSPORT, "SetAVTransportURI", Kind::SOURCE},
    {Service::AV_TRANSPORT, "BecomeCoordinatorOfStandaloneGroup", Kind::LEAVE},
    {Service::RENDERING_CONTROL, "GetVolume", Kind::READ},
    {Service::RENDERING_CONTROL, "GetMute", Kind::READ},
    {Service::RENDERING_CONTROL, "GetOutputFixed", Kind::READ},
    {Service::RENDERING_CONTROL, "GetEQ", Kind::READ},
    {Service::RENDERING_CONTROL, "SetVolume", Kind::VOLUME},
    {Service::RENDERING_CONTROL, "SetMute", Kind::MUTE},
    {Service::GROUP_RENDERING_CONTROL, "GetGroupVolume", Kind::READ},
    {Service::GROUP_RENDERING_CONTROL, "GetGroupMute", Kind::READ},
    {Service::GROUP_RENDERING_CONTROL, "SnapshotGroupVolume", Kind::NEVER},
    {Service::GROUP_RENDERING_CONTROL, "SetGroupVolume", Kind::NEVER},
    {Service::GROUP_RENDERING_CONTROL, "SetRelativeGroupVolume", Kind::NEVER},
    {Service::GROUP_RENDERING_CONTROL, "SetGroupMute", Kind::NEVER},
    {Service::AUDIO_IN, "GetAudioInputAttributes", Kind::READ},
    {Service::AUDIO_IN, "SetAudioInputAttributes", Kind::NEVER},
};

struct Call {
  std::string action;
  std::map<std::string, std::string> args;
  Kind kind = Kind::UNKNOWN;
};

// The action in the header and the one in the body must be the same, and each
// argument is there once: a speaker could read another one than this does.
bool parse_call(const std::string &path, const Headers &headers, const std::string &body, Call &out) {
  std::string header;
  int count = 0;
  for (const auto &h : headers) {
    if (h.first == "SOAPACTION") {
      header = h.second;
      count++;
    }
  }
  XmlElement el;
  if (count != 1 || !xml_first(body, "Body", el))
    return false;
  const auto calls = xml_children(el.inner);
  if (calls.size() != 1)
    return false;
  out.action = calls[0].name;
  for (const auto &a : xml_children(calls[0].inner))
    if (!out.args.emplace(a.name, a.text()).second)
      return false;
  for (const auto &r : RULES) {
    const ServiceInfo &s = service_info(r.service);
    if (path == s.control && out.action == r.action && header == std::string("\"") + s.type + "#" + r.action + "\"")
      out.kind = r.kind;
  }
  return true;
}

bool valid_uuid(const std::string &s) {
  static const std::string START = "RINCON_";
  return s.size() > START.size() && s.compare(0, START.size(), START) == 0 &&
         std::all_of(s.begin() + START.size(), s.end(),
                     [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'); });
}

std::vector<std::string> split(const std::string &s, char at) {
  std::vector<std::string> out;
  size_t from = 0;
  for (size_t end; (end = s.find(at, from)) != std::string::npos; from = end + 1)
    out.push_back(s.substr(from, end - from));
  out.push_back(s.substr(from));
  return out;
}

// Not inet_pton(): the one of the chip also takes "10.0.0", octal and hex
// parts, and any text after a space.
bool valid_ip(const std::string &s) {
  const auto parts = split(s, '.');
  return parts.size() == 4 && std::all_of(parts.begin(), parts.end(), [](const std::string &p) {
           return !p.empty() && p.size() <= 3 && (p.size() == 1 || p[0] != '0') &&
                  std::all_of(p.begin(), p.end(), [](char c) { return c >= '0' && c <= '9'; }) && std::stoi(p) <= 255;
         });
}

}  // namespace

SpeakerGuard::SpeakerGuard(const std::string &speakers, const std::string &keep_queue) {
  if (!this->parse_(speakers, keep_queue)) {
    this->speakers_.clear();
    this->keep_queue_.clear();
  }
}

bool SpeakerGuard::parse_(const std::string &speakers, const std::string &keep_queue) {
  if (speakers.empty()) {
    this->error_ = "the list of speakers is empty";
    return false;
  }
  for (const auto &entry : split(speakers, ',')) {
    const size_t at = entry.find('@');
    Listed l{entry.substr(0, at), at == std::string::npos ? "" : entry.substr(at + 1)};
    if (!valid_uuid(l.uuid) || !valid_ip(l.ip)) {
      this->error_ = "not <ID>@<address>: \"" + entry + "\"";
      return false;
    }
    for (const auto &other : this->speakers_) {
      if (other.uuid == l.uuid || other.ip == l.ip) {
        this->error_ = "twice in the list: \"" + entry + "\"";
        return false;
      }
    }
    this->speakers_.push_back(std::move(l));
  }
  if (keep_queue == "none")
    return true;
  for (const auto &uuid : split(keep_queue, ',')) {
    if (!this->listed_(uuid)) {
      this->error_ = "keep_queue must be \"none\" or IDs from the list of speakers: \"" + uuid + "\"";
      return false;
    }
    this->keep_queue_.insert(uuid);
  }
  return true;
}

bool SpeakerGuard::listed_(const std::string &uuid) const {
  return std::any_of(this->speakers_.begin(), this->speakers_.end(), [&](const Listed &l) { return l.uuid == uuid; });
}

bool SpeakerGuard::group_listed_(const Topology &t, const std::string &uuid) const {
  const Group *g = t.group_of(uuid);
  return g != nullptr &&
         std::all_of(g->members.begin(), g->members.end(), [this](const std::string &m) { return this->listed_(m); });
}

std::string SpeakerGuard::check(const std::string &host, uint16_t port, const std::string &method,
                                const std::string &path, const Headers &headers, const std::string &body) const {
  std::string why;
  if (method == "POST") {
    why = this->check_command_(host, port, path, headers, body);
  } else if (!(method == "GET" && path.compare(0, 5, "/xml/") == 0) && method != "SUBSCRIBE" &&
             method != "UNSUBSCRIBE") {
    why = method + " " + path + " is not known";
  }
  return why.empty() ? "" : "refused by the speaker guard: " + why;
}

std::string SpeakerGuard::check_command_(const std::string &host, uint16_t port, const std::string &path,
                                         const Headers &headers, const std::string &body) const {
  Call call;
  if (!parse_call(path, headers, body, call))
    return "not a clear command";
  if (call.kind == Kind::READ)
    return "";
  if (call.kind == Kind::UNKNOWN)
    return call.action + " is not known";
  if (call.kind == Kind::NEVER)
    return call.action + " is not permitted on any speaker";
  const auto speaker = std::find_if(this->speakers_.begin(), this->speakers_.end(),
                                    [&](const Listed &l) { return l.ip == host && port == 1400; });
  if (speaker == this->speakers_.end())
    return host + " is not on the list";
  const std::string &uuid = speaker->uuid;
  const bool keep_queue = this->keep_queue_.count(uuid) != 0;

  if (call.kind == Kind::VOLUME && call.args["DesiredVolume"] != "0" && call.args["DesiredVolume"] != "1")
    return "volume " + call.args["DesiredVolume"] + " is above 1";
  if (call.kind == Kind::MUTE && call.args["DesiredMute"] != "1")
    return "mute off is not permitted";
  if (call.kind == Kind::QUEUE && keep_queue)
    return "the queue of " + host + " must stay";
  static const std::string JOIN = "x-rincon:", LINE_IN = "x-rincon-stream:", TV = "x-sonos-htastream:";
  std::string join;  // the ID of the speaker whose group it joins
  if (call.kind == Kind::SOURCE) {
    const std::string &uri = call.args["CurrentURI"];
    // A speaker that joins a group loses its queue.
    if (keep_queue && uri != "x-rincon-queue:" + uuid + "#0")
      return "the queue and the source of " + host + " must stay";
    if (uri.compare(0, JOIN.size(), JOIN) == 0) {
      join = uri.substr(JOIN.size());
      if (!this->listed_(join))
        return "a join to " + join + ", which is not on the list";
    }
    if (uri.compare(0, LINE_IN.size(), LINE_IN) == 0 && !this->listed_(uri.substr(LINE_IN.size())))
      return "the line-in of " + uri.substr(LINE_IN.size()) + ", which is not on the list";
    if (uri.compare(0, TV.size(), TV) == 0 && uri != TV + uuid + ":spdif")
      return "a TV that is not the one of " + host;
  }

  Topology t;
  std::string error;
  if (!get_zone_group_state(host, t, &error))
    return "cannot check the speaker: " + error;
  const Room *room = t.room(uuid);
  if (room == nullptr || room->ip != host)
    return host + " is not the address of " + uuid + " now";
  if (!join.empty() && !this->group_listed_(t, join))
    return "a join to a group with a speaker that is not on the list";
  // A command to the group changes all of its rooms.
  bool whole_group = call.kind == Kind::PLAYBACK || call.kind == Kind::QUEUE || call.kind == Kind::SOURCE;
  // A join or a leave changes only this room, but the other rooms of a
  // coordinator get another one, with its source and its queue.
  if (!join.empty() || call.kind == Kind::LEAVE) {
    const Group *g = t.group_of(uuid);
    whole_group = g != nullptr && room->is_coordinator() && g->members.size() > 1;
    if (whole_group)
      for (const auto &m : g->members)
        if (this->keep_queue_.count(m))
          return "the queue of " + m + ", in its group, must stay";
  }
  if (whole_group && !this->group_listed_(t, uuid))
    return "its group has a speaker that is not on the list";
  return "";
}

void SpeakerGuard::install(Controller &controller, std::function<void(const std::string &)> refused) const {
  const SpeakerGuard self = *this;
  set_http_guard_for_test([self, refused](const std::string &host, uint16_t port, const std::string &method,
                                          const std::string &path, const Headers &headers, const std::string &body) {
    std::string why = self.check(host, port, method, path, headers, body);
    if (!why.empty())
      refused(method + " to " + host + " " + why);
    return why;
  });
  controller.refuse_group_all_for_test("refused by the speaker guard: Group all is not permitted");
}

}  // namespace sonos_core
