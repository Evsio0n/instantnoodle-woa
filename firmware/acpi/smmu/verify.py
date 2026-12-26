# SPDX-License-Identifier: MIT
"""Verify the exact MMU DeviceOp bodies inside an ACPICA-compiled SSDT."""
import argparse
import hashlib
import struct
from pathlib import Path


EXPECTED = {
    b"MMU0": (625, "3e90c3a85ebe1bbc6a14356289caf305b247a02c0d80defbd46441abf296f272"),
    b"MMU1": (197, "0fb037632d624eb86e34c3b302f713747294694fdaba4a01fe3057ad39d5f6d7"),
}


def check_table(table):
    if (len(table) < 36 or table[:4] != b"SSDT" or
            struct.unpack_from("<I", table, 4)[0] != len(table) or sum(table) & 255):
        raise ValueError("invalid SSDT header, length or checksum")
    found = {}
    for start in range(36, len(table) - 6):
        if table[start:start + 2] != b"\x5b\x82":
            continue
        offset = start + 2
        lead = table[offset]
        extra = lead >> 6
        name_offset = offset + 1 + extra
        name = table[name_offset:name_offset + 4]
        if name not in EXPECTED:
            continue
        length = lead & (15 if extra else 63)
        for index, byte in enumerate(table[offset + 1:name_offset]):
            length |= byte << (4 + 8 * index)
        if offset + length > len(table) or name in found:
            raise ValueError(f"invalid or duplicate {name!r} DeviceOp")
        block = table[start:offset + length]
        found[name] = (len(block), hashlib.sha256(block).hexdigest())
    if found != EXPECTED:
        raise ValueError(f"unexpected SMMU device definitions: {found}")
    for name, (size, digest) in sorted(found.items()):
        print(f"{name.decode()}: {size} bytes, SHA-256 {digest}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aml", type=Path)
    args = parser.parse_args()
    check_table(args.aml.read_bytes())
