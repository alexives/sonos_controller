# Plan: chunk 1, the `sonos` component

Status: **2026-12-20, steps 1–12 done; every UI command tested on the speakers except SnoozeAlarm.** Steps 1–9 built the protocol core
and the test build; steps 10–12 add the UI API that
[`../handover/2026-12-20-ui-backend-requirements.md`](../handover/2026-12-20-ui-backend-requirements.md)
asks for. The API for chunk 3 is in
[`../handover/2026-12-20-sonos-component-api.md`](../handover/2026-12-20-sonos-component-api.md).
The panel runs `sonos-test.yaml` (the base build plus `sonos:`) with its C6
on esp-hosted 3.1.0. Overview plan:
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
  model (.h/.cpp)                        UI data and rules (pure functions)
  controller (.h/.cpp)                   state, events, polling, liveness,
                                         command queue (plain C++)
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
10. UI API, part 1: `model.{h,cpp}` with the UI data (`State`, `RoomState`,
    `GroupState`, `Favorite`) and the rules (source, transport actions, play
    mode and valid play modes, eligibility, playing favorite, emoji strip,
    instantPlay filter). New reads: `GetOutputFixed`,
    `GetCurrentTransportActions`. SSDP NOTIFY listener for alive and byebye.
11. UI API, part 2: `controller.{h,cpp}` takes the state logic out of the
    ESPHome layer, so the Mac program runs the same code. Per-kind changes,
    room volume by RenderingControl events, offline marking, the running
    alarm from `AlarmRunning` in AVTransport events, coalesced volume
    commands. `sonosctl watch <s>` prints changes and the UI state.
12. ESPHome layer: runs the controller; one YAML trigger per change kind.
    `sonos-test.yaml` logs each trigger.

## Not in this chunk

UI, the settings page, the password and setup flow, CI.

## Results (2026-12-20)

- `sonosctl discover`: 11 players by mDNS and by SSDP, about 2 s each.
- `sonosctl rooms`: 8 groups, 8 visible rooms; the Arc's two surrounds and the
  Sub are hidden as satellites.
- `sonosctl state`, `favorites` (25), `alarms` (3), `actions`: all work.
- `sonosctl events 20`: 18 subscriptions, 18 initial NOTIFY messages, all
  decoded.
- `esphome compile sonos-test.yaml`: builds.
- Panel, step 9: discovery finds 11 players by mDNS through the C6. The first
  build crashed (`std::bad_alloc`: new/malloc stayed in internal RAM) until
  the board file set `CONFIG_SPIRAM_USE_MALLOC`. Every SUBSCRIBE then got
  HTTP 412, because lwIP's `getsockname()` gave a 0.0.0.0 callback address;
  the callback host now comes from ESPHome. After that: 19 subscriptions,
  no group polled.
- `sonosctl watch 25` (steps 10–11): 27 subscriptions (8 coordinators × 2,
  8 rooms, 3 per household); one `topology`, 8 `room_volume`, 1 `favorites`,
  and `group` changes for all 8 groups. Turntable (Port) shows fixed volume;
  Kitchen and Upstairs Bath show their playing favorite (MPR News, The
  Current); the queue group shows all six actions and all play modes, the
  radio groups `play stop` and `crossfade` only (Apple Music radio) or none.
- Panel, step 12 (network flash of commit 400e4f6 plus trigger counters):
  `triggers since boot: topology=1 group=24 room_volume=8 favorites=1
  alarm_started=0 alarm_ended=0 command_failed=0; 8 rooms (1 fixed), 8
  groups, 18 favorites, 27 subscriptions`, and no warnings. The alarm
  triggers wait for a real alarm (alarm #1398 runs daily at 08:00).
- Commands (`sonosctl cmdtest Turntable "Guest Room" Bathroom`, run under the
  2026-12-20 implementation goal): 30 of 30 checks pass. SetVolume (coalesced),
  the fixed-volume refusal, Join, SetGroupVolume with SnapshotGroupVolume,
  Group all (hidden rooms stay out), the coordinator refusal, Remove, a
  direct favorite (MPR News), Stop, a queue favorite on the Port, Next,
  Previous, Pause, Play, SetPlayMode, SetCrossfadeMode. Afterwards each room
  has its saved transport state, volume, play mode, crossfade and source
  again; the Port, which had no source and an empty queue, keeps an empty
  queue. SnoozeAlarm needs a running alarm and is not tested.
- `make test`: 145 checks pass (inline samples and 6 recorded replies;
  18 playable and 7 shortcut favorites).

## Findings for later chunks

1. Room names can start with an emoji ("🍳 Kitchen"). Fredoka has no emoji;
   the component gives `label` with the emoji removed.
2. `ZoneGroupTopology` events carry `AlarmRunSequence`; it may show when an
   alarm starts, as a hint for running-alarm detection (risk 2).
3. 7 of 25 favorites are "shortcut" items with no `<res>`. The UI leaves them
   out (handover decision). The other 18 are `instantPlay`: 5 play direct, 13
   through the queue. None played on a speaker yet (needs Alex's approval).
4. A TV source (`x-sonos-htastream`) reports `NOT_IMPLEMENTED` position and an
   empty title; the UI should show "TV".
5. Offline marking: 270 s with no activity, or SSDP `byebye`. Discovery
   runs every 5 minutes, which is more than 270 s, so a room idle for 2
   minutes gets a `GetVolume` as a liveness check.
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
8. AVTransport events carry `CurrentValidPlayModes`
   (`SHUFFLE,REPEAT,REPEATONE,CROSSFADE`), `AlarmRunning` and `SnoozeRunning`;
   GroupRenderingControl events carry `GroupVolumeChangeable` (0 for the
   Port). These give the "applies" flags and the alarm signal without
   guesswork. A polled stream can show the stream file name (with the
   location query) as its title; the controller shows the station then.
9. The Browse `UpdateID` ("8") and the event's `FavoritesUpdateID`
   ("RINCON_...,1175") have different forms; compare event values only.
10. Group volume is not an exact ratio. From a snapshot of 6 and 12, group
    volume 30 gave 28 and 32, and 3 gave 2 and 4; a return to 9 gave 6 and 12
    exactly. This is the Sonos rule (the app uses the same calls). Right after
    a join, `GetGroupVolume` counts the coordinator only for a few seconds; a
    snapshot taken then holds one room.
11. A queue on its first track has no `Previous` in `CurrentTransportActions`;
    the second track has it.
