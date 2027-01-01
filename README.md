# Sonos Controller

Sonos makes some lovely music, but their app changes frequently, it can be complicated to control, and it means you have to have a phone. That's not really feasible for kids or guests. This bridges that gap with a little touchscreen that's easy to use.

You put it on your WiFi, it finds your speakers, and that's pretty much it.

It runs on two things right now:

- The Guition JC4880P443C, a 4.3" touchscreen. This one does the whole house: volume, groups, favorites, alarms, and it'll show photos from an iCloud album when nobody's using it.
- The M5Stack Dial, which is a little round screen with a knob. It just does one room.

Both have a settings page you can open from your phone. That's where you hide the favorites you don't want, or drag them into the order you like. It's just for that one device, so nothing changes in Sonos.

Anything plugged into a speaker shows up after your favorites, so you can put a record on in the living room and play it in the kitchen. A TV is in there too, but only for the room with the soundbar. Not every speaker says whether something's plugged in, so if there's one you don't use, hide it or move it like any other favorite.

## Installing it

Plug it into your computer and go to the [install page](https://alexives.github.io/sonos_controller/). It's the same page for both, and it figures out which one you plugged in. You'll need Chrome, Edge or a recent Firefox, since Safari can't talk to USB.

Both update themselves after that.

## Building it

You'll need [mise](https://mise.jdx.dev), which gets you the right version of [ESPHome](https://esphome.io).

```sh
mise install
cd esphome
mise exec -- esphome run sonos-panel.yaml  # or sonos-dial.yaml
```

Those two are the dev builds. They're handy, but anyone on your network can control the screen or flash it _without a password_, so use `release.yaml` or `dial-release.yaml` for anything you're giving away. Also, the first flash on a Dial has to be over USB.

## Tests

```sh
make -C tests check
```

This runs against fake speakers, so it won't start blasting music in your kitchen. You'll need [Node.js](https://nodejs.org) for the settings page's script.

If you're fixing a bug, write the test that fails first. `make -C tests coverage-all` (needs Docker) shows the coverage of everything, screens too. The Panel's main screens and the Dial's home screen have tests too (`make -C tests ui`, needs Docker), and a new one is just a file in `tests/ui/panel` or `tests/ui/dial`.

## Contributing

New code needs tests, and that includes the screens. CI checks the coverage of every file and fails if one drops below its floor. If you add tests, run `make -C tests floor-all` (needs Docker) and commit the new floors, so we don't lose the ground you gained. Tests don't sleep or look at the real clock, so that they also pass on a busy computer: `make -C tests check` stops at one that does, unless a comment says why (`// real time: <why>`). If something really can't be tested off the device, say so in the PR and tell me how you tried it.

Go for it! If it's something big, open an issue first so we can talk about it before you spend a bunch of time on it. Otherwise, branch from `main`, run the tests, and open a PR.

The repo is public, so please don't commit WiFi passwords, album links, or raw recordings from your speakers. `tools/anonymize.py` will scramble a recording for you, but look it over before you commit it.

If you see `.prompts`, `.worktrees`, or folders like `docs/plans` in the `.gitignore`, those are my local notes, Claude prompts, and extra checkouts for working on a few things at once.

To release the firmware for both, push a tag like `v0.2.0`. People's touchscreens and Dials update themselves, so try it on real ones first.

## License

[GPL v3](LICENSE), because ESPHome's C++ code is GPL v3 and it's baked into the firmware. Not affiliated with Sonos.
