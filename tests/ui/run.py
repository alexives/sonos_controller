"""Runs the UI test program and compares its pictures with the saved ones.
make -C tests ui runs this in the container: run.py <program> <output folder>
"""

import json
import os
from pathlib import Path
import re
import subprocess
import sys

from PIL import Image, ImageChops

HERE = Path(__file__).parent
TIMEOUT_S = 120


def same_picture(bmp: Path) -> bool:
    saved = HERE / f"{bmp.stem}.png"
    png = bmp.with_suffix(".png")
    now = Image.open(bmp).convert("RGB")
    now.save(png)
    if not saved.exists():
        print(f"FAIL picture {bmp.stem}: no saved picture tests/ui/{saved.name}")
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


def main() -> int:
    program, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    coverage = out / "coverage.json"
    coverage.unlink(missing_ok=True)
    for old in program.parent.rglob("*.gcda"):
        old.unlink()
    for old in (*out.glob("*.bmp"), *out.glob("*.png")):
        old.unlink()
    log = out / "log.txt"
    with log.open("w") as f:
        try:
            code = subprocess.run([program], stdout=f, stderr=subprocess.STDOUT, timeout=TIMEOUT_S).returncode
        except subprocess.TimeoutExpired:
            print(f"FAIL the test program did not end in {TIMEOUT_S} s")
            code = 1
    for line in log.read_text(errors="replace").splitlines():
        if re.match(r"ok  |FAIL|QUARANTINED|\d+ passed", line):
            print(line)
    ok = [same_picture(bmp) for bmp in sorted(out.glob("*.bmp"))]
    if code != 0 or not all(ok):
        print(f"UI tests failed (exit code {code}). The log and the pictures: tests/build/ui-*/out")
        return 1
    # A part of the tests would give low numbers.
    if not os.environ.get("TEST"):
        coverage.write_text(json.dumps(line_counts(program.parent)))
    return 0


sys.exit(main())
