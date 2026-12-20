#!/usr/bin/env python3
"""Make the install site for one release: the install page, the firmware
files and manifest.json.

    make_site.py <build dir> <out dir> <version> <release url>

<build dir> is the ESPHome build folder of release.yaml
(esphome/.esphome/build/sonos-panel/build). manifest.json serves two
readers: ESP Web Tools on the install page (builds[].parts, the factory
image at offset 0) and the panel's update check (builds[].ota, the OTA
image and its MD5).
"""

import hashlib
import json
import shutil
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 5:
        print(__doc__)
        return 2
    build, out, version, release_url = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4]
    factory = build / "firmware.factory.bin"
    ota = build / "firmware.ota.bin"
    for f in (factory, ota):
        if not f.is_file():
            print(f"missing {f}")
            return 1
    out.mkdir(parents=True, exist_ok=True)
    shutil.copy(factory, out / "sonos-panel.factory.bin")
    shutil.copy(ota, out / "sonos-panel.ota.bin")
    shutil.copy(Path(__file__).resolve().parents[2] / "install" / "index.html", out / "index.html")
    manifest = {
        "name": "Sonos Panel",
        "version": version,
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": "ESP32-P4",
                "parts": [{"path": "sonos-panel.factory.bin", "offset": 0}],
                "ota": {
                    "path": "sonos-panel.ota.bin",
                    "md5": hashlib.md5(ota.read_bytes()).hexdigest(),
                    "summary": f"Sonos Panel {version}",
                    "release_url": release_url,
                },
            }
        ],
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"site for {version} in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
