#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify a local copy of the upstream Drivers/Graphics/DXKM directory."""

import argparse
import hashlib
import json
import re
import stat
import sys
from pathlib import Path


MANIFEST = Path(__file__).with_name("kona-dxkm-manifest.json")
COMMIT = "22221a09e02cb7054792427af60299b1c34d3c3e"


def load_files():
    doc = json.loads(MANIFEST.read_text(encoding="utf-8"))
    if doc["schema_version"] != 1 or doc["origin"]["commit"] != COMMIT:
        raise ValueError("unsupported manifest schema or upstream revision")
    files = doc["files"]
    if not isinstance(files, list) or len(files) != doc["file_count"] or not files:
        raise ValueError("invalid manifest file count")
    seen = set()
    total = 0
    for item in files:
        name = item["path"]
        # The pinned upstream directory is flat. Enforce portable basenames
        # even when reading the manifest on a case-sensitive filesystem.
        if not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9._-]*", name):
            raise ValueError(f"invalid package path {name!r}")
        key = name.casefold()
        if key in seen:
            raise ValueError(f"duplicate package path {name!r}")
        seen.add(key)
        if type(item["bytes"]) is not int or item["bytes"] < 0:
            raise ValueError(f"invalid size for {name}")
        if not re.fullmatch(r"[a-f0-9]{64}", item["sha256"]):
            raise ValueError(f"invalid SHA-256 for {name}")
        if not re.fullmatch(r"[a-f0-9]{40}", item["git_blob_sha1"]):
            raise ValueError(f"invalid Git blob SHA-1 for {name}")
        total += item["bytes"]
    if total != doc["total_bytes"]:
        raise ValueError("manifest byte count mismatch")
    return files


def verify_file(path, item):
    metadata = path.lstat()
    if not stat.S_ISREG(metadata.st_mode):
        return "expected a regular file"
    size = item["bytes"]
    if metadata.st_size != size:
        return f"expected {size} bytes, found {metadata.st_size}"
    sha256 = hashlib.sha256()
    git = hashlib.sha1(f"blob {size}\0".encode("ascii"))
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha256.update(chunk)
            git.update(chunk)
    if sha256.hexdigest() != item["sha256"] or git.hexdigest() != item["git_blob_sha1"]:
        return f"digest mismatch (SHA-256 {sha256.hexdigest()}, Git blob {git.hexdigest()})"
    return None


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Checks listed files only. Exit 0: match, 1: package error, 2: invocation or manifest error.",
    )
    parser.add_argument("directory", type=Path, help="local DXKM directory containing qcdxkm8250.sys")
    args = parser.parse_args()
    if not args.directory.is_dir():
        parser.error(f"not a directory: {args.directory}")
    try:
        files = load_files()
    except (OSError, ValueError, TypeError, KeyError) as error:
        parser.exit(2, f"{MANIFEST.name}: {error}\n")
    passed = 0
    for item in files:
        name = item["path"]
        try:
            error = verify_file(args.directory / name, item)
        except FileNotFoundError:
            error = "missing"
        except OSError as exc:
            error = exc.strerror or str(exc)
        if error:
            print(f"{name}: {error}", file=sys.stderr)
        else:
            passed += 1
    print(f"Matched {passed}/{len(files)} files for upstream {COMMIT}.")
    return 0 if passed == len(files) else 1


if __name__ == "__main__":
    sys.exit(main())
