"""The install site of a release (tools/release/make_site.py), from two small
stand-ins for the firmware.

    python3 test_make_site.py
"""

import hashlib
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tools/release/make_site.py"
URL = "https://github.com/someone/repo/releases/tag/v1.2.3"
MANIFEST_URL = "https://someone.github.io/repo/manifest.json"


def image(chip, text):
    """The header of a firmware image (the chip's number is at byte 12), then text."""
    return bytes([0xE9]) + bytes(11) + chip.to_bytes(2, "little") + bytes(10) + text


PANEL_OTA, DIAL_OTA = image(18, b"panel ota"), image(9, b"dial ota")


def update_for(manifest, variant):
    """What ESPHome's update check does (http_request_update.cpp): it stops at
    a build without a chip family, and takes the first one of its own chip.
    Every field it needs must be a string. Gives the firmware's URL and MD5."""
    assert isinstance(manifest["name"], str) and isinstance(manifest["version"], str)
    for build in manifest["builds"]:
        if not isinstance(build.get("chipFamily"), str):
            return None
        if build["chipFamily"] == variant:
            path, md5 = build["ota"]["path"], build["ota"]["md5"]
            assert isinstance(path, str) and isinstance(md5, str)
            if "http" not in path:
                path = MANIFEST_URL[: MANIFEST_URL.rindex("/") + 1] + path
            return path, md5
    return None


class MakeSite(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = pathlib.Path(tmp.name)
        self.panel, self.dial, self.out = self.dir / "panel", self.dir / "dial", self.dir / "site"
        for folder, factory, ota in (
            (self.panel, b"panel factory", PANEL_OTA),
            (self.dial, b"dial factory", DIAL_OTA),
        ):
            folder.mkdir()
            (folder / "firmware.factory.bin").write_bytes(factory)
            (folder / "firmware.ota.bin").write_bytes(ota)

    def run_script(self, *args):
        args = args or (self.panel, self.dial, self.out, "1.2.3", URL)
        return subprocess.run([sys.executable, SCRIPT, *args], capture_output=True, text=True)

    def manifest(self):
        r = self.run_script()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return json.loads((self.out / "manifest.json").read_text())

    def test_files(self):
        self.manifest()
        self.assertEqual(
            sorted(p.name for p in self.out.iterdir()),
            ["index.html", "manifest.json", "quick-start.html", "sonos-dial.factory.bin", "sonos-dial.ota.bin",
             "sonos-panel.factory.bin", "sonos-panel.ota.bin"],
        )
        for name, content in (
            ("sonos-panel.factory.bin", b"panel factory"),
            ("sonos-panel.ota.bin", PANEL_OTA),
            ("sonos-dial.factory.bin", b"dial factory"),
            ("sonos-dial.ota.bin", DIAL_OTA),
            ("index.html", (ROOT / "install/index.html").read_bytes()),
            ("quick-start.html", (ROOT / "install/quick-start.html").read_bytes()),
        ):
            self.assertEqual((self.out / name).read_bytes(), content, name)

    def test_the_install_page_finds_the_image_of_each_chip(self):
        m = self.manifest()
        self.assertEqual(m["version"], "1.2.3")
        self.assertIs(m["new_install_prompt_erase"], True)
        # One name for both: the install window shows it before it knows the chip.
        self.assertEqual(m["name"], "Sonos Controller")
        self.assertEqual(
            {b["chipFamily"]: b["parts"] for b in m["builds"]},
            {
                "ESP32-P4": [{"path": "sonos-panel.factory.bin", "offset": 0}],
                "ESP32-S3": [{"path": "sonos-dial.factory.bin", "offset": 0}],
            },
        )
        self.assertEqual(len(m["builds"]), 2)

    def test_the_dial_has_room_for_the_manifest(self):
        # MAX_MANIFEST in dial_update.cpp: with a larger one the Dial never updates again.
        self.manifest()
        self.assertLessEqual((self.out / "manifest.json").stat().st_size, 4096)

    def test_a_device_finds_the_update_for_its_own_chip(self):
        m = self.manifest()
        for variant, file, ota in (
            ("ESP32-P4", "sonos-panel.ota.bin", PANEL_OTA),
            ("ESP32-S3", "sonos-dial.ota.bin", DIAL_OTA),
        ):
            self.assertEqual(
                update_for(m, variant),
                (f"https://someone.github.io/repo/{file}", hashlib.md5(ota).hexdigest()),
            )
        self.assertIsNone(update_for(m, "ESP32-C6"))

    def test_the_texts_name_the_right_device(self):
        ota = {b["chipFamily"]: b["ota"] for b in self.manifest()["builds"]}
        self.assertEqual(ota["ESP32-P4"]["summary"], "Sonos Panel 1.2.3")
        self.assertEqual(ota["ESP32-S3"]["summary"], "Sonos Dial 1.2.3")
        for o in ota.values():
            self.assertEqual(o["release_url"], URL)

    def test_the_page_uses_only_files_of_the_site(self):
        self.manifest()
        page = (self.out / "index.html").read_text()
        used = re.findall(r"""(?:href|src|manifest)=["']([^"'#]+)["']|fetch\(["']([^"']+)""", page)
        local = {a or b for a, b in used if not (a or b).startswith("https://")}
        self.assertIn("manifest.json", local)
        self.assertIn("quick-start.html", local)
        for name in local:
            self.assertTrue((self.out / name).is_file(), name)

    def test_a_missing_file_makes_no_site(self):
        for folder in (self.panel, self.dial):
            for name in ("firmware.factory.bin", "firmware.ota.bin"):
                with self.subTest(file=f"{folder.name}/{name}"):
                    content = (folder / name).read_bytes()
                    (folder / name).unlink()
                    r = self.run_script()
                    self.assertEqual(r.returncode, 1)
                    self.assertIn(str(folder / name), r.stdout)
                    self.assertFalse(self.out.exists())
                    (folder / name).write_bytes(content)

    def test_firmware_of_another_chip_makes_no_site(self):
        r = self.run_script(self.dial, self.panel, self.out, "1.2.3", URL)
        self.assertEqual(r.returncode, 1)
        self.assertIn("not firmware for the ESP32-P4", r.stdout)
        # The Dial's file is checked too, and a file that is no firmware.
        for bad in (PANEL_OTA, b"\0" + DIAL_OTA[1:], b"\xe9"):
            (self.dial / "firmware.ota.bin").write_bytes(bad)
            r = self.run_script()
            self.assertEqual(r.returncode, 1)
            self.assertIn("not firmware for the ESP32-S3", r.stdout)
        self.assertFalse(self.out.exists())

    def test_wrong_number_of_arguments(self):
        r = self.run_script(self.panel, self.out, "1.2.3", URL)
        self.assertEqual(r.returncode, 2)
        self.assertIn("make_site.py <Panel build dir> <Dial build dir>", r.stdout)


if __name__ == "__main__":
    unittest.main()
