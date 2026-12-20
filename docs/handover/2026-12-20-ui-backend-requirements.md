# Backend requirements from the UI mockup review

Date: 2026-12-20. Source: the mockup plan,
[`../plans/2026-12-20-mockups.md`](../plans/2026-12-20-mockups.md), and the
overview plan, [`../plans/2026-12-19-sonos-panel.md`](../plans/2026-12-19-sonos-panel.md).

This file lists what the LVGL UI (chunk 3) needs from the `sonos` component
(chunk 1) and from the settings page (chunk 4). The overview plan already
carries the edits in section 6. The mockups are approved; the canvas is
https://claude.ai/artifact/6UwEhR3SLtpUTg2qGQn4Cr.

## 1. What the UI shows (for context)

Seven pages, portrait 480×800:

1. **Home:** the selected group. Album art, title, artist, a written state,
   previous / play-pause / next, a group volume slider, and small icon
   buttons for shuffle, repeat and crossfade (each hidden when it does not
   apply). Buttons to Groups, Favorites, and a settings QR page.
2. **Groups:** one scrolling list, one row per group ("Kitchen + 2",
   "Playing · The Current"). A tap selects the group and opens its row in
   place: small player card, one row per member (volume slider, Remove), then
   [Add speakers] [Group all]. Add speakers lists the other rooms with
   "+ Add"; rooms that cannot join are grey with a reason.
3. **Favorites:** tiles; a tap plays on the selected group.
4. **Settings QR:** QR code to the web settings page with a login token.
5. **Alarm overlay:** Snooze and Stop while an alarm sounds.
6. **Setup:** AP name, password, WiFi QR code (first boot).
7. **Web settings page** (phone).

After 60 s with no touch (configurable), the UI selects the default room
again. That timer is UI-side; the component only needs to expose the default
room setting.

## 2. Data the component must expose

### Rooms (one per visible room; key: UUID)

| Field | Notes |
|---|---|
| `uuid`, `name` | Name for display only; never a key. Room names (and favorite titles) can hold emoji (Alex's rooms: "🍳 Kitchen", "🛋 Living Room"); the Fredoka font has no emoji glyphs, so strip emoji or expose a display name without them. |
| `household_id` | Internal; used for eligibility. |
| `online` | Offline after 270 s with no activity, or SSDP `byebye`. |
| `hidden` | From the settings page show/hide switch. A hidden room is not in any list. |
| `group_id`, `is_coordinator` | From ZoneGroupTopology. |
| `volume` (0–100), `mute` | Per room (RenderingControl). |
| `fixed_volume` | `GetOutputFixed` = 1 (e.g. a Port with line out). The UI hides the slider for that room, with no label. It is left out of the group volume. |

### Groups (key: coordinator UUID)

| Field | Notes |
|---|---|
| `coordinator`, `members` | Members in a stable order, coordinator first. |
| `display_name` | "Kitchen", "Kitchen + 2". |
| `transport_state` | Playing, Paused, Stopped, Transitioning. |
| `source` | Queue, radio/stream, line-in, TV (home theater), none. Drives the written state and the placeholder icon. |
| `title`, `artist`, `album` | From AVTransport `CurrentTrackMetaData`; radio uses the station name and the stream title. |
| `art_url` | Track art; fetched via `/getaa` on port 1400. |
| `allowed_actions` | Parsed from `CurrentTransportActions`: Play, Pause, Next, Previous, Seek. Radio and line-in have no Next or Seek. |
| `shuffle`, `repeat` (off / all / one) | From `CurrentPlayMode`. Plus whether play mode applies to the current source (not for radio or line-in). |
| `crossfade` | From `CurrentCrossfadeMode`. Plus whether it applies. |
| `group_volume`, `group_mute` | GroupRenderingControl. |
| `playing_favorite` | Which favorite (if any) plays now: match the current URI to a favorite's `res`. The Favorites page marks that tile "Playing". |

### Eligibility (for the Add speakers list)

For a room and the selected group: `can_join` and, when false, a reason
string. Reasons: "Cannot group with <coordinator name>" (different household),
"Offline". A room that is already in the selected group is not in the list.

### Favorites (per household)

From `Browse FV:2`: `title`, `description` (service name), `album_art_uri`,
`type` (`r:type`), `res`, `resMD`.

- The UI lists only `instantPlay` favorites. `shortcut` favorites (artists,
  music service folders) have an empty `<res>` and open a music service page
  in the Sonos app, so the panel cannot play them. Measured: 7 of the 25
  favorites on Alex's household are `shortcut`.
- **Favorite art: decided 2026-12-20, tiles show art when the favorite has
  it**, else a plain gradient tile. Favorite art URLs are external HTTPS
  (e.g. `is1-ssl.mzstatic.com`, 400×400 JPEG), not `/getaa`, so the
  component needs an HTTPS fetch and a JPEG decode, scaled to the tile art
  size (56 px in the mockup). Fetch in the background, cache, and keep the
  tile usable while the art loads or when it fails.
- **Hidden favorites:** the settings page has a show/hide switch per playable
  favorite. Store the setting by a stable key: the favorite's `res` URI (the
  `FV:2/<n>` item id can change when favorites are edited in the Sonos app).
  A new favorite shows by default.

