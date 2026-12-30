# Sonos Controller

Firmware that turns a small touchscreen into a Sonos remote, for houses that don't have Home Assistant. Join it to your WiFi and it finds the speakers and talks straight to them, so there's no server to run. It's built on [ESPHome](https://esphome.io).

## The devices

| Device | What it's for | Status |
|---|---|---|
| Panel: Guition JC4880P443C, 4.3" touchscreen (ESP32-P4) | The whole house: playback, volume, groups, favorites, alarms, and a photo screensaver from a public iCloud shared album | Released, updates itself |
| Dial: M5Stack Dial, small round screen with a ring (ESP32-S3) | One room: the ring is the volume, a press plays or pauses, a swipe up opens favorites | In development, build it yourself |

## Install the panel

Open the [install page](https://alexives.github.io/sonos_controller/) in Chrome or Edge on a computer (Firefox and Safari can't reach a USB port from a web page), connect the panel over USB-C, and follow the steps. After that, the panel checks for a new version every 6 hours and installs it at night. You can turn that off on its settings page.

There's no install page for the Dial yet, so it has to be built and flashed from a computer.

## Build it

[mise](https://mise.jdx.dev) installs the ESPHome version that the project uses:

```sh
mise install
cd esphome
mise exec -- esphome run sonos-panel.yaml   # compile, flash, and show the log
```

| File in `esphome/` | What it builds |
|---|---|
| `release.yaml` | The panel release |
| `sonos-panel.yaml` | The panel for development |
| `dial-release.yaml` | The Dial without the development tools (CI builds it, but nothing publishes it yet) |
| `sonos-dial.yaml` | The Dial for development |

The development builds accept a network flash with no password, and let anyone on your network work the screen through `/ui`. They're handy on a desk, but don't give one to somebody else.

The first flash of a Dial has to go over USB, because it changes the partitions.

## Testing

```sh
make -C tests check
```

This runs the real Sonos code against fake speakers on your own computer, so you don't need any hardware and it won't touch your real speakers. It needs clang, make, and Python 3.

What we're aiming for:

- **Sonos code (`esphome/components/sonos`):** every behavior has a test, including what happens when a speaker is slow, gone, or sends garbage. At least 80% of the lines are covered overall, and each file has its own floor in `tests/coverage_floor.json`. The run fails below either one, and also on a memory fault or a data race.
- **Bug fixes:** start with a test that fails, then fix it. If a bug can't be fixed right away, its test goes in marked as quarantined, so a normal run lists it and skips it.
- **Firmware:** both release builds have to compile.
- **Screens and the settings page:** there are no automated tests for these yet, so try the change on a real device and say what you tried.

## Where things are

| Folder | What's in it |
|---|---|
| `esphome/components/sonos` | Everything that talks to the speakers. All of it but `sonos_component` is plain C++ that also runs on a computer |
| `esphome/components/sonos_ui`, `sonos_dial_ui` | The screens of the panel and the Dial |
| `esphome/components/panel_settings` | Saved settings and the settings page |
| `esphome/board` | Pins and hardware for each device |
| `tests` | The tests, the fake speakers, and recorded speaker replies with the private data scrambled |
| `tools` | Helpers, such as `sonosctl`, which looks at real speakers from a terminal (a few of its commands change them, and `usage` says which) |

## Contributing

Issues and pull requests are welcome. If it's a bigger change, open an issue first so we can talk it through before you put a lot of time in.

1. Branch from `main`.
2. Make the change, with tests (see [Testing](#testing)).
3. Run `make -C tests check`, and compile the firmware you changed.
4. Open a pull request that says what changed, why, and what you tried on a real device.

Every push runs three jobs: Tests, Panel Release, and Dial Release. The release jobs only check that the firmware compiles, and they're skipped when only `docs/` changes.

This repo is public, so keep WiFi passwords, album links, speaker IDs, and raw speaker recordings out of it. `tools/anonymize.py` makes recordings safe to share, but read what it wrote before you commit it.

### Working on several things at once

These folders are only on your own computer, and git ignores them:

- `.prompts/`: prompts for separate Claude Code sessions, one file for each task. To start one, open a session in the main folder and say "Show me the prompt in .prompts/<file> and then we'll discuss executing it".
- `.worktrees/`: a second copy of the code for each branch, so several tasks can run at the same time without getting in each other's way.
- `docs/plans/`, `docs/handover/`, `docs/research/`, and `docs/reviews/`: working notes. The rest of `docs/` is for documentation that everybody can read.

```sh
git worktree add --no-track -b fix/something .worktrees/fix-something origin/main
git worktree remove .worktrees/fix-something   # after the merge
```

### Publishing a panel release

Push a tag such as `v0.2.0`. The tests have to pass first. Panels in people's houses pick up the new version by themselves, so try it on a real panel before you tag it.

## License

[GPL v3](LICENSE). The firmware includes ESPHome's C++ code, which is GPL v3, so the firmware has to be too. The other main libraries (LVGL is MIT, ESP-IDF is Apache 2.0) are fine with that.

This is a personal project and isn't affiliated with Sonos.
