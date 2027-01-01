#include "services.h"

#include <algorithm>
#include <cstdlib>

#include "clock.h"
#include "http.h"
#include "inputs.h"
#include "model.h"
#include "xml.h"

namespace sonos_core {

namespace {

bool call(const std::string &ip, Service svc, const std::string &action, const Args &args, SoapResult &r,
          std::string *error) {
  r = soap_call(ip, svc, action, args);
  if (!r.ok && error != nullptr)
    *error = action + ": " + r.error;
  return r.ok;
}

bool call(const std::string &ip, Service svc, const std::string &action, const Args &args, std::string *error) {
  SoapResult r;
  return call(ip, svc, action, args, r, error);
}

const Args INSTANCE0 = {{"InstanceID", "0"}};
const Args MASTER = {{"InstanceID", "0"}, {"Channel", "Master"}};

DidlItem first_item(const std::string &didl) {
  if (didl.empty() || didl == "NOT_IMPLEMENTED")
    return DidlItem{};
  auto items = parse_didl(didl);
  return items.empty() ? DidlItem{} : items.front();
}

}  // namespace

// ---- Read calls ----

bool get_household_id(const std::string &ip, std::string &out, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::DEVICE_PROPERTIES, "GetHouseholdID", {}, r, error))
    return false;
  const std::string id = r.get("CurrentHouseholdID");
  if (id.size() > HOUSEHOLD_MAX) {
    if (error != nullptr)
      *error = "GetHouseholdID: the ID is too long";
    return false;
  }
  out = id;
  return true;
}

bool get_zone_group_state(const std::string &ip, Topology &out, std::string *error) {
  SoapResult r = soap_call(ip, Service::ZONE_GROUP_TOPOLOGY, "GetZoneGroupState", {}, 4000, zone_group_filter());
  if (!r.ok) {
    if (error != nullptr)
      *error = "GetZoneGroupState: " + r.error;
    return false;
  }
  if (!parse_zone_group_state(r.out["ZoneGroupState"], out)) {
    if (error != nullptr)
      *error = "GetZoneGroupState: no ZoneGroups in reply";
    return false;
  }
  return true;
}

bool get_zone_group_state(const std::string &ip, const std::shared_ptr<RoomListReader> &reader, std::string *error) {
  SoapResult r = soap_call(ip, Service::ZONE_GROUP_TOPOLOGY, "GetZoneGroupState", {}, 4000,
                           RoomListReader::filter(reader));
  const bool ok = r.http_status == 200 && reader->complete();
  if (!ok && error != nullptr)
    *error = "GetZoneGroupState: " + (r.http_status == 200 ? "no ZoneGroups in reply" : r.error);
  return ok;
}

bool get_transport_info(const std::string &ip, TransportInfo &out, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetTransportInfo", INSTANCE0, r, error))
    return false;
  out.state = r.get("CurrentTransportState");
  out.status = r.get("CurrentTransportStatus");
  return true;
}

bool get_position_info(const std::string &ip, PositionInfo &out, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetPositionInfo", INSTANCE0, r, error))
    return false;
  out.track = atoi(r.get("Track").c_str());
  out.duration = r.get("TrackDuration");
  out.rel_time = r.get("RelTime");
  out.uri = r.get("TrackURI");
  out.meta = first_item(r.get("TrackMetaData"));
  return true;
}

bool get_media_info(const std::string &ip, MediaInfo &out, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetMediaInfo", INSTANCE0, r, error))
    return false;
  out.uri = r.get("CurrentURI");
  out.meta = first_item(r.get("CurrentURIMetaData"));
  return true;
}

bool get_group_volume(const std::string &coordinator_ip, int &volume, std::string *error) {
  SoapResult r;
  if (!call(coordinator_ip, Service::GROUP_RENDERING_CONTROL, "GetGroupVolume", INSTANCE0, r, error))
    return false;
  volume = atoi(r.get("CurrentVolume").c_str());
  return true;
}

