// Typed Sonos calls on top of soap_call(). Read calls first, then commands.
// Every call blocks; the ESPHome layer runs them on a worker task.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "didl.h"
#include "soap.h"
#include "topology.h"

namespace sonos_core {

// ---- Read calls ----

struct TransportInfo {
  std::string state;  // PLAYING, PAUSED_PLAYBACK, STOPPED, TRANSITIONING
  std::string status;
};

struct PositionInfo {
  int track = 0;
  std::string duration;  // "0:03:21"
  std::string rel_time;
  std::string uri;
  DidlItem meta;  // decoded TrackMetaData; empty for "NOT_IMPLEMENTED"
};

struct MediaInfo {
  std::string uri;  // CurrentURI: x-rincon:<uuid> on a group member
  DidlItem meta;
};

struct Favorites {
  std::string update_id;
  int total = 0;
  std::vector<DidlItem> items;
};

struct Alarm {
  std::string id;
  std::string start_time;  // "07:00:00"
  std::string duration;    // "02:00:00"
  std::string recurrence;  // DAILY, WEEKDAYS, WEEKENDS, ONCE, ON_0123456
  bool enabled = false;
  std::string room_uuid;
  std::string program_uri;
  std::string program_metadata;
  std::string play_mode;
  int volume = 0;
  bool include_linked_zones = false;
};

struct Alarms {
  std::string version;  // CurrentAlarmListVersion, "<uuid>:<counter>"
  std::vector<Alarm> items;
};

struct RunningAlarm {
  bool running = false;  // false on UPnP error 800 (no alarm running)
  std::string alarm_id;
  std::string group_id;
  std::string logged_start_time;
};

// The soap result of the last failed call in this thread is not kept; each
// call returns false and fills `error` (if given) instead.
// An ID longer than HOUSEHOLD_MAX is an error: each room and favorite keeps a copy.
constexpr size_t HOUSEHOLD_MAX = 253;  // as in a discovery message; a real one has less than 60
bool get_household_id(const std::string &ip, std::string &out, std::string *error = nullptr);
bool get_zone_group_state(const std::string &ip, Topology &out, std::string *error = nullptr);
// The same through a reader, which keeps the group of one room.
bool get_zone_group_state(const std::string &ip, const std::shared_ptr<RoomListReader> &reader,
                          std::string *error = nullptr);
bool get_transport_info(const std::string &ip, TransportInfo &out, std::string *error = nullptr);
bool get_position_info(const std::string &ip, PositionInfo &out, std::string *error = nullptr);
bool get_media_info(const std::string &ip, MediaInfo &out, std::string *error = nullptr);
bool get_group_volume(const std::string &coordinator_ip, int &volume, std::string *error = nullptr);
bool get_group_mute(const std::string &coordinator_ip, bool &muted, std::string *error = nullptr);
bool get_volume(const std::string &ip, int &volume, std::string *error = nullptr);
bool get_mute(const std::string &ip, bool &muted, std::string *error = nullptr);
// GetOutputFixed: 1 on a speaker with fixed line-out volume (a Port).
bool get_output_fixed(const std::string &ip, bool &fixed, std::string *error = nullptr);
// GetCurrentTransportActions: "Set, Stop, Pause, Play, Next, ..."
bool get_transport_actions(const std::string &coordinator_ip, std::string &actions, std::string *error = nullptr);
bool get_crossfade_mode(const std::string &ip, bool &on, std::string *error = nullptr);
bool get_play_mode(const std::string &ip, std::string &mode, std::string *error = nullptr);
bool get_sleep_timer(const std::string &ip, std::string &remaining, std::string *error = nullptr);
// eq_type: "NightMode" or "DialogLevel" (speech enhancement).
bool get_eq(const std::string &ip, const std::string &eq_type, int &value, std::string *error = nullptr);
bool browse_favorites(const std::string &ip, Favorites &out, std::string *error = nullptr);
// The same, one favorite at a time in small pages, so that the whole reply
// (40 KB for 25 favorites) is never in RAM. `item` gets each favorite and its
// index; index 0 can come again: the favorites changed between two pages and
// the read starts over. A read that takes too long or too many pages ends with
// the error FAVORITES_TOO_LONG: `item` got the first ones, and `total` is set.
constexpr const char *FAVORITES_TOO_LONG = "Browse: the list does not end";
using FavoriteFn = std::function<void(int index, DidlItem &&item)>;
// `goes_on` gets what the first page says, before its items; false ends the read.
using FavoritesGoOn = std::function<bool(int total, const std::string &update_id)>;
bool browse_favorites(const std::string &ip, const FavoriteFn &item, std::string *error = nullptr,
                      int *total = nullptr, std::string *update_id = nullptr, const FavoritesGoOn &goes_on = nullptr);
// The name of the line-in: "Audio Component" when nobody gave it another one.
// A short wait, for speakers that nobody controls now.
bool get_line_in_name(const std::string &ip, std::string &name, std::string *error = nullptr);
bool list_alarms(const std::string &ip, Alarms &out, std::string *error = nullptr);
// Only the id, the time and the room of each alarm, in a fraction of the RAM.
// Not for update_alarm(), which sends every field back.
bool list_alarm_times(const std::string &ip, Alarms &out, std::string *error = nullptr);
bool get_running_alarm(const std::string &ip, RunningAlarm &out, std::string *error = nullptr);

// The action names that a service description (SCPD) lists.
std::vector<std::string> parse_scpd_actions(const std::string &scpd);
bool get_actions(const std::string &ip, Service service, std::vector<std::string> &out,
                 std::string *error = nullptr);

// Parsers, public for the tests.
bool parse_alarm_list(const std::string &xml, std::vector<Alarm> &out);

// ---- Commands (change the speaker) ----
// Group calls go to the coordinator's IP.

bool join_group(const std::string &ip, const std::string &coordinator_uuid, std::string *error = nullptr);
bool leave_group(const std::string &ip, std::string *error = nullptr);
bool play(const std::string &coordinator_ip, std::string *error = nullptr);
bool pause(const std::string &coordinator_ip, std::string *error = nullptr);
bool stop(const std::string &coordinator_ip, std::string *error = nullptr);
bool next_track(const std::string &coordinator_ip, std::string *error = nullptr);
bool previous_track(const std::string &coordinator_ip, std::string *error = nullptr);
bool seek(const std::string &coordinator_ip, const std::string &rel_time, std::string *error = nullptr);
// Call once when a group volume drag starts: SetGroupVolume then changes
// each member in proportion to this snapshot, so members keep their ratio.
bool snapshot_group_volume(const std::string &coordinator_ip, std::string *error = nullptr);
bool set_group_volume(const std::string &coordinator_ip, int volume, std::string *error = nullptr);
bool set_group_mute(const std::string &coordinator_ip, bool muted, std::string *error = nullptr);
bool set_volume(const std::string &ip, int volume, std::string *error = nullptr);
bool set_mute(const std::string &ip, bool muted, std::string *error = nullptr);
bool play_favorite(const std::string &coordinator_ip, const std::string &coordinator_uuid, const DidlItem &fav,
                   std::string *error = nullptr);
// Plays the line-in or the TV with this address (Input::uri()). The queue stays.
bool play_input(const std::string &coordinator_ip, const std::string &uri, std::string *error = nullptr);
// duration "00:10:00"
bool snooze_alarm(const std::string &coordinator_ip, const std::string &duration, std::string *error = nullptr);
bool update_alarm(const std::string &ip, const Alarm &alarm, std::string *error = nullptr);
bool set_crossfade_mode(const std::string &coordinator_ip, bool on, std::string *error = nullptr);
// NORMAL, REPEAT_ALL, REPEAT_ONE, SHUFFLE_NOREPEAT, SHUFFLE, SHUFFLE_REPEAT_ONE
bool set_play_mode(const std::string &coordinator_ip, const std::string &mode, std::string *error = nullptr);
// duration "01:00:00", or "" to cancel
bool set_sleep_timer(const std::string &coordinator_ip, const std::string &duration, std::string *error = nullptr);
bool set_eq(const std::string &ip, const std::string &eq_type, int value, std::string *error = nullptr);

// The URI that play_favorite() queues for a favorite (exposed for tests).
std::string favorite_queue_uri(const DidlItem &fav);

}  // namespace sonos_core
