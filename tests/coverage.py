"""Line coverage of the Sonos core, per file, against the floor.

    python3 coverage.py clang++ [--raise]

Reads build/coverage/*.profraw, prints a table, writes the HTML report, and
fails when a file is below its floor in coverage_floor.json. --raise moves the
floor up to what is measured (never down).
"""

import json
import math
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
OUT = HERE / "build/coverage"
FLOOR = HERE / "coverage_floor.json"
COMPONENTS = HERE.parent / "esphome/components"
PROGRAMS = ["test_core", "test_discovery", "test_http", "test_controller", "test_fake_network"]


def main():
    cxx, raise_floor = sys.argv[1], "--raise" in sys.argv

    def tool(name, *args):
        # The one that belongs to this compiler.
        path = subprocess.check_output([cxx, f"-print-prog-name={name}"], text=True).strip()
        return subprocess.check_output([path, *map(str, args)], text=True)

    data = OUT / "all.profdata"
    tool("llvm-profdata", "merge", *sorted(OUT.glob("*.profraw")), "-o", data)
    objects = [OUT / PROGRAMS[0]] + [a for p in PROGRAMS[1:] for a in ("-object", OUT / p)]
    core = [COMPONENTS / "sonos", COMPONENTS / "sonos_fake"]
    report = json.loads(tool("llvm-cov", "export", "-summary-only", f"-instr-profile={data}", *objects, *core))
    tool("llvm-cov", "show", "-format=html", f"-output-dir={OUT}", f"-instr-profile={data}", *objects, *core)

    # Each line, for report.py.
    lines, name = {}, None
    for row in tool("llvm-cov", "export", "-format=lcov", f"-instr-profile={data}", *objects, *core).splitlines():
        kind, _, value = row.partition(":")
        if kind == "SF":
            name = pathlib.Path(value).resolve().relative_to(COMPONENTS).as_posix()
        elif kind == "DA":
            number, count = value.split(",")[:2]
            lines.setdefault(name, {})[number] = int(count)
    (OUT / "lines.json").write_text(json.dumps(lines))

    floor = json.loads(FLOOR.read_text()) if FLOOR.exists() else {}
    measured = {pathlib.Path(f["filename"]).name: f["summary"]["lines"] for f in report["data"][0]["files"]}
    measured["TOTAL"] = report["data"][0]["totals"]["lines"]
    low = []
    print(f"{'file':<18}{'lines':>7}{'covered':>9}{'':>3}floor")
    for name, lines in measured.items():
        need = floor.get(name, 0)
        below = lines["percent"] < need
        print(f"{name:<18}{lines['count']:>7}{lines['percent']:>8.1f}%{need:>7}%{'  BELOW' if below else ''}")
        if below:
            low.append(name)
    missing = sorted(set(floor) - set(measured))

    print("\nthe core tests only; make -C tests coverage-all adds the UI tests and every other file")
    print(f"\nreport: {OUT / 'index.html'}")

    if raise_floor:
        # Timing moves a line or two between runs: stay a point below.
        new = {n: max(floor.get(n, 0), math.floor(m["percent"]) - 1) for n, m in measured.items()}
        FLOOR.write_text(json.dumps(new, indent=2) + "\n")
        print(f"floor written: {FLOOR}")
    elif low or missing:
        sys.exit(f"coverage below the floor: {', '.join(low + [m + ' (gone)' for m in missing])}")


main()