bool get_group_mute(const std::string &coordinator_ip, bool &muted, std::string *error) {
  SoapResult r;
  if (!call(coordinator_ip, Service::GROUP_RENDERING_CONTROL, "GetGroupMute", INSTANCE0, r, error))
    return false;
  muted = r.get("CurrentMute") == "1";
  return true;
}

bool get_volume(const std::string &ip, int &volume, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::RENDERING_CONTROL, "GetVolume", MASTER, r, error))
    return false;
  volume = atoi(r.get("CurrentVolume").c_str());
  return true;
}

bool get_mute(const std::string &ip, bool &muted, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::RENDERING_CONTROL, "GetMute", MASTER, r, error))
    return false;
  muted = r.get("CurrentMute") == "1";
  return true;
}

bool get_output_fixed(const std::string &ip, bool &fixed, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::RENDERING_CONTROL, "GetOutputFixed", INSTANCE0, r, error))
    return false;
  fixed = r.get("CurrentFixed") == "1";
  return true;
}

bool get_transport_actions(const std::string &ip, std::string &actions, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetCurrentTransportActions", INSTANCE0, r, error))
    return false;
  actions = r.get("Actions");
  return true;
}

bool get_crossfade_mode(const std::string &ip, bool &on, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetCrossfadeMode", INSTANCE0, r, error))
    return false;
  on = r.get("CrossfadeMode") == "1";
  return true;
}

bool get_play_mode(const std::string &ip, std::string &mode, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetTransportSettings", INSTANCE0, r, error))
    return false;
  mode = r.get("PlayMode");
  return true;
}

bool get_sleep_timer(const std::string &ip, std::string &remaining, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::AV_TRANSPORT, "GetRemainingSleepTimerDuration", INSTANCE0, r, error))
    return false;
  remaining = r.get("RemainingSleepTimerDuration");
  return true;
}

bool get_eq(const std::string &ip, const std::string &eq_type, int &value, std::string *error) {
  SoapResult r;
  if (!call(ip, Service::RENDERING_CONTROL, "GetEQ", {{"InstanceID", "0"}, {"EQType", eq_type}}, r, error))
    return false;
  value = atoi(r.get("CurrentValue").c_str());
  return true;
}

bool get_line_in_name(const std::string &ip, std::string &name, std::string *error) {
  SoapResult r = soap_call(ip, Service::AUDIO_IN, "GetAudioInputAttributes", {}, INPUT_TIMEOUT_MS);
  if (!r.ok) {
    if (error != nullptr)
      *error = "GetAudioInputAttributes: " + r.error;
    return false;
  }
  name = r.get("CurrentName");
  return true;
}

bool browse_favorites(const std::string &ip, const FavoriteFn &item, std::string *error, int *total,
                      std::string *update_id, const FavoritesGoOn &goes_on) {
  // No more than MAX_ITEMS favorites are asked for.
  static const int PAGE = 5, MAX_RESTARTS = 3, MAX_ITEMS = 1000;
  // Nothing else runs in this time, and a reply can say that it has only one
  // favorite of very many. 1000 favorites are 200 full pages, and 150 ms for
  // each: twenty times what a real speaker with 70 favorites needs.
  static const int MAX_PAGES = 250, MAX_MS = 30000;
  int start = 0, restarts = 0, all = 0;
  std::string first_id;
  const int64_t end = now_ms() + MAX_MS;
  for (int pages = 0;; pages++) {
    if (pages >= MAX_PAGES || now_ms() >= end) {
      if (error != nullptr)
        *error = FAVORITES_TOO_LONG;
      if (total != nullptr)
        *total = all;
      return false;
    }
    int returned;
    std::string id;
    std::vector<DidlItem> items;
    {
      SoapResult r;
      Args args = {{"ObjectID", "FV:2"},         {"BrowseFlag", "BrowseDirectChildren"},
                   {"Filter", "*"},              {"StartingIndex", std::to_string(start)},
                   {"RequestedCount", std::to_string(PAGE)}, {"SortCriteria", ""}};
      if (!call(ip, Service::CONTENT_DIRECTORY, "Browse", args, r, error))
        return false;
      items = parse_didl(r.get("Result"));
      returned = atoi(r.get("NumberReturned").c_str());
      all = atoi(r.get("TotalMatches").c_str());
      id = r.get("UpdateID");
    }
    if (start == 0) {
      first_id = id;
    } else if (id != first_id && restarts < MAX_RESTARTS) {
      restarts++;
      start = 0;
      continue;
    }
    if (start == 0 && restarts == 0 && goes_on && !goes_on(all, id))
      return true;
    int index = start;
    for (auto &i : items)
      item(index++, std::move(i));
    start += std::clamp(returned, 0, MAX_ITEMS);
    if (returned <= 0 || start >= all || start >= MAX_ITEMS) {
      if (total != nullptr)
        *total = all;
      if (update_id != nullptr)
        *update_id = id;
      return true;
    }
  }
}

