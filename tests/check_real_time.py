"""No test waits for a fixed time, and none looks at the real clock: a busy
computer would make it fail, and every wait makes the tests slower.

    python3 check_real_time.py

Fails on a sleep or a real clock in the C++ files of the tests and of the fake
speakers. Where one is right, say why in a comment at the end of the line, or on
the line above. Above the first line of a function or another block that ends
with {, it is for the whole block:

    // real time: <why>
"""

import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
FOLDERS = [HERE, HERE.parent / "esphome/components/sonos_fake"]

SLEEP = r"\b(?:sleep_for|sleep_until|usleep|nanosleep|sleep|pause_ms|vTaskDelay)\s*\("
CLOCK = r"\b(?:steady_clock|system_clock|high_resolution_clock)\b|\b(?:gettimeofday|clock_gettime|real_ms|steady_ms)\s*\("
# Calls of a member, and the names that a test gives itself (HttpTime::sleep), are not the real one.
NOT_REAL = re.compile(r"(?:\.|->)\s*sleep\s*\(|\bvoid sleep\s*\(")
WHY = re.compile(r"//\s*real time:(.*)")
INSTEAD = {
    "sleep": "wait for the event with a long limit, as until() does, or move the clock of the test",
    "clock": "use the clock of the test (clock_for_test, HttpTime, chip::pass), or check the order of events",
}


def block_end(lines, first):
    """The last line of the block that lines[first] opens."""
    indent = len(lines[first]) - len(lines[first].lstrip())
    for i in range(first + 1, len(lines)):
        line = lines[i]
        if line.lstrip().startswith("}") and len(line) - len(line.lstrip()) <= indent:
            return i
    return first


def faults(text):
    """(line number, what is wrong) for each fault in one file."""
    lines = text.splitlines()
    allowed, out = set(), []
    for i, line in enumerate(lines):
        why = WHY.search(line)
        if why is None:
            continue
        if not why[1].strip():
            out.append((i + 1, "the comment gives no reason: // real time: <why>"))
            continue
        allowed.add(i)
        if line.lstrip().startswith("//") and i + 1 < len(lines):
            following = lines[i + 1]
            whole = following.rstrip().endswith("{") and not following.startswith("namespace")
            allowed.update(range(i + 1, (block_end(lines, i + 1) if whole else i + 1) + 1))
    for i, line in enumerate(lines):
        code = NOT_REAL.sub("", line.split("//")[0])
        for kind, found in (("sleep", re.search(SLEEP, code)), ("clock", re.search(CLOCK, code))):
            if found and i not in allowed:
                out.append((i + 1, f"{found[0].rstrip('( ')}: {INSTEAD[kind]}"))
    return sorted(out)


def files():
    for folder in FOLDERS:
        for path in sorted(folder.rglob("*")):
            if path.suffix in (".cpp", ".h") and HERE / "build" not in path.parents:
                yield path


def main():
    count = 0
    for path in files():
        for line, what in faults(path.read_text()):
            print(f"{path.relative_to(HERE.parent)}:{line}: {what}", file=sys.stderr)
            count += 1
    if count:
        sys.exit(f"{count} times real time in the tests. If one is right, say why: // real time: <why>")


if __name__ == "__main__":
    main()
