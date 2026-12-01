"""Byte-order rewriting for the converters: swap fields in place in a
bytearray, by offset or by a struct layout.

A layout is a struct format string without the byte-order prefix, as the
struct module reads it: 'I' and 'i' and 'f' are 4-byte fields, 'H' and 'h'
2-byte ones, 'B'/'b'/'s'/'x' bytes that stay as they are. For example the
header of a GSL entry could be '32sIII'.
"""

from __future__ import annotations

import struct


def swap32(buf: bytearray, offset: int, count: int = 1) -> None:
    """Reverses count consecutive 4-byte fields starting at offset."""
    end = offset + 4 * count
    view = buf[offset:end]
    view[0::4], view[1::4], view[2::4], view[3::4] = view[3::4], view[2::4], view[1::4], view[0::4]
    buf[offset:end] = view


def swap16(buf: bytearray, offset: int, count: int = 1) -> None:
    """Reverses count consecutive 2-byte fields starting at offset."""
    end = offset + 2 * count
    view = buf[offset:end]
    view[0::2], view[1::2] = view[1::2], view[0::2]
    buf[offset:end] = view


def swap_layout(buf: bytearray, offset: int, layout: str, count: int = 1) -> int:
    """Swaps count consecutive records laid out as layout (big-endian in,
    little-endian out, or back). Returns the offset after the last record."""
    be = struct.Struct(">" + layout)
    le = struct.Struct("<" + layout)
    for _ in range(count):
        le.pack_into(buf, offset, *be.unpack_from(buf, offset))
        offset += be.size
    return offset


def u32be(buf: bytes, offset: int) -> int:
    return struct.unpack_from(">I", buf, offset)[0]


def u16be(buf: bytes, offset: int) -> int:
    return struct.unpack_from(">H", buf, offset)[0]
