#include "sonos_component.h"

#include "esphome/components/network/util.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <cstring>

#include "discovery.h"

namespace esphome::sonos {

static const char *const TAG = "sonos";

namespace core = ::sonos_core;

namespace {

// Fills now-playing fields from the track and the source (radio station or
// queue) metadata.
void apply_track(GroupState &gs, const core::DidlItem &track, const core::DidlItem &source) {
  gs.title = track.title;
  gs.artist = track.creator;
  gs.album = track.album;
  gs.album_art = !track.album_art.empty() ? track.album_art : source.album_art;
  gs.station = source.title;
  // Radio: the track title is often the stream file name, and the song is in
  // streamContent ("Artist - Title").
  if (!track.stream_content.empty()) {
    gs.title = track.stream_content;
    gs.artist.clear();
  } else if (gs.title.empty() || (track.creator.empty() && !source.title.empty() && track.uri.empty())) {
    gs.title = source.title;
  }
}

core::DidlItem first_didl(const std::string &didl) {
  if (didl.empty() || didl == "NOT_IMPLEMENTED")
    return {};
  auto items = core::parse_didl(didl);
  return items.empty() ? core::DidlItem{} : items.front();
}

}  // namespace

void SonosComponent::setup() {
#ifdef USE_ESP32
  if (xTaskCreate(&SonosComponent::task_trampoline, "sonos", this->task_stack_size_, this, 3, &this->task_) != pdPASS) {
    ESP_LOGE(TAG, "Could not start the worker task");
    this->mark_failed();
  }
#endif
}

void SonosComponent::loop() {
  uint32_t v = this->version();
  if (v != this->notified_version_) {
    this->notified_version_ = v;
    for (auto &cb : this->update_callbacks_)
      cb();
  }
}

void SonosComponent::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Sonos:\n"
                "  Discovery interval: %" PRIu32 " s\n"
                "  Event port: %u\n"
                "  Poll interval: %" PRIu32 " s\n"
                "  Task stack: %" PRIu32 " bytes",
                this->discovery_interval_ms_ / 1000, this->event_port_, this->poll_interval_ms_ / 1000,
                this->task_stack_size_);
}

void SonosComponent::enqueue(std::function<void()> fn) {
  std::lock_guard<std::mutex> g(this->lock_);
  this->queue_.push_back(std::move(fn));
}

Snapshot SonosComponent::snapshot() {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_;
}

uint32_t SonosComponent::version() {
  std::lock_guard<std::mutex> g(this->lock_);
  return this->state_.version;
}

void SonosComponent::changed_() { this->state_.version++; }  // lock held by the caller

void SonosComponent::task_trampoline(void *arg) {
  static_cast<SonosComponent *>(arg)->task_main_();
#ifdef USE_ESP32
  vTaskDelete(nullptr);
#endif
}

void SonosComponent::task_main_() {
  while (!network::is_connected())
    delay(500);
  for (const auto &addr : network::get_ip_addresses()) {
    char buf[network::IP_ADDRESS_BUFFER_SIZE];
    addr.str_to(buf);
    if (addr.is_ip4() && strcmp(buf, "0.0.0.0") != 0) {
      this->gena_.set_callback_host(buf);
      ESP_LOGI(TAG, "Event callback address %s", buf);
      break;
    }
  }
  if (!this->gena_.start(this->event_port_))
    ESP_LOGE(TAG, "Could not open the event server on port %u; state is polled", this->event_port_);
  else
    ESP_LOGI(TAG, "Event server on port %u", this->gena_.port());

  uint32_t last_discovery = 0;
  uint32_t last_poll = millis();
  uint32_t last_resubscribe = millis();
  bool first = true;
  while (true) {
    if (!network::is_connected()) {
      delay(1000);
      continue;
    }
    uint32_t now = millis();
    if (first || this->household_ip_.empty() || now - last_discovery >= this->discovery_interval_ms_) {
      this->discover_();
      this->sync_subscriptions_();
      this->log_state_();
      last_discovery = millis();
      first = false;
    }

    while (true) {
      std::function<void()> fn;
      {
        std::lock_guard<std::mutex> g(this->lock_);
        if (this->queue_.empty())
          break;
        fn = std::move(this->queue_.front());
        this->queue_.pop_front();
      }
      fn();
    }

    this->gena_.poll(
        200, [this](const core::GenaEvent &ev) { this->handle_event_(ev); },
        [this](const std::string &ip, core::Service svc) {
          ESP_LOGW(TAG, "Lost the %s subscription on %s; polling", core::service_info(svc).name, ip.c_str());
          std::string coord = this->coordinator_of_ip_(ip);
          std::lock_guard<std::mutex> g(this->lock_);
          auto it = this->state_.group_state.find(coord);
          if (it != this->state_.group_state.end())
            it->second.subscribed = false;
        });

    if (millis() - last_poll >= this->poll_interval_ms_) {
      this->poll_unsubscribed_();
      last_poll = millis();
    }
    if (millis() - last_resubscribe >= 60000) {
      this->sync_subscriptions_();  // try again for failed subscriptions
      last_resubscribe = millis();
    }
  }
}

