# Plan: chunk 5, releases and updates

Status: **2026-12-20, built and checked locally; the first CI run waits for a
GitHub remote (see Results).** Overview plan:
[`2026-12-19-sonos-panel.md`](2026-12-19-sonos-panel.md) (chunk 5).

## Goal

A family member installs the panel from a web page, and the panel updates
itself. One firmware for every house: no WiFi, password, rooms or time zone
in the build.

## Layout

```
esphome/release.yaml             base + UI + sonos + settings, no dev tools;
                                 OTA password, http_request OTA, update entity
tools/release/make_site.py       install site: page, firmware, manifest.json
install/index.html               ESP Web Tools install page
.github/workflows/release.yml    tag v* -> build, GitHub release, Pages
```

## Steps

1. `release.yaml`: `logger` INFO; network flash behind the panel's password
   (`ota: password: ""` builds the check, `panel_settings` sets it at boot);
   `update: platform: http_request` reads `manifest_url` every 6 h.
2. `panel_settings`: with "Automatic updates" on, a new version installs in
   the install hour (default 03:00). The settings page shows "Update
   available", the version, a "what is new" link and Install.
3. `http_request: verify_ssl: true`: firmware comes over HTTPS from GitHub
   Pages, and a forged manifest could otherwise install anything.
4. `make_site.py`: one manifest for both readers: ESP Web Tools
   (`builds[].parts`, the factory image at offset 0, `new_install_prompt_erase`)
   and the panel (`builds[].ota`: path, MD5, summary, release URL).
5. Workflow: on a `v*` tag, ESPHome 2026.12.1 builds `release.yaml` with the
   tag's version and the repository's Pages manifest URL, makes a GitHub
   release with the files, and deploys the site to Pages. The deploy job
   uses the `github-pages` environment: a required reviewer there is the
   production approval, because every panel reads that manifest.
6. `base.yaml` fixes the default time zone to America/Chicago, so a CI build
   (UTC machine) matches a local one; the settings page changes it.

## Results (2026-12-20)

1. `esphome -s version 0.2.0 -s manifest_url https://example.invalid/... compile release.yaml`:
   success, flash 2.1 MB of 8 MB.
2. No house values in the generated `main.cpp`: no SSID other than the
   placeholder AP name "Sonos Panel Setup" (replaced at boot by "Sonos Panel
   XXXX"), no password, no room IDs, no address. The time zone is the fixed
   default.
3. `make_site.py` made `manifest.json` (version 0.2.0, chipFamily ESP32-P4,
   OTA MD5), the 2.2 MB factory image, the 2.1 MB OTA image and the page.
4. With `verify_ssl: true` on the development build, favorite art from
   external HTTPS still loads (Favorites screenshot).

Checked again on 2026-12-20 after chunk 6: `release.yaml` compiles (2.17 MB),
with no SSID, room ID, address or album link in `main.cpp`, and no
development tools (`/ui`, `/screenshot`). The board file now also sets
`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` and `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`
(chunk 6), so the first release build is a full one.

Not run yet, because there is no GitHub remote: the workflow itself, the
Pages deploy, an update from the manifest on a panel, and an install from
the page. ESP Web Tools needs Chrome or Edge (Web Serial); the page says so.
