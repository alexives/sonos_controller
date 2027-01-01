#include "model.h"

#include <algorithm>

#include "systems.h"

namespace sonos_core {

namespace {

bool starts_with(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }

std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos)
    return "";
  size_t b = s.find_last_not_of(" \t");
  return s.substr(a, b - a + 1);
}

bool is_emoji(uint32_t cp) {
  return (cp >= 0x1F000 && cp <= 0x1FAFF) ||  // pictographs, flags, emoticons
         (cp >= 0x2300 && cp <= 0x23FF) ||    // misc technical (watch, hourglass)
         (cp >= 0x2600 && cp <= 0x27BF) ||    // misc symbols, dingbats
         (cp >= 0x2B00 && cp <= 0x2BFF) ||    // arrows and stars
         (cp >= 0xFE00 && cp <= 0xFE0F) ||    // variation selectors
         (cp >= 0xE0000 && cp <= 0xE007F) ||  // tags
         cp == 0x200D || cp == 0x20E3;        // joiner, keycap
}

}  // namespace

const char *play_state_name(PlayState s) {
  switch (s) {
    case PlayState::STOPPED:
      return "stopped";
    case PlayState::PLAYING:
      return "playing";
    case PlayState::PAUSED:
      return "paused";
    case PlayState::TRANSITIONING:
      return "transitioning";
    default:
      return "unknown";
  }
}

const char *source_name(Source s) {
  switch (s) {
    case Source::QUEUE:
      return "queue";
    case Source::STREAM:
      return "stream";
    case Source::LINE_IN:
      return "line-in";
    case Source::TV:
      return "tv";
    default:
      return "none";
  }
}

const char *repeat_name(Repeat r) {
  switch (r) {
    case Repeat::ALL:
      return "all";
    case Repeat::ONE:
      return "one";
    default:
      return "off";
  }
}

PlayState parse_play_state(const std::string &s) {
  if (s == "PLAYING")
    return PlayState::PLAYING;
  if (s == "PAUSED_PLAYBACK" || s == "PAUSED")
    return PlayState::PAUSED;
  if (s == "STOPPED" || s == "NO_MEDIA_PRESENT")
    return PlayState::STOPPED;
  if (s == "TRANSITIONING")
    return PlayState::TRANSITIONING;
  return PlayState::UNKNOWN;
}

TransportActions parse_transport_actions(const std::string &actions) {
  TransportActions out;
  size_t pos = 0;
  while (pos <= actions.size()) {
    size_t comma = actions.find(',', pos);
    if (comma == std::string::npos)
      comma = actions.size();
    std::string a = trim(actions.substr(pos, comma - pos));
    if (a == "Play")
      out.play = true;
    else if (a == "Pause")
      out.pause = true;
    else if (a == "Stop")
      out.stop = true;
    else if (a == "Next")
      out.next = true;
    else if (a == "Previous")
      out.previous = true;
    else if (a == "Seek" || a == "X_DLNA_SeekTime")
      out.seek = true;
    pos = comma + 1;
  }
  return out;
}

void parse_play_mode(const std::string &mode, bool &shuffle, Repeat &repeat) {
  shuffle = mode == "SHUFFLE" || mode == "SHUFFLE_NOREPEAT" || mode == "SHUFFLE_REPEAT_ONE";
  if (mode == "SHUFFLE" || mode == "REPEAT_ALL")
    repeat = Repeat::ALL;
  else if (mode == "REPEAT_ONE" || mode == "SHUFFLE_REPEAT_ONE")
    repeat = Repeat::ONE;
  else
    repeat = Repeat::OFF;
}

std::string make_play_mode(bool shuffle, Repeat repeat) {
  switch (repeat) {
    case Repeat::ALL:
      return shuffle ? "SHUFFLE" : "REPEAT_ALL";
    case Repeat::ONE:
      return shuffle ? "SHUFFLE_REPEAT_ONE" : "REPEAT_ONE";
    default:
      return shuffle ? "SHUFFLE_NOREPEAT" : "NORMAL";
  }
}

PlayModeSupport parse_valid_play_modes(const std::string &modes) {
  PlayModeSupport out;
  size_t pos = 0;
  while (pos <= modes.size()) {
    size_t comma = modes.find(',', pos);
    if (comma == std::string::npos)
      comma = modes.size();
    std::string m = trim(modes.substr(pos, comma - pos));
    if (m == "SHUFFLE")
      out.shuffle = true;
    else if (m == "REPEAT")
      out.repeat = true;
    else if (m == "REPEATONE")
      out.repeat_one = true;
    else if (m == "CROSSFADE")
      out.crossfade = true;
    pos = comma + 1;
  }
  return out;
}

PlayModeSupport play_mode_support_for(Source s) {
  PlayModeSupport out;
  if (s == Source::QUEUE)
    out.shuffle = out.repeat = out.repeat_one = out.crossfade = true;
  return out;
}

