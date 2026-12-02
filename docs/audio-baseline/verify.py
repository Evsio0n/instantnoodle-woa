#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check historical IN2010 audio hashes without loading images or touching hardware."""
import argparse
import hashlib
import json
import stat
import sys
from pathlib import Path


HERE = Path(__file__).resolve().parent


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(block)
    return sha.hexdigest()


def check_files(directory, entries):
    for entry in entries:
        relative = entry["path"]
        path = directory / relative
        try:
            meta = path.lstat()
            if not stat.S_ISREG(meta.st_mode):
                yield f"{relative}: expected regular file"
            elif meta.st_size != entry["bytes"]:
                yield f"{relative}: size differs"
            elif digest(path) != entry["sha256"]:
                yield f"{relative}: SHA-256 differs"
        except OSError as error:
            yield f"{relative}: {error.strerror}"


def check_receipt(receipt, groups):
    records = receipt["firmware"]
    expected = {r["path"]: (r["bytes"], r["sha256"]) for group in
                ("board-firmware", "additional-split-files") for r in groups[group]}
    actual = {r["name"]: (r["size"], r["sha256"]) for r in records}
    if len(records) != len(actual):
        yield "duplicate firmware filenames in receipt"
    for name in sorted(actual.keys() | expected.keys()):
        if actual.get(name) != expected.get(name):
            yield f"{name}: receipt and archive differ"
    deployed = receipt["drivers"]
    running = {r["name"]: (r["sha256"], r["state"]) for r in deployed}
    if len(deployed) != len(running):
        yield "duplicate driver names in receipt"
    for group in ("backend-image", "endpoint-package"):
        for entry in groups[group]:
            if entry["path"].endswith(".sys"):
                name = Path(entry["path"]).stem
                if running.get(name) != (entry["sha256"], "Running"):
                    yield f"{name}: image hash or reported service state differs"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=Path, help="compare a saved live-board.json with the archive hashes")
    parser.add_argument("--group", help="check the listed files in one group; firmware-all combines both firmware groups")
    parser.add_argument("--directory", type=Path, help="directory containing that group's relative paths")
    args = parser.parse_args()
    if not args.receipt and not args.group:
        parser.error("specify --receipt or --group and --directory")
    if bool(args.group) != bool(args.directory):
        parser.error("--group and --directory go together")
    groups = json.loads((HERE / "sha256.json").read_text(encoding="utf-8"))["groups"]
    issues = []
    if args.receipt:
        receipt = json.loads(args.receipt.read_text(encoding="utf-8-sig"))
        issues.extend(check_receipt(receipt, groups))
        print("Compared the 21 firmware files and two running driver image digests in the receipt.")
    if args.group:
        if args.group == "firmware-all":
            entries = groups["board-firmware"] + groups["additional-split-files"]
        elif args.group in groups:
            entries = groups[args.group]
        else:
            parser.error(f"unknown group {args.group!r}")
        issues.extend(check_files(args.directory, entries))
        print(f"Checked {len(entries)} listed files in {args.group}.")
    for issue in issues:
        print(issue, file=sys.stderr)
    if not issues:
        print("All requested checks match.")
    return int(bool(issues))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"Invalid input: {error}")
