"""The three coverage numbers: Core, Screen and Combined, per file.

    python3 report.py <coverage.json of a UI test>... [--raise]

Merges line results, because clang (the core tests) and GCC (the UI tests, in
Docker) write data that do not mix. A line is covered if any test program ran
it. Reads build/coverage/lines.json (make coverage) and the coverage.json that
ui/run.py writes for each build. Fails when a number or a file is below its floor in
coverage_floor_all.json.

What no test compiles stays in the numbers, as not covered: a whole file, and a
part of a file behind an #if. Its lines are counted from the text, so that count
is a little higher than the compiler's. Code that runs only on the chip is on
the list in chip_only.json and not in the percentages.
"""

import json
import math
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
COMPONENTS = HERE.parent / "esphome/components"
CORE_LINES = HERE / "build/coverage/lines.json"
FLOOR = HERE / "coverage_floor_all.json"
CHIP_ONLY = HERE / "chip_only.json"


def group(name):
    """Core or Screen. Every component folder counts, also a new one."""
    path = pathlib.PurePath(name)
    return "Core" if path.parts[0] == "sonos" and path.stem != "sonos_component" else "Screen"


def code_lines(text, header):
    """Numbers of the lines that hold code, from the text only.

    A header mostly declares things, and a compiler counts only what runs: a
    line counts there if it has a function body or a statement in one.
    """
    blank = lambda m: re.sub(r"[^\n]", " ", m.group())
    text = re.sub(r'R"(\w*)\(.*?\)\1"|/\*.*?\*/', blank, text, flags=re.S)
    out = set()
    for n, line in enumerate(text.split("\n"), 1):
        line = re.sub(r"//.*", "", line).strip()
        if not re.search(r"\w", line) or line.startswith(("#", "namespace", "using ")):
            continue
        if not header or re.search(r"\)\s*(const\s*|override\s*|noexcept\s*)*(->[^{]*)?\{|^return\b|^(if|for|while)\b", line):
            out.add(n)
    return out


def branches(text):
    """Line ranges of each branch of each #if, without the directives."""
    out, stack = [], []
    for n, line in enumerate(text.split("\n"), 1):
        m = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b", line)
        if not m:
            continue
        if not m[1].startswith("if"):
            out.append((stack.pop() + 1, n - 1))
        if m[1] != "endif":
            stack.append(n)
    return out


def chip_only():
    """{file: {line}} from the list. Text marks the place, not line numbers."""
    out = {}
    for e in json.loads(CHIP_ONLY.read_text()):
        lines = (COMPONENTS / e["file"]).read_text().split("\n")
        first = [n for n, line in enumerate(lines, 1) if line.strip() == e["from"]]
        if len(first) != 1:
            sys.exit(f"chip_only.json: {e['file']}: {len(first)} lines are \"{e['from']}\", must be 1")
        last = next((n for n in range(first[0], len(lines) + 1) if lines[n - 1].strip() == e["to"]), None)
        if last is None:
            sys.exit(f"chip_only.json: {e['file']}: no line \"{e['to']}\" after \"{e['from']}\"")
        out.setdefault(e["file"], set()).update(range(first[0], last + 1))
    return out


def lines_that_count(runs, text):
    """The first that has the file says it: clang, for what it compiled. GCC
    splits some statements in another way. The others add what the first did
    not compile: a part behind an #if that only one build has."""
    lines = set(runs[0]) if runs else set()
    for run in runs[1:]:
        new = [part for part in branches(text) if not any(part[0] <= n <= part[1] for n in lines)]
        lines.update(n for n in run if any(first <= n <= last for first, last in new))
    return lines


def measure(sources):
    """{file: {line: was it run}} and {file: lines on the chip list}."""
    data = [json.loads(p.read_text()) for p in sources]
    chip = chip_only()
    result, listed = {}, {}
    for path in sorted([*COMPONENTS.glob("*/*.cpp"), *COMPONENTS.glob("*/*.h")]):
        name = path.relative_to(COMPONENTS).as_posix()
        if any(path.stat().st_mtime > p.stat().st_mtime for p in sources):
            sys.exit(f"{name} is newer than the coverage data: run make -C tests coverage-all")
        text = path.read_text()
        runs = [{int(n): c for n, c in d[name].items()} for d in data if name in d]
        lines = {n: any(r.get(n) for r in runs) for n in lines_that_count(runs, text)}
        compiled = {n for r in runs for n in r}
        code = code_lines(text, path.suffix == ".h")
        if not runs:
            lines = dict.fromkeys(code, False)
        for first, last in branches(text) if runs else []:
            if not any(first <= n <= last for n in compiled):
                lines.update(dict.fromkeys((n for n in code if first <= n <= last), False))
        off = chip.get(name, set())
        listed[name] = len(off & lines.keys())
        lines = {n: hit for n, hit in lines.items() if n not in off}
        if lines or listed[name]:
            result[name] = (lines, bool(runs))
    return result, listed


def main():
    args = [a for a in sys.argv[1:] if a != "--raise"]
    raise_floor = "--raise" in sys.argv
    sources = [CORE_LINES, *map(pathlib.Path, args)]
    for p in sources:
        if not p.exists():
            sys.exit(f"no coverage data in {p}: run make -C tests coverage-all (without TEST)")
    result, listed = measure(sources)

    floor = json.loads(FLOOR.read_text()) if FLOOR.exists() else {}
    totals = {"Core": [0, 0], "Screen": [0, 0], "Combined": [0, 0]}
    percent, low = {}, []

    def row(name, hit, count, note=""):
        percent[name] = p = 100 * hit / count if count else 100.0
        need = floor.get(name, 0)
        if p < need:
            low.append(name)
            note += "  BELOW"
        print(f"{name:<38}{count:>7}{p:>8.1f}%{need:>7}%{note}")

    print(f"{'file':<38}{'lines':>7}{'covered':>9}{'':>3}floor")
    for which in ("Core", "Screen"):
        for name, (lines, compiled) in result.items():
            if group(name) == which:
                hit = sum(lines.values())
                row(name, hit, len(lines), "" if compiled else "  no test compiles it")
                for t in (which, "Combined"):
                    totals[t][0] += hit
                    totals[t][1] += len(lines)
    print()
    for name, (hit, count) in totals.items():
        row(name, hit, count)
    print(f"\nonly on the chip, not in the percentages: {sum(listed.values())} lines (chip_only.json)")
    for name, n in listed.items():
        if n:
            print(f"  {name}: {n}")

    if raise_floor:
        # As in coverage.py: timing moves a line or two between runs.
        new = {n: max(floor.get(n, 0), math.floor(p) - 1, 0) for n, p in percent.items()}
        FLOOR.write_text(json.dumps(new, indent=2) + "\n")
        print(f"floor written: {FLOOR}")
        return
    gone = [f"{n} (gone)" for n in floor if n not in percent]
    if low or gone:
        sys.exit(f"coverage below the floor: {', '.join(low + gone)}")


main()
