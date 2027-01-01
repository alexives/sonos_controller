#!/usr/bin/env python3
"""Make the install site for one release: the install page, the quick start
guide, the firmware files of the Panel and the Dial, and one manifest.json for both.

    make_site.py <Panel build dir> <Dial build dir> <out dir> <version> <release url>

A build dir is the ESPHome build folder of release.yaml or dial-release.yaml
(esphome/.esphome/build/sonos-panel/build, .../sonos-dial/build).

manifest.json has two readers, and both find their build by the chip:
- ESP Web Tools on the install page reads builds[].parts, the factory image
  at offset 0.
- The update check of a device reads builds[].ota, the OTA image and its MD5.
Panels that people already have read it at the same address, so keep its
name, its fields, and one build for each chip.
"""

import hashlib
import json
import shutil
import sys
from pathlib import Path

INSTALL = Path(__file__).resolve().parents[2] / "install"
# The install page, and the quick start guide for the Panel that it links to.
PAGES = ("index.html", "quick-start.html")
# File name, name for people, chip family, and the chip's number in the header
# of a firmware image.
DEVICES = (
    ("sonos-panel", "Sonos Panel", "ESP32-P4", 18),
    ("sonos-dial", "Sonos Dial", "ESP32-S3", 9),
)


def check(ota: Path, family: str, chip: int) -> None:
    """The OTA image starts with 0xE9 and has the chip's number at byte 12."""
    head = ota.read_bytes()[:14]
    if len(head) < 14 or head[0] != 0xE9 or int.from_bytes(head[12:14], "little") != chip:
        raise ValueError(f"{ota} is not firmware for the {family}")


def make_site(builds, out: Path, version: str, release_url: str) -> None:
    """builds: the build dirs, in the order of DEVICES. Checks everything
    before it writes, so a bad build makes no site."""
    for build, (_, _, family, chip) in zip(builds, DEVICES):
        for name in ("firmware.factory.bin", "firmware.ota.bin"):
            if not (build / name).is_file():
                raise ValueError(f"missing {build / name}")
        check(build / "firmware.ota.bin", family, chip)

    out.mkdir(parents=True, exist_ok=True)
    for page in PAGES:
        shutil.copy(INSTALL / page, out / page)
    entries = []
    for build, (file, name, family, _) in zip(builds, DEVICES):
        shutil.copy(build / "firmware.factory.bin", out / f"{file}.factory.bin")
        shutil.copy(build / "firmware.ota.bin", out / f"{file}.ota.bin")
        entries.append(
            {
                "chipFamily": family,
                "parts": [{"path": f"{file}.factory.bin", "offset": 0}],
                "ota": {
                    "path": f"{file}.ota.bin",
                    "md5": hashlib.md5((out / f"{file}.ota.bin").read_bytes()).hexdigest(),
                    "summary": f"{name} {version}",
                    "release_url": release_url,
                },
            }
        )
    manifest = {
        "name": "Sonos Controller",
        "version": version,
        "new_install_prompt_erase": True,
        "builds": entries,
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")


def main() -> int:
    if len(sys.argv) != 6:
        print(__doc__)
        return 2
    panel, dial, out, version, release_url = sys.argv[1:]
    try:
        make_site((Path(panel), Path(dial)), Path(out), version, release_url)
    except ValueError as e:
        print(e)
        return 1
    print(f"site for {version} in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
