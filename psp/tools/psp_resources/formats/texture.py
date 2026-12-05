"""Textures: GVR textures (alone, in GVM archives, with GVPL palettes) in the
PSP's layouts (bare texture files here; in PRS, AFS, GSL and BML archives
through entries.py and archives.py).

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

Large textures of the 3D world (HALVED_FILES: areas, enemies, NPCs) are
halved in width and height: the PSP's 480x272 screen shows them the same and
the 24 MB console has no room for the GameCube's full-size ones. A mipmapped
texture drops its first level; one without mipmaps is box-filtered
(texconv_halve). The game reads each texture's size from its GVRT header,
and Ninja's texture coordinates are normalised, so nothing else changes.
Menus and 2D textures keep their size (sprites are drawn texel for pixel).
"""

from __future__ import annotations

import contextlib
import ctypes
import fnmatch
import struct

from ..core import Converted, Pending, converter
from ..native import library

TEXTURE_TAGS = (b"GVMH", b"GBIX", b"GCIX", b"GVRT", b"GVPL")
MAX_LEVELS = 8

# Files (fnmatch on the lower-case base name) whose large textures are halved,
# and from which size: a texture is halved when its longer side is at least
# HALVE_FROM and its shorter at least HALVE_MIN, and halved again when its
# longer side was at least HALVE_TWICE_FROM (256 becomes 64, 512 becomes 128:
# a sixteenth of the memory).
HALVED_FILES = (
    "map_*.gvm", "gsl_*.gsl", "*.bml",
    # the 3D world's own texture files: objects and doors, props, NPC bodies,
    # boss and enemy variants (menus, fonts, logos and effects stay whole)
    "obj_*.gvm", "fe_obj_*.gvm", "fs_obj_*.gvm", "fd_obj*.gvm", "bm_obj_*.gvm", "o_*.gvm",
    "n_*_body.gvm", "hhm_*_body.gvm", "boss*.gvm", "re?_*.gvm", "me?_*.gvm",
    "f512_inazuma.gvm", "modelparticle_*.gvm", "bg_lightning.gvm",
)
HALVE_FROM = 128
HALVE_TWICE_FROM = 256
HALVE_MIN = 16
_halving = False


@contextlib.contextmanager
def halving_for(rel: str):
    """Halves the large textures converted inside the block if rel (a disc
    file) is one of HALVED_FILES."""
    global _halving
    base = rel.replace("\\", "/").split("/")[-1].lower()
    previous = _halving
    _halving = any(fnmatch.fnmatch(base, p) for p in HALVED_FILES)
    try:
        yield
    finally:
        _halving = previous


def _texconv():
    lib = library("texconv")
    lib.texconv_size.restype = ctypes.c_uint
    lib.texconv_gc_size.restype = ctypes.c_uint
    lib.texconv_convert.restype = ctypes.c_int
    lib.texconv_halve.restype = ctypes.c_int
    return lib


def _full_chain(w: int, h: int) -> int:
    n = 1
    while (w > 1 or h > 1) and n < MAX_LEVELS:
        w, h = max(1, w >> 1), max(1, h >> 1)
        n += 1
    return n


def _halved(lib, gx_format: int, width: int, height: int, mipmapped: bool, src: bytes):
    """The GameCube texels of a texture at half its size: (width, height, texels)."""
    level0 = lib.texconv_gc_size(gx_format, width, height, 1)
    w, h = width // 2, height // 2
    if mipmapped:
        # the levels after the first; a chain capped at MAX_LEVELS is one
        # level short of the halved texture's, which repeats its last level
        have = _full_chain(width, height) - 1
        rest = src[level0:level0 + lib.texconv_gc_size(gx_format, w, h, have)]
        need = _full_chain(w, h)
        if need > have:
            last = lib.texconv_gc_size(gx_format, w, h, have - 1)
            rest += rest[last:last + lib.texconv_gc_size(gx_format, max(1, w >> need - 1), max(1, h >> need - 1), 1)]
        return w, h, rest
    out = ctypes.create_string_buffer(lib.texconv_gc_size(gx_format, w, h, 1))
    if lib.texconv_halve(gx_format, width, height, src, len(src), out) != 0:
        raise ValueError(f"texture data too short ({width}x{height}, format {gx_format:#x})")
    return w, h, out.raw


def convert_gvrt_body(body: bytes) -> bytes:
    """A GVRT chunk's body (description + texels) for the PSP."""
    fmt_word, width, height = struct.unpack_from(">IHH", body, 0)
    gx_format = fmt_word & 0xFF
    lib = _texconv()
    src = body[8:]
    if _halving and max(width, height) >= HALVE_FROM and min(width, height) >= HALVE_MIN:
        twice = max(width, height) >= HALVE_TWICE_FROM and min(width, height) >= 2 * HALVE_MIN
        width, height, src = _halved(lib, gx_format, width, height, bool(fmt_word & 0x100), src)
        if twice:
            width, height, src = _halved(lib, gx_format, width, height, bool(fmt_word & 0x100), src)
    levels = _full_chain(width, height) if fmt_word & 0x100 else 1
    size = lib.texconv_size(gx_format, width, height, levels)
    out = ctypes.create_string_buffer(size)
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


# ---------------------------------------------------------------------------
# Converters (archives that hold textures: archives.py)
# ---------------------------------------------------------------------------

@converter("texture", ["*.gvm", "*.gvr", "*.gvp"], version=4)
def texture_file(rel: str, data: bytes):
    """GVM/GVR/GVP texture files."""
    with halving_for(rel):
        converted = convert_texture_data(data)
    if converted is None:
        return Pending("not a GVM/GVR/GVP texture")
    return Converted(converted)
