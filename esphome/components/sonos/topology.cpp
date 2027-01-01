#include "topology.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "http.h"
#include "xml.h"

namespace sonos_core {

namespace {

// Every attribute that parse_zone_group_state() reads must be here.
const char *const KEPT_ATTRS[] = {"ID",        "Coordinator",  "UUID",    "ZoneName", "Location",
                                  "Invisible", "IsZoneBridge", "BootSeq", "SWGen",    nullptr};
// The same for RoomListReader.
const char *const READER_ATTRS[] = {"ID",        "Coordinator",  "UUID",    "ZoneName", "Location",      "Invisible",
                                    "IsZoneBridge", "BootSeq",   "SWGen",   "ChannelMapSet", "HTSatChanMapSet", nullptr};

constexpr size_t MAX_TAG = 4096;   // of a room list, escaped
constexpr size_t MAX_UUID = 63;    // a real one has 24 characters
constexpr size_t MAX_MEMBERS = 64;  // of one group in RoomListReader; a real one has 32 at most

std::string host_of(const std::string &location) {
  std::string host, path;
  uint16_t port;
  return parse_url(location, host, port, path) ? host : "";
}

// Drops the attributes that are not in `kept`, a list that ends with nullptr.
class AttrFilter {
 public:
  explicit AttrFilter(const char *const *kept) : kept_(kept) {}
  void operator()(std::string &piece) {
    this->out_.clear();
    for (char c : piece)
      this->add_(c);
    piece.swap(this->out_);
  }

 private:
  enum class State { TEXT, TAG, NAME, QUOTE, VALUE };

  // Collects an entity (&lt;), which can be split between two pieces.
  void add_(char c) {
    if ((c == '&' || c == '<') && !this->entity_.empty())
      this->flush_entity_();
    if (c == '&' || !this->entity_.empty()) {
      this->entity_ += c;
      if (c == ';' || this->entity_.size() > 10)
        this->flush_entity_();
      return;
    }
    this->token_(std::string(1, c));
  }
  void flush_entity_() {
    std::string e;
    e.swap(this->entity_);
    this->token_(e);
  }

  void token_(const std::string &t) {
    if (t == "<") {  // the end of the escaped value
      this->pass_();
      this->state_ = State::TEXT;
    }
    switch (this->state_) {
      case State::TEXT:
        this->out_ += t;
        if (t == "&lt;")
          this->state_ = State::TAG;
        return;
      case State::NAME:  // after a space in a tag: `held_` is the space and the name
        if (t == "=") {
          this->held_ += t;
          this->state_ = State::QUOTE;
          return;
        }
        if (t != " " && t != "\t" && t != "\r" && t != "\n" && t != "/" && t != "&gt;" && this->held_.size() < 64) {
          this->held_ += t;
          return;
        }
        this->pass_();
        this->state_ = State::TAG;
        break;
      case State::QUOTE:
        if (t == "&quot;" || t == "\"" || t == "&apos;" || t == "'") {
          const std::string name = this->held_.substr(1, this->held_.size() - 2);
          this->keep_ = false;
          for (const char *const *k = this->kept_; *k != nullptr; k++)
            this->keep_ |= name == *k;
          if (this->keep_)
            this->out_ += this->held_ + t;
          this->held_.clear();
          this->quote_ = t;
          this->state_ = State::VALUE;
          return;
        }
        this->pass_();
        this->state_ = State::TAG;
        break;
      case State::VALUE:
        if (this->keep_)
          this->out_ += t;
        if (t == this->quote_)
          this->state_ = State::TAG;
        return;
      case State::TAG:
        break;
    }
    // In a tag, outside an attribute.
    if (t == " " || t == "\t" || t == "\r" || t == "\n") {
      this->held_ = t;
      this->state_ = State::NAME;
      return;
    }
    this->out_ += t;
    if (t == "&gt;")
      this->state_ = State::TEXT;
  }
  void pass_() {
    this->out_ += this->held_;
    this->held_.clear();
  }

