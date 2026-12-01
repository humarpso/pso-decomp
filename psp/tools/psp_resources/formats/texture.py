"""Textures: GVR textures (alone, in GVM archives, with GVPL palettes) in the
PSP's layouts, wherever they are on the disc: bare, PRS-compressed, in AFS,
GSL and BML archives.

The texels follow psp/src/dolphin/gx_texture_layout.h (DXT1 for CMPR,
swizzled 4444/5650/indexed for the rest), converted by native/texconv.c; the
game sizes its texture buffers with GXGetTexBufferSize, which the PSP build
computes from the same layout. Palettes become the PSP's CLUT formats.

The headers end up in the byte order the game reads natively on the PSP:
chunk tags and sizes were little-endian already (the game swapped them, a
no-op on the PSP); the GVM header's flags and count, its directory entries,
the GBIX global index, the GVRT description (format word, width, height) and
the GVPL header were big-endian and become little-endian. Each GVRT chunk's
size is rewritten for the new texel data.
"""

from __future__ import annotations

import ctypes
import struct

from .. import prs
from ..core import Converted, Native, Pending, converter
from ..native import library
from .containers import rebuild_afs, rebuild_bml, rebuild_gsl

TEXTURE_TAGS = (b"GVMH", b"GBIX", b"GCIX", b"GVRT", b"GVPL")
MAX_LEVELS = 8


def _texconv():
    lib = library("texconv")
    lib.texconv_size.restype = ctypes.c_uint
    lib.texconv_gc_size.restype = ctypes.c_uint
    lib.texconv_convert.restype = ctypes.c_int
    return lib


def _full_chain(w: int, h: int) -> int:
    n = 1
    while (w > 1 or h > 1) and n < MAX_LEVELS:
        w, h = max(1, w >> 1), max(1, h >> 1)
        n += 1
    return n


def convert_gvrt_body(body: bytes) -> bytes:
    """A GVRT chunk's body (description + texels) for the PSP."""
    fmt_word, width, height = struct.unpack_from(">IHH", body, 0)
    gx_format = fmt_word & 0xFF
    levels = _full_chain(width, height) if fmt_word & 0x100 else 1
    lib = _texconv()
    size = lib.texconv_size(gx_format, width, height, levels)
    out = ctypes.create_string_buffer(size)
    src = body[8:]
    if lib.texconv_convert(gx_format, width, height, levels, src, len(src), out) != 0:
        raise ValueError(f"texture data too short ({width}x{height}, format {gx_format:#x})")
    return struct.pack("<IHH", fmt_word, width, height) + out.raw


def convert_gvpl_body(body: bytes) -> bytes:
    """A GVPL chunk's body: format, two pads, entry count, then the entries."""
    fmt, pad_a, pad_b, count = struct.unpack_from(">HhhH", body, 0)
    entries = ctypes.create_string_buffer(bytes(body[8:8 + count * 2]), count * 2)
    _texconv().texconv_palette(fmt, entries, count)
    return struct.pack("<HhhH", fmt, pad_a, pad_b, count) + entries.raw + body[8 + count * 2:]


def convert_chunks(data: bytes, start: int) -> bytes:
    """The chunk stream from start: GBIX/GCIX, GVRT, GVPL and others."""
    out = bytearray()
    pos = start
    while pos + 8 <= len(data):
        tag = data[pos:pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + size]
        if tag == b"GVRT":
            body = convert_gvrt_body(body)
        elif tag in (b"GBIX", b"GCIX") and len(body) >= 4:
            body = struct.pack("<I", struct.unpack_from(">I", body, 0)[0]) + body[4:]
        elif tag == b"GVPL":
            body = convert_gvpl_body(body)
        elif tag[:1] == b"\0" or not tag.isascii():
            out += data[pos:]  # padding after the last chunk
            break
        out += tag + struct.pack("<I", len(body)) + body
        pos += 8 + size
    return bytes(out)


