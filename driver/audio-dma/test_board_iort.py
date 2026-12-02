# SPDX-License-Identifier: MIT
"""In-memory structural fixtures; these are not board firmware tables."""
import struct
import unittest

from verify_board_iort import ID_MAPPING, InvalidIort, NODE_HEADER, verify


def node(kind, payload, maps=()):
    body = payload + b"".join(ID_MAPPING.pack(*entry) for entry in maps)
    return NODE_HEADER.pack(kind, 16 + len(body), 0, 0, len(maps), 16 + len(payload) if maps else 0) + body


def named(name, mapping):
    return node(1, bytes(12) + bytes((32,)) + name + b"\0", mapping)


def smmu(base=0x15000000, model=3, global_irq=60):
    return node(3, struct.pack("<QQ7I", base, 0x100000, model, 0, global_irq, 1, 76, 0, 0) +
                struct.pack("<IIIIQ", 97, 0, 0, 0, 160))


def sealed(data):
    b = bytearray(data)
    b[9] = 0
    b[9] = -sum(b) & 255
    return bytes(b)


def table(nodes):
    payload = b"".join(nodes)
    header = struct.pack("<4sIBB6s8sI4sI", b"IORT", 48 + len(payload), 0, 0, b"TEST  ", b"VERIFY  ", 1, b"TEST", 1)
    return sealed(header + struct.pack("<III", len(nodes), 48, 0) + payload)


class VerifyIort(unittest.TestCase):
    mapping = (0, 0, 0x1801, 48, 1)

    def fixture(self, name=b"\\_SB.ARQ0", mappings=None, other=(), target=None):
        target = smmu() if target is None else target
        mappings = [self.mapping] if mappings is None else mappings
        return table([target, named(name, mappings), *other])

    def test_direct_and_acpi_nameseg_padding(self):
        for name in (b"\\_SB.ARQ0", b"\\_SB_.ARQ0"):
            x = verify(self.fixture(name=name))
            self.assertEqual((x["stream_id"], x["smmu_base"]), ("0x1801", "0x15000000"))

    def test_unrelated_nodes_and_forward_reference(self):
        its = node(0, struct.pack("<II", 1, 0))
        # This reserved-memory range describes a reservation on the same SID,
        # not another bus-master. An ITS group and another requester coexist.
        rmr = node(6, struct.pack("<III", 0, 1, 28) + struct.pack("<QQI", 0x800000, 4096, 0), [self.mapping])
        unrelated = named(b"\\_SB.OTH0", [(0, 7, 0x1900, 48, 0)])
        self.assertTrue(verify(self.fixture(other=[its, unrelated, rmr]))["verified"])
        req = named(b"\\_SB.ARQ0", [self.mapping])
        req = named(b"\\_SB.ARQ0", [(0, 0, 0x1801, 48 + len(req), 1)])
        self.assertTrue(verify(table([req, smmu()]))["verified"])

    def test_wrong_path_binding_or_route(self):
        for name in (b"ADSP", b"\\_SB.ADSP.ADCM", b"\\_SB.ARQ0.CHLD", b"\\_SB.OTHER"):
            with self.subTest(name=name), self.assertRaises(InvalidIort):
                verify(self.fixture(name=name))
        for maps in ([], [self.mapping, self.mapping], [(0, 0, 0x1801, 48, 0)],
                     [(0, 0, 0x1801, 48, 3)], [(0, 0, 0x1802, 48, 1)],
                     [(0, 0, 0x1801, 49, 1)]):
            with self.subTest(maps=maps), self.assertRaises(InvalidIort):
                verify(self.fixture(mappings=maps))
        for target in (smmu(base=0x03da0000), smmu(model=0), smmu(global_irq=40),
                       smmu(global_irq=120), node(4, b"\x00" * 64)):
            with self.subTest(target=target), self.assertRaises(InvalidIort):
                verify(self.fixture(target=target))

    def test_duplicates_conflicts_and_boundaries(self):
        for extra in [named(b"\\_SB_.ARQ0", [self.mapping]), smmu(),
                      named(b"\\_SB.OTH0", [self.mapping]),
                      named(b"\\_SB.OTH0", [(0, 1, 0x1800, 48, 0)]),
                      named(b"\\_SB.OTH0", [(0xffffffff, 2, 0x1808, 48, 0)])]:
            with self.subTest(extra=extra), self.assertRaises(InvalidIort):
                verify(self.fixture(other=[extra]))
        unrelated = named(b"\\_SB.OTH0", [(0, 0, 0x1800, 48, 0)])
        self.assertTrue(verify(self.fixture(other=[unrelated]))["verified"])

    def test_table_corruption(self):
        clean = self.fixture()
        cases = [clean[1:], clean[:-1], clean + b"\0", clean[:9] + bytes([clean[9] ^ 1]) + clean[10:]]
        for position, fmt, value in [(40, "<I", 40), (36, "<I", 4000),
                                     (49, "<H", 2), (49, "<H", 65535),
                                     (48 + len(smmu()) + 12, "<I", 0xffffffff),
                                     (48 + len(smmu()) + 12, "<I", 16)]:
            broken = bytearray(clean)
            struct.pack_into(fmt, broken, position, value)
            cases.append(sealed(broken))
        for data in cases:
            with self.subTest(data=data), self.assertRaises(InvalidIort):
                verify(data)


if __name__ == "__main__":
    unittest.main()
