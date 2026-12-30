"""Makes tests/fixtures from the private recordings in tests/replies.

    python3 tools/anonymize.py

Every value is scrambled unless its name is in KEEP: a letter becomes another
letter, a digit another digit, and the same word always becomes the same
other word. Lengths, punctuation, emoji and the nesting stay, because the
parsers depend on them. The key is new in each run and is not saved.

Stops if a value that was scrambled is still somewhere in the output. Read
the fixtures before you commit them: the repository is public.
"""

import hashlib
import hmac
import pathlib
import random
import re
import secrets
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent / "tests"
FILES = ["zgs", "alarms", "favorites", "position", "device_description", "scpd_avtransport"]
KEY = secrets.token_bytes(32)

# Values that every Sonos system of this model has, or plain numbers and
# switches that the tests read.
KEEP = set("""
encodingStyle nameSpace class type protocolInfo restricted ordinal
NumberReturned TotalMatches Track TrackDuration RelTime AbsTime RelCount AbsCount
SWGen swGen Invisible Enabled IncludeLinkedZones PlayMode Recurrence Duration Volume Reason
SoftwareVersion MinCompatibleVersion LegacyCompatibleVersion
deviceType manufacturer manufacturerURL modelNumber modelDescription modelName modelURL displayName
softwareVersion hardwareVersion displayVersion minCompatibleVersion legacyCompatibleVersion apiVersion
minApiVersion nsVersion version major minor mimetype width height depth url
serviceType serviceId controlURL eventSubURL SCPDURL interactionPattern X_QPlay_SoftwareCapability name
""".split())
# Words that stay inside addresses and ids: what the core looks at.
WORDS = set("""
x http https sonos sonosapi stream radio hls static rincon cpcontainer mp3radio queue buzzer aac file
uuid RINCON FV xml device description getaa jpg png mp3 LF RF LR RR SW CC SUB 1400 01400 sid flags sn s u
""".split())
# Scrambled where they are part of a private value, but common elsewhere.
PUBLIC = set("Media Renderer Server Sonos sonos class false genre image rhapsody".split())
ENTITIES = [("&lt;", "<"), ("&gt;", ">"), ("&quot;", '"'), ("&apos;", "'"), ("&amp;", "&")]

secret_words, ips = set(), {}
products = []  # "Sonos Beam Media Server": friendlyName has it between private parts


def unescape(s):
    for e, c in ENTITIES:
        s = s.replace(e, c)
    return s


def escape(s, raw):
    """Escapes s as `raw` is escaped: some speakers leave quotes as they are."""
    for e, c in reversed(ENTITIES):
        if c not in "\"'" or c not in raw:
            s = s.replace(c, e)
    return s


def scramble_word(word):
    rnd = random.Random(hmac.new(KEY, word.encode(), hashlib.sha256).digest())
    hexa = re.fullmatch(r"[0-9A-F]{12}", word)
    while True:
        out = "".join(
            rnd.choice("0123456789ABCDEF") if hexa
            else rnd.choice("0123456789") if c.isdigit()
            else rnd.choice("bcdfghjklmnpqrstvwxz" if c.islower() else "BCDFGHJKLMNPQRSTVWXZ")
            for c in word
        )
        if out != word:
            break
    if len(word) >= 5:
        secret_words.add(word)
    return out


def scramble(value):
    if value in ("NOT_IMPLEMENTED", "-1") or re.fullmatch(r"FV:2(/\d+)?", value):
        return value
    if re.fullmatch(r"\d\d:\d\d:\d\d", value):  # an alarm time
        rnd = random.Random(hmac.new(KEY, value.encode(), hashlib.sha256).digest())
        return f"{rnd.randrange(24):02}:{rnd.randrange(0, 60, 5):02}:00"
    for product in products:
        before, found, after = value.partition(f" - {product} - ")
        if found:
            return scramble(before) + found + scramble(after)
    address = re.match(r"[A-Za-z][\w.+-]*:|/|RINCON_", value)

    def one(m):
        t = m[0]
        if re.fullmatch(r"\d+\.\d+\.\d+\.\d+", t):
            secret_words.add(t)
            return ips.setdefault(t, f"10.0.0.{len(ips) + 1}")
        if m[1]:  # RINCON_<MAC>01400
            return "RINCON_" + scramble_word(m[1]) + m[2]
        if t.startswith("%") or (address and t in WORDS):
            return t
        return scramble_word(t)

    return re.sub(r"RINCON_([0-9A-F]{12})(\d{5})|\d+\.\d+\.\d+\.\d+|%[0-9A-Fa-f]{2}|[^\W_]+", one, value)


def value(name, raw, fn):
    text = unescape(raw)
    if re.search(r"<[A-Za-z]", text):  # XML inside XML
        return escape(document(text, fn), raw)
    if name.split(":")[-1] in KEEP or name.startswith("xmlns") or not raw.strip():
        return raw
    return escape(fn(text), raw)


def document(xml, fn):
    out, tag = [], ""
    for part in re.findall(r"<[^>]*>|[^<]+", xml):
        if part.startswith("<"):
            m = re.match(r"<([\w:-]+)", part)
            if m:
                tag = m[1]
                part = re.sub(r'([\w:-]+)="([^"]*)"', lambda a: f'{a[1]}="{value(a[1], a[2], fn)}"', part)
            out.append(part)
        else:
            out.append(value(tag, part, fn))
    return "".join(out)


def main():
    done = {}
    for name in FILES:
        text = (ROOT / "replies" / f"{name}.xml").read_text()
        if name == "scpd_avtransport":  # the names of the actions are enough
            text = re.sub(r"\s*<argumentList>.*?</argumentList>|\s*<serviceStateTable>.*?</serviceStateTable>", "",
                          text, flags=re.S)
            done[name] = text
            continue
        if document(text, lambda v: v) != text:
            sys.exit(f"{name}: cannot take it apart and put it together again")
        products[:] = re.findall(r"<modelDescription>([^<]+)<", text)
        done[name] = document(text, scramble)

    everything = "\n".join(done.values())
    plain = unescape(unescape(unescape(everything)))
    left = sorted(w for w in secret_words - PUBLIC if re.search(rf"(?<![^\W_]){re.escape(w)}(?![^\W_])", plain))
    if left:
        sys.exit(f"{len(left)} scrambled values are still in the output, for example under: "
                 + ", ".join(sorted({n for n, t in done.items() for w in left if w in t})))
    (ROOT / "fixtures").mkdir(exist_ok=True)
    for name, text in done.items():
        (ROOT / "fixtures" / f"{name}.xml").write_text(text)
        print(f"fixtures/{name}.xml: {len(text)} characters")
    print(f"{len(secret_words)} different words and {len(ips)} addresses replaced; none is left")


main()
