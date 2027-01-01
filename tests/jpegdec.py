"""The JPEG decoder of the Dial, for the tests: the version that ESPHome uses.

    python3 jpegdec.py <folder>    puts its source there

It takes a copy that an ESPHome build on this computer downloaded, or else
downloads it. In both cases the checksum must be right. ui/run.py checks the one
that ESPHome used, so a new ESPHome with another JPEGDEC fails there: then
change the three values below (COMMIT is the one of the tag).
"""

import hashlib
import io
import pathlib
import sys
import tarfile
import urllib.request

VERSION = "1.8.4-esphome.4"
COMMIT = "858912e76f32b538fb17697ed25a22b1362a398f"
SHA256 = "7c9d16d5c658c065d385db8a6835610b18de5a94d91df355fd24da9b29e1ba29"

URL = f"https://codeload.github.com/esphome-libs/JPEGDEC/tar.gz/{COMMIT}"
FILES = ("JPEGDEC.cpp", "JPEGDEC.h", "jpeg.inl", "s3_simd_420.S", "s3_simd_444.S", "s3_simd_dequant.S")
HERE = pathlib.Path(__file__).resolve().parent
BUILDS = (HERE / "build", HERE.parent / "esphome/.esphome")


def checksum(files):
    """One for all files, with their names. None if one is missing."""
    if any(files.get(name) is None for name in FILES):
        return None
    parts = (f"{name} {hashlib.sha256(files[name]).hexdigest()}\n" for name in FILES)
    return hashlib.sha256("".join(parts).encode()).hexdigest()


def read(folder):
    return {name: (folder / name).read_bytes() for name in FILES if (folder / name).is_file()}


def download():
    print(f"JPEGDEC {VERSION}: {URL}")
    with urllib.request.urlopen(URL, timeout=60) as reply:
        archive = tarfile.open(fileobj=io.BytesIO(reply.read()), mode="r:gz")
    # Only these files, and only in RAM: no path of the archive is used.
    wanted = {f"JPEGDEC-{COMMIT}/src/{name}": name for name in FILES}
    return {wanted[m.name]: archive.extractfile(m).read() for m in archive if m.name in wanted and m.isfile()}


def main():
    copies = (read(f) for b in BUILDS for f in b.glob("**/pio_components/**/esphome-libs/JPEGDEC/src"))
    files = next((c for c in copies if checksum(c) == SHA256), None) or download()
    if checksum(files) != SHA256:
        sys.exit(f"JPEGDEC {VERSION}: wrong checksum {checksum(files)}")
    out = pathlib.Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (out / name).write_bytes(data)


if __name__ == "__main__":
    main()
