# Plan: remaining work after chunks 1–5

Status: **2026-12-20, approved; A–E done and checked on the panel; F done
except Alex's Group all test and the deferred items.** Results: chunk 3
plan "Follow-up" (A–C, E), chunk 4 "Follow-up", chunk 6 plan (D). Follows the queue review
with Alex on 2026-12-20. Chunk plans: 3 (UI), 4 (web settings), 5 (release).

## Decisions from the queue review

1. Finger test on the panel failed: group rows take no tap. Cause found:
   plain LVGL boxes take touches by default, so the text column inside a row
   takes the tap. Taps around it work.
2. Phone test of the settings page: works.
3. Snooze test with a temporary alarm: approved, in the Upstairs Bedroom.
4. First-boot test: deferred.
5. Screensaver: plan shown again here (part D) for approval.
6. GitHub remote, push, first release and install test: deferred until
   everything is built and works.

## A. Touch fix and real-touch checks

1. Plain boxes no longer take touches; only buttons, sliders and the two
   scroll lists do (in the code, compiled, not flashed for sure, not
   committed).
2. A dev-only `/ui?tap=x,y` presses the screen at a point through a second
   LVGL input device, so a test goes through LVGL's real hit test. The old
   `/ui?row=` called the action directly and could not find fault 1.
3. A dev-only dry-run switch (`/ui?dry=1`): a tap that would send a speaker
   command logs "would send <command>" and sends nothing. The tap tests run
   with it on, so no speaker changes.
4. Check with taps at screen points: every group row, open-row buttons,
   member Remove, "+ Add", Group all (dry run only), a Favorites tile (art,
   tag and title areas), home buttons, sliders by a press and drag.
5. Alex already checked on the panel (2026-12-20): grouping rooms and a
   favorite from home work. Alex tests Group all on the real speakers at the
   end; no test presses it for real.

## B. Groups: a Favorites button in the open row

1. The open group row gets a "Favorites" button (56 px, white, star icon,
   full width) under Add speakers and Group all.
2. A tap selects that group and opens Favorites ("Plays on <group>").

## C. Return to the last selected room by default

1. Default (no default room picked): the timeout goes back to home and keeps
   the last selected group. The panel remembers the last selected room
   across restarts (NVS, written at most once a minute).
2. With a default room picked on the settings page: the timeout goes back to
   that room, as now.
3. Settings page: the "Default room" list starts with "Last selected room"
   (the default) in place of "First room". The settings QR page shows "Last
   selected" when none is picked.

## D. Screensaver from a public iCloud shared album (chunk 6)

1. Settings page, section "Photo album": a link field for a public iCloud
   shared album ("Public Website" on), kept in NVS and never in the build;
   "Start photos after": 1, 2 or 5 minutes, or Never.
2. With a link set, photos replace the dim after the idle time; with no
   link, the panel dims as now.
3. Screen: each photo fills the 480×800 screen, a new one every minute; a
   landscape photo fits with dark bands, so faces are not cut. A small clock
   in a corner and a line with what plays now in the selected room.
4. The first touch only closes the photos and shows home. An alarm closes
   them and shows the alarm overlay.
5. Code: the kitchen panel's `AlbumFetcher` (own task, PSRAM strings); the
   album list is read again every 2 h because photo URLs expire after about
   2 h. One 480×800 image buffer (768 KB PSRAM).
6. No WiFi: the last photo stays, with a small "Offline" mark.
7. Test with the album link from Alex's 1Password environment, read at run
   time. The link goes into no file, commit, log or message.

## E. Snooze test

`sonosctl alarmtest "Upstairs Bedroom"` (Alex's choice, 2026-12-20): a
one-time alarm about 70 s ahead at volume 5; the panel shows the alarm
overlay (screenshot); the controller snoozes it, then stops it; the alarm is
deleted and the room restored. The room plays pink noise on repeat, so the
restore also presses Play when the room was playing before, and the check
needs it playing its queue again at the same volume, play mode and source.
Alex's three alarms are not touched.

## F. Close-out

1. Chunk 3, 4 and 5 plans updated with the results of A–E; a chunk 6 plan
   for the screensaver with its results.
2. Mac tests pass; release build compiles with no house values.
3. Alex's test of Group all on the real speakers.
4. Then the deferred items: first-boot test, GitHub remote and push, first
   release with the `github-pages` reviewer, install from the page.