bool browse_favorites(const std::string &ip, Favorites &out, std::string *error) {
  out = Favorites{};
  return browse_favorites(
      ip,
      [&out](int index, DidlItem &&item) {
        if (index == 0)
          out.items.clear();
        out.items.push_back(std::move(item));
      },
      error, &out.total, &out.update_id);
}

bool parse_alarm_list(const std::string &xml, std::vector<Alarm> &out) {
  out.clear();
  XmlElement root;
  if (!xml_first(xml, "Alarms", root))
    return false;
  for (const auto &a : xml_children(root.inner)) {
    if (a.name != "Alarm")
      continue;
    Alarm al;
    al.id = a.attr("ID");
    al.start_time = a.attr("StartTime");
    al.duration = a.attr("Duration");
    al.recurrence = a.attr("Recurrence");
    al.enabled = a.attr("Enabled") == "1";
    al.room_uuid = a.attr("RoomUUID");
    al.program_uri = a.attr("ProgramURI");
    al.program_metadata = a.attr("ProgramMetaData");
    al.play_mode = a.attr("PlayMode");
    al.volume = atoi(a.attr("Volume").c_str());
    al.include_linked_zones = a.attr("IncludeLinkedZones") == "1";
    out.push_back(std::move(al));
  }
  return true;
}

static bool read_alarm_list(const std::string &ip, Alarms &out, std::string *error, BodyFilter filter) {
  SoapResult r = soap_call(ip, Service::ALARM_CLOCK, "ListAlarms", {}, 4000, std::move(filter));
  if (!r.ok) {
    if (error != nullptr)
      *error = "ListAlarms: " + r.error;
    return false;
  }
  out.version = r.get("CurrentAlarmListVersion");
  if (!parse_alarm_list(r.get("CurrentAlarmList"), out.items)) {
    if (error != nullptr)
      *error = "ListAlarms: no Alarms in reply";
    return false;
  }
  return true;
}

bool list_alarms(const std::string &ip, Alarms &out, std::string *error) {
  return read_alarm_list(ip, out, error, nullptr);
}

bool list_alarm_times(const std::string &ip, Alarms &out, std::string *error) {
  static const char *const KEPT[] = {"ID", "StartTime", "RoomUUID", nullptr};
  return read_alarm_list(ip, out, error, attr_filter(KEPT));
}

bool get_running_alarm(const std::string &ip, RunningAlarm &out, std::string *error) {
  out = RunningAlarm{};
  SoapResult r = soap_call(ip, Service::AV_TRANSPORT, "GetRunningAlarmProperties", INSTANCE0);
  if (!r.ok) {
    if (r.upnp_error == 800)
      return true;  // no alarm running
    if (error != nullptr)
      *error = "GetRunningAlarmProperties: " + r.error;
    return false;
  }
  out.running = true;
  out.alarm_id = r.get("AlarmID");
  out.group_id = r.get("GroupID");
  out.logged_start_time = r.get("LoggedStartTime");
  return true;
}

