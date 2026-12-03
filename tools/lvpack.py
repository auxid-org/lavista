#!/usr/bin/env python3
"""lvpack.py - pack an SPA build directory into a single .lvpack blob.

LaVista consumers embed the resulting blob into their executable (see the
`lavista_embed_bundle` CMake helper) and LaVista serves it in place of the
on-disk SPA folder, so the app ships without any loose HTML/JS/CSS.

Format (all integers little-endian, all offsets absolute from file start):

    magic        4 bytes  = b"LVPK"
    version      u32      = 1
    entry_count  u32
    index        entry_count * 24 bytes, each:
                   path_off u32, path_len u32,   # UTF-8 path in the string blob
                   mime_off u32, mime_len u32,   # UTF-8 MIME in the string blob
                   data_off u32, data_len u32    # file bytes in the data blob
    string blob  concatenated paths + MIME strings (no separators; lengths given)
    data blob    concatenated file contents

Paths are stored **case-preserved**, forward-slash, with no leading slash,
relative to the pack root. Vite emits case-sensitive hashed names
(`index-BbizzebX.js`) and web URLs are case-sensitive, so the C++ reader looks
up entries by exact case on the percent-decoded request path. MIME is resolved
here at pack time (the extension table lives in this tool, not in C++). No
compression in v1 — serving is local; add per-entry deflate later only if
executable size ever matters.

Usage:
    lvpack.py <dist-dir> <out.lvpack>
    lvpack.py --verify <out.lvpack>      # parse + integrity-check an existing pack
"""

from __future__ import annotations

import os
import struct
import sys
from pathlib import Path

MAGIC = b"LVPK"
VERSION = 1
HEADER_STRUCT = struct.Struct("<4sII")       # magic, version, entry_count
INDEX_STRUCT = struct.Struct("<IIIIII")      # path_off,path_len,mime_off,mime_len,data_off,data_len

# Extension -> MIME. Covers the Vite SPA surface (JS/CSS/HTML/fonts/wasm/images).
# Unknown extensions fall back to application/octet-stream.
MIME_BY_EXT = {
    ".html": "text/html",
    ".htm": "text/html",
    ".js": "text/javascript",
    ".mjs": "text/javascript",
    ".cjs": "text/javascript",
    ".css": "text/css",
    ".json": "application/json",
    ".map": "application/json",
    ".wasm": "application/wasm",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".gif": "image/gif",
    ".webp": "image/webp",
    ".ico": "image/x-icon",
    ".ttf": "font/ttf",
    ".otf": "font/otf",
    ".woff": "font/woff",
    ".woff2": "font/woff2",
    ".txt": "text/plain",
    ".wgsl": "text/plain",
    ".md": "text/markdown",
}


def mime_for(path: str) -> str:
    return MIME_BY_EXT.get(os.path.splitext(path)[1].lower(), "application/octet-stream")


def pack(dist_dir: Path) -> bytes:
    if not dist_dir.is_dir():
        raise SystemExit(f"lvpack: not a directory: {dist_dir}")

    # Collect (path, bytes) case-preserved, forward-slash, sorted for determinism.
    files: list[tuple[str, bytes]] = []
    for dirpath, _dirnames, filenames in os.walk(dist_dir):
        for name in filenames:
            fp = Path(dirpath) / name
            rel = fp.relative_to(dist_dir).as_posix()  # forward-slash, case preserved
            files.append((rel, fp.read_bytes()))
    files.sort(key=lambda e: e[0])

    if not any(p == "index.html" for p, _ in files):
        raise SystemExit(f"lvpack: {dist_dir} has no index.html at its root")

    # Build the string blob (dedup identical strings) and the data blob.
    strings = bytearray()
    string_offsets: dict[bytes, int] = {}
    header_size = HEADER_STRUCT.size + INDEX_STRUCT.size * len(files)

    def intern(s: str) -> tuple[int, int]:
        b = s.encode("utf-8")
        off = string_offsets.get(b)
        if off is None:
            off = header_size + len(strings)   # absolute file offset
            string_offsets[b] = off
            strings.extend(b)
        return off, len(b)

    index_records: list[tuple[int, int, int, int, int, int]] = []
    data = bytearray()
    # Data blob starts after header + index + strings; but strings grow as we
    # intern, so resolve data offsets in a second pass once the string blob is final.
    data_specs: list[tuple[tuple[int, int], tuple[int, int], int]] = []  # (path, mime), data_len
    for rel, content in files:
        path_ref = intern(rel)
        mime_ref = intern(mime_for(rel))
        data_specs.append((path_ref, mime_ref, len(content)))

    data_base = header_size + len(strings)
    cursor = data_base
    for (rel, content), (path_ref, mime_ref, data_len) in zip(files, data_specs):
        index_records.append((path_ref[0], path_ref[1], mime_ref[0], mime_ref[1], cursor, data_len))
        data.extend(content)
        cursor += data_len

    out = bytearray()
    out.extend(HEADER_STRUCT.pack(MAGIC, VERSION, len(files)))
    for rec in index_records:
        out.extend(INDEX_STRUCT.pack(*rec))
    out.extend(strings)
    out.extend(data)
    assert len(out) == data_base + len(data), "lvpack: internal size mismatch"
    return bytes(out)


def verify(blob: bytes) -> int:
    """Parse a pack the way the C++ reader does; raise on any inconsistency."""
    if len(blob) < HEADER_STRUCT.size:
        raise SystemExit("lvpack verify: too small for header")
    magic, version, count = HEADER_STRUCT.unpack_from(blob, 0)
    if magic != MAGIC:
        raise SystemExit(f"lvpack verify: bad magic {magic!r}")
    if version != VERSION:
        raise SystemExit(f"lvpack verify: unsupported version {version}")
    index_end = HEADER_STRUCT.size + INDEX_STRUCT.size * count
    if len(blob) < index_end:
        raise SystemExit("lvpack verify: truncated index")
    seen = set()
    have_index_html = False
    for i in range(count):
        po, pl, mo, ml, do, dl = INDEX_STRUCT.unpack_from(blob, HEADER_STRUCT.size + i * INDEX_STRUCT.size)
        for off, length, what in ((po, pl, "path"), (mo, ml, "mime"), (do, dl, "data")):
            if off + length > len(blob):
                raise SystemExit(f"lvpack verify: entry {i} {what} out of bounds")
        path = blob[po:po + pl].decode("utf-8")
        if path in seen:
            raise SystemExit(f"lvpack verify: duplicate path {path!r}")
        seen.add(path)
        if path == "index.html":
            have_index_html = True
    if not have_index_html:
        raise SystemExit("lvpack verify: no index.html entry")
    return count


def main(argv: list[str]) -> int:
    if len(argv) == 3 and argv[1] == "--verify":
        n = verify(Path(argv[2]).read_bytes())
        print(f"lvpack: {argv[2]} OK ({n} entries)")
        return 0
    if len(argv) != 3:
        print(__doc__)
        return 2
    dist_dir, out_path = Path(argv[1]), Path(argv[2])
    blob = pack(dist_dir)
    verify(blob)  # never emit a pack that won't parse
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)
    print(f"lvpack: {dist_dir} -> {out_path} ({verify(blob)} entries, {len(blob)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
