#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build an offline IN2010 audio-requester IORT candidate from the pinned Kona template."""
import argparse
import hashlib
from pathlib import Path
import struct

from verify_board_iort import (
    AUDIO_SID, ID_MAPPING, NAMED_COMPONENT, NODE_HEADER, SINGLE_MAPPING, SMMU_BASE,
    InvalidIort, read_nodes, require, validate_smmu, verify,
)

DONOR_SHA256 = "da13b7ef280d4c81a56baa50bfc5c82b6e0bcd03da5b8246a7a3cdcbe6671b95"
DONOR_PATH = b"\\_SB.ADSP.ADCM"
BOARD_PATH = b"\\_SB.ARQ0"


def checksum(table):
    table[9] = 0
    table[9] = -sum(table) & 0xff


def build(raw):
    require(hashlib.sha256(raw).hexdigest() == DONOR_SHA256, "unsupported source template")
    table = bytearray(raw)
    # This particular firmware input has a pre-publication ACPI checksum.
    checksum(table)
    nodes = read_nodes(table)
    original, = [n for n in nodes.values() if n.kind == NAMED_COMPONENT and n.name() == DONOR_PATH]
    first, remaining = original.mappings
    _, _, sid, ref, _ = first
    require(first == (0x07030000, 0, AUDIO_SID, ref, 0), "unexpected audio mapping")
    require(remaining == (0x07030001, 0, 0x0c26, ref, 0), "unexpected companion mapping")
    target = nodes[ref]
    validate_smmu(target)
    require(target.smmu_base() == SMMU_BASE, "wrong SMMU target")

    # Keep every published node offset valid. Convert the former first record to
    # padding and retain the original companion mapping at its original offset.
    table[original.offset + original.mapping_offset:
          original.offset + original.mapping_offset + ID_MAPPING.size] = bytes(ID_MAPPING.size)
    struct.pack_into("<II", table, original.offset + 8, 1, original.mapping_offset + ID_MAPPING.size)

    # Dedicated ACPI PDO: a single stream, noncoherent as in the source node,
    # with a 32-bit device-logical common-buffer aperture in the Windows client.
    memory_properties = original.data[16:28]
    name = BOARD_PATH + b"\0"
    payload = memory_properties + bytes([32]) + name
    payload += bytes(-(NODE_HEADER.size + len(payload)) % 4)
    start = NODE_HEADER.size + len(payload)
    header = NODE_HEADER.pack(NAMED_COMPONENT, start + ID_MAPPING.size, 0, 0, 1, start)
    table += header + payload + ID_MAPPING.pack(0, 0, sid, ref, SINGLE_MAPPING)
    struct.pack_into("<I", table, 4, len(table))
    struct.pack_into("<I", table, 36, len(nodes) + 1)
    checksum(table)
    result = bytes(table)
    verify(result)
    changed = read_nodes(result)
    for address, node in nodes.items():
        if address != original.offset:
            require(changed[address].data == node.data, "unrelated IORT node changed")
    require(changed[original.offset].mappings == (remaining,), "companion mapping changed")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor", type=Path)
    parser.add_argument("output", type=Path, help="new file for offline inspection")
    args = parser.parse_args()
    try:
        result = build(args.donor.read_bytes())
        with args.output.open("xb") as stream:
            stream.write(result)
        print(f"Candidate: {len(result)} bytes; SHA-256 {hashlib.sha256(result).hexdigest()}")
    except (OSError, InvalidIort) as exc:
        parser.exit(1, f"Build failed: {exc}\n")


if __name__ == "__main__":
    main()