void SonosComponent::discover_() {
  std::string err;
  uint32_t t0 = millis();
  auto players = core::mdns_discover(2000, &err);
  const char *how = "mDNS";
  if (players.empty()) {
    players = core::ssdp_discover(2000, &err);
    how = "SSDP";
  }
  ESP_LOGI(TAG, "Discovery: %u players by %s in %" PRIu32 " ms%s%s", (unsigned) players.size(), how, millis() - t0,
           err.empty() ? "" : ", ", err.c_str());
  if (players.empty())
    return;

  std::map<std::string, std::string> found;  // household -> ip
  for (const auto &p : players) {
    std::string hh = p.household;
    if (hh.empty() && !p.uuid.empty()) {
      auto it = this->household_of_uuid_.find(p.uuid);
      if (it != this->household_of_uuid_.end())
        hh = it->second;
    }
    if (hh.empty()) {
      if (!core::get_household_id(p.ip, hh, &err)) {
        ESP_LOGW(TAG, "%s: %s", p.ip.c_str(), err.c_str());
        continue;
      }
    }
    if (!p.uuid.empty())
      this->household_of_uuid_[p.uuid] = hh;
    // Keep the speaker used before, if it is still there.
    auto prev = this->household_ip_.find(hh);
    if (prev != this->household_ip_.end() && prev->second == p.ip)
      found[hh] = p.ip;
    else if (!found.count(hh))
      found[hh] = p.ip;
  }
  this->household_ip_ = found;
  for (const auto &kv : this->household_ip_)
    this->read_household_(kv.first, kv.second);
}

void SonosComponent::read_household_(const std::string &household, const std::string &ip) {
  this->refresh_topology_(household, ip);
  this->read_favorites_(household, ip);
  this->read_alarms_(household, ip);
  auto topo = this->topology_.find(household);
  if (topo == this->topology_.end())
    return;
  for (const auto &g : topo->second.groups) {
    const core::Room *c = topo->second.room(g.coordinator);
    if (c != nullptr)
      this->read_group_(c->uuid, c->ip);
  }
}

void SonosComponent::refresh_topology_(const std::string &household, const std::string &ip) {
  core::Topology topo;
  std::string err;
  if (!core::get_zone_group_state(ip, topo, &err)) {
    ESP_LOGW(TAG, "Topology from %s: %s", ip.c_str(), err.c_str());
    return;
  }
  this->topology_[household] = topo;
  for (const auto &r : topo.rooms)
    this->household_of_uuid_[r.uuid] = household;

  // Room volumes for the group editor.
  std::map<std::string, std::pair<int, bool>> volumes;
  for (const auto &r : topo.rooms) {
    int vol = -1;
    bool mute = false;
    core::get_volume(r.ip, vol, nullptr);
    core::get_mute(r.ip, mute, nullptr);
    volumes[r.uuid] = {vol, mute};
  }

  std::lock_guard<std::mutex> g(this->lock_);
  this->state_.rooms.clear();
  this->state_.groups.clear();
  for (const auto &hk : this->topology_) {
    for (const auto &r : hk.second.rooms) {
      RoomInfo info;
      info.room = r;
      info.household = hk.first;
      auto v = volumes.find(r.uuid);
      if (v != volumes.end()) {
        info.volume = v->second.first;
        info.mute = v->second.second;
      }
      this->state_.rooms.push_back(std::move(info));
    }
    for (const auto &gr : hk.second.groups)
      this->state_.groups.push_back(gr);
  }
  // Drop the state of groups that no longer exist.
  for (auto it = this->state_.group_state.begin(); it != this->state_.group_state.end();) {
    bool exists = false;
    for (const auto &gr : this->state_.groups)
      exists |= gr.coordinator == it->first;
    it = exists ? std::next(it) : this->state_.group_state.erase(it);
  }
  this->changed_();
}

