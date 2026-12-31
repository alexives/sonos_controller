// What the UI reads: rooms, groups, favorites, and the rules that derive
// UI fields (source, allowed actions, play mode, eligibility) from raw
// Sonos values. Pure functions; no network calls.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "didl.h"

namespace sonos_core {

enum class PlayState : uint8_t { UNKNOWN, STOPPED, PLAYING, PAUSED, TRANSITIONING };
enum class Source : uint8_t {
  NONE,     // nothing loaded
  QUEUE,    // the Sonos queue (albums, playlists, tracks)
  STREAM,   // radio station or other stream (no next, no seek)
  LINE_IN,  // analog or optical line-in of a speaker
  TV,       // home theater input (HDMI ARC / optical)
};
enum class Repeat : uint8_t { OFF, ALL, ONE };

const char *play_state_name(PlayState s);
const char *source_name(Source s);
const char *repeat_name(Repeat r);

PlayState parse_play_state(const std::string &transport_state);

// CurrentTransportActions: "Set, Stop, Pause, Play, X_DLNA_SeekTime, Next, ..."
struct TransportActions {
  bool play = false;
  bool pause = false;
  bool stop = false;
  bool next = false;
  bool previous = false;
  bool seek = false;
};
TransportActions parse_transport_actions(const std::string &actions);

// CurrentPlayMode: NORMAL, SHUFFLE, SHUFFLE_NOREPEAT, REPEAT_ALL,
// REPEAT_ONE, SHUFFLE_REPEAT_ONE.
void parse_play_mode(const std::string &mode, bool &shuffle, Repeat &repeat);
std::string make_play_mode(bool shuffle, Repeat repeat);

// Which play controls apply to what plays now. From CurrentValidPlayModes
// ("SHUFFLE,REPEAT,REPEATONE,CROSSFADE") when the speaker sent it in an
// event; else from the source (queue: all; anything else: none).
struct PlayModeSupport {
  bool shuffle = false;
  bool repeat = false;
  bool repeat_one = false;
  bool crossfade = false;
};
PlayModeSupport parse_valid_play_modes(const std::string &modes);
PlayModeSupport play_mode_support_for(Source s);

// Source from the AVTransportURI (the coordinator's CurrentURI).
Source classify_source(const std::string &av_transport_uri);

// Room names can hold emoji ("🍳 Kitchen"); the UI font has none. Removes
// emoji, variation selectors and joiners, and trims spaces. Returns the
// name unchanged if nothing is left.
std::string strip_emoji(const std::string &name);

// A favorite the panel can play: "instantPlay", or no type with a URI.
// "shortcut" favorites open a music service page and are left out.
bool favorite_is_playable(const DidlItem &fav);

// The favorite whose <res> matches the current AVTransportURI or
// EnqueuedTransportURI. Returns its id, or "" if none matches. `favorites`
// is a list of anything with an id and a uri (DidlItem, Favorite); `use`
// says which of them count.
template<typename List, typename Use>
std::string match_favorite(const List &favorites, const std::string &av_transport_uri,
                           const std::string &enqueued_uri, Use use) {
  for (const auto *u : {&av_transport_uri, &enqueued_uri}) {
    if (u->empty() || u->rfind("x-rincon-queue:", 0) == 0)
      continue;
    for (const auto &f : favorites)
      if (!f.uri.empty() && f.uri == *u && use(f))
        return f.id;
  }
  return "";
}
template<typename List>
std::string match_favorite(const List &favorites, const std::string &av_transport_uri,
                           const std::string &enqueued_uri) {
  return match_favorite(favorites, av_transport_uri, enqueued_uri, [](const auto &) { return true; });
}

// Album art: absolute URLs pass through; paths ("/getaa?...") get the
// speaker's address on port 1400.
std::string absolute_art_url(const std::string &art, const std::string &speaker_ip);

// ---- The state the UI reads ----

struct RoomState {
  std::string uuid;  // the key; names are for display only
  std::string name;   // as set in the Sonos app
  std::string label;  // name without emoji, for the UI font
  std::string ip;
  std::string household_id;
  std::string group_id;
  std::string coordinator;  // uuid of the group coordinator
  bool is_coordinator = false;
  bool online = true;
  bool hidden = false;  // hidden on the settings page: in no list
  int volume = -1;      // 0-100; -1 not known
  bool mute = false;
  bool fixed_volume = false;     // GetOutputFixed = 1: show "Fixed volume"
  bool volume_available = true;  // false: GetVolume failed, hide the slider
};

struct AlarmInfo {
  std::string id;
  std::string start_time;  // "07:00:00"
  std::string room_uuid;
  std::string room_label;
};

// All of a group but its members: the same size for a group of any size.
struct GroupInfo {
  std::string coordinator;  // the key
  std::string id;
  std::string household_id;
  std::string display_name;          // "Kitchen", "Kitchen + 2"
  bool hidden = false;               // every member is hidden: in no list

