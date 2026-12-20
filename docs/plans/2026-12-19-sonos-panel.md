# Plan: Sonos-only firmware for the 4.3" panel

Status: **drafted 2026-12-19, revised 2026-12-20 (4.3" panel first, kitchen panel
design, five chunks with the UI as a separate plan). Approved as a whole on
2026-12-20.**

Background, research and the reasons behind each decision:
[`../research/2026-12-19-design-context.md`](../research/2026-12-19-design-context.md).

**Users:** family houses with no Home Assistant and no ESPHome server. Alex
will probably not run this firmware on their own panels, and keeps a test panel
for releases.

## 1. Base

- **Hardware:** Guition JC4880P443C (ESP32-P4 + ESP32-C6 over SDIO, 4.3"
  MIPI-DSI panel, `mipi_dsi` model `JC4880P443`, GT911 touch at 0x5D), portrait
  480×800. Copy the display, touch, backlight and `esp32_hosted` blocks from
  `~/repos/hass_config/esphome/desk-display.yaml`. Keep the board blocks in their
  own file, so a 10.1" board (JC8012P4A1C) can be added later.
- **Design:** the "Modern" design of the kitchen panel in `~/repos/smac_hass`
  (mockups: the "Modern" page of the Kitchen Panel Mockups canvas; code:
  `kitchen_panel/components/kitchen/kitchen_ui.cpp`). Same colors, Fredoka
  fonts and Material Design Icons, resized for 480×800 portrait. Pages,
  layout and sizes: the approved mockups plan,
  [`2026-12-20-mockups.md`](2026-12-20-mockups.md).
- **Firmware:** ESPHome with one custom C++ component, `sonos`. LVGL pages in
  YAML. No `api:` block. `web_server_base` serves the custom settings page; the
  standard `web_server` entity page is not used.
- **Protocol:** UPnP/SOAP on port 1400, for S1 and S2. The local websocket API
  on port 1443 is out of scope, behind one transport interface so it can be
  added later.
- **Clock:** `time: platform: sntp`, with a time zone setting.

## 2. Discovery and rooms

1. Find speakers with mDNS `_sonos._tcp`, with SSDP
   (`urn:schemas-upnp-org:device:ZonePlayer:1`) as a fallback.
2. Read each speaker's household ID. Households stay internal and never appear
   in the UI.
3. Read the group layout, alarms and favorites for each household from one
   speaker in it.
4. Hide bridges, satellites, Subs and bonded speakers with the SoCo rules
   (`Invisible="1"`, `ChannelMapSet`, `HTSatChanMapSet`). Send requests for a
   satellite to its parent.
5. Identify rooms by UUID, never by name.
6. Show all rooms in one list. In the group editor, a room that cannot join the
   selected group is grey and not selectable, with a reason such as "Cannot
   group with Kitchen". Different household and offline are both reasons.

## 3. State

1. Subscribe to UPnP events (GENA); receive NOTIFY messages on a small HTTP
   server on the panel.
2. Subscribe to AVTransport and GroupRenderingControl on each group
   coordinator; ZoneGroupTopology and AlarmClock on one speaker per household.
3. 1200 s subscription timeout with automatic renewal. Poll every 10 s if a
   subscription fails.
4. Mark a speaker offline after 270 s with no activity, or on SSDP `byebye`.
5. Re-read alarms only when `AlarmListVersion` rises, and favorites only when
   `FavoritesUpdateID` changes.

## 4. Commands and art

- A queue and a worker task send SOAP calls, so a slow speaker cannot freeze
  the UI.
- Album art comes from `/getaa` on port 1400 and is decoded by the P4 hardware
  JPEG decoder (as `jpeg_stream` does for cameras on the LCARS panel).
- Show a control only if the speaker answers for it. The service description
  is not enough: the Port's `/xml/RenderingControl1.xml` lists `NightMode`,
  but `GetEQ NightMode` returns error 402 on it. Read each value at startup
  (and on its event) and hide the control on an error. Transport buttons
  follow `CurrentTransportActions`; a fixed-volume room (`GetOutputFixed` =
  1) has no volume slider. This also covers S1 speakers.

## 5. Features

| Feature | Sonos call |
|---|---|
| Groups | Join: `SetAVTransportURI` with `x-rincon:<coordinator uid>`. Leave: `BecomeCoordinatorOfStandaloneGroup` |
| Favorites | List for the selected room (`Browse FV:2`). Radio, line-in, audiobook: play the URI with its `resMD`. Otherwise: clear the queue, `AddURIToQueue`, play from the queue |
| Transport | `Play`, `Pause`, `Next`, `Previous`, `Seek` |
| Volume | `SetGroupVolume`, `SetVolume` per room, `SetMute` |
| Alarm alert | Full-screen overlay with Snooze (`SnoozeAlarm`) and Stop |
| Playback options | `SetCrossfadeMode`, `SetPlayMode` (shuffle/repeat) |

## 6. Settings page (`http://<panel>/`, one page)

All configuration lives on one page so it is easy to find.

