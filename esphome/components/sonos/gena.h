// UPnP event subscriptions (GENA): SUBSCRIBE, renew, UNSUBSCRIBE, and a
// small HTTP server that receives NOTIFY messages.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "http.h"
#include "soap.h"

namespace sonos_core {

struct LastChangeValue {
  std::string name;  // "TransportState", "Volume", ...
  std::string val;   // decoded
  std::string channel;  // RenderingControl: "Master", "LF", ...; else empty
};

struct GenaEvent {
  std::string ip;    // speaker the subscription is on
  Service service = Service::AV_TRANSPORT;
  std::string sid;
  uint32_t seq = 0;
  // It came after a newer one of its subscription: what it says is not true any
  // more. But an event holds only what changed, so the newer one can lack a part
  // of it: read that again.
  bool old = false;
  size_t size = 0;  // of the body, in bytes
  size_t kept = 0;  // of that, after the filter
  std::vector<std::pair<std::string, std::string>> properties;  // top-level variables, decoded
  std::vector<LastChangeValue> last_change;                      // from LastChange, if present

  std::string property(const std::string &name) const {
    for (const auto &p : this->properties)
      if (p.first == name)
        return p.second;
    return "";
  }
  // The same without a copy: the event does not have it after that.
  std::string take_property(const std::string &name) {
    for (auto &p : this->properties)
      if (p.first == name)
        return std::move(p.second);
    return "";
  }
  std::string change(const std::string &name, const std::string &channel = "") const {
    for (const auto &c : this->last_change)
      if (c.name == name && (channel.empty() || c.channel == channel))
        return c.val;
    return "";
  }
};

// Decodes a NOTIFY body (e:propertyset) into `ev`.
void parse_notify_body(const std::string &body, GenaEvent &ev);

class GenaClient {
 public:
  using Callback = std::function<void(GenaEvent &)>;
  using Lost = std::function<void(const std::string &ip, Service)>;

  // Opens the NOTIFY server. Port 0 picks a free port.
  bool start(uint16_t port = 0);
  void stop();  // unsubscribes everything, closes the server
  uint16_t port() const { return this->server_.port(); }
  // Events of speakers with a subscription that could not be read: the state may be old.
  uint32_t failed_events() const { return this->server_.failed(); }
  // The address the speakers send NOTIFY messages to. Empty: found per
  // speaker with local_ip_for().
  void set_callback_host(const std::string &ip) { this->callback_host_ = ip; }

  // The filter for a room list, asked for each message. None: zone_group_filter().
  void set_room_list_filter(std::function<BodyFilter()> choose) { this->room_list_filter_ = std::move(choose); }

  // Subscribes; returns false and fills `error` on failure.
  bool subscribe(const std::string &ip, Service service, std::string *error = nullptr,
                 int timeout_s = 1200);
  // With `tell` false the speaker gets no message: it drops the subscription
  // when its next event is refused.
  bool unsubscribe(const std::string &ip, Service service, bool tell = true);
  void unsubscribe_all();
  // Drops the subscriptions on a speaker. It is told, in case it did not
  // restart and still sends their events; after one call without an answer
  // (2 s) the rest are dropped here only.
  void drop(const std::string &ip);
  bool is_subscribed(const std::string &ip, Service service) const;

  // Handles waiting NOTIFY messages (up to `timeout_ms`), then renews a few
  // of the subscriptions that are due, the oldest first. The rest waits for
  // the next call, so that the caller can do other work in between; until all
  // are renewed, a call does not wait for messages.
  // A failed renewal drops the subscription and calls `on_lost`, so the caller
  // can fall back to polling. No answer drops all subscriptions on that
  // speaker and ends the call: each request can wait 4 s. The speakers in
  // `offline` get no request: what is due on them is dropped.
  // Returns true when no renewal is left and every speaker answered: there is
  // time for other work that can wait for a speaker.
  bool poll(int timeout_ms, const Callback &on_event, const Lost &on_lost = nullptr,
            const std::set<std::string> &offline = {});

  // A renewal waits for the next poll().
  bool renewal_due() { return this->next_due_() != nullptr; }

  size_t count() const { return this->subs_.size(); }
  std::vector<std::pair<std::string, Service>> subscriptions() const {
    std::vector<std::pair<std::string, Service>> out;
    out.reserve(this->subs_.size());
    for (const auto &s : this->subs_)
      out.emplace_back(s.ip, s.service);
    return out;
  }

 private:
  struct Sub {
    std::string ip;
    Service service;
    std::string sid;
    int timeout_s;
    int64_t renew_at_ms;
    bool has_seq = false;
    uint32_t seq = 0;     // of its newest event
    uint8_t old_ones = 0;  // since that one
  };
  // The numbers of the events: 0 after the subscription, then up to the largest
  // one, then 1. A number that is lower by at most OLD_BY is of an old event.
  // After OLD_ONES of them, or with a lower one, the speaker began to count again.
  static constexpr int OLD_BY = 16, OLD_ONES = 3;
  enum class Age : uint8_t { NEW, SAME, OLD };
  static Age take_seq_(Sub &sub, uint32_t seq);

  // All are due a minute early. 200 subscriptions with 50 ms for each reply
  // take 10 s of that.
  static constexpr int RENEW_CALLS = 4;  // in one poll()
  static constexpr int RENEW_MS = 200;   // no new one after this time

  Sub *next_due_();  // nullptr: none
  bool renew_(Sub &sub, bool &answered);
  bool renew_some_(const Lost &on_lost, const std::set<std::string> &offline);

  HttpServer server_;
  std::string callback_host_;
  std::function<BodyFilter()> room_list_filter_;
  std::deque<Sub> subs_;  // 200 of them in one block are too large for a chip with no PSRAM
  uint32_t next_path_ = 1;
};

}  // namespace sonos_core
