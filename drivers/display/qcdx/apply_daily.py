# SPDX-License-Identifier: MIT
"""Apply the daily system's edits to Qualcomm's original D3D11, D3D12 and SMMU drivers.

  python3 drivers/display/qcdx/apply_daily.py FILE              check only
  python3 drivers/display/qcdx/apply_daily.py FILE --output NEW write a new unsigned file (an existing file is refused)

The edits are in daily-patches.json. The input must be the exact original (SHA-256), every old word must match, and the result must have the
recorded SHA-256, which is the daily file before signing. This repository contains no Qualcomm file; bring your own licensed copy."""
import argparse, hashlib, json, struct, sys
from pathlib import Path

from apply_mdss import pe_checksum


def patch(data, entry):
    pe, = struct.unpack_from("<I", data, 0x3C)
    if data[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", data, pe + 24)[0] != 0x20B:
        raise ValueError("expected a PE32+ image")
    certificate = pe + 24 + 112 + 4 * 8
    start, size = struct.unpack_from("<II", data, certificate)
    if not size or start + size != len(data):
        raise ValueError("unexpected certificate table")
    image = bytearray(data[:start])
    struct.pack_into("<II", image, certificate, 0, 0)
    count, = struct.unpack_from("<H", image, pe + 6)
    table = pe + 24 + struct.unpack_from("<H", image, pe + 20)[0]
    sections = [struct.unpack_from("<IIII", image, table + 40 * i + 8) for i in range(count)]
    for rva, old, new, purpose in entry["edits"]:
        rva, old, new = int(rva, 16), int(old, 16), int(new, 16)
        at = next(raw + rva - va for _, va, length, raw in sections if va <= rva < va + length)
        if struct.unpack_from("<I", image, at)[0] != old:
            raise ValueError(f"unexpected word at RVA {rva:#x}: {purpose}")
        struct.pack_into("<I", image, at, new)
    struct.pack_into("<I", image, pe + 88, 0)
    struct.pack_into("<I", image, pe + 88, pe_checksum(image))
    return bytes(image)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("input", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    data = args.input.read_bytes()
    found = hashlib.sha256(data).hexdigest()
    entries = json.loads(Path(__file__).with_name("daily-patches.json").read_text())["files"]
    entry = next((e for e in entries if e["original_sha256"] == found), None)
    if not entry:
        raise ValueError("not one of the known originals: " + ", ".join(e["file"] for e in entries))
    image = patch(data, entry)
    result = hashlib.sha256(image).hexdigest()
    if result != entry["patched_unsigned_sha256"]:
        raise ValueError("the result differs from the recorded file")
    print(f"{entry['file']}: {len(entry['edits'])} words, unsigned SHA-256 {result}")
    if args.output:
        with args.output.open("xb") as stream:
            stream.write(image)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, StopIteration) as error:
        sys.exit(f"error: {error}")
