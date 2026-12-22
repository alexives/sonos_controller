"""Works a development Dial over the network and saves its screen as a PNG.

    python3 tools/dialshot.py <ip> out.png [key=value ...]

Each key=value goes to GET /ui first, for example dry=1 turn=2 swipe=up
press=1 tap=120,30 demo=alarm (demo= ends it) room=Kitchen (until a
restart, not saved) max=40 (the maximum volume, saved). Use dry=1 to send nothing to
the speakers. sleep=<seconds> waits here.
"""

import struct
import sys
import time
import urllib.request
import zlib

SIZE, ROWS = 240, 16


def get(ip, query):
    with urllib.request.urlopen(f"http://{ip}/ui?{query}", timeout=10) as r:
        return r.read()


def main():
    ip, out, *steps = sys.argv[1:]
    for step in steps:
        if step.startswith("sleep="):
            time.sleep(float(step[6:]))
        else:
            get(ip, step)
            time.sleep(0.3)
    if out == "-":
        return
    time.sleep(0.4)
    raw = b"".join(get(ip, f"shot={y}") for y in range(0, SIZE, ROWS))
    lines = bytearray()
    for y in range(SIZE):
        lines.append(0)
        for x in range(SIZE):
            (p,) = struct.unpack_from(">H", raw, (y * SIZE + x) * 2)
            inside = (x - 119.5) ** 2 + (y - 119.5) ** 2 <= 120**2
            lines += bytes((
                (p >> 11) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31,
            )) if inside else b"\x60\x60\x60"

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    with open(out, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(lines))) + chunk(b"IEND", b""))


main()
