# Sonos component API for the UI (chunk 3)

Date: 2026-12-20. Answers
[`2026-12-20-ui-backend-requirements.md`](2026-12-20-ui-backend-requirements.md)
sections 2–4. Code: `esphome/components/sonos/` (`model.h` for the data,
`controller.h` for the commands, `sonos_component.h` for the ESPHome side).

## 1. Shape

- The `sonos` component runs a plain C++ `sonos_core::Controller` on its own
  FreeRTOS task. Every speaker call runs on that task, so a slow speaker
  cannot freeze the UI.
- The UI reads a copy of the state with `id(sonos_ctl).snapshot()` (a
  `sonos_core::State`). The copy is consistent, and the UI can keep it.
- The UI sends commands with `id(sonos_ctl).controller().<command>(...)`.
  A command only queues work. Its result comes back as a change (an event
  from the speaker), or as `on_command_failed`.
- Change triggers and callbacks run on the ESPHome main loop, so LVGL calls
  are safe in them.
- Keys are UUIDs (`RINCON_...`): a room by its uuid, a group by its
  coordinator's uuid, favorites by their `id` (`FV:2/377`). Names are for
  display only.

```yaml
external_components:
  - source: { type: local, path: components }
    components: [sonos]

sonos:
  id: sonos_ctl
  on_group_change:
    - lambda: |-
        auto s = id(sonos_ctl).snapshot();
        auto *g = s.group(id);   // `id` = the coordinator uuid
        if (g) { /* redraw the player card for g */ }
```

Options: `discovery_interval` (5min), `event_port` (1401), `poll_interval`
(10s), `offline_after` (270s), `task_stack_size` (16384).

## 2. Change notifications

One trigger per kind. Each trigger gets two `std::string` arguments: `id`
and `text`. The same kinds are available in C++ with
`add_on_change_callback(sonos_core::Change::GROUP, cb)`.

| YAML trigger | `Change` | `id` | When |
|---|---|---|---|
| `on_topology_change` | `TOPOLOGY` | "" | Rooms or groups changed: layout, names, online, hidden, default room. Redraw the Groups page. |
| `on_group_change` | `GROUP` | coordinator | Now playing, transport, play mode, group volume, playing favorite, alarm flags. |
| `on_room_volume_change` | `ROOM_VOLUME` | room uuid | Room volume, mute or fixed volume. |
| `on_favorites_change` | `FAVORITES` | household | The favorites list. |
| `on_alarm_started` | `ALARM_STARTED` | coordinator | An alarm sounds on this group. Show the alarm overlay. |
| `on_alarm_ended` | `ALARM_ENDED` | coordinator | The alarm stopped (or was snoozed off). Hide the overlay. |
| `on_command_failed` | `COMMAND_FAILED` | target uuid | `text` says what failed, e.g. `Play: UPnP error 701`. |

Changes of the same kind and id coalesce between two main loop passes.

## 3. Data (`model.h`)

### `State`

| Member | Notes |
|---|---|
| `rooms` | `std::vector<RoomState>`, visible rooms, sorted by label. |
| `groups` | `std::vector<GroupState>`, sorted by display name. |
| `favorites` | `std::vector<Favorite>`, playable favorites of every household. |
| `default_room` | Room uuid, "" if not set. |
| `version` | Goes up on every change. |
| `room(uuid)`, `group(coordinator)`, `group_of_room(uuid)`, `favorite(id)` | Lookups; `nullptr` if not found. |
| `favorites_for(coordinator)` | The favorites of that group's household (the Favorites page). |
| `eligibility(room, coordinator)` | The Add speakers rule (section 3.4). |

### 3.1 `RoomState`

| Field | Notes |
|---|---|
| `uuid` | The key. |
| `name` | As set in the Sonos app; can hold emoji ("🍳 Kitchen"). |
| `label` | `name` without emoji ("Kitchen"). Use this with Fredoka, which has no emoji. |
| `ip`, `household_id`, `group_id`, `coordinator`, `is_coordinator` | From ZoneGroupTopology. |
| `online` | False after `offline_after` with no activity (events, replies, SSDP alive), or at once on SSDP `byebye`. A room idle for 2 minutes gets a `GetVolume` to check. |
| `hidden` | Set by the settings page. A hidden room is in no list. |
| `volume` (0–100, -1 unknown), `mute` | RenderingControl, by event. |
| `fixed_volume` | `GetOutputFixed` = 1 (the Port "Turntable"). Hide the slider, with no label. |
| `volume_available` | False when `GetVolume` failed: hide the slider (probe rule). |

### 3.2 `GroupState`

