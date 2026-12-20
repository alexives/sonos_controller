# Plan: chunk 4, the web settings page

Status: **2026-12-20, done on the panel; Alex's phone check passed.**
Overview plan: [`2026-12-19-sonos-panel.md`](2026-12-19-sonos-panel.md)
(chunk 4, sections 6 and 7). Design: canvas `Web.dc.html` and
[`2026-12-20-mockups.md`](2026-12-20-mockups.md) section 5 items 5, 6, 8.

## Goal

`http://<panel IP>/` on a phone changes the panel's settings, stored in NVS:
rooms and favorites shown or hidden, default room, return timeout, dim time,
time zone, automatic updates, password; plus logs and a firmware upload.
Sign-in by the QR code token or by the password.

## Layout

```
esphome/components/panel_settings/
  panel_settings.{h,cpp}   NVS storage, AP and OTA password, web handler
  web_page.h               the sign-in page and the settings page (HTML, CSS, JS)
```

`web_server` is gone from `base.yaml`: its page on `/`, its event log and
its entity controls have no sign-in. `sonos-test.yaml` keeps it.

## Steps

1. Storage (chunk 3 step 1), plus thread safety: the password and token
   behind a lock; web changes queued and applied on the main loop; the
   state JSON made on the main loop every 2 s.
2. Sign-in: `/?token=<token>` or `POST /login` (password) sets an HttpOnly,
   SameSite=Strict cookie that holds the token. A wrong password waits 1 s.
   A new password makes a new token, so old QR codes and other browsers are
   signed out. Compares run in constant time.
3. API: `GET /api/state`, `POST /api/set` (k, v), `POST /api/password`,
   `GET /api/log` (last 80 lines), `POST /api/firmware` (raw body to the
   OTA backend; the request is refused unless signed in).
4. The settings page from `Web.dc.html`; the Updates section shows only in a
   build with an `update` entity (chunk 5).
5. Setup AP: name "Sonos Panel XXXX" (last 4 MAC digits), the panel password.
   Release builds also give network flash the panel password (`ota_id`).
6. Dim: the backlight goes to 15% after the "Dim the screen after" time with
   no touch; a touch or an alarm brings it back.

## Decisions

- Time zones: a fixed list of 10 IANA names, each with its DST rule in C++
  (ESPHome has no runtime POSIX parser). Alex confirmed the short list is
  fine (2026-12-20).
- Hidden favorites are kept by a hash of the `res` URI, so a renamed or moved
  favorite keeps its state.
- The IDF web server sends no 3xx with extra headers; sign-in answers 200
  with a page that moves to `/`.

## Results (2026-12-20)

On the panel at 192.168.1.20, with curl:

1. Sign-in: `/` with no cookie gives the sign-in page; `/api/state` 401;
   wrong password 401; wrong token 401; token sign-in sets the cookie.
2. State: 8 rooms (Turntable "Fixed volume"), 18 favorites, art URLs.
3. Each setting changed through `/api/set` and showed on the panel: Upstairs
   Bedroom left the Groups list, "Dreaming" left Favorites, Kitchen showed
   as default room on the settings QR page, the panel returned from Bathroom
   to Kitchen after 30 s, the clock moved to New York time (Mac 13:44
   Chicago, panel 2:45), "Screen dimmed" logged at 60 s idle.
4. A change with no cookie: 401.
5. Firmware upload: no cookie refused; 4 KB of random data 400 "The panel
   did not take that file"; the real 2.1 MB `firmware.ota.bin` 200 in 45 s,
   the panel restarted on it, and every setting was still there.
6. Password: wrong current 400, 5 characters 400, a change 200; the browser
   stays signed in; the old QR token and old password give 401; the new
   password signs in. Changed back to the original. The password never
   shows in the log.
7. Test values restored afterwards.

Findings:

1. A screenshot is 1.1 MB at about 42 KB/s on this WiFi link (RSSI −65 dBm),
   so it takes 22–27 s; the network flash upload runs at about 55 KB/s.
2. The light component writes no log line for a brightness change here;
   `sonos_ui` logs "Screen dimmed" and "Screen bright" itself.

Open: open the page on a phone through the panel's QR code (Alex).

## Follow-up (2026-12-20)

1. Alex opened the page on a phone through the QR code: works.
2. "Default room" starts with "Last selected room" (the default); the
   settings QR page shows "Last selected" when none is picked.
3. New section "Photo album" (chunk 6): a link field (sent, never sent
   back: `/api/state` has only `album_set`), "Remove link", and "Start
   photos after" (1, 2 or 5 minutes, or Never). The link and the time are
   in their own NVS blob (`panel_settings_album`), so the main blob keeps
   its size and the password stays. The log says only "album link set" or
   "removed".
4. `/api/set` takes values up to 199 characters (album links).
5. `/api/log` keeps the first 90 s after a boot apart from the rolling
   log, so a boot can be read after the fact.
