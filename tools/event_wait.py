#!/usr/bin/env python3
"""How long does a real speaker wait to deliver an event?

  event_wait.py list             the speakers, and what each one does (reads only)
  event_wait.py run <ip> [n]     measures n times (default 3)

`run` subscribes to the volume events of one speaker. Its first event comes at
once, so nothing about the music or the volume changes. It always unsubscribes.
"""
import html
import http.client
import re
import select
import socket
import sys
import time

EVENTS = "/MediaRenderer/RenderingControl/Event"
LIMIT = 90  # seconds to wait for the speaker to give up, and for a second try


def soap(ip, path, service, action, args=""):
    body = ('<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body>'
            f'<u:{action} xmlns:u="urn:schemas-upnp-org:service:{service}:1">{args}</u:{action}></s:Body></s:Envelope>')
    c = http.client.HTTPConnection(ip, 1400, timeout=5)
    c.request("POST", path, body.encode(), {
        "Content-Type": 'text/xml; charset="utf-8"',
        "SOAPACTION": f'"urn:schemas-upnp-org:service:{service}:1#{action}"'})
    text = c.getresponse().read().decode("utf-8", "replace")
    c.close()
    return text


def discover():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    msg = ("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\n"
           "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n").encode()
    found = set()
    end = time.monotonic() + 4
    for _ in range(3):
        s.sendto(msg, ("239.255.255.250", 1900))
    while time.monotonic() < end:
        try:
            data, peer = s.recvfrom(4096)
        except socket.timeout:
            continue
        if b"Sonos" in data:
            found.add(peer[0])
    return sorted(found)


def list_speakers():
    todo = set(discover())
    if not todo:
        sys.exit("no speakers found")
    while todo:
        text = html.unescape(soap(todo.pop(), "/ZoneGroupTopology/Control", "ZoneGroupTopology", "GetZoneGroupState"))
        for group in re.findall(r"<ZoneGroup .*?</ZoneGroup>", text, re.S):
            members = re.findall(r"<ZoneGroupMember [^>]*>", group)
            shown = [m for m in members if 'Invisible="1"' not in m]
            todo -= set(re.findall(r"http://([\d.]+):1400", group))
            for m in shown:
                ip = re.search(r"http://([\d.]+):1400", m).group(1)
                info = soap(ip, "/MediaRenderer/AVTransport/Control", "AVTransport", "GetTransportInfo",
                            "<InstanceID>0</InstanceID>")
                state = re.search(r"<CurrentTransportState>(\w+)", info)
                name = html.unescape(re.search(r'ZoneName="([^"]*)"', m).group(1))
                version = re.search(r'SoftwareVersion="([^"]*)"', m).group(1)
                print(f"{ip:15} {state.group(1) if state else '?':16} rooms in group {len(shown)}, "
                      f"players {len(members) + group.count('<Satellite ')}, {version}  {name}")


def gena(ip, method, headers):
    c = http.client.HTTPConnection(ip, 1400, timeout=5)
    c.request(method, EVENTS, headers=headers)
    r = c.getresponse()
    r.read()
    c.close()
    return r.status, r.getheader("SID")


def next_connection(server, seconds):
    if not select.select([server], [], [], seconds)[0]:
        return None
    return server.accept()[0]


def seq_of(data):
    m = re.search(rb"(?im)^SEQ: *(\d+)", data)
    return m.group(1).decode() if m else "?"


def wait_for_close(conn):
    """Reads and never replies. Returns (seconds, how it ended, the data)."""
    t0 = time.monotonic()
    data = b""
    while True:
        left = LIMIT - (time.monotonic() - t0)
        if left <= 0 or not select.select([conn], [], [], left)[0]:
            return LIMIT, "still open", data
        try:
            part = conn.recv(65536)
        except ConnectionError as e:
            return time.monotonic() - t0, type(e).__name__, data
        if not part:
            return time.monotonic() - t0, "closed", data
        data += part


def measure(ip, mode):
    """mode: reply (the normal case), silent (accept, no reply), refused (no server)."""
    local = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    local.connect((ip, 1400))
    host = local.getsockname()[0]
    local.close()
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.bind((host, 0))
    if mode != "refused":
        server.listen(16)
    status, sid = gena(ip, "SUBSCRIBE", {"CALLBACK": f"<http://{host}:{server.getsockname()[1]}/notify/1>",
                                         "NT": "upnp:event", "TIMEOUT": "Second-600"})
    if status != 200:
        print(f"{mode}: SUBSCRIBE gave HTTP {status}")
        return False
    ok = True
    try:
        if mode == "refused":
            time.sleep(3)  # the first event finds no server
            server.listen(16)
        t0 = time.monotonic()
        conn = next_connection(server, LIMIT if mode == "refused" else 10)
        if mode == "refused":
            print("refused: " + (f"sent again after {time.monotonic() - t0 + 3:.1f} s" if conn
                                 else f"not sent again in {LIMIT} s"))
        elif conn is None:
            print(f"{mode}: no event in 10 s (a firewall on this computer?)")
            ok = False
        elif mode == "reply":
            conn.settimeout(5)
            data = conn.recv(65536)
            conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            print(f"reply: event SEQ {seq_of(data)} arrived {time.monotonic() - t0:.2f} s after the subscription")
        else:
            seconds, how, data = wait_for_close(conn)
            print(f"silent: event SEQ {seq_of(data)}, {len(data)} bytes; {how} after {seconds:.1f} s")
            t0 = time.monotonic()
            again = next_connection(server, 60)
            print("    " + (f"sent again {time.monotonic() - t0:.1f} s later" if again else "not sent again in 60 s"))
            if again:
                seconds, how, data = wait_for_close(again)
                print(f"    second try: SEQ {seq_of(data)}; {how} after {seconds:.1f} s")
                again.close()
        if conn:
            conn.close()
        status, _ = gena(ip, "SUBSCRIBE", {"SID": sid, "TIMEOUT": "Second-600"})
        print(f"    renewal: HTTP {status} ({'the speaker kept' if status == 200 else 'the speaker dropped'} "
              "the subscription)")
    finally:
        status, _ = gena(ip, "UNSUBSCRIBE", {"SID": sid})
        print(f"    unsubscribed: HTTP {status}")
        server.close()
    return ok


if __name__ == "__main__":
    sys.stdout.reconfigure(line_buffering=True)
    if sys.argv[1:] == ["list"]:
        list_speakers()
    elif len(sys.argv) in (3, 4) and sys.argv[1] == "run":
        if not measure(sys.argv[2], "reply"):
            sys.exit(1)
        for _ in range(int(sys.argv[3]) if len(sys.argv) == 4 else 3):
            measure(sys.argv[2], "silent")
        measure(sys.argv[2], "refused")
    else:
        sys.exit(__doc__)