void SonosComponent::read_group_(const std::string &coordinator_uuid, const std::string &ip) {
  std::string err;
  core::TransportInfo ti;
  core::PositionInfo pi;
  core::MediaInfo mi;
  int vol = -1;
  bool mute = false, xfade = false;
  std::string mode;
  bool ok = core::get_transport_info(ip, ti, &err);
  ok &= core::get_position_info(ip, pi, &err);
  ok &= core::get_media_info(ip, mi, &err);
  ok &= core::get_group_volume(ip, vol, &err);
  core::get_group_mute(ip, mute, nullptr);
  core::get_play_mode(ip, mode, nullptr);
  core::get_crossfade_mode(ip, xfade, nullptr);
  if (!ok)
    ESP_LOGW(TAG, "Group %s (%s): %s", coordinator_uuid.c_str(), ip.c_str(), err.c_str());

  std::lock_guard<std::mutex> g(this->lock_);
  GroupState &gs = this->state_.group_state[coordinator_uuid];
  gs.coordinator = coordinator_uuid;
  gs.transport_state = ti.state;
  apply_track(gs, pi.meta, mi.meta);
  gs.group_volume = vol;
  gs.group_mute = mute;
  gs.play_mode = mode;
  gs.crossfade = xfade;
  this->changed_();
}

void SonosComponent::read_favorites_(const std::string &household, const std::string &ip) {
  core::Favorites favs;
  std::string err;
  if (!core::browse_favorites(ip, favs, &err)) {
    ESP_LOGW(TAG, "Favorites from %s: %s", ip.c_str(), err.c_str());
    return;
  }
  std::lock_guard<std::mutex> g(this->lock_);
  this->state_.favorites[household] = std::move(favs);
  this->changed_();
}

void SonosComponent::read_alarms_(const std::string &household, const std::string &ip) {
  core::Alarms alarms;
  std::string err;
  if (!core::list_alarms(ip, alarms, &err)) {
    ESP_LOGW(TAG, "Alarms from %s: %s", ip.c_str(), err.c_str());
    return;
  }
  std::lock_guard<std::mutex> g(this->lock_);
  this->state_.alarms[household] = std::move(alarms);
  this->changed_();
}

void SonosComponent::sync_subscriptions_() {
  if (this->gena_.port() == 0)
    return;
  std::vector<std::pair<std::string, core::Service>> want;
  std::map<std::string, std::string> coord_of_ip;
  for (const auto &hk : this->topology_) {
    for (const auto &g : hk.second.groups) {
      const core::Room *c = hk.second.room(g.coordinator);
      if (c == nullptr)
        continue;
      want.emplace_back(c->ip, core::Service::AV_TRANSPORT);
      want.emplace_back(c->ip, core::Service::GROUP_RENDERING_CONTROL);
      coord_of_ip[c->ip] = c->uuid;
    }
    auto ip = this->household_ip_.find(hk.first);
    if (ip != this->household_ip_.end()) {
      want.emplace_back(ip->second, core::Service::ZONE_GROUP_TOPOLOGY);
      want.emplace_back(ip->second, core::Service::ALARM_CLOCK);
      want.emplace_back(ip->second, core::Service::CONTENT_DIRECTORY);
    }
  }
  // Drop subscriptions that are no longer wanted (a room left a group, a
  // speaker went away).
  for (const auto &have : this->gena_.subscriptions()) {
    bool keep = false;
    for (const auto &w : want)
      keep |= w == have;
    if (!keep)
      this->gena_.unsubscribe(have.first, have.second);
  }
  std::map<std::string, bool> coord_ok;
  for (const auto &w : want) {
    bool ok = this->gena_.is_subscribed(w.first, w.second);
    if (!ok) {
      std::string err;
      ok = this->gena_.subscribe(w.first, w.second, &err);
      if (!ok)
        ESP_LOGW(TAG, "Subscribe %s on %s: %s", core::service_info(w.second).name, w.first.c_str(), err.c_str());
    }
    auto c = coord_of_ip.find(w.first);
    if (c != coord_of_ip.end() &&
        (w.second == core::Service::AV_TRANSPORT || w.second == core::Service::GROUP_RENDERING_CONTROL)) {
      auto it = coord_ok.find(c->second);
      coord_ok[c->second] = (it == coord_ok.end() ? true : it->second) && ok;
    }
  }
  std::lock_guard<std::mutex> g(this->lock_);
  for (const auto &kv : coord_ok)
    this->state_.group_state[kv.first].subscribed = kv.second;
}

