#include "soap.h"

#include <cstdlib>

#include "http.h"
#include "xml.h"

namespace sonos_core {

namespace {

const ServiceInfo SERVICES[] = {
    {"AVTransport", "urn:schemas-upnp-org:service:AVTransport:1", "/MediaRenderer/AVTransport/Control",
     "/MediaRenderer/AVTransport/Event", "/xml/AVTransport1.xml"},
    {"RenderingControl", "urn:schemas-upnp-org:service:RenderingControl:1",
     "/MediaRenderer/RenderingControl/Control", "/MediaRenderer/RenderingControl/Event",
     "/xml/RenderingControl1.xml"},
    {"GroupRenderingControl", "urn:schemas-upnp-org:service:GroupRenderingControl:1",
     "/MediaRenderer/GroupRenderingControl/Control", "/MediaRenderer/GroupRenderingControl/Event",
     "/xml/GroupRenderingControl1.xml"},
    {"ContentDirectory", "urn:schemas-upnp-org:service:ContentDirectory:1", "/MediaServer/ContentDirectory/Control",
     "/MediaServer/ContentDirectory/Event", "/xml/ContentDirectory1.xml"},
    {"AlarmClock", "urn:schemas-upnp-org:service:AlarmClock:1", "/AlarmClock/Control", "/AlarmClock/Event",
     "/xml/AlarmClock1.xml"},
    {"DeviceProperties", "urn:schemas-upnp-org:service:DeviceProperties:1", "/DeviceProperties/Control",
     "/DeviceProperties/Event", "/xml/DeviceProperties1.xml"},
    {"ZoneGroupTopology", "urn:schemas-upnp-org:service:ZoneGroupTopology:1", "/ZoneGroupTopology/Control",
     "/ZoneGroupTopology/Event", "/xml/ZoneGroupTopology1.xml"},
    {"AudioIn", "urn:schemas-upnp-org:service:AudioIn:1", "/AudioIn/Control", "/AudioIn/Event", "/xml/AudioIn1.xml"},
};

}  // namespace

const ServiceInfo &service_info(Service s) { return SERVICES[static_cast<int>(s)]; }

const ServiceInfo *service_by_name(const std::string &name) {
  for (const auto &s : SERVICES)
    if (name == s.name)
      return &s;
  return nullptr;
}

std::string soap_envelope(const ServiceInfo &svc, const std::string &action, const Args &args) {
  std::string body =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
      "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
      "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>";
  body += "<u:" + action + " xmlns:u=\"" + svc.type + "\">";
  for (const auto &a : args)
    body += "<" + a.first + ">" + xml_escape(a.second) + "</" + a.first + ">";
  body += "</u:" + action + "></s:Body></s:Envelope>";
  return body;
}

void soap_parse_reply(const std::string &action, int http_status, const std::string &body, SoapResult &result) {
  result.http_status = http_status;
  XmlElement el;
  if (http_status == 200 && xml_first(body, action + "Response", el)) {
    for (const auto &child : xml_children(el.inner))
      result.out[child.name] = child.text();
    result.ok = true;
    return;
  }
  result.ok = false;
  std::string code = xml_text(body, "errorCode");
  if (!code.empty())
    result.upnp_error = atoi(code.c_str());
  std::string desc = xml_text(body, "errorDescription");
  if (desc.empty())
    desc = xml_text(body, "faultstring");
  result.error = "HTTP " + std::to_string(http_status);
  if (result.upnp_error != 0)
    result.error += ", UPnP error " + std::to_string(result.upnp_error);
  if (!desc.empty())
    result.error += ": " + desc;
}

SoapResult soap_call(const std::string &ip, Service service, const std::string &action, const Args &args,
                     int timeout_ms, BodyFilter filter) {
  const ServiceInfo &svc = service_info(service);
  SoapResult result;
  std::string body = soap_envelope(svc, action, args);
  Headers headers = {
      {"Content-Type", "text/xml; charset=\"utf-8\""},
      {"SOAPACTION", std::string("\"") + svc.type + "#" + action + "\""},
  };
  HttpResponse resp;
  std::string err;
  if (!http_request(ip, 1400, "POST", svc.control, headers, body, resp, timeout_ms, &err, std::move(filter))) {
    result.error = err;
    return result;
  }
  soap_parse_reply(action, resp.status, resp.body, result);
  return result;
}

}  // namespace sonos_core
