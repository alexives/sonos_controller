// SOAP calls to a Sonos speaker on port 1400.
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "http.h"

namespace sonos_core {

// The UPnP services a speaker offers. Paths are the same on S1 and S2.
enum class Service {
  AV_TRANSPORT,
  RENDERING_CONTROL,
  GROUP_RENDERING_CONTROL,
  CONTENT_DIRECTORY,
  ALARM_CLOCK,
  DEVICE_PROPERTIES,
  ZONE_GROUP_TOPOLOGY,
  AUDIO_IN,  // only a speaker with a line-in has it
};

struct ServiceInfo {
  const char *name;         // "AVTransport"
  const char *type;         // "urn:schemas-upnp-org:service:AVTransport:1"
  const char *control;      // control URL path
  const char *event;        // event subscription URL path
  const char *description;  // service description (SCPD) path
};

const ServiceInfo &service_info(Service s);
// By name ("AVTransport"); nullptr if unknown.
const ServiceInfo *service_by_name(const std::string &name);

using Args = std::vector<std::pair<std::string, std::string>>;

struct SoapResult {
  bool ok = false;
  int http_status = 0;
  int upnp_error = 0;  // UPnP errorCode from a fault, 0 if none
  std::string error;   // transport or fault text
  std::map<std::string, std::string> out;  // reply arguments, decoded

  std::string get(const std::string &name) const {
    auto it = out.find(name);
    return it == out.end() ? std::string() : it->second;
  }
};

std::string soap_envelope(const ServiceInfo &svc, const std::string &action, const Args &args);

// Parses a SOAP reply body into `result` (arguments or fault).
void soap_parse_reply(const std::string &action, int http_status, const std::string &body, SoapResult &result);

SoapResult soap_call(const std::string &ip, Service service, const std::string &action, const Args &args,
                     int timeout_ms = 4000, BodyFilter filter = nullptr);

}  // namespace sonos_core