void SonosComponent::handle_event_(const core::GenaEvent &ev) {
  switch (ev.service) {
    case core::Service::AV_TRANSPORT: {
      std::string coord = this->coordinator_of_ip_(ev.ip);
      if (coord.empty())
        return;
      core::DidlItem track = first_didl(ev.change("CurrentTrackMetaData"));
      core::DidlItem source = first_didl(ev.change("AVTransportURIMetaData"));
      if (source.title.empty())
        source = first_didl(ev.change("EnqueuedTransportURIMetaData"));
      std::lock_guard<std::mutex> g(this->lock_);
      GroupState &gs = this->state_.group_state[coord];
      gs.coordinator = coord;
      std::string v;
      if (!(v = ev.change("TransportState")).empty())
        gs.transport_state = v;
      if (!(v = ev.change("CurrentPlayMode")).empty())
        gs.play_mode = v;
      if (!(v = ev.change("CurrentCrossfadeMode")).empty())
        gs.crossfade = v == "1";
      for (const auto &c : ev.last_change) {
        if (c.name == "CurrentTrackMetaData") {
          apply_track(gs, track, source);
          break;
        }
      }
      this->changed_();
      ESP_LOGD(TAG, "%s: %s  %s%s%s", coord.c_str(), gs.transport_state.c_str(), gs.title.c_str(),
               gs.artist.empty() ? "" : " - ", gs.artist.c_str());
      break;
    }
    case core::Service::GROUP_RENDERING_CONTROL: {
      std::string coord = this->coordinator_of_ip_(ev.ip);
      if (coord.empty())
        return;
      std::lock_guard<std::mutex> g(this->lock_);
      GroupState &gs = this->state_.group_state[coord];
      std::string v;
      if (!(v = ev.property("GroupVolume")).empty())
        gs.group_volume = atoi(v.c_str());
      if (!(v = ev.property("GroupMute")).empty())
        gs.group_mute = v == "1";
      this->changed_();
      ESP_LOGD(TAG, "%s: group volume %d%s", coord.c_str(), gs.group_volume, gs.group_mute ? " (muted)" : "");
      break;
    }
    case core::Service::ZONE_GROUP_TOPOLOGY: {
      std::string zgs = ev.property("ZoneGroupState");
      if (zgs.empty())
        return;
      std::string hh = this->household_of_ip_(ev.ip);
      core::Topology topo;
      if (hh.empty() || !core::parse_zone_group_state(zgs, topo))
        return;
      bool same = false;
      auto old = this->topology_.find(hh);
      if (old != this->topology_.end() && old->second.groups.size() == topo.groups.size()) {
        same = true;
        for (size_t i = 0; i < topo.groups.size(); i++)
          same &= old->second.groups[i].members == topo.groups[i].members;
      }
      if (same)
        return;
      ESP_LOGI(TAG, "Group layout changed: %u groups", (unsigned) topo.groups.size());
      this->refresh_topology_(hh, ev.ip);
      this->sync_subscriptions_();
      for (const auto &g : topo.groups) {
        const core::Room *c = topo.room(g.coordinator);
        if (c == nullptr)
          continue;
        bool known;
        {
          std::lock_guard<std::mutex> l(this->lock_);
          known = this->state_.group_state.count(c->uuid) && !this->state_.group_state[c->uuid].transport_state.empty();
        }
        if (!known)
          this->read_group_(c->uuid, c->ip);
      }
      break;
    }
    case core::Service::ALARM_CLOCK: {
      std::string ver = ev.property("AlarmListVersion");
      std::string hh = this->household_of_ip_(ev.ip);
      if (ver.empty() || hh.empty())
        return;
      std::string have;
      {
        std::lock_guard<std::mutex> g(this->lock_);
        auto it = this->state_.alarms.find(hh);
        if (it != this->state_.alarms.end())
          have = it->second.version;
      }
      if (ver != have) {
        ESP_LOGI(TAG, "Alarm list version %s -> %s", have.c_str(), ver.c_str());
        this->read_alarms_(hh, ev.ip);
      }
      break;
    }
    case core::Service::CONTENT_DIRECTORY: {
      std::string ver = ev.property("FavoritesUpdateID");
      std::string hh = this->household_of_ip_(ev.ip);
      if (ver.empty() || hh.empty())
        return;
      static std::map<std::string, std::string> last;  // worker task only
      auto it = last.find(hh);
      if (it != last.end() && it->second != ver) {
        ESP_LOGI(TAG, "Favorites changed (%s)", ver.c_str());
        this->read_favorites_(hh, ev.ip);
      }
      last[hh] = ver;
      break;
    }
    default:
      break;
  }
}