Source classify_source(const std::string &u) {
  if (u.empty())
    return Source::NONE;
  if (starts_with(u, "x-rincon-queue:"))
    return Source::QUEUE;
  if (starts_with(u, "x-sonos-htastream:"))
    return Source::TV;
  if (starts_with(u, "x-rincon-stream:"))
    return Source::LINE_IN;
  return Source::STREAM;  // radio, AirPlay, Spotify Connect, plain http
}

namespace {

// Empty when nothing is left.
std::string without_emoji(const std::string &name) {
  std::string out;
  size_t i = 0;
  while (i < name.size()) {
    unsigned char c = name[i];
    size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + len > name.size())
      len = 1;
    uint32_t cp = c;
    if (len == 2)
      cp = ((c & 0x1F) << 6) | (name[i + 1] & 0x3F);
    else if (len == 3)
      cp = ((c & 0x0F) << 12) | ((name[i + 1] & 0x3F) << 6) | (name[i + 2] & 0x3F);
    else if (len == 4)
      cp = ((c & 0x07) << 18) | ((name[i + 1] & 0x3F) << 12) | ((name[i + 2] & 0x3F) << 6) | (name[i + 3] & 0x3F);
    if (!is_emoji(cp))
      out.append(name, i, len);
    i += len;
  }
  // Collapse the double spaces that a removed emoji can leave.
  std::string collapsed;
  for (char ch : out) {
    if (ch == ' ' && !collapsed.empty() && collapsed.back() == ' ')
      continue;
    collapsed += ch;
  }
  return trim(collapsed);
}

constexpr size_t INPUT_NAME_MAX = 64;
const char *const LINE_IN_START = "x-rincon-stream:";
const char *const TV_START = "x-sonos-htastream:";
const char *const TV_END = ":spdif";

}  // namespace

std::string strip_emoji(const std::string &name) {
  const std::string out = without_emoji(name);
  return out.empty() ? name : out;
}

std::string input_name(const std::string &name) {
  if (name == "Audio Component")
    return "";
  std::string out = without_emoji(name);
  if (out.size() > INPUT_NAME_MAX) {
    size_t end = INPUT_NAME_MAX;  // before a character, not inside one
    while (end > 0 && (out[end] & 0xC0) == 0x80)
      end--;
    out.resize(end);
  }
  return out;
}

std::string Input::uri(bool of_tv) const {
  return of_tv ? TV_START + this->uuid + TV_END : LINE_IN_START + this->uuid;
}

bool Input::operator==(const Input &o) const {
  return this->uuid == o.uuid && this->name == o.name && this->room == o.room && this->household == o.household &&
         this->line_in == o.line_in && this->tv == o.tv && this->here == o.here && this->connected == o.connected;
}

std::string FavoriteRow::title() const {
  if (this->favorite != nullptr)
    return this->favorite->title;
  if (this->tv)
    return "TV";
  return !this->input->name.empty() ? this->input->name : !this->input->room.empty() ? this->input->room : "Line-in";
}

std::string FavoriteRow::description() const {
  if (this->favorite != nullptr)
    return this->favorite->description;
  if (this->tv)
    return this->input->room;
  return this->input->name.empty() || this->input->name == this->input->room ? "Line-in"
                                                                             : "Line-in \xC2\xB7 " + this->input->room;
}

bool favorite_is_playable(const DidlItem &fav) {
  if (fav.type == "instantPlay")
    return true;
  return fav.type.empty() && !fav.uri.empty();
}

Favorite make_favorite(DidlItem &&item, const std::string &household_id) {
  Favorite f;
  f.plays_direct = favorite_plays_direct(item);
  f.household_id = household_id;
  f.id = std::move(item.id);
  f.title = std::move(item.title);
  f.description = std::move(item.description);
  f.album_art_uri = std::move(item.album_art);
  f.type = std::move(item.type);
  f.uri = std::move(item.uri);
  f.res_md = std::move(item.res_md);
  return f;
}

std::string absolute_art_url(const std::string &art, const std::string &ip) {
  if (art.empty() || starts_with(art, "http://") || starts_with(art, "https://"))
    return art;
  if (ip.empty())
    return "";
  return "http://" + ip + ":1400" + (art[0] == '/' ? "" : "/") + art;
}

// ---- State ----

const RoomState *State::room(const std::string &uuid) const {
  for (const auto &r : this->rooms)
    if (r.uuid == uuid)
      return &r;
  return nullptr;
}

const GroupState *State::group(const std::string &coordinator) const {
  for (const auto &g : this->groups)
    if (g.coordinator == coordinator)
      return &g;
  return nullptr;
}

