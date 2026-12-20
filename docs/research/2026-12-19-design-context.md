# Design context: Sonos-only panel firmware

Research, measurements and decisions from the design session on 2026-12-19.
The plan itself is in
[`../plans/2026-12-19-sonos-panel.md`](../plans/2026-12-19-sonos-panel.md).

## Goal

A firmware for the Guition 10.1" ESP32-P4 panel (JC8012P4A1C) that only does
Sonos, with no Home Assistant behind it: local discovery, group management,
favorites, alarm acknowledgement (snooze/stop), and basic settings such as
crossfade. The panels go to family members' houses.

Related repos (reference only):

- `~/repos/hass_config/esphome/lcars-panel.yaml`: Alex's LCARS panel on the
  same hardware, portrait 800×1280, HA-backed. Source of the display, GSL3680
  touch (`jtenniswood/esphome-media-player` external component) and
  `esp32_hosted` blocks. Partition table: two 0x7C0000 (7.75 MB) app slots.
- `~/repos/smac_hass`: the parents' HA install; steampunk kitchen panel on the
  same hardware in landscape 1280×800, built with ESPHome + LVGL.

## Measurements on Alex's speakers (read-only)

Probed 2026-12-19 from the Mac.

- mDNS `_sonos._tcp` found 8 players. All are S2 (`swGen` 2, version 27.5),
  one household: Play:3 (Upstairs Bedroom), Play:1 (Living Room), One SL ×3
  (Bathroom, Guest Room, Upstairs Bath), Beam (Kitchen, 192.168.1.39), Sub,
  Port (Turntable).
- On the Kitchen Beam, port 1400:
  - `GetZoneGroupState` returned 13 KB of XML.
  - `ListAlarms` returned 3 alarms.
  - `Browse FV:2` returned 25 favorites.
  - `GetCrossfadeMode` returned 0.
  - `/xml/AVTransport1.xml` lists `SnoozeAlarm`, `GetRunningAlarmProperties`,
    `SetCrossfadeMode`, `ConfigureSleepTimer`.
  - `GetRunningAlarmProperties` returned error 800 with no alarm running;
    behaviour during an alarm is untested.
- Port 1443: `/api/v1/players/local/info` answered with header
  `X-Sonos-Api-Key: 123e4567-e89b-12d3-a456-426655440000`: API version 1.55.0,
  websocket `wss://192.168.1.39:1443/websocket/api`.

## Prior art

### Standalone ESP32 Sonos libraries

ESP32Sonos, javos65/Sonos-ESP32 (last updated 2020), koweblomke/esp32-sonos-display:
play/pause/volume only. None handles groups, favorites or alarms. Use as
examples only.

### Home Assistant `components/sonos` (SoCo 0.32.6)

- Discovery: SSDP `urn:schemas-upnp-org:device:ZonePlayer:1` + mDNS
  `_sonos._tcp`, plus manual hosts polled every 60 s. The first speaker found
  is used to read the topology; speakers are created from `visible_zones`, the
  rest are marked invisible.
- Subscriptions: `alarmClock`, `avTransport`, `contentDirectory`,
  `deviceProperties`, `renderingControl`, `zoneGroupTopology`; timeout 1200 s,
  auto-renew. Fallback poll every 10 s.
- Availability: checked every 60 s; offline after 270 s with no activity, or
  on SSDP `byebye`.
- Alarms and favorites are cached per household and re-read only when
  `AlarmListVersion` / `FavoritesUpdateID` from events changes.
- Playing a favorite (`media_player.py` `_play_favorite`): radio, line-in and
  audiobooks use `play_uri` with `resource_meta_data`; everything else clears
  the queue, `add_to_queue(favorite.reference)`, `play_from_queue(0)`.
- HA lists and edits alarms but does not detect a running alarm or snooze.

### SoCo

- `discovery.py`: SSDP M-SEARCH to 239.255.255.250:1900, optional subnet scan.
- `zonegroupstate.py`: hides `Invisible="1"` members and bonded
  `ChannelMapSet` / `HTSatChanMapSet`; forwards satellite polls to the parent
  because satellites can return stale payloads. One cache per household.
- `join()`: `SetAVTransportURI` with `x-rincon:<uid>`; `unjoin()`:
  `BecomeCoordinatorOfStandaloneGroup`.
- No `SnoozeAlarm` or running-alarm support.

