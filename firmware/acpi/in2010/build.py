#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the three IN2010 board tables and validate the fixed DXE ABI."""
from pathlib import Path
import argparse
import hashlib
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
EXPECTED = {
    "controller": (152, "9836679763385883078fc5bb26d5afba715bc9493b75b85ccb2acc16166ca05f"),
    "buttons": (828, "1db0c7c266e962ae87b1875bee4420f838a83db6309fa0f802ea69bc6ba6bbd4"),
    "M1LEASE1": (1003, "ad9ac681dcb2a4b9f79a5c91d18c6b9a625a67ee5f920e019aff09942fc3d004"),
}


def compile_asl(path, tmp, limit=None):
    src = (HERE / (path + ".asl")).read_text()
    pad = 0
    for _ in range(5):
        if pad < 0:
            break
        (tmp / "out.asl").write_text(src.replace("// PAD", "Noop " * pad))
        subprocess.run(["iasl", "-ve", "out.asl"], cwd=tmp, check=True)
        data = (tmp / "out.aml").read_bytes()
        if sum(data) & 255 or struct.unpack_from("<I", data, 4)[0] != len(data):
            raise ValueError("invalid ACPI checksum or length")
        if limit is None or len(data) == limit:
            return data
        pad += limit - len(data)
    raise ValueError(f"unexpected {path} table size")


def lease(template):
    # The publisher fills this extension after sampling the retained DRV2 votes.
    if (len(template) != 963 or template[16:24] != b"M1LEASE1" or
            template[330:338] != b"BWV2BCM!" or b"BWD1" in template):
        raise ValueError("incompatible M1LEASE1 layout")
    data = bytearray(template)
    data += b"\x08\x5c\x2f\x03_SB_PEP0BWD1\x11\x17\x0a\x14" + bytes(20)
    struct.pack_into("<I", data, 4, len(data))
    data[9] = 0
    data[9] = -sum(data) & 255
    return bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as name:
        tmp = Path(name)
        tables = {key: compile_asl(key, tmp, EXPECTED[key][0]) for key in ("controller", "buttons")}
        tables["M1LEASE1"] = lease(compile_asl("MmuLease", tmp))
        for key, buf in tables.items():
            size, want = EXPECTED[key]
            got = hashlib.sha256(buf).hexdigest()
            if len(buf) != size or got != want or sum(buf) & 255:
                raise ValueError(f"{key} changed ({got}). Check iASL version and DXE offsets.")
            print(key, len(buf), got)
        for key, buf in tables.items():
            (out / (key + ".aml")).write_bytes(buf)
        data = tables["M1LEASE1"]
        (out / "M1LeaseBytes.inc").write_text("".join(
            "    " + ", ".join(f"0x{b:02x}" for b in data[i:i+16]) + ",\n"
            for i in range(0, len(data), 16)))
        (out / "fixture.aml").write_bytes(compile_asl("fixture", tmp))


if __name__ == "__main__":
    main()