| Field | Notes |
|---|---|
| `coordinator` | The key. |
| `members` | Coordinator first, then by label. Stable. |
| `display_name` | "Kitchen", "Kitchen + 2" (labels, no emoji). |
| `hidden` | Every member is hidden: leave the group out of lists. |
| `play_state` | `PlayState::PLAYING`, `PAUSED`, `STOPPED`, `TRANSITIONING`, `UNKNOWN`. `play_state_name()` gives text. Raw value in `transport_state`. |
| `source` | `Source::NONE`, `QUEUE`, `STREAM` (radio and other streams), `LINE_IN`, `TV`. From the AVTransportURI. `source_name()` gives text. |
| `title`, `artist`, `album`, `station` | Radio: `title` is the song from `streamContent` if the station sends one, else the station name. |
| `art_url` | Absolute URL. Track art from the speaker is `http://<speaker>:1400/getaa?...`; radio art can be external `https://`. "" if none. |
| `actions` | `TransportActions`: `play`, `pause`, `stop`, `next`, `previous`, `seek`. From `CurrentTransportActions`. Measured: radio has `play` and `stop`, TV has only `play`, a queue has all six except `previous` on its first track. Hide buttons that are false. |
| `shuffle`, `repeat` (`Repeat::OFF`, `ALL`, `ONE`), `crossfade` | Current values. |
| `play_modes` | `PlayModeSupport`: `shuffle`, `repeat`, `repeat_one`, `crossfade`. Which controls apply now. From the speaker's `CurrentValidPlayModes` event; if the group is polled, from the source (queue: all, else none). Hide controls that are false. |
| `group_volume` (0–100), `group_mute` | GroupRenderingControl. |
| `group_volume_changeable` | False when every member has fixed volume. |
| `playing_favorite` | Favorite `id` that plays now, or "". Matches the AVTransportURI or the enqueued URI to a favorite's `res`. Works for radio favorites; a favorite played through the queue matches only while its URI is the enqueued URI. |
| `alarm_running`, `snooze_running`, `alarm` | `AlarmInfo`: `id`, `start_time` ("07:00:00"), `room_uuid`, `room_label`. Valid while `alarm_running`. |
| `subscribed` | False: the group has no events and is polled every `poll_interval`. |

### 3.3 `Favorite`

`id`, `household_id`, `title`, `description` (service name, e.g. "Sonos
Radio", "Apple Music"), `album_art_uri` (external HTTPS), `type`, `uri`,
`res_md`, `plays_direct` (radio and similar: no queue). Only `instantPlay`
favorites are in the list; `shortcut` favorites are left out (7 of 25 on
Alex's household).

### 3.4 `Eligibility` (Add speakers)

`State::eligibility(room_uuid, coordinator)` gives:

| Case | `listed` | `can_join` | `text` |
|---|---|---|---|
| Room already in the group | false | false | |
| Room hidden | false | false | |
| Other household | true | false | "Cannot group with Kitchen" |
| Offline | true | false | "Offline" |
| Otherwise | true | true | |

`reason` (`JoinReason`) gives the same case as an enum.

### 3.5 Helpers

`strip_emoji()`, `play_state_name()`, `source_name()`, `repeat_name()`,
`make_play_mode()`, `parse_play_mode()`.

## 4. Commands (`controller.h`)

Group commands take the coordinator uuid.

| UI action | Call | Sends |
|---|---|---|
| Play, Pause, Next, Previous | `play(c)`, `pause(c)`, `next(c)`, `previous(c)` | `Play`, `Pause`, `Next`, `Previous` |
| Group volume drag start | `begin_group_volume(c)` | `SnapshotGroupVolume` |
| Group volume drag move | `set_group_volume(c, v)` | `SetGroupVolume`; coalesced, only the newest value is sent |
| Room volume drag | `set_room_volume(room, v)` | `SetVolume`; coalesced. Refused for a fixed-volume room. |
| Shuffle, repeat | `set_play_mode(c, shuffle, repeat)` | `SetPlayMode` (one call for both) |
| Crossfade | `set_crossfade(c, on)` | `SetCrossfadeMode` |
| + Add | `join(room, c)` | `SetAVTransportURI x-rincon:<c>` on the room |
| Remove | `leave(room)` | `BecomeCoordinatorOfStandaloneGroup`. Refused for the coordinator of a group with members. |
| Group all | `group_all(c)` | `join` for every room with `can_join` |
| Play a favorite | `play_favorite(c, favorite_id)` | Direct: `SetAVTransportURI` + `Play`. Queue: `RemoveAllTracksFromQueue`, `AddURIToQueue`, `SetAVTransportURI x-rincon-queue`, `Seek`, `Play`. |
| Snooze | `snooze_alarm(c, minutes = 10)` | `SnoozeAlarm` |
| Stop (alarm) | `stop_alarm(c)` | `Stop` |
| Stop (transport) | `stop_playback(c)` | `Stop` |

Settings: `set_room_hidden(room, hidden)`, `set_default_room(room)`. The
settings page (chunk 4) stores them and sets them at boot; the component
does not store them. The "return to the default room after 60 s" timer is
UI-side.

**Status:** every command above has run against the real speakers
(`sonosctl cmdtest`, 30 checks) except `snooze_alarm`, which needs a running
alarm. Group volume follows the Sonos rule, not an exact ratio; a return to
the start value gives the start member volumes again.

## 5. What the UI does itself

1. Skip `hidden` rooms and groups in every list.
2. Use `label` and `display_name`, not `name`, with the Fredoka font.
3. Hide transport buttons and play mode controls that do not apply
   (`actions`, `play_modes`).
4. Hide the slider, with no label, for `fixed_volume`; also hide it when
   `volume_available` is false.
5. Keep the slider value it drags; the event from the speaker confirms it.
6. Fetch and decode art. `/getaa` art is JPEG over HTTP from the speaker;
   favorite art is external HTTPS (open question in the mockups).

## 6. How to see it

- Mac: `make -C tools/sonosctl sonosctl && tools/sonosctl/sonosctl watch 30`
  runs the same controller, prints each change, then the whole UI state
  (groups, members, actions, play modes, Add speakers list, favorites).
- Panel: `esphome/sonos-test.yaml` has one logging lambda per trigger. The
  web log at `http://<panel IP>/` shows `[ui]` lines.
