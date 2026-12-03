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
    def __init__(self, name: str, path: Path, parent: "Node | None", is_dir: bool | None = None,
                 data: bytes | None = None):
        """A file or directory on disk, or (is_dir or data given) one made up
        for the image, at `path` as if it were there."""
        self.name, self.path, self.parent = name, path, parent
        self.data = data
        virtual = is_dir is not None or data is not None
        self.is_dir = is_dir if is_dir is not None else (False if data is not None else path.is_dir())
        self.children: list[Node] = []
        self.lba = 0
        if data is not None:
            self.size = len(data)
        else:
            self.size = 0 if self.is_dir else path.stat().st_size
        self.mtime = parent.mtime if virtual and parent is not None else path.stat().st_mtime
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


# The PSP's UMD file system opens only the files whose directory records are
# in the first sector of their directory (it lists them all): on hardware,
# _27/CITY.ADX (record at byte 506) opened and _27/SOUND.BIN (byte 2198) did
# not. So every directory must fit in one sector. One that does not keeps its
# subdirectories, and its files go to two levels of 16 subdirectories by a
# hash of their upper-case names: FNV-1a h, "_<h % 16>/_<h / 16 % 16>" in
# hexadecimal (dvd.c computes the same). USRDIR/_BUCKETS.TXT lists those
# directories (relative to USRDIR, upper case, one a line) for dvd.c, which
# asks for the files there.
BUCKETS = 16
BUCKET_LIST = "_BUCKETS.TXT"

# The first sector files may use (room before them, as for other tools' tables).
FIRST_FILE_LBA = 0


def bucket_keys(name: str) -> tuple[str, str]:
    h = 2166136261
    for b in name.upper().encode("ascii"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return f"{h % BUCKETS:X}", f"{h // BUCKETS % BUCKETS:X}"


def directory_bytes(d: Node) -> int:
    return len(directory_extent(directory_records(d)))


def bucket_directories(root: Node) -> None:
    usrdir = next((c for c in root.children if c.name == "PSP_GAME"), None)
    usrdir = next((c for c in usrdir.children if c.name == "USRDIR"), None) if usrdir else None
    if usrdir is None:
        return
    split: list[str] = []

    def subdirectory(parent: Node, key: str, table: dict[str, Node]) -> Node:
        if key not in table:
            table[key] = Node("_" + key, parent.path / ("_" + key), parent, is_dir=True)
        return table[key]

    def visit(d: Node, rel: str) -> None:
        for c in list(d.children):
            if c.is_dir:
                visit(c, f"{rel}/{c.name}" if rel else c.name)
        if directory_bytes(d) <= SECTOR:
            return
        files = [c for c in d.children if not c.is_dir]
        first: dict[str, Node] = {}
        second: dict[tuple[str, str], Node] = {}
        for f in files:
            k1, k2 = bucket_keys(f.name)
            a = subdirectory(d, k1, first)
            if (k1, k2) not in second:
                second[(k1, k2)] = Node("_" + k2, a.path / ("_" + k2), a, is_dir=True)
                a.children.append(second[(k1, k2)])
            b = second[(k1, k2)]
            f.parent = b
            b.children.append(f)
        d.children = [c for c in d.children if c.is_dir] + list(first.values())
        for n in [d] + list(first.values()) + list(second.values()):
            n.children.sort(key=lambda c: c.iso_name())
        split.append(rel.upper())

    visit(usrdir, "")
    if split:
        listing = "".join(s + "\n" for s in sorted(split)).encode("ascii")
        usrdir.children.append(Node(BUCKET_LIST, usrdir.path / BUCKET_LIST, usrdir, data=listing))
        usrdir.children.sort(key=lambda c: c.iso_name())
        print(f"mkiso: split in two levels of {BUCKETS} subdirectories: {', '.join(s or 'USRDIR' for s in sorted(split))}")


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


# The CD-XA system use field every directory record of a UMD has (as UMDGen
# writes them): owner group and user 0, attributes (0x8D55 a directory,
# 0x0D55 a file: mode 2 form 1, everyone may read and run), "XA", file
# number 0, 5 bytes reserved. Besides being what the PSP expects, its zero
# bytes end the name: the PSP's UMD file system reads a name up to a zero
# byte, and without the field an odd-length name (SOUND.BIN: ISO 9660 pads
# only even-length ones) ran into the next record and never opened.
XA_DIRECTORY = bytes.fromhex("000000008d555841000000000000")
XA_FILE = bytes.fromhex("000000000d555841000000000000")


def dir_record(node: Node, name: bytes, xa: bool = True) -> bytes:
    """A directory record; xa=False only for the volume descriptor's root
    record, which is 34 bytes."""
    size = len(name)
    system_use = (XA_DIRECTORY if node.is_dir else XA_FILE) if xa else b""
    length = 33 + size + (1 - size % 2) + len(system_use)  # name padded to an even length
    rec = bytearray(length)
    rec[0] = length
    rec[2:10] = both32(node.lba)
    rec[10:18] = both32(node.size)
    rec[18:25] = record_date(node.mtime)
    rec[25] = 2 if node.is_dir else 0
    rec[28:32] = both16(1)
    rec[32] = size
    rec[33:33 + size] = name
    rec[length - len(system_use):] = system_use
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
    bucket_directories(root)
    dirs = directories(root)
    big = [d for d in dirs if directory_bytes(d) > SECTOR]
    if big:
        sys.exit("mkiso: directories over one sector, which the PSP cannot open files past: "
                 + ", ".join(f"{d.path} ({directory_bytes(d)} bytes)" for d in big))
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
    lba = max(lba, FIRST_FILE_LBA)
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
    pvd[156:190] = dir_record(root, b"\0", xa=False)
    pvd[190:318] = text(volume_id, 128)          # volume set
    pvd[318:446] = text("", 128)                  # publisher
    pvd[446:574] = text("", 128)                  # data preparer
    pvd[574:702] = text("PSP GAME", 128)          # application
    pvd[702:813] = text("", 111)                  # copyright, abstract, bibliographic files
    pvd[813:830] = volume_date(newest)            # creation
    pvd[830:847] = volume_date(newest)            # modification
    pvd[847:864] = volume_date(None)              # expiration
    pvd[864:881] = volume_date(newest)            # effective
    pvd[881] = 2  # file structure version, as UMDGen and UMDs have it

    # Application use: the disc's identity line, as UMDGen copies it from
    # UMD_DATA.BIN ("ULUS-99999|0000000000000001|0001").
    umd_data = (root_dir / "UMD_DATA.BIN").read_bytes().split(b"|")
    pvd[883:1024] = b"|".join(umd_data[:3]).ljust(141, b" ")[:141]  # spaces to 1024, then zeros
    assert len(pvd) == SECTOR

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
            if node.data is not None:
                f.write(node.data)
                continue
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
