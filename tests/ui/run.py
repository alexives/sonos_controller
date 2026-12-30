"""Runs the UI test program and compares its pictures with the saved ones.
make -C tests ui runs this in the container: run.py <program> <output folder>
"""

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


def main() -> int:
    program, out = sys.argv[1], Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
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
    return 0


sys.exit(main())