std::vector<std::string> parse_scpd_actions(const std::string &scpd) {
  std::vector<std::string> out;
  XmlElement list;
  if (!xml_first(scpd, "actionList", list))
    return out;
  for (const auto &a : xml_children(list.inner))
    if (a.name == "action")
      out.push_back(xml_text(a.inner, "name"));
  return out;
}

bool get_actions(const std::string &ip, Service service, std::vector<std::string> &out, std::string *error) {
  HttpResponse resp;
  if (!http_request(ip, 1400, "GET", service_info(service).description, {}, "", resp, 4000, error))
    return false;
  if (resp.status != 200) {
    if (error != nullptr)
      *error = "HTTP " + std::to_string(resp.status);
    return false;
  }
  out = parse_scpd_actions(resp.body);
  return true;
}

// ---- Commands ----

bool join_group(const std::string &ip, const std::string &coordinator_uuid, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "SetAVTransportURI",
              {{"InstanceID", "0"}, {"CurrentURI", "x-rincon:" + coordinator_uuid}, {"CurrentURIMetaData", ""}},
              error);
}

bool leave_group(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "BecomeCoordinatorOfStandaloneGroup", INSTANCE0, error);
}

bool play(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Play", {{"InstanceID", "0"}, {"Speed", "1"}}, error);
}

bool pause(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Pause", INSTANCE0, error);
}

bool stop(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Stop", INSTANCE0, error);
}

bool next_track(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Next", INSTANCE0, error);
}

bool previous_track(const std::string &ip, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Previous", INSTANCE0, error);
}

bool seek(const std::string &ip, const std::string &rel_time, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "Seek", {{"InstanceID", "0"}, {"Unit", "REL_TIME"}, {"Target", rel_time}},
              error);
}

bool set_group_volume(const std::string &ip, int volume, std::string *error) {
  if (volume < 0)
    volume = 0;
  if (volume > 100)
    volume = 100;
  return call(ip, Service::GROUP_RENDERING_CONTROL, "SetGroupVolume",
              {{"InstanceID", "0"}, {"DesiredVolume", std::to_string(volume)}}, error);
}

bool snapshot_group_volume(const std::string &ip, std::string *error) {
  return call(ip, Service::GROUP_RENDERING_CONTROL, "SnapshotGroupVolume", INSTANCE0, error);
}

bool set_group_mute(const std::string &ip, bool muted, std::string *error) {
  return call(ip, Service::GROUP_RENDERING_CONTROL, "SetGroupMute",
              {{"InstanceID", "0"}, {"DesiredMute", muted ? "1" : "0"}}, error);
}

bool set_volume(const std::string &ip, int volume, std::string *error) {
  if (volume < 0)
    volume = 0;
  if (volume > 100)
    volume = 100;
  return call(ip, Service::RENDERING_CONTROL, "SetVolume",
              {{"InstanceID", "0"}, {"Channel", "Master"}, {"DesiredVolume", std::to_string(volume)}}, error);
}

bool set_mute(const std::string &ip, bool muted, std::string *error) {
  return call(ip, Service::RENDERING_CONTROL, "SetMute",
              {{"InstanceID", "0"}, {"Channel", "Master"}, {"DesiredMute", muted ? "1" : "0"}}, error);
}

std::string favorite_queue_uri(const DidlItem &fav) {
  if (!fav.uri.empty())
    return fav.uri;
  // "shortcut" favorites (artists, playlists from a music service) have no
  // <res>; the target is the container in resMD. UNTESTED against a speaker.
  DidlItem target = first_item(fav.res_md);
  if (!target.uri.empty())
    return target.uri;
  if (!target.id.empty())
    return "x-rincon-cpcontainer:" + target.id;
  return "";
}

