// The line-in and TV inputs of the speakers, and the part of the Controller
// that keeps them.
#include "inputs.h"

#include <algorithm>
#include <memory>
#include <set>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "clock.h"
#include "controller.h"
#include "memory.h"
#include "xml.h"

namespace sonos_core {

namespace {

constexpr size_t MAX_SPEAKERS = 64;          // that are asked: two systems of 32 rooms
constexpr size_t MAX_TEXT = 256;             // of a tag or a value, in bytes
constexpr int CHECK_MS = 6 * 3600000;        // a speaker that answered is asked again
constexpr int RETRY_MS[] = {60000, 300000, 1800000};  // one that did not; the last one again and again
constexpr int SILENCE_GAP_MS = 20000;        // after one that did not answer: a command waits for it too
constexpr int TELL_MS = 5000;                // a round of questions gives one change in this time
constexpr size_t ENTRY = 512;                // an Input with its texts

uint32_t ip_number(const std::string &ip) {
  in_addr a{};
  return inet_pton(AF_INET, ip.c_str(), &a) == 1 ? static_cast<uint32_t>(a.s_addr) : 0;
}

std::string ip_text(uint32_t ip) {
  in_addr a{};
  a.s_addr = ip;
  char out[INET_ADDRSTRLEN];
  return inet_ntop(AF_INET, &a, out, sizeof(out)) != nullptr ? out : "";
}

bool starts(const std::string &s, const char *with) { return s.rfind(with, 0) == 0; }

}  // namespace

// ---- The device description ----

void InputsReader::add(const std::string &piece) {
  for (char c : piece) {
    if (c == '<') {
      this->in_tag_ = true;
      this->tag_.clear();
    } else if (this->in_tag_ && c == '>') {
      this->in_tag_ = false;
      this->end_tag_();
      this->text_.clear();
    } else {
      std::string &to = this->in_tag_ ? this->tag_ : this->text_;
      if (to.size() < MAX_TEXT)
        to += c;
    }
  }
}

void InputsReader::end_tag_() {
  std::string name = this->tag_.substr(0, this->tag_.find_first_of(" \t\r\n"));
  const bool closes = name[0] == '/';
  const size_t colon = name.find(':');
  name.erase(0, colon != std::string::npos ? colon + 1 : closes ? 1 : 0);
  if (name == "deviceList") {
    this->in_list_ = !closes;
  } else if (closes && name == "root") {
    this->complete_ = true;
  } else if (closes && name == "serviceType") {
    const std::string &t = this->text_;
    this->found.line_in |= t.find(":service:AudioIn:") != std::string::npos;
    this->found.tv |= t.find(":service:HTControl:") != std::string::npos;
  } else if (closes && !this->in_list_) {
    // The devices in the list have names of their own.
    const std::string text = xml_unescape(this->text_);
    if (name == "UDN" && this->found.uuid.empty())
      this->found.uuid = starts(text, "uuid:") ? text.substr(5) : text;
    else if (name == "roomName" && this->found.room.empty())
      this->found.room = text;
  }
}

bool read_inputs(const std::string &ip, InputsFound &out, std::string *error) {
  auto reader = std::make_shared<InputsReader>();
  HttpResponse resp;
  if (!http_request(ip, 1400, "GET", "/xml/device_description.xml", {}, "", resp, INPUT_TIMEOUT_MS, error,
                    [reader](std::string &piece) {
                      reader->add(piece);
                      piece.clear();
                    }))
    return false;
  if (resp.status != 200 || !reader->complete() || reader->found.uuid.empty()) {
    if (error != nullptr)
      *error = resp.status != 200 ? "HTTP " + std::to_string(resp.status) : "bad device description";
    return false;
  }
  out = std::move(reader->found);
  return true;
}

// ---- The controller: any thread ----

void Controller::play_input_(const std::string &c, const std::string &id) {
  this->enqueue_({"PlayInput", c, [this, c, id](std::string &e) {
                    std::string speaker;
                    {
                      std::lock_guard<std::mutex> g(this->lock_);
                      for (const auto &row : this->state_.inputs_for(c))
                        if (row.uri() == id)
                          speaker = row.input->uuid;
                    }
                    if (speaker.empty()) {
                      e = "this group cannot play that input now";
                      return false;
                    }
                    if (sonos_core::play_input(this->ip_of_(c), id, &e))
                      return true;
                    // Perhaps its speaker is gone, or has no input any more.
                    if (InputCheck *check = this->input_check_(system_hash(speaker)))
                      check->due = now_ms();
                    return false;
                  }});
}

// ---- Worker thread ----

InputCheck *Controller::input_check_(uint32_t uuid) {
  auto c = std::find_if(this->input_checks_.begin(), this->input_checks_.end(),
                        [uuid](const InputCheck &x) { return x.uuid == uuid; });
  return c == this->input_checks_.end() ? nullptr : &*c;
}

std::shared_ptr<const Input> Controller::input_(uint32_t uuid) const {
  for (const auto &i : this->state_.inputs)
    if (system_hash(i->uuid) == uuid)
      return i;
  return nullptr;
}

// Only what differs counts as a change.
void Controller::put_input_(const Input &input) {
  auto &all = this->state_.inputs;
  auto old = std::find_if(all.begin(), all.end(), [&](const auto &i) { return i->uuid == input.uuid; });
  if (old != all.end() && **old == input)
    return;
  auto entry = std::make_shared<const Input>(input);
  std::lock_guard<std::mutex> g(this->lock_);
  if (old != all.end())
    all.erase(old);
  all.insert(std::upper_bound(all.begin(), all.end(), entry,
                              [](const auto &a, const auto &b) {
                                return a->room != b->room ? a->room < b->room : a->uuid < b->uuid;
                              }),
             std::move(entry));
  this->input_changed_();
}

void Controller::drop_input_(uint32_t uuid) {
  auto &all = this->state_.inputs;
  auto old = std::find_if(all.begin(), all.end(), [&](const auto &i) { return system_hash(i->uuid) == uuid; });
  if (old == all.end())
    return;
  std::lock_guard<std::mutex> g(this->lock_);
  all.erase(old);
  this->input_changed_();
}

void Controller::input_changed_() {
  if (this->inputs_changed_ == 0)
    this->inputs_changed_ = now_ms();
}

void Controller::input_here_(InputCheck &check) {
  const auto old = this->input_(check.uuid);
  // The rooms of a device that follows all of them say it themselves.
  const bool here = check.listed && (!check.silent || !this->following_);
  if (old == nullptr || old->here == here)
    return;
  Input next = *old;
  next.here = here;
  this->put_input_(next);
}

void Controller::list_input_player_(const Room &r, bool visible) {
  auto &seen = this->seen_list_;
  const uint32_t uuid = system_hash(r.uuid);
  // The others are of no interest, and a list can have many of them.
  if (visible ? seen.players.size() < 2 * MAX_SPEAKERS : this->input_check_(uuid) != nullptr)
    seen.players.push_back({uuid, system_hash(r.boot_seq), ip_number(r.ip), visible});
  if (!visible || r.name.empty())
    return;
  const auto known = this->input_(uuid);
  std::string room;
  if (known != nullptr && (room = input_name(r.name)) != known->room)
    seen.renamed.emplace_back(uuid, std::move(room));
}

// A complete room list that is in use. The one of a device that follows one
// room was looked at while it arrived.
void Controller::list_inputs_(const std::string &household, const Topology &list) {
  auto &seen = this->seen_list_;
  if (!this->following_) {
    seen.players.clear();
    seen.renamed.clear();
    for (const auto &r : list.rooms)
      this->list_input_player_(r, true);
    for (const auto &u : list.hidden)
      this->list_input_player_(Room{u, "", "", "", "", "", {}}, false);
  }
  const uint32_t hh = system_hash(household);
  const int64_t now = now_ms();
  auto listed = [&seen](uint32_t uuid) {
    return std::any_of(seen.players.begin(), seen.players.end(), [uuid](const ListedPlayer &p) { return p.uuid == uuid; });
  };
  for (InputCheck &c : this->input_checks_) {
    if (c.household != hh || !c.listed || listed(c.uuid))
      continue;
    // A speaker without power leaves the list. What it has stays for a while.
    c.listed = false;
    c.due = now + CHECK_MS;
    this->input_here_(c);
  }
  for (const ListedPlayer &p : seen.players) {
    InputCheck *c = this->input_check_(p.uuid);
    bool ask = true;
    if (!p.visible) {  // a part of another room now
      this->forget_input_(p.uuid);
      continue;
    }
    if (p.ip == 0)
      continue;
    if (c == nullptr) {
      if (this->input_checks_.size() >= MAX_SPEAKERS)
        continue;
      this->input_checks_.emplace_back();
      c = &this->input_checks_.back();
      c->uuid = p.uuid;
      c->due = now;
    } else if (c->household != hh || c->boot != p.boot || c->ip != p.ip || !c->listed) {
      c->due = now;
      c->tries = 0;
      c->silent &= c->listed;
    } else {
      ask = false;
    }
    // Half of an answer from before the change is of no use.
    if (ask && this->input_found_ != nullptr && system_hash(this->input_found_->uuid) == p.uuid)
      this->input_found_.reset();
    if (c->household != hh)
      this->drop_input_(p.uuid);  // it is in another system now
    c->household = hh;
    c->boot = p.boot;
    c->ip = p.ip;
    c->listed = true;
    this->input_here_(*c);
  }
  for (auto &name : seen.renamed) {
    const auto old = this->input_(name.first);
    if (old == nullptr)
      continue;
    Input next = *old;
    next.room = std::move(name.second);
    this->put_input_(next);
  }
  seen.players = {};
  seen.renamed = {};
}

void Controller::forget_input_(uint32_t uuid) {
  this->input_checks_.erase(std::remove_if(this->input_checks_.begin(), this->input_checks_.end(),
                                           [uuid](const InputCheck &c) { return c.uuid == uuid; }),
                            this->input_checks_.end());
  this->drop_input_(uuid);
  this->count_inputs_left_out_();
}

// It said that it is there: a silent one is asked at once. One that is in no
// room list is not asked, and its `due` is the time to forget it.
void Controller::input_speaker_answers_(const std::string &ip) {
  if (this->input_checks_.empty())
    return;
  const uint32_t number = ip_number(ip);
  for (InputCheck &c : this->input_checks_)
    if (c.listed && c.silent && c.ip == number)
      c.due = std::min(c.due, now_ms());
}

// Any device can say goodbye for a speaker, so it is asked again soon.
void Controller::input_speaker_left_(const std::string &uuid) {
  InputCheck *c = this->input_check_(system_hash(uuid));
  if (c == nullptr || c->silent)
    return;
  c->silent = true;
  c->tries = 1;
  if (c->listed)
    c->due = now_ms() + RETRY_MS[0];
  this->input_here_(*c);
}

// One request at most, for the speaker that waits longest. The name of a
// line-in is asked right after the description.
void Controller::read_input_part_() {
  const int64_t now = now_ms();
  if (this->following_ && this->room_.empty())
    return;  // nobody can play one
  if (this->input_found_ != nullptr) {
    this->read_input_name_();
    return;
  }
  if (std::none_of(this->input_checks_.begin(), this->input_checks_.end(),
                   [now](const InputCheck &c) { return c.due <= now; }))
    return;
  InputCheck *next = nullptr;
  std::vector<uint32_t> gone;
  std::set<std::string> offline;
  if (!this->following_)
    offline = this->offline_ips_();
  for (InputCheck &c : this->input_checks_) {
    if (c.due > now || (c.silent && now < this->input_gap_))
      continue;
    if (!c.listed)
      gone.push_back(c.uuid);
    else if ((offline.empty() || !offline.count(ip_text(c.ip))) && (next == nullptr || c.due < next->due))
      next = &c;
  }
  if (next != nullptr && gone.empty()) {
    const std::string ip = ip_text(next->ip);
    const uint32_t uuid = next->uuid;
    InputsFound found;
    std::string err;
    const bool ok = read_inputs(ip, found, &err);
    if (!ok || system_hash(found.uuid) != uuid) {
      this->input_failed_(uuid, ok ? "another speaker is at this address" : err);
      return;
    }
    if (!found.line_in && !found.tv) {
      this->input_read_(uuid, nullptr);
      return;
    }
    this->input_found_ = std::make_unique<Input>();
    Input &i = *this->input_found_;
    i.uuid = std::move(found.uuid);
    i.room = input_name(found.room);
    i.household = next->household;
    i.line_in = found.line_in;
    i.tv = found.tv;
    if (!found.line_in)
      this->input_read_(uuid, std::move(this->input_found_));
  }
  for (uint32_t uuid : gone)
    this->forget_input_(uuid);
}

void Controller::read_input_name_() {
  std::unique_ptr<Input> input = std::move(this->input_found_);
  const uint32_t uuid = system_hash(input->uuid);
  const InputCheck *c = this->input_check_(uuid);
  if (c == nullptr || !c->listed)
    return;
  const std::string ip = ip_text(c->ip);
  std::string name, err;
  if (get_line_in_name(ip, name, &err)) {
    input->name = input_name(name);
  } else if (this->silent_ips_.count(ip)) {
    this->input_failed_(uuid, err);
    return;
  } else if (const auto old = this->input_(uuid)) {
    input->name = old->name;
  }
  this->input_read_(uuid, std::move(input));
}

// It did not answer, or its answer was no good: what is known stays.
void Controller::input_failed_(uint32_t uuid, const std::string &why) {
  InputCheck *c = this->input_check_(uuid);
  if (c == nullptr)
    return;
  const std::string ip = ip_text(c->ip);
  c->silent = this->silent_ips_.count(ip) != 0;
  if (c->silent)
    this->input_gap_ = now_ms() + SILENCE_GAP_MS;
  const size_t last = sizeof(RETRY_MS) / sizeof(RETRY_MS[0]) - 1;
  c->due = now_ms() + RETRY_MS[std::min<size_t>(c->tries, last)];
  c->tries = std::min<size_t>(c->tries, last) + 1;
  if (c->tries == 1)
    this->log_(LogLevel::WARN, "Inputs of %s: %s", ip.c_str(), why.c_str());
  this->input_here_(*c);
}

// The speaker said what it has; nullptr: no input.
void Controller::input_read_(uint32_t uuid, std::unique_ptr<Input> input) {
  InputCheck *c = this->input_check_(uuid);
  if (c == nullptr)
    return;
  c->silent = c->left_out = c->refused = false;
  c->tries = 0;
  c->due = now_ms() + CHECK_MS;
  c->has_input = input != nullptr;
  if (input == nullptr) {
    this->drop_input_(uuid);
    this->count_inputs_left_out_();
    return;
  }
  const auto old = this->input_(uuid);
  const size_t spare = this->given_up_ >= GiveUp::FAVORITES ? RamLimits::FREE : 0;
  if (old == nullptr && !memory_free(ENTRY, 2048 + spare)) {
    // Not worth the pictures: later. take_back_() asks at once.
    c->left_out = true;
    c->due = now_ms() + RETRY_MS[1];
    this->count_inputs_left_out_();
    return;
  }
  // Without its events nothing takes back what it said about the cable.
  input->connected =
      old == nullptr || old->connected || !this->gena_.is_subscribed(ip_text(c->ip), Service::AUDIO_IN);
  this->put_input_(*input);
  this->count_inputs_left_out_();
}

void Controller::count_inputs_left_out_() {
  int more = 0;
  for (const InputCheck &c : this->input_checks_)
    more += c.left_out;
  std::lock_guard<std::mutex> g(this->lock_);
  if (more == this->state_.inputs_more)
    return;
  this->state_.inputs_more = more;
  this->input_changed_();
}

// Lock held. The RAM of the list, for the favorites that fit. The speakers that
// are known to have an input are asked again.
bool Controller::give_up_inputs_() {
  if (this->state_.inputs.empty())
    return false;
  this->state_.inputs = {};
  this->state_.inputs_gone = true;
  this->state_.inputs_more = 0;
  this->ask_inputs_again_(false);
  this->input_changed_();
  return true;
}

void Controller::ask_inputs_again_(bool only_left_out) {
  for (InputCheck &c : this->input_checks_)
    if (only_left_out ? c.left_out : c.has_input)
      c.due = now_ms();
}

void Controller::input_event_(const GenaEvent &ev) {
  const InputCheck *c = nullptr;
  for (const InputCheck &x : this->input_checks_)
    if (x.ip == ip_number(ev.ip) && x.listed)
      c = &x;
  const auto old = c != nullptr ? this->input_(c->uuid) : nullptr;
  if (old == nullptr)
    return;
  Input next = *old;
  const std::string name = ev.property("AudioInputName"), connected = ev.property("LineInConnected");
  if (!name.empty())
    next.name = input_name(name);
  if (!connected.empty())
    next.connected = connected != "0";
  this->put_input_(next);
}

// Whether the speaker said no: then the next read of its inputs tries again.
bool Controller::refused_input_events_(const std::string &ip, Service service) {
  if (service != Service::AUDIO_IN || this->silent_ips_.count(ip))
    return false;
  for (InputCheck &c : this->input_checks_)
    if (c.ip == ip_number(ip))
      c.refused = true;
  return true;
}

// The addresses of the rooms that are followed and have a line-in.
std::vector<std::string> Controller::input_event_ips_() const {
  std::vector<std::string> out;
  if (this->state_.inputs.empty())
    return out;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms) {
      const uint32_t uuid = system_hash(r.uuid);
      const auto input = this->input_(uuid);
      if (r.ip.empty() || input == nullptr || !input->line_in)
        continue;
      if (std::any_of(this->input_checks_.begin(), this->input_checks_.end(),
                      [uuid](const InputCheck &c) { return c.uuid == uuid && c.listed && !c.refused; }))
        out.push_back(r.ip);
    }
  return out;
}

