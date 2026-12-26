# SPDX-License-Identifier: MIT
"""Run with Python 3.10+, ACPICA iasl and acpiexec on PATH."""
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from make_panel_rom import make_include


class PanelRomTest(unittest.TestCase):
    # Non-proprietary input crossing the 4 KiB read limit.
    xml = b"<test>" + b"x" * 4100 + b"</test>"

    def test_payload(self):
        expected = hashlib.sha256(self.xml + b"\0").hexdigest()
        src, digest = make_include(self.xml, expected)
        self.assertEqual(expected, digest)
        self.assertEqual(make_include(self.xml + b"\0", expected), (src, digest))
        for bad in [b"", b"A", b"<a/>\0\0", b"<a>\0</a>", b"\xff"]:
            with self.assertRaises(ValueError):
                make_include(bad, None)
        with self.assertRaises(ValueError):
            make_include(self.xml, "0" * 64)

    def test_acpi(self):
        asl, _ = make_include(self.xml, None)
        # Return summary integers so ACPICA does not truncate multi-page buffers.
        wrapper = """
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "PNLFIXT ", 1) {
    Scope (\\_SB) { Device (GPU0) { Name (_HID, "OPN0001")
""" + asl + """
        Method (SIZE, 2) { Return (SizeOf (_ROM (Arg0, Arg1, Zero))) }
        Method (BYTE, 2) { Return (DerefOf (Index (_ROM (Arg0, 2, Zero), Arg1))) }
    }}
}
"""
        end = len(self.xml)
        cases = [
            ("SIZE", 0, 0, 0), ("SIZE", end + 1, 0, 0),
            ("SIZE", 0, 8192, 4096), ("SIZE", end - 1, 4096, 2),
            ("SIZE", end, 1, 1), ("SIZE", end + 1, 3, 1),
            ("BYTE", 0, 0, ord("<")), ("BYTE", end - 1, 0, ord(">")),
            ("BYTE", end - 1, 1, 0), ("BYTE", end + 1, 0, 0),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "panel.asl")
            path.write_text(wrapper)
            subprocess.run(["iasl", str(path)], check=True, capture_output=True)
            commands = "; ".join(f"evaluate _SB.GPU0.{m} {a:#x} {b:#x}" for m, a, b, _ in cases)
            run = subprocess.run(["acpiexec", "-b", commands, str(path.with_suffix(".aml"))],
                                 check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        values = re.findall(r"\[Integer\] = ([0-9A-Fa-f]+)", run.stdout)
        self.assertEqual([int(n, 16) for n in values], [v for _, _, _, v in cases], run.stdout)


if __name__ == "__main__":
    unittest.main()