bool play_favorite(const std::string &ip, const std::string &coordinator_uuid, const DidlItem &fav,
                   std::string *error) {
  if (favorite_plays_direct(fav)) {
    if (!call(ip, Service::AV_TRANSPORT, "SetAVTransportURI",
              {{"InstanceID", "0"}, {"CurrentURI", fav.uri}, {"CurrentURIMetaData", fav.res_md}}, error))
      return false;
    return play(ip, error);
  }
  std::string uri = favorite_queue_uri(fav);
  if (uri.empty()) {
    if (error != nullptr)
      *error = "favorite has no playable URI: " + fav.title;
    return false;
  }
  if (!call(ip, Service::AV_TRANSPORT, "RemoveAllTracksFromQueue", INSTANCE0, error))
    return false;
  if (!call(ip, Service::AV_TRANSPORT, "AddURIToQueue",
            {{"InstanceID", "0"},
             {"EnqueuedURI", uri},
             {"EnqueuedURIMetaData", fav.res_md},
             {"DesiredFirstTrackNumberEnqueued", "0"},
             {"EnqueueAsNext", "0"}},
            error))
    return false;
  if (!call(ip, Service::AV_TRANSPORT, "SetAVTransportURI",
            {{"InstanceID", "0"}, {"CurrentURI", "x-rincon-queue:" + coordinator_uuid + "#0"}, {"CurrentURIMetaData", ""}},
            error))
    return false;
  if (!call(ip, Service::AV_TRANSPORT, "Seek", {{"InstanceID", "0"}, {"Unit", "TRACK_NR"}, {"Target", "1"}}, error))
    return false;
  return play(ip, error);
}

bool play_input(const std::string &ip, const std::string &uri, std::string *error) {
  if (!call(ip, Service::AV_TRANSPORT, "SetAVTransportURI",
            {{"InstanceID", "0"}, {"CurrentURI", uri}, {"CurrentURIMetaData", ""}}, error))
    return false;
  SoapResult r;
  std::string why;
  if (call(ip, Service::AV_TRANSPORT, "Play", {{"InstanceID", "0"}, {"Speed", "1"}}, r, &why))
    return true;
  // The sound of a TV starts by itself, so a speaker can refuse this while it is off.
  if (r.upnp_error != 0 && classify_source(uri) == Source::TV)
    return true;
  if (error != nullptr)
    *error = why;
  return false;
}

bool snooze_alarm(const std::string &ip, const std::string &duration, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "SnoozeAlarm", {{"InstanceID", "0"}, {"Duration", duration}}, error);
}

bool update_alarm(const std::string &ip, const Alarm &a, std::string *error) {
  return call(ip, Service::ALARM_CLOCK, "UpdateAlarm",
              {{"ID", a.id},
               {"StartLocalTime", a.start_time},
               {"Duration", a.duration},
               {"Recurrence", a.recurrence},
               {"Enabled", a.enabled ? "1" : "0"},
               {"RoomUUID", a.room_uuid},
               {"ProgramURI", a.program_uri},
               {"ProgramMetaData", a.program_metadata},
               {"PlayMode", a.play_mode},
               {"Volume", std::to_string(a.volume)},
               {"IncludeLinkedZones", a.include_linked_zones ? "1" : "0"}},
              error);
}

bool set_crossfade_mode(const std::string &ip, bool on, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "SetCrossfadeMode", {{"InstanceID", "0"}, {"CrossfadeMode", on ? "1" : "0"}},
              error);
}

bool set_play_mode(const std::string &ip, const std::string &mode, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "SetPlayMode", {{"InstanceID", "0"}, {"NewPlayMode", mode}}, error);
}

bool set_sleep_timer(const std::string &ip, const std::string &duration, std::string *error) {
  return call(ip, Service::AV_TRANSPORT, "ConfigureSleepTimer",
              {{"InstanceID", "0"}, {"NewSleepTimerDuration", duration}}, error);
}

bool set_eq(const std::string &ip, const std::string &eq_type, int value, std::string *error) {
  return call(ip, Service::RENDERING_CONTROL, "SetEQ",
              {{"InstanceID", "0"}, {"EQType", eq_type}, {"DesiredValue", std::to_string(value)}}, error);
}

}  // namespace sonos_core