### Music Assistant

- `providers/sonos` (S2) uses aiosonos 0.5.2: the local websocket API on port
  1443 with a fixed public API key. Namespaces: groups, playback, playback
  metadata/session, group and player volume, audio clip, home theater,
  settings (read). No favorites, alarms or crossfade.
- Even MA falls back to UPnP: `upnp.py` says the websocket API "sets only the
  home theater options, and sends no event when a setting changes".
- Discovery by mDNS only; waits 5 s, reads `/api/v1/players/local/info`,
  ignores players without the `PLAYBACK` capability (satellites).
- `providers/sonos_s1` uses SoCo (UPnP), which shows UPnP covers S1.

Conclusion: UPnP on port 1400 is the only API that covers every needed feature
on both S1 and S2.

### ESPHome 2026.12.1 source (Alex's mise install)

- `update: platform: http_request`: one required `source` URL; polls every 6 h;
  selects the build whose `chipFamily` matches; marks an update available when
  the manifest version is **not equal** to `esphome: project: version` (no
  ordering, so downgrades are possible). Only checks; something must call
  `update.perform`.
- `ota: platform: http_request`: downloads and checks MD5.
- `http_request`: `verify_ssl` defaults to true (ESP-IDF certificate bundle).
- `web_server` OTA platform depends only on `network` and `web_server_base`.
  `web_server_base` credentials are compile-time `const char*` values.
- `ota: platform: esphome`: `set_auth_password()` exists for run-time passwords
  when the config has `password: ""`.
- `wifi`: `WiFiComponent::set_ap()` and `WiFiAP::set_password()` are public.
- `esp32_hosted` has an update platform for the C6: `type: embedded` (image in
  the P4 firmware, SHA256) or `type: http`.
- OTA rollback needs `safe_mode`.

### ESPHome release practice

Read the workflows of `esphome/firmware`, `esphome/workflows`, Apollo
Automation MSR-2 and `jtenniswood/esphome-media-player`:

- A GitHub Release (or a CI draft release) triggers `esphome compile` with a
  pinned ESPHome version.
- Factory image, OTA image and `manifest.json` (with MD5) go on the release.
- Apollo and esphome-media-player host the manifest and an ESP Web Tools page
  on GitHub Pages; ESPHome's own firmware uses Cloudflare R2.
- ESPHome uses `beta` / `production` channels with a GitHub environment per
  channel.
- None signs firmware images.

## Decisions and reasons

| Decision | Reason |
|---|---|
| ESPHome + custom `sonos` component | Reuses the working display, touch, C6 WiFi, captive portal and OTA. Updates without HA work via `http_request`. Plain ESP-IDF would only add signing and task control. |
| UPnP on port 1400 only | Only API with favorites, alarms and settings on S1 and S2. |
| Households internal only | Rooms in different households are not really "elsewhere" to users; they just cannot group. Show them grey with a reason. |
| One custom settings page | All configuration in one place, easy to discover. The standard page cannot list speakers found at run time. |
| GitHub Releases + Pages | Usual ESPHome practice, free, stable URL. rio_grande is not reachable from family houses. |
| Install button + automatic install at a set time, can be turned off | Family panels must stay current without help. No playback check. |
| C6 firmware embedded | P4 and C6 can never get out of step; a mismatch could cut WiFi and block all later updates. |
| MD5 + HTTPS, GitHub `production` environment approval | Matches ESPHome's own practice. |
| No beta channel | Alex flashes their own test panel locally. |
| ~~Landscape 1280×800~~ (replaced 2026-12-20) | Was: rooms and now playing on one screen. Now the 4.3" panel (JC4880P443C, portrait 480×800) comes first, with the smac_hass kitchen panel Modern design; the 10.1" panel is a later second board. |
| Per-panel random password, shown at setup, written on the back, editable | A shared password would be readable from the public firmware. MAC-based password was rejected. |
| Same password for settings page, network flash and fallback AP | One password per panel for family members. |
| WiFi QR code on screen during setup | Phone joins the AP with no typing. |

## Source clones

Clones used for this research were in the session scratchpad, which is
temporary. Upstream: `home-assistant/core` (`homeassistant/components/sonos`),
`music-assistant/server` (`music_assistant/providers/sonos*`),
`music-assistant/aiosonos`, `SoCo/SoCo`.