### Alarm

A running-alarm signal per group (start and end), with what the overlay needs:
the room or group name and the alarm time. See overview plan risk 2:
`GetRunningAlarmProperties` returns error 800 with no alarm running; its
behavior during an alarm is untested.

### Change notifications

One callback (or trigger) per kind, so the UI redraws only what changed:
topology changed, group state changed, room volume changed, favorites changed,
alarm started, alarm ended.

## 3. Commands the UI calls

All go through the command queue and worker task, so a slow speaker cannot
freeze the UI.

| UI action | Call |
|---|---|
| Play, Pause, Next, Previous | `Play`, `Pause`, `Next`, `Previous` on the coordinator. |
| Group volume drag | `SnapshotGroupVolume` when the drag starts, then `SetGroupVolume` while it moves. Sonos changes each member in proportion, so members keep their ratio. Coalesce: send only the newest value when calls queue up. |
| Room volume drag | `SetVolume` on that room. Same coalescing. Not offered for a fixed-volume room. |
| Shuffle, repeat | `SetPlayMode` (one call sets both: NORMAL, SHUFFLE, SHUFFLE_NOREPEAT, REPEAT_ALL, REPEAT_ONE, SHUFFLE_REPEAT_ONE). |
| Crossfade | `SetCrossfadeMode`. |
| + Add (room joins the selected group) | `SetAVTransportURI` with `x-rincon:<coordinator uuid>` on that room. The room leaves its old group; a group with no rooms left goes away. |
| Remove (room leaves) | `BecomeCoordinatorOfStandaloneGroup` on that room. Never offered for the coordinator. The room becomes its own group. |
| Group all | Join every room that can join (same household, online, not hidden). |
| Play a favorite | Radio, line-in, audiobook: play the URI with its `resMD`. Otherwise: clear the queue, `AddURIToQueue`, play from the queue. |
| Snooze, Stop (alarm) | `SnoozeAlarm`; Stop on the coordinator. |

Not needed by the v1 UI: `Seek`, `ListAlarms` / `UpdateAlarm` (the alarm list
is dropped), `ConfigureSleepTimer`, `SetEQ` (night mode and speech are
dropped), mute buttons.

## 4. Which controls a speaker has

The service description is not a reliable guide. Measured 2026-12-20:

| Call | Port (Turntable) | Beam (Kitchen) |
|---|---|---|
| `/xml/RenderingControl1.xml` lists `NightMode`, `SpeechEnhanceEnabled` | yes | yes |
| `GetEQ NightMode` | error 402 | 0 |
| `GetEQ DialogLevel` | error 402 | 1 |
| `GetSupportsOutputFixed` | 1 | 0 |
| `GetOutputFixed` | 1 | 0 |
| `GetVolume` | 100 | 15 |

Rule: read each value at startup (and on the matching event) and hide the
control when the speaker returns an error. This replaces "show a control if
the service description lists its action" in section 4 of the overview plan.

## 5. Settings page (chunk 4)

1. **Login by token.** The panel's settings QR page shows a QR code for
   `http://<panel IP>/?token=<token>`. The page checks the token and sets a
   login cookie. This replaces HTTP Basic for the settings page. Network flash
   keeps the password. Use the IP address, not a `.local` name (some Android
   phones cannot resolve `.local`).
2. **Favorites section.** A show/hide switch for each playable
   (`instantPlay`) favorite, with its art, title and service. Artists and
   folders are not listed. Hidden by `res` URI (section 2).
3. **Return timeout.** "Return to default room after", in the Panel section,
   default 60 s.
4. **Default room** (already in the overview plan) is the room the timeout
   returns to.

## 6. Overview plan edits (approved and applied 2026-12-20)

1. Section 4: replace the service description rule with the probe rule
   (section 4 above).
2. Section 5: drop the alarm list row; drop `ConfigureSleepTimer` and `SetEQ`
   from the Settings row.
3. Section 6: add the return timeout setting and the Favorites show/hide
   section.
4. Section 7: the settings page uses the token login, not HTTP Basic.
5. "Later ideas": add the alarm list, the sleep timer, night mode and speech
   enhancement.

## 7. Tests to add

1. Group volume: a group with the Port (fixed volume) in it; a drag to 0 and
   back keeps the member ratio.
2. Join and leave: a room joins from another group; the old group goes away
   when it has no rooms left; a removed room shows as its own group.
3. Transport actions: radio shows no Next; an album queue shows all.
4. Favorites: only `instantPlay` items listed; each type plays (album,
   playlist, radio station, track).
5. Alarm: snooze and stop during a real alarm.