  PlayState play_state = PlayState::UNKNOWN;
  std::string transport_state;  // raw: PLAYING, PAUSED_PLAYBACK, ...
  Source source = Source::NONE;
  std::string av_transport_uri;
  std::string title;
  std::string artist;
  std::string album;
  std::string station;  // radio station or source title
  std::string art_url;  // absolute http URL ("" if none)
  TransportActions actions;
  bool shuffle = false;
  Repeat repeat = Repeat::OFF;
  bool crossfade = false;
  PlayModeSupport play_modes;  // which of shuffle, repeat, crossfade apply
  int group_volume = -1;
  bool group_mute = false;
  bool group_volume_changeable = true;  // GroupVolumeChangeable (false: all fixed)
  std::string playing_favorite;         // favorite id, or ""

  bool alarm_running = false;
  bool snooze_running = false;
  AlarmInfo alarm;  // valid while alarm_running

  bool subscribed = false;  // false: polled every poll interval
  int more = 0;  // rooms of the group that are in no list, for lack of RAM
};

struct GroupState : GroupInfo {
  std::vector<std::string> members;  // coordinator first, then by label
};

struct Favorite {
  std::string id;  // "FV:2/12"
  std::string household_id;
  std::string title;
  std::string description;  // service name, e.g. "TuneIn"
  std::string album_art_uri;
  std::string type;  // r:type
  std::string uri;   // <res>
  std::string res_md;
  bool plays_direct = false;  // radio, line-in, audiobook: no queue
};
Favorite make_favorite(DidlItem &&item, const std::string &household_id);

// The favorites list, read-only and shared: a copy (each snapshot() makes
// one) points at the same items. The list is 20 KB or more with its
// metadata, which is too much to copy on a chip with no PSRAM. New favorites
// make a new list; the old one goes away with its last reader.
class FavoriteList {
 public:
  FavoriteList() = default;
  FavoriteList(std::initializer_list<Favorite> items) : FavoriteList(std::vector<Favorite>(items)) {}
  explicit FavoriteList(std::vector<Favorite> &&items)
      : items_(std::make_shared<const std::vector<Favorite>>(std::move(items))) {}

  const Favorite *begin() const { return this->items_ ? this->items_->data() : nullptr; }
  const Favorite *end() const { return this->begin() + this->size(); }
  size_t size() const { return this->items_ ? this->items_->size() : 0; }
  bool empty() const { return this->size() == 0; }
  const Favorite &operator[](size_t i) const { return (*this->items_)[i]; }

 private:
  std::shared_ptr<const std::vector<Favorite>> items_;
};

enum class JoinReason : uint8_t { OK, IN_GROUP, HIDDEN, OTHER_HOUSEHOLD, OFFLINE, UNKNOWN };

struct Eligibility {
  bool listed = false;    // shown in the Add speakers list
  bool can_join = false;  // "+ Add" active
  JoinReason reason = JoinReason::UNKNOWN;
  std::string text;  // "Cannot group with Kitchen", "Offline"
};

// What a screen for one room shows. It has no list of rooms, so it takes the
// same RAM in a home of any size.
struct RoomView {
  bool found = false;  // false: this room is in no list, and the rest is empty
  RoomState room;
  GroupInfo group;
  int members = 0;                 // rooms in the group that are not hidden
  bool coordinator_online = true;
  FavoriteList favorites;          // every household
  int favorites_more = 0;          // these did not fit in the RAM
  bool not_found = false;          // it is in no room list for some time
};

struct State {
  std::vector<RoomState> rooms;    // visible rooms, by label
  std::vector<GroupState> groups;  // by display name
  FavoriteList favorites;          // playable favorites, every household
  std::string default_room;        // uuid, "" if not set
  // Only with Controller::follow_room(): the room that was chosen, and the
  // visible room that it belongs to.
  std::string followed, shown_as;
  bool room_not_found = false;
  int favorites_more = 0;
  uint32_t version = 0;            // goes up on every change

  const RoomState *room(const std::string &uuid) const;
  const GroupState *group(const std::string &coordinator) const;
  const GroupState *group_of_room(const std::string &room_uuid) const;
  RoomView view(const std::string &room_uuid) const;
  const Favorite *favorite(const std::string &id) const;
  // Favorites of the household of a group.
  std::vector<const Favorite *> favorites_for(const std::string &coordinator) const;
  // Whether `room_uuid` can join the group of `coordinator`.
  Eligibility eligibility(const std::string &room_uuid, const std::string &coordinator) const;
};

// Members in a stable order (coordinator first, then by label) and the
// display name, from the rooms.
void order_members(GroupState &g, const std::vector<RoomState> &rooms);

}  // namespace sonos_core
