"""PSO's encrypted, PRS-compressed files (load_encrypted_text_archive): an
8-byte header (decompressed size, seed), then PRS data XORed word by word
with SubtractiveRng's stream (SubtractiveRng.cpp). The PSP reads the header
and XORs as little-endian words, so converted files are written that way."""

from __future__ import annotations

import struct

from .. import prs

M = 0xFFFFFFFF


class SubtractiveRng:
    def __init__(self, seed: int):
        t = [0] * 56
        t[55] = seed & M
        prev, s = 1, seed & M
        for i in range(1, 55):
            idx = (21 * i) % 55
            t[idx] = prev
            prev = (s - prev) & M
            s = t[idx]
        self.t = t
        for _ in range(4):
            self._refill()
        self.pos = 55

    def _refill(self):
        t = self.t
        for i in range(1, 25):
            t[i] = (t[i] - t[i + 31]) & M
        for i in range(25, 56):
            t[i] = (t[i] - t[i - 24]) & M

    def next(self) -> int:
        self.pos += 1
        if self.pos > 55:
            self._refill()
            self.pos = 1
        return self.t[self.pos]


def _xor(data: bytes, seed: int, endian: str) -> bytes:
    n = (len(data) + 3) // 4
    padded = data + bytes(n * 4 - len(data))
    words = struct.unpack(f"{endian}{n}I", padded)
    rng = SubtractiveRng(seed)
    return struct.pack(f"{endian}{n}I", *(w ^ rng.next() for w in words))


def decrypt(data: bytes) -> tuple[bytes, int]:
    """The decompressed contents of a GameCube file, and its seed."""
    size, seed = struct.unpack_from(">II", data, 0)
    plain = _xor(data[8:], seed, ">")
    out = prs.decompress(plain, max_output_size=max(size, 1) + 0x1000)
    return out[:size], seed


def encrypt(contents: bytes, seed: int) -> bytes:
    """The PSP file for contents: little-endian header and words."""
    return struct.pack("<II", len(contents), seed) + _xor(prs.compress(contents), seed, "<")


# ---------------------------------------------------------------------------
# Text*.pr2 / .pr3 (load_text_resource_pair): the .pr2 is the image of a REL
# data file, the .pr3 its trailer (at the start) and u16 pointer deltas.
# ---------------------------------------------------------------------------

from ..core import Converted, Pending, converter, read_source  # noqa: E402
from .ninja import Body  # noqa: E402


PR3_TABLE = 0x20  # apply_pointer_relocations: the deltas follow the trailer (its first word is unused)


def _pr3_pointers(pr3: bytes) -> list[int]:
    table, count = PR3_TABLE, struct.unpack_from(">I", pr3, 4)[0]
    out, pos = [], 0
    for i in range(count):
        pos += struct.unpack_from(">H", pr3, table + 2 * i)[0] * 4
        out.append(pos)
    return out


@converter("text-pr2", ["Text*.pr2"], version=2)
def text_pr2(rel: str, data: bytes):
    """Text tables: char pointers (little-endian) and single-byte text."""
    try:
        image, seed = decrypt(data)
        pr3, _ = decrypt(read_source(rel[:-1] + "3"))
    except (OSError, ValueError, struct.error) as e:
        return Pending(f"text: {e}")
    b = Body(image, _pr3_pointers(pr3))
    _swap_keyboard_layout(b, struct.unpack_from(">I", pr3, 0x10)[0])
    b.keep_all_but_pointers()  # text; finish() swaps the pointer words
    return Converted(encrypt(b.finish(), seed))


KEYBOARD_PAGE_KEYS = 7 * 16  # TWindowKeyBoardSoft: 7 rows of 16 keys


def _swap_keyboard_layout(b: Body, root: int) -> None:
    """The root's first entry is the soft keyboard's layout (TLanguage.cpp,
    SoftKeyboardLayout): page count and tab width bytes, then the page table,
    each page 7 x 16 u16 Shift-JIS key codes the game reads as numbers."""
    layout = b.ptr(root)
    if layout is None:
        return
    b.keep(layout, 4)
    pages = b.ptr(layout + 4)
    if pages is None:
        return
    end = min(b.region_end(pages), pages + 4 * b.orig[layout])  # page_count entries
    entry = pages
    while entry + 4 <= end and entry in b.pointers:
        page = b.ptr(entry)
        if page is not None:
            b.swap16(page, min(KEYBOARD_PAGE_KEYS, (b.region_end(page) - page) // 2))
        entry += 4


@converter("text-pr3", ["Text*.pr3"], version=1)
def text_pr3(rel: str, data: bytes):
    """The text tables' pointer lists: trailer and u16 deltas little-endian."""
    try:
        pr3, seed = decrypt(data)
    except (ValueError, struct.error) as e:
        return Pending(f"text: {e}")
    table, count = PR3_TABLE, struct.unpack_from(">I", pr3, 4)[0]
    out = bytearray(pr3)
    struct.pack_into("<5I", out, 0, *struct.unpack_from(">5I", pr3, 0))
    for i in range(count):
        struct.pack_into("<H", out, table + 2 * i, struct.unpack_from(">H", pr3, table + 2 * i)[0])
    return Converted(encrypt(bytes(out), seed))


# ---------------------------------------------------------------------------
# Encrypted REL data files (load_encrypted_archive_data): *.cpt, ChatSensor.prs
# ---------------------------------------------------------------------------

def _convert_encrypted_rel(name: str, data: bytes) -> bytes:
    from . import rel
    contents, seed = decrypt(data)
    stats: dict = {}
    converted = rel.convert_rel(name, contents, stats)
    if converted is None:
        raise ValueError("REL family without a walker yet")
    if stats.get("uncovered"):
        raise ValueError(f"REL walker leaves bytes unexplained: {stats['uncovered'][:4]}")
    return encrypt(converted, seed)


@converter("encrypted-rel", ["*.cpt", "ChatSensor.prs", "ws_data_*.bin"], version=3)
def encrypted_rel(rel_path: str, data: bytes):
    """Encrypted, compressed REL data files."""
    try:
        return Converted(_convert_encrypted_rel(rel_path, data))
    except (ValueError, struct.error) as e:
        return Pending(f"encrypted REL: {e}")


# ---------------------------------------------------------------------------
# PlyMotionData.rlc (RlcArchive.cpp): "RelChunkVer0.20", u32 count, u32
# directory offset, u32, u32 -- read byte-wise as big-endian on purpose, so it
# stays so -- then {offset, size} per chunk; each chunk an encrypted REL.
# ---------------------------------------------------------------------------

@converter("rlc", ["*.rlc"], version=1)
def rlc_file(rel_path: str, data: bytes):
    """RLC archives of encrypted motion RELs."""
    if data[:12] != b"RelChunkVer0":
        return Pending("not an RLC archive")
    count, directory = struct.unpack_from(">II", data, 0x10)
    chunks = [struct.unpack_from(">II", data, directory + 8 * i) for i in range(count)]
    first = min(o for o, _ in chunks)
    out = bytearray(data[:first])
    try:
        for i, (offset, size) in enumerate(chunks):
            body = _convert_encrypted_rel(f"plymotiondata#{i}", data[offset:offset + size])
            out += bytes(-len(out) % 0x20)
            struct.pack_into(">II", out, directory + 8 * i, len(out), len(body))
            out += body
    except (ValueError, struct.error) as e:
        return Pending(f"RLC chunk {i}: {e}")
    out += bytes(-len(out) % 0x20)
    return Converted(bytes(out))
