# Plan: chunk 6, the photo screensaver

Status: **2026-12-20, done on the panel with a real shared album (see Results).**
Plan of record: [`2026-12-20-remaining-work.md`](2026-12-20-remaining-work.md)
part D (approved by Alex on 2026-12-20).

## Goal

When nobody uses the panel, it shows photos from a public iCloud shared
album, with a clock and what plays in the selected room. With no album
link, or an album that gives no photo, the screen dims as before.

## Layout

| Part | Where |
| --- | --- |
| Album link and "Start photos after" | `panel_settings` (own NVS blob, settings page section "Photo album") |
| Album listing | `sonos_ui/album.cpp`: the kitchen panel's `AlbumFetcher` (smac_hass), one change |
| Screen | `sonos_ui.cpp` `build_saver_()`, on LVGL's top layer under the alarm and the toast |
| Photo | `online_image` `photo_image`: JPEG, RGB565, fit into 480×800, two buffers |

## Decisions

1. The link is a runtime setting only: never in the build, never sent back
   to the page, never logged. Tests read it from the 1Password environment
   `sonos_controller` (`icloud_link`), mounted outside the repo.
2. The screensaver starts only after one photo from the album has loaded.
   After 5 failed photos in a row it stays off until the next listing, and
   the screen dims.
3. Photos replace the dim. The first touch only closes them and shows
   home; an alarm closes them and shows the overlay.
4. Two photo buffers (2 × 768 KB PSRAM, not one as planned): the old photo
   stays while the next one loads.
5. Boot order, from the kitchen panel: the album lists 20 s after WiFi
   comes up; a failed listing tries again after 1 min, doubling to 2 h; a
   list older than 90 min is read again after 2 failed photos (photo URLs
   last about 2 h).
6. One TLS connection at a time: no photo download while the album lists,
   and no listing while a photo downloads.

## Results (2026-12-20)

On the panel at 192.168.1.20 with the kitchen album (57 photos in 13
posts, 54 of them HEIC):

1. The album listed 20 s after WiFi; the first photo loaded before the
   screensaver started; it started at 60 s idle ("Start photos after" 1
   minute). Five photos in a row loaded, one a minute, with no error.
2. Screen: a photo fitted with dark bands, the clock (`d120`), and
   "Upstairs Bedroom · pink.mp3".
3. The first touch (over the Play button) closed the photos and pressed
   nothing; the next touch reached Play (dry run). `/ui?alarm=1` closed
   the photos and showed the overlay.
4. A made-up album link: "Album is not public", the photos closed, the
   screen dimmed, retries after 1 then 2 minutes.
5. The album token is in no file, commit or panel log (checked by script
   without printing it).
6. Final firmware (89eef59), 15:36: "saver on photos=57 shown=1", a photo
   with the clock (screenshot); the first touch closed it ("event saver"),
   the second reached Play (dry run); the demo alarm closed it again. The
   now-playing line is empty while the selected room is paused.

Findings:

1. The kitchen fetcher takes the asset's "JPEG full" file first; for a
   HEIC photo that file is HEIC data with `Content-Type: image/jpeg`
   (JPEGDEC error 4, no FFD8). The master's `resJPEGMedRes` (2048 px JPEG,
   0.6–0.9 MB) decodes, so it is taken first. The kitchen panel likely
   skips most of its photos the same way (not checked there).
2. Internal RAM: this board needs `CONFIG_SPIRAM_USE_MALLOC` for the
   Sonos XML (commit a74ed00), and small blocks then fill internal RAM
   (44 KB free, 20 KB largest): the album's TLS failed in the AES DMA
   ("Failed to allocate memory for the array of DMA descriptors"). The
   board now keeps 64 KB internal (`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`)
   and sends blocks from 4 KB up to PSRAM
   (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`): 70–76 KB free after that. Two
   TLS connections at once still failed, so they now take turns.
3. The photo URLs are about 560 characters: http_request's default 512 B
   send buffer gave "Out of buffer"; it is 2048 B now.
4. `online_image` logs each URL at DEBUG; it logs at INFO in this build,
   so photo URLs stay out of the log.
5. An album whose first reply is large (Alex's one-photo test album:
   124 KB) does not parse with `json::parse_json` ("Can not allocate more
   memory"); the kitchen album's is 7 KB. Fixed later on 2026-12-20: the
   first two replies parse in PSRAM with a filter, as the photo list
   already did; the test album lists its 3 photos.
6. Starting a photo download blocks the main loop for 0.4–0.9 s (TLS
   connect), once a minute while photos show.
