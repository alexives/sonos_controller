# Plan: chunk 1, the `sonos` component

Status: **2026-12-20, steps 1–8 done; step 9 waits for the panel's WiFi
setup.** The panel runs `sonos-test.yaml` (the base build plus `sonos:`) with
its C6 on esp-hosted 3.1.0. Overview plan:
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
  http, xml, soap, discovery, topology,  protocol core: plain C++17, no
  didl, services, gena (.h/.cpp)         ESPHome types
tools/sonosctl/
  Makefile, main.cpp     Mac test program
tests/
  replies/              recorded speaker replies (not committed: household
                        IDs, MACs, stream URLs with location)
  test_core.cpp         parser tests (inline samples + recorded replies)
```

The core files sit next to the ESPHome layer, not in a subfolder: ESPHome
copies only the top-level files of an external component.

BSD sockets work on macOS and on ESP-IDF (lwIP), so the core builds unchanged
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

## Results (2026-12-20)

- `sonosctl discover`: 11 players by mDNS and by SSDP, about 2 s each.
- `sonosctl rooms`: 8 groups, 8 visible rooms; the Arc's two surrounds and the
  Sub are hidden as satellites.
- `sonosctl state`, `favorites` (25), `alarms` (3), `actions`: all work.
- `sonosctl events 20`: 18 subscriptions, 18 initial NOTIFY messages, all
  decoded.
- `make test`: 73 checks pass (inline samples and 6 recorded replies).
- `esphome compile sonos-test.yaml`: builds.

## Findings for later chunks

1. Room names can start with an emoji ("🍳 Kitchen"). Fredoka has no emoji,
   so the UI needs an emoji fallback font, or must strip them.
2. `ZoneGroupTopology` events carry `AlarmRunSequence`; it may show when an
   alarm starts, as a hint for running-alarm detection (risk 2).
3. Most favorites are "shortcut" items with no `<res>`; their queue URI is
   built from the resMD container ID (`x-rincon-cpcontainer:<id>`). Not yet
   played on a speaker (needs Alex's approval).
4. A TV source (`x-sonos-htastream`) reports `NOT_IMPLEMENTED` position and an
   empty title; the UI should show "TV".
5. Not yet in the component: offline marking after 270 s and SSDP `byebye`.
6. The core namespace is `sonos_core`: a global `sonos` namespace collides with
   `esphome::sonos` in ESPHome's generated `main.cpp`.
7. Pre-work on this panel (MAC 80:f1:b2:d8:43:ef, P4 rev v3.2): the C6 came
   with esp-hosted 2.3.2. The 2026.10.2 update build uploaded 3.1.0 but
   activation failed with `ESP_ERR_NOT_SUPPORTED`; the next P4 reset (which
   resets the C6) booted 3.1.0. The vendor firmware did not answer esptool;
   download mode (BOOT held at power-on) was needed once. After an ESPHome
   build is on, esptool reaches the chip with its normal reset, and
   `--after watchdog-reset` restarts it (the RTS reset leaves it in the
   flasher stub).