def convert_gvm(data: bytes) -> bytes:
    """GVMH: tag, size, flags and count (big-endian), the directory, then the
    textures' chunks at size + 8."""
    size = struct.unpack_from("<I", data, 4)[0]
    flags, count = struct.unpack_from(">HH", data, 8)
    header = bytearray(data[:8 + size])
    struct.pack_into("<HH", header, 8, flags, count)
    stride = 2 + (28 if flags & 1 else 0) + (2 if flags & 2 else 0) + (2 if flags & 4 else 0) + (4 if flags & 8 else 0)
    pos = 12
    for _ in range(count):
        # image index, name[28], format, dimensions, global index
        struct.pack_into("<H", header, pos, struct.unpack_from(">H", header, pos)[0])
        field = pos + 2 + (28 if flags & 1 else 0)
        for present, width in ((flags & 2, 2), (flags & 4, 2), (flags & 8, 4)):
            if present:
                if width == 2:
                    struct.pack_into("<H", header, field, struct.unpack_from(">H", header, field)[0])
                else:
                    struct.pack_into("<I", header, field, struct.unpack_from(">I", header, field)[0])
                field += width
        pos += stride
    return bytes(header) + convert_chunks(data, 8 + size)


def convert_texture_data(data: bytes) -> bytes | None:
    """A GVM, GVR or GVP file's bytes for the PSP, or None if it is none of them."""
    tag = data[:4]
    if tag == b"GVMH":
        return convert_gvm(data)
    if tag in TEXTURE_TAGS:
        return convert_chunks(data, 0)
    return None


def _prs_texture(data: bytes) -> bytes | None:
    """A PRS-compressed GVM/GVR for the PSP, recompressed; None if it is not one."""
    try:
        plain = prs.decompress(data, max_output_size=8 << 20)
    except Exception:
        return None
    converted = convert_texture_data(plain)
    return None if converted is None else prs.compress(converted)


def convert_entry(name: str, data: bytes) -> bytes | None:
    """An archive entry for the PSP if it holds textures (bare or PRS'd), else None."""
    converted = convert_texture_data(data)
    if converted is not None:
        return converted
    if name.lower().endswith((".bml",)):
        try:
            return rebuild_bml(data, lambda n, b: _prs_texture(b))
        except (ValueError, struct.error):
            return None
    if data[:4] == b"AFS\0":
        return rebuild_afs(data, convert_entry)
    return _prs_texture(data)


# ---------------------------------------------------------------------------
# Converters
# ---------------------------------------------------------------------------

@converter("texture", ["*.gvm", "*.gvr", "*.gvp"], version=1)
def texture_file(rel: str, data: bytes):
    """GVM/GVR/GVP texture files."""
    converted = convert_texture_data(data)
    if converted is None:
        return Pending("not a GVM/GVR/GVP texture")
    return Converted(converted)


@converter("bml-textures", ["*.bml"], version=1)
def bml_file(rel: str, data: bytes):
    """BML archives: little-endian table, textures converted (models pending)."""
    try:
        return Converted(rebuild_bml(data, lambda n, b: _prs_texture(b)))
    except (ValueError, struct.error) as e:
        return Pending(str(e))


@converter("gsl", ["*.gsl"], version=1)
def gsl_file(rel: str, data: bytes):
    """GSL archives: little-endian table, textures inside converted."""
    return Converted(rebuild_gsl(data, convert_entry))


@converter("afs-textures", ["ItemTexture.afs", "ItemKT.afs", "pl*tex.afs"], version=1)
def afs_textures(rel: str, data: bytes):
    """AFS archives of textures (bare or PRS-compressed)."""
    converted = rebuild_afs(data, convert_entry)
    return Converted(converted) if converted is not None else Native()


@converter("prs-texture", ["*.prs"], version=1)
def prs_file(rel: str, data: bytes):
    """PRS-compressed files: textures converted, others pending."""
    converted = _prs_texture(data)
    if converted is None:
        return Pending("PRS-compressed file that is not a texture")
    return Converted(converted)