// A line-in that said "not connected" is offered again when nothing would tell
// that the cable is back: its room is not followed now, or it takes no
// subscription.
void Controller::check_inputs_cable_() {
  for (const InputCheck &c : this->input_checks_) {
    const auto old = this->input_(c.uuid);
    if (old == nullptr || old->connected)
      continue;
    const std::string ip = ip_text(c.ip);
    const auto follow = this->input_event_ips_();
    if (this->gena_.is_subscribed(ip, Service::AUDIO_IN) || std::find(follow.begin(), follow.end(), ip) != follow.end())
      continue;
    Input next = *old;
    next.connected = true;
    this->put_input_(next);
    return;  // the others in the next step
  }
}

// Whether the inputs that were given up are all read again, or counted.
void Controller::check_inputs_gone_() {
  if (!this->state_.inputs_gone ||
      std::any_of(this->input_checks_.begin(), this->input_checks_.end(), [this](const InputCheck &c) {
        return c.has_input && !c.left_out && this->input_(c.uuid) == nullptr;
      }))
    return;
  std::lock_guard<std::mutex> g(this->lock_);
  this->state_.inputs_gone = false;
  this->input_changed_();
}

void Controller::tend_inputs_() {
  // A system that is off or gone takes its inputs with it. A new room to
  // follow does not.
  std::vector<uint32_t> gone;
  for (const InputCheck &c : this->input_checks_)
    if (std::none_of(this->systems_.begin(), this->systems_.end(), [&](const SonosSystem &s) {
          return s.on && !s.household.empty() && system_hash(s.household) == c.household;
        }))
      gone.push_back(c.uuid);
  for (uint32_t uuid : gone)
    this->forget_input_(uuid);
  this->check_inputs_cable_();
  this->check_inputs_gone_();
  if (this->inputs_changed_ == 0)
    return;
  const int64_t now = now_ms();
  const bool round = this->input_found_ != nullptr ||
                     std::any_of(this->input_checks_.begin(), this->input_checks_.end(),
                                 [now](const InputCheck &c) { return c.due <= now; });
  if (round && now - this->inputs_changed_ < TELL_MS)
    return;
  this->inputs_changed_ = 0;
  this->sync_ = true;  // the events of a line-in
  std::lock_guard<std::mutex> g(this->lock_);
  for (auto &gs : this->state_.groups) {
    const std::string favorite = gs.playing_favorite, station = gs.station;
    this->derive_group_(gs, this->raw_[gs.coordinator]);
    if (gs.playing_favorite != favorite || gs.station != station)
      this->note_(Change::GROUP, gs.coordinator);
  }
  this->note_(Change::FAVORITES, "");
}

// Lock held. Marks the input that plays, and gives it its name.
void Controller::derive_input_(GroupState &g) {
  if (g.source != Source::LINE_IN && g.source != Source::TV)
    return;
  const uint32_t household = system_hash(g.household_id);
  for (const auto &i : this->state_.inputs) {
    const bool tv = g.source == Source::TV;
    if (i->household != household || !(tv ? i->tv : i->line_in) || i->uri(tv) != g.av_transport_uri)
      continue;
    const FavoriteRow row{nullptr, i, tv};
    if (g.playing_favorite.empty())
      g.playing_favorite = row.id();
    if (!tv)
      g.station = row.title();
  }
}

}  // namespace sonos_core
