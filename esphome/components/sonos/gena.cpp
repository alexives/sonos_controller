#include "gena.h"

#include <algorithm>
#include <cstdlib>

#include "clock.h"
#include "topology.h"
#include "xml.h"

namespace sonos_core {

namespace {

// "Second-1200" -> 1200
int parse_timeout(const std::string &h, int fallback) {
  size_t dash = h.find('-');
  if (dash == std::string::npos)
    return fallback;
  int v = atoi(h.c_str() + dash + 1);
  return v > 0 ? v : fallback;
}

}  // namespace

// Renew a minute early, or at 80 % for short timeouts, but not in less than
// 30 s: other work waits while a renewal is due, so one must not always be due.
int64_t GenaClient::renew_time_(int timeout_s) const {
  const int64_t now = now_ms();
  int64_t lead = timeout_s > 300 ? 60 : timeout_s / 5;
  const int64_t at = now + std::max<int64_t>(timeout_s - lead, 30) * 1000;
  return now < this->often_until_ ? std::min(at, now + OFTEN_MS) : at;
}

void parse_notify_body(const std::string &body, GenaEvent &ev) {
  ev.properties.clear();
  ev.last_change.clear();
  size_t pos = 0;
  XmlElement prop;
  while (xml_find(body, "property", prop, pos)) {
    for (const auto &var : xml_children(prop.inner)) {
      std::string value = var.text();
      if (var.name == "LastChange") {
        // <Event><InstanceID val="0"><TransportState val="PLAYING"/>...</InstanceID></Event>
        XmlElement inst;
        if (xml_first(value, "InstanceID", inst)) {
          XmlElement c;
          for (size_t at = 0; xml_next_child(inst.inner, c, at);)
            ev.last_change.push_back({c.name, c.attr("val"), c.attr("channel")});
        }
      }
      ev.properties.emplace_back(var.name, std::move(value));
    }
  }
}

bool GenaClient::start(uint16_t port, int64_t often_ms) {
  this->often_until_ = now_ms() + often_ms;
  return this->server_.start(port);
}

void GenaClient::stop() {
  this->unsubscribe_all();
  this->server_.stop();
}

bool GenaClient::subscribe(const std::string &ip, Service service, std::string *error, int timeout_s) {
  if (!this->server_.running()) {
    if (error != nullptr)
      *error = "NOTIFY server not started";
    return false;
  }
  std::string local = this->callback_host_.empty() ? local_ip_for(ip) : this->callback_host_;
  if (local.empty() || local == "0.0.0.0") {
    if (error != nullptr)
      *error = "no local address for " + ip;
    return false;
  }
  std::string callback =
      "<http://" + local + ":" + std::to_string(this->server_.port()) + "/notify/" + std::to_string(this->next_path_++) + ">";
  HttpResponse resp;
  Headers h = {{"CALLBACK", callback}, {"NT", "upnp:event"}, {"TIMEOUT", "Second-" + std::to_string(timeout_s)}};
  if (!http_request(ip, 1400, "SUBSCRIBE", service_info(service).event, h, "", resp, 4000, error))
    return false;
  std::string sid = resp.header("sid");
  if (resp.status != 200 || sid.empty()) {
    if (error != nullptr)
      *error = "SUBSCRIBE " + std::string(service_info(service).name) + ": HTTP " + std::to_string(resp.status) +
               " (callback " + callback + ")";
    return false;
  }
  int granted = parse_timeout(resp.header("timeout"), timeout_s);
  this->unsubscribe(ip, service);  // replace an older one
  this->subs_.push_back({ip, service, sid, granted, this->renew_time_(granted)});
  return true;
}

bool GenaClient::renew_(Sub &sub, HttpOutcome &outcome, std::string *error) {
  HttpResponse resp;
  Headers h = {{"SID", sub.sid}, {"TIMEOUT", "Second-" + std::to_string(sub.timeout_s)}};
  const bool ok = http_request(sub.ip, 1400, "SUBSCRIBE", service_info(sub.service).event, h, "", resp, 4000, error);
  outcome = resp.outcome;
  if (!ok || resp.status != 200)
    return false;
  sub.timeout_s = parse_timeout(resp.header("timeout"), sub.timeout_s);
  sub.renew_at_ms = this->renew_time_(sub.timeout_s);
  return true;
}

GenaClient::Who GenaClient::who_is_at(const std::string &ip, const std::string &uuid, int max_age_ms, std::string *error) {
  const std::string start = "uuid:" + uuid + "_";
  Sub *ask = nullptr;
  for (auto &s : this->subs_) {
    if (s.ip != ip || s.sid.compare(0, start.size(), start) != 0)
      continue;
    if (s.heard_at_ms != 0 && now_ms() - s.heard_at_ms < max_age_ms)
      return Who::SAME;
    if (ask == nullptr || s.renew_at_ms < ask->renew_at_ms)
      ask = &s;  // the renewal that comes first anyway
  }
  if (ask == nullptr)
    return Who::NOT_SURE;
  HttpOutcome outcome;
  if (this->renew_(*ask, outcome, error)) {
    ask->heard_at_ms = now_ms();
    return Who::SAME;
  }
  if (outcome != HttpOutcome::ANSWER)
    return Who::NO_ANSWER;
  this->unsubscribe(ip, ask->service, false);
  this->renew_all_of_(ip);
  return Who::NOT_SURE;
}

void GenaClient::renew_all_of_(const std::string &ip) {
  for (auto &s : this->subs_)
    if (s.ip == ip)
      s.renew_at_ms = 0;
}

void GenaClient::doubt(const std::string &ip) {
  for (auto &s : this->subs_)
    if (ip.empty() || s.ip == ip)
      s.heard_at_ms = 0;
}

bool GenaClient::unsubscribe(const std::string &ip, Service service, bool tell) {
  for (auto it = this->subs_.begin(); it != this->subs_.end(); ++it) {
    if (it->ip == ip && it->service == service) {
      HttpResponse resp;
      if (tell)
        http_request(ip, 1400, "UNSUBSCRIBE", service_info(service).event, {{"SID", it->sid}}, "", resp, 2000,
                     nullptr);
      this->subs_.erase(it);
      return true;
    }
  }
  return false;
}

void GenaClient::unsubscribe_all() {
  while (!this->subs_.empty()) {
    Sub s = this->subs_.back();
    this->unsubscribe(s.ip, s.service);
  }
}

void GenaClient::drop(const std::string &ip) {
  bool answers = true;
  for (auto it = this->subs_.begin(); it != this->subs_.end();) {
    if (it->ip != ip) {
      ++it;
      continue;
    }
    HttpResponse resp;  // 412 after a restart: it does not know the SID
    if (answers)
      answers = http_request(ip, 1400, "UNSUBSCRIBE", service_info(it->service).event, {{"SID", it->sid}}, "", resp,
                             2000, nullptr);
    it = this->subs_.erase(it);
  }
}

bool GenaClient::is_subscribed(const std::string &ip, Service service) const {
  for (const auto &s : this->subs_)
    if (s.ip == ip && s.service == service)
      return true;
  return false;
}

bool GenaClient::heard(const std::string &ip, Service service, int ms) const {
  for (const auto &s : this->subs_)
    if (s.ip == ip && s.service == service)
      return s.event_at_ms != 0 && now_ms() - s.event_at_ms < ms;
  return false;
}

bool GenaClient::poll(int timeout_ms, const Callback &on_event, const Lost &on_lost,
                      const std::set<std::string> &offline) {
  auto choose = [this](const std::map<std::string, std::string> &headers) -> BodyFilter {
    auto sid = headers.find("sid");
    for (const auto &s : this->subs_) {
      if (sid == headers.end() || s.sid != sid->second)
        continue;
      if (s.service == Service::ZONE_GROUP_TOPOLOGY)
        return this->room_list_filter_ ? this->room_list_filter_() : zone_group_filter();
      return nullptr;
    }
    // Nobody uses this body, but its sender gets a reply: keep nothing of it.
    return [](std::string &piece) { piece.clear(); };
  };
  // By its address, or by the SID when the network changes the address.
  auto is_known = [this](const std::string &ip, const std::map<std::string, std::string> &headers) {
    auto sid = headers.find("sid");
    return std::any_of(this->subs_.begin(), this->subs_.end(), [&](const Sub &s) {
      return s.ip == ip || (sid != headers.end() && s.sid == sid->second);
    });
  };
  this->server_.poll(this->next_due_() != nullptr ? 0 : timeout_ms, [&](HttpRequest &req) {
    if (req.method != "NOTIFY")
      return 405;
    std::string sid = req.headers.count("sid") ? req.headers.at("sid") : "";
    for (auto &s : this->subs_) {
      if (s.sid != sid)
        continue;
      std::string sender = req.peer_ip;
#ifdef SONOS_TEST_HOOKS
      if (this->sender_for_test_)
        sender = this->sender_for_test_(sid);
#endif
      s.event_at_ms = now_ms();
      // From another address: the speaker moved, and another one can have the old one.
      if (sender == s.ip)
        s.heard_at_ms = now_ms();
      else
        this->doubt(s.ip);
      GenaEvent ev;
      auto seq = req.headers.find("seq");
      if (seq != req.headers.end()) {
        ev.seq = static_cast<uint32_t>(strtoul(seq->second.c_str(), nullptr, 10));
        const Age age = take_seq_(s, ev.seq);
        if (age == Age::SAME)
          return 200;  // the speaker did not get the first reply
        ev.old = age == Age::OLD;
      }
      ev.ip = s.ip;
      ev.service = s.service;
      ev.sid = sid;
      ev.size = req.received;
      ev.kept = req.body.size();
      parse_notify_body(req.body, ev);
      std::string().swap(req.body);  // on_event() can need the RAM
      if (on_event)
        on_event(ev);
      return 200;
    }
    return 412;  // unknown SID: Precondition Failed, the speaker drops it
  }, choose, is_known);

  return this->renew_some_(on_lost, offline);
}

GenaClient::Age GenaClient::take_seq_(Sub &sub, uint32_t seq) {
  const int32_t ahead = static_cast<int32_t>(seq - sub.seq);  // also across the largest number
  if (sub.has_seq && ahead == 0)
    return Age::SAME;
  if (sub.has_seq && ahead < 0 && ahead >= -OLD_BY && sub.old_ones < OLD_ONES) {
    sub.old_ones++;
    return Age::OLD;
  }
  sub.has_seq = true;
  sub.seq = seq;
  sub.old_ones = 0;
  return Age::NEW;
}

GenaClient::Sub *GenaClient::next_due_() {
  auto first = std::min_element(this->subs_.begin(), this->subs_.end(),
                                [](const Sub &x, const Sub &y) { return x.renew_at_ms < y.renew_at_ms; });
  return first != this->subs_.end() && now_ms() >= first->renew_at_ms ? &*first : nullptr;
}

bool GenaClient::renew_some_(const Lost &on_lost, const std::set<std::string> &offline) {
  const int64_t end = now_ms() + RENEW_MS;
  for (int calls = 0; calls < RENEW_CALLS && now_ms() < end;) {
    Sub *s = this->next_due_();
    if (s == nullptr)
      break;
    const std::string ip = s->ip;
    const Service svc = s->service;
    const bool ask = !offline.count(ip);
    bool answered = false, refused = false;
    if (ask) {
      calls++;
      HttpOutcome outcome;
      if (this->renew_(*s, outcome))
        continue;
      answered = outcome != HttpOutcome::NO_ANSWER;  // a fault on this side is no silence
      refused = outcome == HttpOutcome::ANSWER;
    }
    std::vector<Service> lost;
    for (auto it = this->subs_.begin(); it != this->subs_.end();) {
      if (it->ip == ip && (!answered || it->service == svc)) {
        lost.push_back(it->service);
        it = this->subs_.erase(it);
      } else {
        ++it;
      }
    }
    if (refused)
      this->renew_all_of_(ip);
    if (on_lost)
      for (Service l : lost)
        on_lost(ip, l);
    if (ask && !answered)
      return false;
  }
  return this->next_due_() == nullptr;
}

}  // namespace sonos_core
