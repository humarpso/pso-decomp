"""Archive layouts several converters rebuild: AFS (CRI), GSL and BML (Sega).

Each `rebuild_*` takes the archive and a function that converts one entry
(returning the new bytes, or None to keep it), and lays the archive out
again with the new sizes. The tables are written in the byte order the game
reads natively on the PSP: AFS stays little-endian (CRI reads it byte by
byte), GSL and BML become little-endian (the GameCube read them as native
big-endian words)."""

from __future__ import annotations

import struct
from typing import Callable

from .. import prs

AFS_ALIGN = 0x800
GSL_SECTOR = 0x800
GSL_TABLE = 6 * GSL_SECTOR  # 256 entries of 0x30 bytes
BML_SECTOR = 0x800

Convert = Callable[[str, bytes], "bytes | None"]


def _align(out: bytearray, n: int) -> None:
    out += bytes(-len(out) % n)


def rebuild_afs(data: bytes, convert: Convert) -> bytes | None:
    """CRI AFS: 'AFS\\0', count, (offset, size) per entry, then the offset and
    size of an optional directory of 0x30-byte records (name, date, size)."""
    if data[:4] != b"AFS\0":
        return None
    count = struct.unpack_from("<I", data, 4)[0]
    entries = [struct.unpack_from("<II", data, 8 + 8 * i) for i in range(count)]
    dir_offset, dir_size = struct.unpack_from("<II", data, 8 + 8 * count)
    bodies, changed = [], False
    for i, (offset, size) in enumerate(entries):
        body = data[offset:offset + size]
        new = convert(f"#{i}", body)
        changed |= new is not None
        bodies.append(body if new is None else new)
    if not changed:
        return None
    header_size = entries[0][0] if entries else AFS_ALIGN
    out = bytearray(data[:header_size])
    table = []
    for body in bodies:
        table.append((len(out), len(body)))
        out += body
        _align(out, AFS_ALIGN)
    if dir_offset:
        directory = bytearray(data[dir_offset:dir_offset + dir_size])
        for i, (_, size) in enumerate(table):
            if i * 0x30 + 0x30 <= len(directory):
                struct.pack_into("<I", directory, i * 0x30 + 0x2C, size)
        dir_offset = len(out)
        out += directory
        _align(out, AFS_ALIGN)
    for i, (offset, size) in enumerate(table):
        struct.pack_into("<II", out, 8 + 8 * i, offset, size)
    struct.pack_into("<II", out, 8 + 8 * count, dir_offset, dir_size)
    return bytes(out)


def rebuild_gsl(data: bytes, convert: Convert) -> bytes:
    """Sega GSL (src/pso/system/TGStream.cpp, GslArchive.h): a 12 KB table of
    0x30-byte entries (name[32], sector offset, size, decoded size, pad) ended
    by an empty name, then the files on 2048-byte boundaries."""
    entries = []
    for i in range(GSL_TABLE // 0x30):
        e = data[i * 0x30:(i + 1) * 0x30]
        if len(e) < 0x30 or e[0] == 0:
            break
        name = e[:32].split(b"\0")[0].decode("latin-1")
        sector, size, decoded = struct.unpack_from(">III", e, 32)
        entries.append((e, name, data[sector * GSL_SECTOR:sector * GSL_SECTOR + size], decoded))
    out = bytearray(GSL_TABLE)
    for i, (e, name, body, decoded) in enumerate(entries):
        new = convert(name, body)
        if new is not None:
            body = new
        sector = len(out) // GSL_SECTOR
        record = bytearray(e)
        struct.pack_into("<III", record, 32, sector, len(body), decoded)
        out[i * 0x30:(i + 1) * 0x30] = record
        out += body
        _align(out, GSL_SECTOR)
    return bytes(out)


def _bml_layout(data: bytes, count: int, header_size: int, small: bool, align: int):
    """The (data, texture) slices of every record if the archive is laid out
    with this alignment, else None. A layout is right when it accounts for
    every byte: what lies between entries is padding (zeros)."""
    pos = header_size
    slices = []
    for i in range(count):
        rec = 0x40 + i * 0x40
        size, _, _, tex = struct.unpack_from(">IIII", data, rec + 32)
        body = (pos, pos + size)
        pos += size
        end = pos + (-pos % align)
        if data[pos:end].strip(b"\0"):
            return None
        pos = end
        tex_slice = None
        if small and tex:
            tex_slice = (pos, pos + tex)
            pos += tex
            end = pos + (-pos % align)
            if data[pos:end].strip(b"\0"):
                return None
            pos = end
        if pos > len(data) + align:
            return None
        slices.append((body, tex_slice))
    if data[pos:].strip(b"\0"):
        return None
    return slices


def rebuild_bml(data: bytes, convert_body: Convert, convert_texture: Convert) -> bytes:
    """Sega BML (src/pso/system/BmlResource.cpp): a 0x40-byte header (entry
    count at 4, 0x50 at 8 when entries are PRS-compressed, the 'small' flag at
    9), then 0x40-byte records (name[32], size, pad, raw size, texture size,
    pad), padded to 2048 bytes; then per record its data and, with the small
    flag, its PRS-compressed GVM textures. The loader aligns entries to 32
    bytes with the small flag and 2048 without, but some archives (the player
    models) use 2048 with it; the alignment is the one that accounts for every
    byte of the archive. Each entry's data goes through convert_body and its
    textures through convert_texture (None keeps them)."""
    count = struct.unpack_from(">I", data, 4)[0]
    if count == 0 or 0x40 * (count + 1) > len(data):
        raise ValueError("not a BML archive")
    small = data[9] != 0
    header_size = (((count + 1) * 0x40) + BML_SECTOR - 1) // BML_SECTOR * BML_SECTOR
    for align in ((32, BML_SECTOR) if small else (BML_SECTOR, 32)):
        slices = _bml_layout(data, count, header_size, small, align)
        if slices is not None:
            break
    else:
        raise ValueError("BML layout not recognized")
    header = bytearray(data[:header_size])
    struct.pack_into("<I", header, 4, count)
    out = bytearray()
    for i, (body, tex_slice) in enumerate(slices):
        rec = 0x40 + i * 0x40
        name = header[rec:rec + 32].split(b"\0")[0].decode("latin-1")
        size, pad, raw, tex = struct.unpack_from(">IIII", data, rec + 32)
        body_data = data[body[0]:body[1]]
        converted_body = convert_body(name, body_data)
        if converted_body is not None:
            body_data = converted_body
            size = len(body_data)
            # The loader allocates the raw size and decompresses into it
            # (LoadBmlExec), and converted entries can be larger than the
            # originals: the raw size must be the converted one.
            if data[8] == 0x50:
                raw = len(prs.decompress(body_data))
            else:
                raw = size
        out += body_data
        _align(out, align)
        if tex_slice is not None:
            tex_body = data[tex_slice[0]:tex_slice[1]]
            converted = convert_texture(name, tex_body)
            if converted is not None:
                tex_body = converted
            tex = len(tex_body)
            out += tex_body
            _align(out, align)
        struct.pack_into("<IIII", header, rec + 32, size, pad, raw, tex)
    return bytes(header) + bytes(out)
