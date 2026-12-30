#!/usr/bin/env python3
"""Sends good and bad HTTP messages to the event port (1401) of a real M5 Dial.

  python3 tools/dial_http_test.py <address of the Dial>

It checks that each message is answered or refused as expected, and that the
Dial still answers after it. This is the only test of the RAM check in
http.cpp, which runs only on the chip.

- For the Dial only: the 60 KB messages must not fit in its RAM. A panel has
  PSRAM and can accept them.
- It does not see a restart. Read the serial log at the same time:
  esphome logs sonos-dial.yaml --device /dev/cu.usbmodem...
"""
import socket
import sys
import time

if len(sys.argv) != 2:
    sys.exit(__doc__)
HOST = sys.argv[1]


def send(data):
    t = time.time()
    try:
        s = socket.create_connection((HOST, 1401), 15)
        s.settimeout(15)
        try:
            s.sendall(data)
        except OSError:
            pass  # refused before all of it was sent
        try:
            r = s.recv(200)
            out = r.split(b"\r\n")[0].decode() if r else "closed, no reply"
        except ConnectionResetError:
            out = "closed (reset), no reply"
        s.close()
    except OSError as e:
        out = "ERROR %r" % e
    return out, time.time() - t


N = b"NOTIFY /test HTTP/1.1\r\nSID: uuid:test\r\n"
CH = N + b"Transfer-Encoding: chunked\r\n\r\n"


def chunk(b):
    return b"%x\r\n" % len(b) + b + b"\r\n"


def cl(n, body):
    return N + b"Content-Length: %d\r\n\r\n" % n + body


CASES = [
    ("small valid", cl(4, b"body"), "reply"),
    ("small chunked", CH + chunk(b"x" * 300) + b"0\r\n\r\n", "reply"),
    ("20 KB, Content-Length", cl(20000, b"x" * 20000), "reply"),
    ("12 KB in chunks of 3000", CH + chunk(b"x" * 3000) * 4 + b"0\r\n\r\n", "reply"),
    ("huge Content-Length", cl(99999999999999999999, b"abc"), "refused"),
    ("Content-Length that overflowed the check", cl(4294967295, b"abc"), "refused"),
    ("chunk of ffffffff", CH + b"ffffffff\r\nabc", "refused"),
    ("256 KB + 1", cl(262145, b"abc"), "refused"),
    ("60 KB, one chunk (RAM check)", CH + chunk(b"x" * 60000) + b"0\r\n\r\n", "refused"),
    ("60 KB in chunks of 3000 (RAM check)", CH + chunk(b"x" * 3000) * 20 + b"0\r\n\r\n", "refused"),
    ("60 KB, Content-Length (RAM check)", cl(60000, b"x" * 60000), "refused"),
    ("23000 stated, 24000 sent", cl(23000, b"x" * 24000), "reply"),
    ("1500 headers", N + b"".join(b"h%d:\r\n" % i for i in range(1500)) + b"\r\n", "refused"),
]
bad = 0
for name, data, want in CASES:
    out, sec = send(data)
    ok = out.startswith("HTTP/") if want == "reply" else out.startswith("closed")
    time.sleep(1)
    alive, _ = send(cl(4, b"body"))
    ok = ok and alive.startswith("HTTP/")
    bad += not ok
    print(f"{time.strftime('%H:%M:%S')} {'ok  ' if ok else 'FAIL'} {name}: {out} ({sec:.1f} s); then: {alive}", flush=True)
    time.sleep(2)
print("failures:", bad)
sys.exit(1 if bad else 0)