- **Speakers:** show/hide switch per room, stored by UUID. New rooms are shown
  by default. A hidden room does not appear on the panel and cannot be grouped
  from it.
- **Favorites:** show/hide switch per playable favorite, stored by its `res`
  URI. New favorites are shown by default.
- **Panel:** default room, "Return to default room after" (default 60 s),
  screen dim time, time zone.
- **Updates:** "Update available" with an Install button, an "Automatic
  updates" switch (on by default), and the automatic install time.
- **Password:** "Change password" (asks for the current one; warns that the
  label on the back of the display is now out of date).
- **Firmware:** manual firmware upload.
- **Logs:** live log view.

## 7. Password and setup

1. At first boot the panel makes a random 12-character password and stores it
   in NVS.
2. The panel starts the fallback AP with that password. The screen shows the AP
   name, the password and a WiFi QR code until WiFi setup completes. Write the
   password on the back of the display.
3. The phone joins the AP; the captive portal takes the home WiFi credentials.
4. The same password protects the settings page (a login form; the panel's
   settings QR page also gives a sign-in token, `http://<panel IP>/?token=…`;
   either sets a login cookie), network flash (`ota: platform: esphome` with `password: ""`, then
   `set_auth_password()` at boot) and the fallback AP.
5. A USB flash with "erase" on the ESP Web Tools page clears NVS: the panel
   starts as new, with a new password.

## 8. Updates and releases

1. Publishing a GitHub Release starts CI, which runs `esphome compile` with a
   pinned ESPHome version on one generic config (no per-house values, no
   secrets).
2. CI uploads the factory image, the OTA image and `manifest.json` (`name`,
   `version`, `builds[].chipFamily`, `ota.path`, `ota.md5`, optional `summary`,
   `release_url`) to the release. The manifest and the ESP Web Tools install
   page go to GitHub Pages.
3. Before the `production` environment approval, flash the release onto the
   test panel. Check the screen, WiFi, and an update from the previous release.
4. Panels check the manifest every 6 h (`update: platform: http_request`). They
   install on an Install press, or automatically at the configured time. The
   automatic install does not check for playback.
5. Each P4 release embeds the C6 firmware (`esp32_hosted` update,
   `type: embedded`, SHA256), so the two chips never get out of step.
6. OTA rollback (needs `safe_mode`) recovers from an image that does not boot.
7. No beta channel.
8. One board for now. A second board needs its own manifest URL and its own CI
   build: both boards are `chipFamily` ESP32-P4, so one manifest cannot tell
   them apart.
9. Integrity: HTTPS with certificate checks (`verify_ssl` defaults to true) plus
   MD5. No image signing, same as ESPHome's own firmware.

Caution for local builds: the update check treats any version that differs from
the manifest as an update, so a panel with a local build will be replaced by the
production release at the next automatic install. Turn off automatic updates on
a panel that runs a local build.

## 9. Order of work

The work is in five chunks. This plan is the overview; each chunk gets its own
detailed plan before work on it starts. The UI (chunks 2 and 3) is a separate
line of work with its own plan, so it can go on beside chunk 1.

0. **Pre-work:** update the C6 on the 4.3" panel to esp-hosted 3.1.0 and flash
   the base build (`esphome/sonos-panel.yaml`: board, captive portal WiFi,
   network flash, web log, one status label).
1. **Sonos component:** the protocol core in plain C++ (no ESPHome types, BSD
   sockets, so the same code builds on the Mac and on ESP-IDF), a test program
   on the Mac that runs each call against real speakers, then a thin ESPHome
   layer (actions, triggers, logs). Test YAML on the 4.3" panel, no LVGL. Done
   when the panel finds the speakers, follows their state from events, and
   runs each command in section 5.
2. **Mockups:** see
   [`2026-12-20-mockups.md`](2026-12-20-mockups.md).
3. **UI:** LVGL pages on top of the component, from the approved mockups.
4. **Settings page, password and setup flow.**
5. **CI release workflow and the GitHub Pages install page.**

## 10. Risks

1. Sonos does not document the UPnP API and can change it.
2. Running-alarm detection and `SnoozeAlarm` are new (neither HA nor SoCo does
   them). Test during a real alarm.
3. Multicast discovery through `esp32_hosted` on the C6 is untested.
4. S1 support is untested until a house with S1 speakers tries it.
5. The event parser must handle escaped XML inside XML (`LastChange`).
6. Two setup steps need a check during the build: the AP password must be set
   before the WiFi component starts its AP, and the settings page must protect
   the firmware upload with the run-time password (the `web_server` OTA
   platform checks compile-time `web_server_base` credentials).

## Later ideas (not in this plan)

- "Send diagnostics" button for remote support of family panels.
- Local websocket API (port 1443) as a second transport.
- 10.1" panel (JC8012P4A1C, landscape 1280×800) as a second board.
- Alarm list (`ListAlarms`, `UpdateAlarm`), sleep timer
  (`ConfigureSleepTimer`), night mode and speech enhancement (`SetEQ`):
  dropped from v1 in the mockup review, 2026-12-20.
