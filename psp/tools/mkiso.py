#!/usr/bin/env python3
"""Writes a PSP UMD image (ISO 9660) from a directory laid out like a UMD:

  UMD_DATA.BIN
  PSP_GAME/PARAM.SFO
  PSP_GAME/SYSDIR/EBOOT.BIN
  PSP_GAME/USRDIR/...

The image is what PPSSPP and the ISO drivers of custom firmware load. Like the
images the usual tools write for the PSP (mkisofs -iso-level 4 -sysid
"PSP GAME" ...), names are stored as they are, without ";1" versions or 8.3
mangling, and there are no Joliet or Rock Ridge extensions. The system and
application identifiers are "PSP GAME".

The boot files (PARAM.SFO, SYSDIR/, UMD_DATA.BIN) come first on the disc and
the game data after them. The output only changes when the input does: file
timestamps come from the files, the volume's from the newest of them.

Usage:
  python3 psp/tools/mkiso.py pack/psp pack/pso.iso --volume-id ULUS99999
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import time
from pathlib import Path

SECTOR = 2048
SYSTEM_AREA = 16  # sectors 0-15 are left empty


def both16(v: int) -> bytes:
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v: int) -> bytes:
    return struct.pack("<I", v) + struct.pack(">I", v)


def text(s: str, n: int) -> bytes:
    """A space-padded identifier field."""
    b = s.encode("ascii")
    if len(b) > n:
        sys.exit(f"identifier too long for a {n}-byte field: {s!r}")
    return b.ljust(n, b" ")


def record_date(t: float) -> bytes:
    """The 7-byte date of a directory record (UTC)."""
    g = time.gmtime(t)
    return bytes([g.tm_year - 1900, g.tm_mon, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, 0])


def volume_date(t: float | None) -> bytes:
    """The 17-byte date of the volume descriptor (UTC); unset when t is None."""
    if t is None:
        return b"0" * 16 + b"\0"
    return time.strftime("%Y%m%d%H%M%S00", time.gmtime(t)).encode("ascii") + b"\0"


class Node:
    def __init__(self, name: str, path: Path, parent: "Node | None"):
        self.name, self.path, self.parent = name, path, parent
        self.is_dir = path.is_dir()
        self.children: list[Node] = []
        self.lba = 0
        self.size = 0 if self.is_dir else path.stat().st_size
        self.mtime = path.stat().st_mtime
        self.number = 0  # directory number in the path table (1 = root)

    def iso_name(self) -> bytes:
        # Upper case, as ISO 9660 has it: the PSP's own UMD file system does
        # not find "SOUND.BIN" under the name "sound.bin" (the game asks for
        # names in either case; dvd.c asks disc0: for them in upper case).
        b = self.name.upper().encode("ascii")
        if len(b) > 207:
            sys.exit(f"name too long for ISO 9660: {self.path}")
        return b


def scan(root: Path, exclude: set[str]) -> Node:
    def walk(node: Node) -> None:
        for p in sorted(node.path.iterdir(), key=lambda p: p.name.upper().encode("ascii")):
            if p.name.startswith(".") or p.relative_to(root).as_posix() in exclude:
                continue
            try:
                p.name.encode("ascii")
            except UnicodeEncodeError:
                sys.exit(f"non-ASCII name: {p}")
            child = Node(p.name, p, node)
            node.children.append(child)
            if child.is_dir:
                walk(child)
    top = Node("", root, None)
    walk(top)
    return top


def directories(root: Node) -> list[Node]:
    """Every directory in path table order: by depth, then parent, then name."""
    out, level = [], [root]
    while level:
        out += level
        level = [c for d in level for c in d.children if c.is_dir]
    for i, d in enumerate(out, 1):
        d.number = i
    return out


def files_in_disc_order(root: Node) -> list[Node]:
    """Boot files first (everything outside USRDIR), then the game data."""
    all_files: list[Node] = []

    def walk(node: Node) -> None:
        for c in node.children:
            (walk if c.is_dir else all_files.append)(c)
    walk(root)
    boot = [f for f in all_files if "USRDIR" not in f.path.parts]
    return boot + [f for f in all_files if "USRDIR" in f.path.parts]


def dir_record(node: Node, name: bytes) -> bytes:
    size = len(name)
    length = 33 + size + (1 - size % 2)  # padded to an even length
    rec = bytearray(length)
    rec[0] = length
    rec[2:10] = both32(node.lba)
    rec[10:18] = both32(node.size)
    rec[18:25] = record_date(node.mtime)
    rec[25] = 2 if node.is_dir else 0
    rec[28:32] = both16(1)
    rec[32] = size
    rec[33:33 + size] = name
    return bytes(rec)


def directory_records(d: Node) -> list[bytes]:
    parent = d.parent or d
    return ([dir_record(d, b"\0"), dir_record(parent, b"\1")]
            + [dir_record(c, c.iso_name()) for c in d.children])


def directory_extent(records: list[bytes]) -> bytes:
    """Directory records packed into sectors; a record never crosses a sector boundary."""
    out = bytearray()
    for r in records:
        if len(out) % SECTOR + len(r) > SECTOR:
            out += bytes(SECTOR - len(out) % SECTOR)
        out += r
    if len(out) % SECTOR:
        out += bytes(SECTOR - len(out) % SECTOR)
    return bytes(out)


def path_table(dirs: list[Node], big_endian: bool) -> bytes:
    out = bytearray()
    for d in dirs:
        name = d.iso_name() if d.parent else b"\0"
        parent = d.parent.number if d.parent else 1
        out += bytes([len(name), 0])
        out += struct.pack(">IH" if big_endian else "<IH", d.lba, parent)
        out += name + (b"\0" if len(name) % 2 else b"")
    return bytes(out)


def sectors(n: int) -> int:
    return (n + SECTOR - 1) // SECTOR


def build(root_dir: Path, out: Path, volume_id: str, exclude: set[str] = frozenset()) -> None:
    root = scan(root_dir, set(exclude))
    dirs = directories(root)
    files = files_in_disc_order(root)
    for required in ("UMD_DATA.BIN", "PSP_GAME/PARAM.SFO", "PSP_GAME/SYSDIR/EBOOT.BIN"):
        if not (root_dir / required).is_file():
            sys.exit(f"{root_dir / required} is missing")

    # Layout: descriptors, path tables (L then M), directories, files.
    pt_size = len(path_table(dirs, False))
    lba = SYSTEM_AREA + 2  # primary volume descriptor, terminator
    l_table = lba
    lba += sectors(pt_size)
    m_table = lba
    lba += sectors(pt_size)
    # A directory's size depends only on its children's names, so sizes come first.
    for d in dirs:
        d.size = len(directory_extent(directory_records(d)))
    for d in dirs:
        d.lba = lba
        lba += sectors(d.size)
    for f in files:
        f.lba = lba
        lba += max(1, sectors(f.size))
    total = lba
    newest = max([f.mtime for f in files] + [d.mtime for d in dirs])

    pvd = bytearray(SECTOR)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = text("PSP GAME", 32)
    pvd[40:72] = text(volume_id, 32)
    pvd[80:88] = both32(total)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(SECTOR)
    pvd[132:140] = both32(pt_size)
    pvd[140:144] = struct.pack("<I", l_table)
    pvd[148:152] = struct.pack(">I", m_table)
    pvd[156:190] = dir_record(root, b"\0")
    pvd[190:318] = text(volume_id, 128)          # volume set
    pvd[318:446] = text("", 128)                  # publisher
    pvd[446:574] = text("", 128)                  # data preparer
    pvd[574:702] = text("PSP GAME", 128)          # application
    pvd[702:813] = text("", 111)                  # copyright, abstract, bibliographic files
    pvd[813:830] = volume_date(newest)            # creation
    pvd[830:847] = volume_date(newest)            # modification
    pvd[847:864] = volume_date(None)              # expiration
    pvd[864:881] = volume_date(newest)            # effective
    pvd[881] = 1

    terminator = bytearray(SECTOR)
    terminator[0] = 255
    terminator[1:6] = b"CD001"
    terminator[6] = 1

    tmp = out.with_suffix(out.suffix + ".tmp")
    out.parent.mkdir(parents=True, exist_ok=True)
    with open(tmp, "wb") as f:
        f.write(bytes(SECTOR * SYSTEM_AREA))
        f.write(pvd)
        f.write(terminator)
        for table_lba, big in ((l_table, False), (m_table, True)):
            f.seek(table_lba * SECTOR)
            f.write(path_table(dirs, big))
        for d in dirs:
            f.seek(d.lba * SECTOR)
            f.write(directory_extent(directory_records(d)))
        for node in files:
            f.seek(node.lba * SECTOR)
            with open(node.path, "rb") as src:
                while chunk := src.read(1 << 20):
                    f.write(chunk)
        f.truncate(total * SECTOR)
    os.replace(tmp, out)
    print(f"{out}: {total * SECTOR / (1 << 20):.1f} MiB, {len(dirs)} directories, {len(files)} files")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root", type=Path, help="the UMD contents (pack/psp)")
    ap.add_argument("output", type=Path, help="the ISO to write")
    ap.add_argument("--volume-id", default="PSP GAME", help="volume identifier, e.g. the disc ID")
    ap.add_argument("--exclude", action="append", default=[],
                    help="a path under root to leave out of the image (repeatable)")
    args = ap.parse_args()
    build(args.root, args.output, args.volume_id.upper(), set(args.exclude))


if __name__ == "__main__":
    main()
