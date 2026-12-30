"""Runs the UI test program and compares its pictures with the saved ones.
make -C tests ui runs this in the container: run.py <dial or panel> <program> <output folder>
"""

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

HERE = Path(__file__).parent
TIMEOUT_S = 60  # for each test


def same_picture(bmp: Path, saved_in: Path) -> bool:
    saved = saved_in / f"{bmp.stem}.png"
    png = bmp.with_suffix(".png")
    now = Image.open(bmp).convert("RGB")
    now.save(png)
    if not saved.exists():
        print(f"FAIL picture {bmp.stem}: no saved picture tests/ui/{saved_in.name}/{saved.name}")
        return False
    old = Image.open(saved).convert("RGB")
    if old.size == now.size:
        diff = ImageChops.difference(old, now)
        if diff.getbbox() is None:
            print(f"ok   picture {bmp.stem}")
            return True
        pixels = sum(1 for p in diff.get_flattened_data() if p != (0, 0, 0))
        print(f"FAIL picture {bmp.stem}: {pixels} pixels differ in {diff.getbbox()}, by up to "
              f"{max(high for _, high in diff.getextrema())}")
    else:
        print(f"FAIL picture {bmp.stem}: size {now.size}, saved {old.size}")
    return False


def line_counts(build: Path) -> dict[str, dict[int, int]]:
    """How often each line of our components ran, from the data of GCC."""
    counts: dict[str, dict[int, int]] = {}
    # .gcno: a file that is compiled but never ran has no .gcda.
    for notes in sorted(build.glob("obj/src/esphome/components/*/*.gcno")):
        # A failure here must stop the run, or a file would leave the numbers.
        text = subprocess.run(["gcov", "--json-format", "--stdout", notes], cwd=build, check=True,
                              capture_output=True, text=True).stdout
        for file in (f for line in text.splitlines() for f in json.loads(line)["files"]):
            name = file["file"].rpartition("esphome/components/")[2]
            if (HERE / "components" / name).parent.is_dir():
                continue  # a test version, not the real file
            lines = counts.setdefault(name, {})
            for line in file["lines"]:
                number = line["line_number"]
                lines[number] = max(lines.get(number, 0), line["count"])
    return counts


def run(program: Path, env: dict[str, str]) -> tuple[int | str, str]:
    """The exit code and the output. Each run has its own saved preferences."""
    # Empty is not the same as not set for the program.
    base = {k: v for k, v in os.environ.items() if k != "TEST" or v}
    with tempfile.TemporaryDirectory() as prefs:
        try:
            done = subprocess.run([program], env=base | {"ESPHOME_PREFDIR": prefs} | env, timeout=TIMEOUT_S,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            return done.returncode, done.stdout.decode(errors="replace")
        except subprocess.TimeoutExpired as e:
            return f"no end in {TIMEOUT_S} s", (e.stdout or b"").decode(errors="replace")


def main() -> int:
    sys.stdout.reconfigure(line_buffering=True)  # each line at once, also in CI
    device, program, out = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    out.mkdir(parents=True, exist_ok=True)
    coverage = out / "coverage.json"
    coverage.unlink(missing_ok=True)
    for old in program.parent.rglob("*.gcda"):
        old.unlink()
    for old in (*out.glob("*.bmp"), *out.glob("*.png")):
        old.unlink()
    code = 0
    names = run(program, {})[1].splitlines()
    names = [n.removeprefix("test ") for n in names if n.startswith("test ")]
    if not names or len(set(names)) != len(names):
        print(f"FAIL no tests, or two with the same name: {names}")
        return 1
    only = os.environ.get("TEST") or ""
    with (out / "log.txt").open("w") as log:
        for name in (n for n in names if only in n):
            this, text = run(program, {"UI_TEST": name})
            log.write(f"======== {name}\n{text}")
            for line in text.splitlines():
                if re.match(r"ok  |FAIL|QUARANTINED", line):
                    print(line)
            if this not in (0, 1):
                print(f"FAIL {name}: the program ended with {this}")
            code = code or this
    ok = [same_picture(bmp, HERE / device) for bmp in sorted(out.glob("*.bmp"))]
    if code != 0 or not all(ok):
        print(f"UI tests failed (exit code {code}). The log and the pictures: tests/build/ui-*/out/{device}")
        return 1
    # A part of the tests would give low numbers.
    if not os.environ.get("TEST"):
        coverage.write_text(json.dumps(line_counts(program.parent)))
    return 0


sys.exit(main())
