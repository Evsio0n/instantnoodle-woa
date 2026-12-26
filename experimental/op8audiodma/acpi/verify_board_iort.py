#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check a captured IORT for the IN2010 audio requester's direct DMA route."""
import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import struct

NODE_HEADER = struct.Struct("<BHBIII")
ID_MAPPING = struct.Struct("<IIIII")
SMMU_BASE = 0x15000000
AUDIO_SID = 0x1801
SINGLE_MAPPING = 1
MAX_ID = 0xFFFFFFFF
NAMED_COMPONENT, PCI_ROOT, SMMU_V1V2, SMMU_V3 = 1, 2, 3, 4
AUDIO_PATHS = (b"\\_SB.ARQ0", b"\\_SB_.ARQ0")  # canonical ACPI NameSeg padding


class InvalidIort(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise InvalidIort(message)


@dataclass(frozen=True)
class Node:
    offset: int
    kind: int
    data: bytes
    mappings: tuple
    mapping_offset: int

    def name(self):
        end = self.mapping_offset if self.mappings else len(self.data)
        # Fixed header, node flags, memory properties and address-size limit.
        terminator = self.data.find(b"\0", 29, end)
        require(terminator > 29, f"missing named-component name at {self.offset:#x}")
        return self.data[29:terminator]

    def smmu_base(self):
        require(len(self.data) >= 24, f"truncated SMMU at {self.offset:#x}")
        return struct.unpack_from("<Q", self.data, 16)[0]


def read_nodes(raw):
    require(len(raw) >= 48 and raw[:4] == b"IORT", "expected a complete binary IORT")
    length, = struct.unpack_from("<I", raw, 4)
    require(length == len(raw), "ACPI length differs from the file length")
    require(sum(raw) % 256 == 0, "invalid ACPI checksum")
    count, pos = struct.unpack_from("<II", raw, 36)
    require(48 <= pos <= length, "node array offset outside the table")
    require(0 < count <= (length - pos) // NODE_HEADER.size, "invalid IORT node count")
    nodes = {}
    for _ in range(count):
        require(pos + NODE_HEADER.size <= length, "truncated node header")
        kind, size, _, _, nmap, start = NODE_HEADER.unpack_from(raw, pos)
        require(size >= NODE_HEADER.size and pos + size <= length, f"invalid node length at {pos:#x}")
        data = raw[pos:pos + size]
        mappings = ()
        if nmap:
            end = start + nmap * ID_MAPPING.size
            require(NODE_HEADER.size <= start and end <= size, f"invalid mapping array at {pos:#x}")
            mappings = tuple(ID_MAPPING.iter_unpack(data[start:end]))
        node = Node(pos, kind, data, mappings, start)
        if kind == NAMED_COMPONENT:
            node.name()
        nodes[pos] = node
        pos += size
    require(not any(raw[pos:]), "unaccounted nonzero bytes after last IORT node")
    for node in nodes.values():
        for first, nids, out, ref, flags in node.mappings:
            require(ref in nodes, f"mapping at {node.offset:#x} references no node header")
            if not flags & SINGLE_MAPPING:
                require(first + nids <= MAX_ID and out + nids <= MAX_ID,
                        f"mapping ID range wraps at {node.offset:#x}")
    return nodes


def validate_smmu(node):
    data = node.data
    require(node.kind == SMMU_V1V2 and len(data) >= 60, "target is not a complete SMMUv1/v2 node")
    base, span, model, _, global_irq, ctx_count, ctx, pmu_count, pmu = struct.unpack_from("<QQ7I", data, 16)
    require(model in (1, 3), "target model must be generic SMMUv2 or Arm MMU-500")
    require(base == SMMU_BASE and 0 < span <= (1 << 64) - base, "wrong apps SMMU base or span")
    arrays = [(global_irq, 16), (ctx, ctx_count * 8), (pmu, pmu_count * 8)]
    if node.mappings:
        arrays.append((node.mapping_offset, len(node.mappings) * ID_MAPPING.size))
    last = 60
    for start, size in sorted((s, n) for s, n in arrays if n):
        require(last <= start and start + size <= len(data), "invalid or overlapping target SMMU arrays")
        last = start + size
    return span, model


def verify(raw):
    nodes = read_nodes(raw)
    audio = [node for node in nodes.values() if node.kind == NAMED_COMPONENT and node.name() in AUDIO_PATHS]
    require(len(audio) == 1, f"expected one exact ARQ0 named component, found {len(audio)}")
    requester = audio[0]
    require(len(requester.mappings) == 1, "ARQ0 must have exactly one ID mapping")
    _, _, sid, ref, flags = requester.mappings[0]
    require(flags == SINGLE_MAPPING, "ARQ0 requires the single-mapping flag with no reserved flags")
    require(sid == AUDIO_SID, "ARQ0 output SID differs from 0x1801")
    target = nodes[ref]
    span, model = validate_smmu(target)
    for other in nodes.values():
        if other is target or other is requester:
            continue
        if other.kind in (SMMU_V1V2, SMMU_V3):
            require(other.smmu_base() != SMMU_BASE, "duplicate SMMU declaration for the apps SMMU base")
        # Named components / PCI roots are other requesters. For example, RMR
        # mappings describe reservations and do not describe another requester.
        if other.kind not in (NAMED_COMPONENT, PCI_ROOT):
            continue
        for _, nids, output, destination, other_flags in other.mappings:
            if destination == ref:
                end = output if other_flags & SINGLE_MAPPING else output + nids
                require(not output <= sid <= end, "another requester maps directly to the same apps SMMU SID")
    return {"verified": True, "table_sha256": hashlib.sha256(raw).hexdigest(), "table_revision": raw[8],
            "node_count": len(nodes), "requester": requester.name().decode("ascii"),
            "named_component_offset": hex(requester.offset), "smmu_node_offset": hex(target.offset),
            "mapping": "single", "stream_id": hex(sid), "smmu_model": model,
            "smmu_base": hex(SMMU_BASE), "smmu_span": hex(span)}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("iort", type=Path, help="one raw binary ACPI IORT captured from the target OS")
    args = p.parse_args()
    try:
        print(json.dumps(verify(args.iort.read_bytes()), indent=2))
    except (OSError, InvalidIort) as exc:
        p.exit(1, f"IORT check failed: {exc}\n")


if __name__ == "__main__":
    main()