const GroupState *State::group_of_room(const std::string &room_uuid) const {
  for (const auto &g : this->groups)
    for (const auto &m : g.members)
      if (m == room_uuid)
        return &g;
  return nullptr;
}

RoomView State::view(const std::string &chosen) const {
  RoomView v;
  v.favorites = this->favorites;
  v.favorites_more = this->favorites_more + this->inputs_more;
  v.list_short = v.favorites_more != 0 || this->favorites_gone || this->inputs_gone;
  v.not_found = this->room_not_found;
  const std::string &room_uuid = chosen == this->followed && !this->shown_as.empty() ? this->shown_as : chosen;
  const RoomState *r = this->room(room_uuid);
  const GroupState *g = this->group_of_room(room_uuid);
  if (r == nullptr || g == nullptr)
    return v;
  v.found = true;
  v.room = *r;
  v.group = *g;
  for (const auto &m : g->members) {
    const RoomState *member = this->room(m);
    v.members += member != nullptr && !member->hidden;
  }
  v.members += g->more;
  v.inputs = this->inputs_for(g->coordinator);
  const RoomState *lead = this->room(g->coordinator);
  v.coordinator_online = lead == nullptr || lead->online;
  return v;
}

const Favorite *State::favorite(const std::string &id) const {
  for (const auto &f : this->favorites)
    if (f.id == id)
      return &f;
  return nullptr;
}

std::vector<const Favorite *> State::favorites_for(const std::string &coordinator) const {
  std::vector<const Favorite *> out;
  const GroupState *g = this->group(coordinator);
  if (g == nullptr)
    return out;
  for (const auto &f : this->favorites)
    if (f.household_id == g->household_id)
      out.push_back(&f);
  return out;
}

bool State::input_online(const Input &input) const {
  const RoomState *r = this->room(input.uuid);
  return input.here && (r == nullptr || r->online);
}

std::vector<FavoriteRow> State::inputs_for(const std::string &coordinator) const {
  std::vector<FavoriteRow> out;
  const GroupState *g = this->group(coordinator);
  if (g == nullptr || this->inputs.empty())
    return out;
  const uint32_t household = system_hash(g->household_id);
  for (auto &row : this->all_inputs()) {
    if (row.input->household != household || !this->input_online(*row.input) || (row.tv && row.input->uuid != coordinator))
      continue;
    const std::string uri = row.uri();
    if (std::none_of(this->favorites.begin(), this->favorites.end(),
                     [&](const Favorite &f) { return f.uri == uri && f.household_id == g->household_id; }))
      out.push_back(std::move(row));
  }
  return out;
}

std::vector<FavoriteRow> State::all_inputs() const {
  std::vector<FavoriteRow> out;
  for (const auto &i : this->inputs) {
    if (i->line_in && i->connected)
      out.push_back({nullptr, i, false});
    if (i->tv)
      out.push_back({nullptr, i, true});
  }
  return out;
}

Eligibility State::eligibility(const std::string &room_uuid, const std::string &coordinator) const {
  Eligibility e;
  const RoomState *r = this->room(room_uuid);
  const GroupState *g = this->group(coordinator);
  if (r == nullptr || g == nullptr)
    return e;  // UNKNOWN, not listed
  if (std::find(g->members.begin(), g->members.end(), room_uuid) != g->members.end()) {
    e.reason = JoinReason::IN_GROUP;
    return e;
  }
  if (r->hidden) {
    e.reason = JoinReason::HIDDEN;
    return e;
  }
  e.listed = true;
  if (r->household_id != g->household_id) {
    const RoomState *c = this->room(coordinator);
    e.reason = JoinReason::OTHER_HOUSEHOLD;
    e.text = "Cannot group with " + (c != nullptr ? c->label : g->display_name);
    return e;
  }
  if (!r->online) {
    e.reason = JoinReason::OFFLINE;
    e.text = "Offline";
    return e;
  }
  e.can_join = true;
  e.reason = JoinReason::OK;
  return e;
}

void order_members(GroupState &g, const std::vector<RoomState> &rooms) {
  auto label = [&rooms](const std::string &uuid) -> std::string {
    for (const auto &r : rooms)
      if (r.uuid == uuid)
        return r.label;
    return uuid;
  };
  std::vector<std::string> rest;
  for (const auto &m : g.members)
    if (m != g.coordinator)
      rest.push_back(m);
  std::sort(rest.begin(), rest.end(), [&](const std::string &a, const std::string &b) {
    std::string la = label(a), lb = label(b);
    return la != lb ? la < lb : a < b;
  });
  g.members.clear();
  g.members.push_back(g.coordinator);
  g.members.insert(g.members.end(), rest.begin(), rest.end());
  g.display_name = label(g.coordinator);
  if (!rest.empty() || g.more > 0)
    g.display_name += " + " + std::to_string(rest.size() + g.more);
}

}  // namespace sonos_core
