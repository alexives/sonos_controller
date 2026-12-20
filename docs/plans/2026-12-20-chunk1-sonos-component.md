# Plan: chunk 1, the `sonos` component

Status: **2026-12-20, in progress.** Overview plan:
[`2026-12-19-sonos-panel.md`](2026-12-19-sonos-panel.md) (chunk 1).

## Goal

A Sonos protocol core that the panel firmware and a Mac test program share,
plus a thin ESPHome layer. Done when:

1. The Mac test program finds the speakers and reads groups, transport state,
   volume, favorites and alarms from the real speakers.
2. The Mac test program subscribes to GENA events and prints the decoded
   changes (`LastChange`, `ZoneGroupState`, `AlarmListVersion`).
3. The ESPHome layer builds in a test YAML for the 4.3" panel and runs the same
   discovery and reads on the panel, with results in the log.

Rule for tests against Alex's speakers: read calls and subscriptions only.
Commands that change a speaker (play, volume, group, alarm edits) are written
and unit-tested against recorded replies, and run on a real speaker only after
Alex approves it.

## Layout

```
esphome/components/sonos/
  __init__.py, sonos_component.{h,cpp}   ESPHome layer (thin)
  core/                                  plain C++17, no ESPHome types
    http.{h,cpp}        HTTP/1.1 client and a tiny server, BSD sockets
    xml.{h,cpp}         small XML scanner, entity decode
    soap.{h,cpp}        SOAP envelope, reply arguments, UPnP faults
    discovery.{h,cpp}   mDNS _sonos._tcp query, SSDP M-SEARCH fallback
    topology.{h,cpp}    ZoneGroupState parse, SoCo visibility rules
    didl.{h,cpp}        DIDL-Lite parse (favorites, track metadata)
    services.{h,cpp}    typed calls: AVTransport, RenderingControl,
                        GroupRenderingControl, ContentDirectory,
                        AlarmClock, DeviceProperties, ZoneGroupTopology
    gena.{h,cpp}        SUBSCRIBE / renew / UNSUBSCRIBE, NOTIFY server,
                        LastChange decode
tools/sonosctl/
  Makefile, main.cpp     Mac test program
tests/
  replies/              recorded speaker replies (from read calls)
  test_core.cpp         parser tests on the recorded replies
```

BSD sockets work on macOS and on ESP-IDF (lwIP), so `core/` builds unchanged
on both. The Mac build uses Apple clang and make; no other tools.

## Steps

1. HTTP client, XML scanner, SOAP: `sonosctl call <ip> <service> <action>`.
2. Discovery: mDNS and SSDP. `sonosctl discover` lists IP, UUID, model, name,
   household.
3. Topology: `sonosctl rooms` shows groups and visible rooms; bonded
   speakers, Subs and satellites hidden.
4. Reads: `sonosctl state`, `favorites`, `alarms`, plus the service
   description check (which actions a speaker lists).
5. Commands: typed calls for section 5 of the overview plan, tested against
   recorded replies only.
6. GENA: `sonosctl events <seconds>` subscribes, prints decoded NOTIFY
   bodies, renews, and unsubscribes at the end.
7. Parser tests on recorded replies (`make test`).
8. ESPHome layer: a worker task that runs discovery and reads, logs the
   results, and keeps the subscriptions. Test YAML
   `esphome/sonos-test.yaml` (base build + `sonos:`), no LVGL.
9. On the panel (needs the C6 update and WiFi): the same reads and events in
   the log. This also tests multicast through `esp32_hosted` (risk 3).

## Not in this chunk

UI, the settings page, the password and setup flow, CI.
