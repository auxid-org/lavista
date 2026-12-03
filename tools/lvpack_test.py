#!/usr/bin/env python3
"""Tests for the .lvpack format: the packer round-trip and the validation that
both lvpack.verify() and the C++ BundlePack::parse (cpp/bundle_pack.cpp) enforce.

Run:  python3 lvpack_test.py
The two implementations share one format contract (magic, version, absolute
offsets, in-bounds path/mime/data ranges, an index.html entry); these cases
exercise the rejection paths the C++ reader also has.
"""

import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lvpack

_passed = 0
_failed = 0


def check(name: str, cond: bool) -> None:
    global _passed, _failed
    if cond:
        _passed += 1
        print(f"  [PASS] {name}")
    else:
        _failed += 1
        print(f"  [FAIL] {name}")


def expect_reject(name: str, blob: bytes) -> None:
    try:
        lvpack.verify(blob)
        check(name, False)  # should have raised
    except SystemExit:
        check(name, True)


def make_valid_pack() -> bytes:
    d = Path(tempfile.mkdtemp())
    (d / "index.html").write_bytes(b"<!doctype html><body>hi</body>")
    (d / "assets").mkdir()
    (d / "assets" / "App-BbizzebX.js").write_bytes(b"console.log(1)")  # case-sensitive name
    (d / "onig.wasm").write_bytes(b"\x00asm\x01\x00\x00\x00")
    return lvpack.pack(d)


def main() -> int:
    print("=== .lvpack format tests ===")

    blob = make_valid_pack()

    # --- happy path -------------------------------------------------------
    check("valid pack verifies", lvpack.verify(blob) == 3)

    # Parse the index the way the C++ reader does and confirm lookups.
    magic, ver, cnt = lvpack.HEADER_STRUCT.unpack_from(blob, 0)
    entries = {}
    for i in range(cnt):
        po, pl, mo, ml, do, dl = lvpack.INDEX_STRUCT.unpack_from(blob, lvpack.HEADER_STRUCT.size + i * lvpack.INDEX_STRUCT.size)
        entries[blob[po:po + pl].decode()] = (blob[do:do + dl], blob[mo:mo + ml].decode())
    check("lookup hit: index.html bytes", entries["index.html"][0] == b"<!doctype html><body>hi</body>")
    check("lookup hit: MIME resolved at pack time", entries["index.html"][1] == "text/html")
    check("lookup hit: case-preserved asset", "assets/App-BbizzebX.js" in entries)
    check("lookup hit: wasm MIME", entries["onig.wasm"][1] == "application/wasm")
    check("lookup miss: lowercased name absent", "assets/app-bbizzebx.js" not in entries)
    check("forward-slash paths (no backslashes)", all("\\" not in p for p in entries))

    # --- rejection paths (mirrored in C++ BundlePack::parse) --------------
    expect_reject("empty buffer", b"")
    expect_reject("too small for header", b"LVPK\x01")
    expect_reject("bad magic", b"XXXX" + blob[4:])
    expect_reject("unsupported version", blob[:4] + struct.pack("<I", 999) + blob[8:])
    # Claim more entries than the index can hold.
    expect_reject("truncated index (count too big)", blob[:8] + struct.pack("<I", 100000) + blob[12:])
    # Corrupt the first entry's data range to point past EOF.
    bad = bytearray(blob)
    off = lvpack.HEADER_STRUCT.size + 16  # data_off field of entry 0
    struct.pack_into("<I", bad, off, len(blob) + 1000)
    expect_reject("data offset out of bounds", bytes(bad))
    # A pack with no index.html.
    d = Path(tempfile.mkdtemp())
    (d / "only.js").write_bytes(b"x")
    try:
        lvpack.pack(d)
        check("pack without index.html rejected", False)
    except SystemExit:
        check("pack without index.html rejected", True)

    print(f"\n{_passed}/{_passed + _failed} passed")
    return 1 if _failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