void SonosComponent::poll_unsubscribed_() {
  std::vector<std::string> coords;
  {
    std::lock_guard<std::mutex> g(this->lock_);
    for (const auto &kv : this->state_.group_state)
      if (!kv.second.subscribed)
        coords.push_back(kv.first);
  }
  for (const auto &uuid : coords) {
    for (const auto &hk : this->topology_) {
      const core::Room *r = hk.second.room(uuid);
      if (r != nullptr)
        this->read_group_(uuid, r->ip);
    }
  }
}

void SonosComponent::log_state_() {
  Snapshot s = this->snapshot();
  ESP_LOGI(TAG, "%u households, %u rooms, %u groups, %u subscriptions", (unsigned) this->household_ip_.size(),
           (unsigned) s.rooms.size(), (unsigned) s.groups.size(), (unsigned) this->gena_.count());
  for (const auto &g : s.groups) {
    std::string names;
    for (const auto &m : g.members) {
      for (const auto &r : s.rooms) {
        if (r.room.uuid == m) {
          if (!names.empty())
            names += " + ";
          names += r.room.name;
        }
      }
    }
    auto gs = s.group_state.find(g.coordinator);
    if (gs == s.group_state.end()) {
      ESP_LOGI(TAG, "  [%s]", names.c_str());
      continue;
    }
    ESP_LOGI(TAG, "  [%s] %s vol %d%s  %s%s%s", names.c_str(), gs->second.transport_state.c_str(),
             gs->second.group_volume, gs->second.subscribed ? "" : " (polled)", gs->second.title.c_str(),
             gs->second.artist.empty() ? "" : " - ", gs->second.artist.c_str());
  }
  for (const auto &f : s.favorites)
    ESP_LOGI(TAG, "  %u favorites (UpdateID %s)", (unsigned) f.second.items.size(), f.second.update_id.c_str());
  for (const auto &a : s.alarms) {
    ESP_LOGI(TAG, "  %u alarms (version %s)", (unsigned) a.second.items.size(), a.second.version.c_str());
    for (const auto &al : a.second.items)
      ESP_LOGI(TAG, "    #%s %s %s %s", al.id.c_str(), al.start_time.c_str(), al.recurrence.c_str(),
               al.enabled ? "on" : "off");
  }
}

std::string SonosComponent::household_of_ip_(const std::string &ip) {
  for (const auto &kv : this->household_ip_)
    if (kv.second == ip)
      return kv.first;
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == ip)
        return hk.first;
  return "";
}

std::string SonosComponent::coordinator_of_ip_(const std::string &ip) {
  for (const auto &hk : this->topology_)
    for (const auto &r : hk.second.rooms)
      if (r.ip == ip && r.is_coordinator())
        return r.uuid;
  return "";
}

}  // namespace esphome::sonos