  const char *const *kept_;
  State state_ = State::TEXT;
  std::string out_, entity_, held_, quote_;
  bool keep_ = false;
};

}  // namespace

BodyFilter zone_group_filter() { return AttrFilter(KEPT_ATTRS); }

BodyFilter attr_filter(const char *const *kept) { return AttrFilter(kept); }

RoomListReader::RoomListReader(Options options) : options_(std::move(options)) {}

BodyFilter RoomListReader::filter(std::shared_ptr<RoomListReader> reader) {
  return [reader, drop = AttrFilter(READER_ATTRS)](std::string &piece) mutable {
    drop(piece);
    reader->add_(piece);
    if (reader->in_list_)
      piece.clear();
  };
}

void RoomListReader::add_(const std::string &piece) {
  static const std::string OPEN = "&lt;", CLOSE = "&gt;";
  if (this->complete_)
    return;
  this->text_ += piece;
  size_t at = 0;
  while (!this->complete_) {
    const size_t open = this->text_.find(OPEN, at);
    if (open == std::string::npos) {
      // The start of an entity can be at the end.
      at = std::max(at, this->text_.size() - std::min(this->text_.size(), OPEN.size() - 1));
      break;
    }
    const size_t close = this->text_.find(CLOSE, open);
    at = open;
    if (close == std::string::npos)
      break;
    this->tag_(xml_unescape(std::string_view(this->text_).substr(open, close + CLOSE.size() - open)));
    at = close + CLOSE.size();
  }
  this->text_.erase(0, at);
  if (this->text_.size() > MAX_TAG)
    this->text_.clear();
}

void RoomListReader::tag_(std::string tag) {
  if (tag == "</ZoneGroups>") {
    this->complete_ = this->in_list_;
  } else if (tag == "</ZoneGroup>") {
    this->end_group_();
  } else if (tag == "</ZoneGroupMember>") {
    this->end_member_();
  }
  if (tag.compare(0, 2, "</") == 0 || tag.size() < 3)
    return;
  const bool alone = tag[tag.size() - 2] == '/';
  if (!alone)
    tag.insert(tag.size() - 1, "/");
  XmlElement el;
  size_t from = 0;
  if (!xml_next_child(tag, el, from))
    return;
  if (el.name == "ZoneGroups") {
    this->in_list_ = true;
    this->complete_ = alone;
  } else if (el.name == "ZoneGroup") {
    this->group_ = Group{};
    this->group_.id = el.attr("ID");
    this->group_.coordinator = el.attr("Coordinator");
    this->rooms_.clear();
    this->host_.clear();
    this->map_.clear();
  } else if (el.name == "ZoneGroupMember") {
    Room &r = this->room_;
    r = Room{};
    r.uuid = el.attr("UUID");
    r.name = el.attr("ZoneName");
    r.ip = host_of(el.attr("Location"));
    r.group_id = this->group_.id;
    r.coordinator = this->group_.coordinator;
    r.boot_seq = el.attr("BootSeq");
    this->visible_ = el.attr("Invisible") != "1" && el.attr("IsZoneBridge") != "1";
    this->map_of_room_ = el.attr("ChannelMapSet") + ";" + el.attr("HTSatChanMapSet");
    this->has_room_ = false;
    if (this->list.type == 0)
      this->list.type = atoi(el.attr("SWGen").c_str());
    if (alone)
      this->end_member_();
  } else if (el.name == "Satellite") {
    const std::string uuid = el.attr("UUID");
    this->has_room_ |= !uuid.empty() && uuid == this->options_.room;
    if (this->options_.each)
      this->options_.each(Room{uuid, "", "", "", "", "", {}}, false);
  }
}

void RoomListReader::end_member_() {
  Room &r = this->room_;
  const std::string &want = this->options_.room;
  if (r.uuid.empty() || r.uuid.size() > MAX_UUID)
    return;
  if (this->options_.each)
    this->options_.each(r, this->visible_);
  const bool mapped = !want.empty() && this->map_of_room_.find(want + ":") != std::string::npos;
  if (!this->visible_) {
    // The room is bonded to another one, and its own map says to which.
    if (r.uuid == want)
      this->map_ += ";" + this->map_of_room_;
    return;
  }
  this->visible_rooms++;
  if (want.empty())
    return;
  if (r.uuid == want || this->has_room_)
    this->host_ = r.uuid;
  else if (mapped)
    this->map_ += ";" + r.uuid + ":";
  const bool needed = r.uuid == want || this->has_room_ || mapped || r.uuid == this->group_.coordinator;
  if (!needed && (this->options_.few || this->rooms_.size() >= MAX_MEMBERS)) {
    if (!this->options_.hidden || !this->options_.hidden(r.uuid))
      this->group_.more++;
    return;
  }
  this->rooms_.push_back(std::move(r));
}

void RoomListReader::end_group_() {
  if (this->options_.room.empty())
    return;
  // The visible one of the rooms in the map. More than one, or none: not clear.
  if (this->host_.empty() && !this->map_.empty()) {
    int found = 0;
    for (const auto &r : this->rooms_)
      if (this->map_.find(r.uuid + ":") != std::string::npos) {
        this->host_ = r.uuid;
        found++;
      }
    if (found != 1)
      this->host_.clear();
  }
  if (!this->host_.empty()) {
    this->host = this->host_;
    for (const auto &r : this->rooms_) {
      if (r.uuid == this->group_.coordinator)
        this->group_.members.insert(this->group_.members.begin(), r.uuid);
      else
        this->group_.members.push_back(r.uuid);
    }
    this->list.rooms = std::move(this->rooms_);
    this->list.groups.assign(1, std::move(this->group_));
  }
  this->rooms_.clear();
  this->host_.clear();
}

const Room *Topology::room(const std::string &uuid) const {
  for (const auto &r : this->rooms)
    if (r.uuid == uuid)
      return &r;
  return nullptr;
}

const Group *Topology::group_of(const std::string &uuid) const {
  for (const auto &g : this->groups)
    for (const auto &m : g.members)
      if (m == uuid)
        return &g;
  return nullptr;
}

bool parse_zone_group_state(const std::string &xml, Topology &out) {
  out = Topology{};
  XmlElement groups_el;
  if (!xml_first(xml, "ZoneGroups", groups_el))
    return false;
  XmlElement zg, m;
  for (size_t at = 0; xml_next_child(groups_el.inner, zg, at);) {
    if (zg.name != "ZoneGroup")
      continue;
    Group group;
    group.id = zg.attr("ID");
    group.coordinator = zg.attr("Coordinator");
    for (size_t in_group = 0; xml_next_child(zg.inner, m, in_group);) {
      if (m.name != "ZoneGroupMember")
        continue;
      Room room;
      room.uuid = m.attr("UUID");
      room.name = m.attr("ZoneName");
      room.group_id = group.id;
      room.coordinator = group.coordinator;
      room.boot_seq = m.attr("BootSeq");
      room.ip = host_of(m.attr("Location"));
      if (out.type == 0)
        out.type = atoi(m.attr("SWGen").c_str());
      for (const auto &sat : xml_children(m.inner)) {
        if (sat.name == "Satellite") {
          room.satellites.push_back(sat.attr("UUID"));
          out.hidden.push_back(sat.attr("UUID"));
        }
      }
      if (m.attr("Invisible") == "1" || m.attr("IsZoneBridge") == "1") {
        out.hidden.push_back(room.uuid);
        continue;
      }
      if (room.uuid == group.coordinator)
        group.members.insert(group.members.begin(), room.uuid);
      else
        group.members.push_back(room.uuid);
      out.rooms.push_back(std::move(room));
    }
    if (!group.members.empty())
      out.groups.push_back(std::move(group));
  }
  return true;
}

}  // namespace sonos_core
