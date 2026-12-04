"""Ninja chunk files (.nj models, .njm motions, texture lists) in the byte
order the game reads natively on the PSP.

A chunk file is a sequence of chunks: a tag, a little-endian size, the body,
and after each data chunk a POF0 chunk listing the body's pointer words (the
game adds the body's address to them when it loads it: load_nj_chunk_model_resource,
read_ninja_chunk). Tags, sizes and POF0 need nothing; the bodies were
big-endian and become little-endian, walked from their root structure so each
field is swapped at its own width:

  NJCM  NJS_OBJECT tree (13 words each) -> NJS_CNK_MODEL (6 words) ->
        vertex list: 32-bit words, except the last word of each vertex in the
          NF/S5/S4/IN types (0x25-0x28, 0x2C-0x2F), which holds two 16-bit
          values (a weighted vertex's weight and index);
        polygon list: a stream of 16-bit values up to its end chunk
  NJTL  NJS_TEXLIST -> NJS_TEXNAME array (pointer, attr, texaddr); names are bytes
  NMDM  NJS_MOTION (mdata, frames, 16-bit type and inp_fn) -> rows of key
        pointers and counts -> keys by channel: float keys, angle keys (32-bit,
        or 16-bit NJS_MKEY_SA where the array only has room for those; the
        game picks the sampler at run time), quaternion keys, shape keys;
        linear angle, position and scale keys that interpolation reproduces
        within a small tolerance are dropped and the chunk compacted

        Trees with weighted vertices: skin.py (hardware skinning)
  GJCM  Ginja models: ginja.py (GX display lists become GE display lists)

Every word POF0 lists is a pointer and is swapped as one, reached or not.
"""

from __future__ import annotations

import bisect
import math
import struct

NJ_TAGS_TEXLIST = (b"NJTL", b"GJTL")
NJ_TAGS_MOTION = (b"NMDM", b"GMDM", b"NSSM", b"GSSM")  # NSSM: shape motions (.njs), the same NJS_MOTION
NJ_TAGS_MODEL = (b"NJCM",)
CHUNK_TAGS = (b"NJCM", b"GJCM", b"NJTL", b"GJTL", b"NMDM", b"GMDM", b"NJIN", b"NJBM", b"GJBM", b"NJLI",
              b"NJCA", b"GLIM", b"GCAM", b"NSSM", b"GSSM", b"POF0")

# Vertex chunk types whose last word per vertex is two 16-bit values.
VERTEX_HALF_WORD_TYPES = set(range(0x25, 0x29)) | set(range(0x2C, 0x30))


def pof0_offsets(pof: bytes) -> list[int]:
    """The pointer word offsets a POF0 body lists (byte-coded deltas in words)."""
    out, pos, i = [], 0, 0
    while i < len(pof):
        b0 = pof[i]
        i += 1
        kind = b0 & 0xC0
        if kind == 0x40:
            v = b0 & 0x3F
        elif kind == 0x80 and i < len(pof):
            v = ((b0 & 0x3F) << 8) | pof[i]
            i += 1
        elif kind == 0xC0 and i + 2 < len(pof):
            v = ((b0 & 0x3F) << 24) | (pof[i] << 16) | (pof[i + 1] << 8) | pof[i + 2]
            i += 3
        else:
            continue
        pos += v * 4
        out.append(pos)
    return out


class Body:
    """One chunk body: reads come from the big-endian original, writes go to
    the little-endian copy, and no field is swapped twice."""

    def __init__(self, data: bytes, pointers: list[int]):
        self.orig = data
        self.out = bytearray(data)
        self.done = bytearray(len(data))
        self.pointers = set(p for p in pointers if p + 4 <= len(data))
        self.targets = sorted({self.u32(p) for p in self.pointers if 0 < self.u32(p) < len(data)})

    def ptr(self, off: int) -> int | None:
        """The target of the pointer word at off, or None if it holds none.
        With a pointer list, a listed word is a pointer whatever it holds (0
        is the start of the data); without one, 0 is NULL."""
        if not self.valid(off):
            return None
        if self.pointers:
            return self.u32(off) if off in self.pointers else None
        return self.u32(off) or None

    def u32(self, off: int) -> int:
        return struct.unpack_from(">I", self.orig, off)[0]

    def u16(self, off: int) -> int:
        return struct.unpack_from(">H", self.orig, off)[0]

    def valid(self, off: int, size: int = 4) -> bool:
        return 0 <= off and off + size <= len(self.orig)

    def swap32(self, off: int, count: int = 1) -> None:
        for o in range(off, off + 4 * count, 4):
            if self.valid(o) and not self.done[o]:
                self.out[o:o + 4] = self.orig[o:o + 4][::-1]
                self.done[o:o + 4] = b"\1\1\1\1"

    def swap16(self, off: int, count: int = 1) -> None:
        for o in range(off, off + 2 * count, 2):
            if self.valid(o, 2) and not self.done[o]:
                self.out[o:o + 2] = self.orig[o:o + 2][::-1]
                self.done[o:o + 2] = b"\1\1"

    def keep(self, off: int, size: int) -> None:
        """Marks bytes that need no swapping (bytes, strings) as handled."""
        for o in range(max(0, off), min(off + size, len(self.orig))):
            self.done[o] = 1

    def keep_all_but_pointers(self) -> None:
        """Marks every byte outside the pointer words as needing no swap."""
        inside = bytearray(len(self.orig))
        for p in self.pointers:
            inside[p:p + 4] = b"\1\1\1\1"
        for o in range(len(self.orig)):
            if not inside[o]:
                self.done[o] = 1

    def keep_rest(self) -> int:
        """Marks every byte not yet handled as needing no swap (data the game
        never reads); returns how many of them are nonzero."""
        n = 0
        inside = bytearray(len(self.orig))
        for p in self.pointers:  # finish() swaps them
            inside[p:p + 4] = b"\1\1\1\1"
        for o in range(len(self.orig)):
            if not self.done[o] and not inside[o]:
                n += self.orig[o] != 0
                self.done[o] = 1
        return n

    def uncovered(self) -> list[tuple[int, int]]:
        """The runs of nonzero bytes no walker claimed: (offset, length)."""
        runs, start = [], None
        covered = bytearray(self.done)
        for p in self.pointers:  # finish() swaps them
            covered[p:p + 4] = b"\1\1\1\1"
        for o in range(len(self.orig) + 1):
            open_ = o < len(self.orig) and not covered[o] and self.orig[o] != 0
            if open_ and start is None:
                start = o
            elif not open_ and start is not None:
                runs.append((start, o - start))
                start = None
        return runs

    def region_end(self, off: int) -> int:
        """Where the block at off ends: the next pointer target, or the body's end."""
        for t in self.targets:
            if t > off:
                return t
        return len(self.orig)

    def finish(self) -> bytes:
        for p in self.pointers:
            self.swap32(p)
        return bytes(self.out)


# ---------------------------------------------------------------------------
# Models
# ---------------------------------------------------------------------------

def convert_vertex_list(b: Body, off: int) -> None:
    while b.valid(off, 4):
        head = b.u32(off)
        b.swap32(off)
        kind = head & 0xFF
        if kind == 0xFF:
            return
        length = head >> 16
        if length == 0 or not b.valid(off, 4 * (length + 1)):
            return
        info = b.u32(off + 4)
        b.swap32(off + 4)
        count = info >> 16
        data = off + 8
        words = length - 1
        per_vertex = words // count if count else 0
        if count and per_vertex and kind in VERTEX_HALF_WORD_TYPES:
            for v in range(count):
                vo = data + v * per_vertex * 4
                b.swap32(vo, per_vertex - 1)
                b.swap16(vo + (per_vertex - 1) * 4, 2)
            b.swap32(data + count * per_vertex * 4, words - count * per_vertex)
        else:
            b.swap32(data, words)
        off = data + words * 4


def convert_polygon_list(b: Body, off: int) -> None:
    while b.valid(off, 2):
        head = b.u16(off)
        b.swap16(off)
        kind = head & 0xFF
        if kind == 0xFF:
            return
        if kind == 0 or kind < 8:
            off += 2  # null and bits chunks: the header alone
        elif kind < 16:
            b.swap16(off + 2)  # tiny (texture) chunks: one more value
            off += 4
        elif kind < 0xFF:
            if not b.valid(off + 2, 2):
                return
            size = b.u16(off + 2)
            b.swap16(off + 2, 1 + size)
            off += 4 + size * 2


def convert_chunk_model(b: Body, off: int) -> None:
    if not b.valid(off, 24) or b.done[off]:
        return
    vlist, plist = b.ptr(off), b.ptr(off + 4)
    b.swap32(off, 6)
    if vlist is not None and b.valid(vlist):
        convert_vertex_list(b, vlist)
    if plist is not None and b.valid(plist, 2):
        convert_polygon_list(b, plist)


def convert_object_tree(b: Body, root: int = 0) -> int:
    stack, seen = [root], set()
    while stack:
        off = stack.pop()
        if off in seen or not b.valid(off, 52):
            continue
        seen.add(off)
        model, child, sibling = b.ptr(off + 4), b.ptr(off + 44), b.ptr(off + 48)
        b.swap32(off, 13)
        if model is not None:
            convert_chunk_model(b, model)
        if sibling is not None:
            stack.append(sibling)
        if child is not None:
            stack.append(child)
    return len(seen)


# ---------------------------------------------------------------------------
# Texture lists
# ---------------------------------------------------------------------------

def convert_texlist(b: Body, off: int = 0) -> None:
    if not b.valid(off, 8):
        return
    names, count = b.ptr(off), b.u32(off + 4)
    b.swap32(off, 2)
    if names is not None and count < 4096:
        for i in range(count):
            t = names + 12 * i
            name = b.ptr(t)
            b.swap32(t, 3)
            if name is not None:  # the file name: bytes, NUL-terminated
                end = b.orig.find(b"\0", name)
                b.keep(name, (end if end >= 0 else len(b.orig)) - name + 1)


# ---------------------------------------------------------------------------
# Motions
# ---------------------------------------------------------------------------

# Channels in row order, by NJS_MOTION type bit: (bit, key kind).
MOTION_CHANNELS = [(0x1, "f"), (0x2, "a"), (0x2000, "q"), (0x4, "f"), (0x8, "f"), (0x40, "f"),
                   (0x10, "p"), (0x20, "p"), (0x80, "a1"), (0x100, "a1")]


def _angle_keys_are_short(b: Body, keys: int, count: int, frames: int) -> bool:
    room = b.region_end(keys) - keys
    if room < count * 16:
        return True
    if room >= count * 16 and count > 1:
        # Both fit: the 32-bit frames of real 32-bit keys rise and stay small.
        prev = -1
        for i in range(count):
            f = b.u32(keys + i * 16)
            if f <= prev or f > max(frames, 0xFFFF):
                return True
            prev = f
    return False


def convert_motion(b: Body, off: int = 0) -> None:
    if not b.valid(off, 12):
        return
    mdata, frames = b.ptr(off), b.u32(off + 4)
    mtype, inp_fn = b.u16(off + 8), b.u16(off + 10)
    b.swap32(off, 2)
    b.swap16(off + 8, 2)
    channels = inp_fn & ~0xC0 & 0xFF
    kinds = [kind for bit, kind in MOTION_CHANNELS if mtype & bit][:channels]
    if mdata is None or not channels or not b.valid(mdata, channels * 8):
        return
    row_bytes = channels * 8
    rows = (b.region_end(mdata) - mdata) // row_bytes
    for r in range(rows):
        row = mdata + r * row_bytes
        b.swap32(row, 2 * channels)
        for c, kind in enumerate(kinds):
            keys, count = b.ptr(row + 4 * c), b.u32(row + 4 * (channels + c))
            if keys is None or not count or count > 0x10000 or not b.valid(keys):
                continue
            if kind == "f":
                b.swap32(keys, 4 * count)
            elif kind == "q":
                b.swap32(keys, 5 * count)
            elif kind == "a1":
                b.swap32(keys, 2 * count)
            elif kind == "a":
                if _angle_keys_are_short(b, keys, count, frames):
                    # through the array's end (a few hold more keys than their
                    # count), never into a pointer word
                    end = b.region_end(keys)
                    stop = next((q for q in range(keys + 8 * count, end, 4) if q in b.pointers), end)
                    b.swap16(keys, max(4 * count, (stop - keys) // 2))
                else:
                    b.swap32(keys, 4 * count)
            elif kind == "p":
                for k in range(count):
                    b.swap32(keys + 8 * k, 2)
                    arr = b.ptr(keys + 8 * k + 4)
                    if arr is not None and b.valid(arr):
                        b.swap32(arr, (b.region_end(arr) - arr) // 4)


# Keyframe reduction. The game finds a motion's keys by searching their frames
# and blends linearly between two neighbours (angles the short way round), so
# a key that the line through the keys around it passes within a tolerance of
# can go. The kept keys move to the front of their array; reduce_motion_keys
# returns the freed tails for compact_body to cut out of the chunk.
KEY_TOLERANCE_ANGLE = 16      # 16-bit angle units: 0.09 degrees
KEY_TOLERANCE_POSITION = 0.01
KEY_TOLERANCE_SCALE = 0.001


def _reducible_keys(frames: list[int], values: list[list[float]], tol: float, angle: bool) -> list[int]:
    """The indices of the keys to keep: the first, the last, and each key the
    line from the last kept key cannot reach within tol."""
    n = len(frames)
    if n <= 2:
        return list(range(n))
    kept, i = [0], 0
    while i < n - 1:
        j = i + 1
        while j + 1 < n:
            k = j + 1
            f0, f1 = frames[i], frames[k]
            if f1 <= f0:
                break
            a, c = values[i], values[k]
            if angle and any(abs(c[x] - a[x]) >= 32768 for x in range(len(a))):
                break  # the game would take the other way round
            if any(abs(a[x] + (frames[m] - f0) / (f1 - f0) * (c[x] - a[x]) - values[m][x]) > tol
                   for m in range(i + 1, k) for x in range(len(a))):
                break
            j = k
        kept.append(j)
        i = j
    return kept


def _unwrapped(raw: list[tuple]) -> list[list[int]]:
    out = [list(raw[0])]
    for k in range(1, len(raw)):
        out.append([out[-1][x] + ((raw[k][x] - raw[k - 1][x] + 32768) % 65536 - 32768)
                    for x in range(len(raw[k]))])
    return out


def reduce_motion_keys(b: Body, off: int = 0) -> list[tuple[int, int]]:
    """Drops the keys interpolation reproduces from a converted NJS_MOTION in
    b.out; returns the freed byte ranges. Run after convert_motion."""
    if not b.valid(off, 12):
        return []
    mdata, frames = b.ptr(off), b.u32(off + 4)
    mtype, inp_fn = b.u16(off + 8), b.u16(off + 10)
    channels = inp_fn & ~0xC0 & 0xFF
    spline = (inp_fn & 0xC0) >> 6 == 1
    picked = [(bit, kind) for bit, kind in MOTION_CHANNELS if mtype & bit][:channels]
    if mdata is None or not channels or not b.valid(mdata, channels * 8):
        return []
    rows = (b.region_end(mdata) - mdata) // (channels * 8)
    refs: dict[int, list[tuple[int, int, int, str]]] = {}
    for r in range(rows):
        row = mdata + r * channels * 8
        for c, (bit, kind) in enumerate(picked):
            keys, count = b.ptr(row + 4 * c), b.u32(row + 4 * (channels + c))
            if keys is not None and 2 < count <= 0x10000 and b.valid(keys):
                refs.setdefault(keys, []).append((r, row + 4 * (channels + c), count, kind, bit))
    cuts = []
    for keys, users in refs.items():
        if len(users) != 1:
            continue  # shared by rows: leave it whole
        r, count_at, count, kind, bit = users[0]
        if kind == "f":
            if spline or (r == 0 and bit == 0x1):
                continue  # the root's position keys are patched and walked by index
            size = 16
            if not b.valid(keys, count * size):
                continue
            fr = [b.u32(keys + 16 * k) for k in range(count)]
            values = [list(struct.unpack_from(">3f", b.orig, keys + 16 * k + 4)) for k in range(count)]
            if not all(math.isfinite(v) for key in values for v in key):
                continue
            tol, angle = KEY_TOLERANCE_SCALE if bit == 0x4 else KEY_TOLERANCE_POSITION, False
        elif kind == "a":
            short = _angle_keys_are_short(b, keys, count, frames)
            size = 8 if short else 16
            if not b.valid(keys, count * size):
                continue
            if short:
                fr = [b.u16(keys + 8 * k) for k in range(count)]
                raw = [struct.unpack_from(">3h", b.orig, keys + 8 * k + 2) for k in range(count)]
            else:
                fr = [b.u32(keys + 16 * k) for k in range(count)]
                raw = [struct.unpack_from(">3i", b.orig, keys + 16 * k + 4) for k in range(count)]
            values, tol, angle = _unwrapped(raw), KEY_TOLERANCE_ANGLE, True
        elif kind == "a1":
            size = 8
            if not b.valid(keys, count * size):
                continue
            fr = [b.u32(keys + 8 * k) for k in range(count)]
            raw = [struct.unpack_from(">i", b.orig, keys + 8 * k + 4) for k in range(count)]
            values, tol, angle = _unwrapped(raw), KEY_TOLERANCE_ANGLE, True
        else:
            continue
        kept = _reducible_keys(fr, values, tol, angle)
        if len(kept) == count:
            continue
        packed = b"".join(bytes(b.out[keys + size * k:keys + size * (k + 1)]) for k in kept)
        b.out[keys:keys + len(packed)] = packed
        b.out[count_at:count_at + 4] = struct.pack("<I", len(kept))
        cuts.append((keys + len(packed), keys + count * size))
    return cuts


def compact_body(body: bytes, pointers: list[int], cuts: list[tuple[int, int]]) -> tuple[bytes, list[int]]:
    """body (little-endian) without the cut ranges, its pointers moved to
    match. A cut that a pointer word sits in or points into stays."""
    targets = {struct.unpack_from("<I", body, p)[0] for p in pointers}
    safe = sorted((s, e) for s, e in cuts
                  if not any(s < t < e for t in targets) and not any(s - 4 < p < e for p in pointers))
    if not safe:
        return body, pointers
    ends = [e for _, e in safe]
    removed = [0]
    for s, e in safe:
        removed.append(removed[-1] + e - s)

    def moved(x: int) -> int:  # less every cut that ends at or before x
        return x - removed[bisect.bisect_right(ends, x)]

    out, pos = bytearray(), 0
    for s, e in safe:
        out += body[pos:s]
        pos = e
    out += body[pos:]
    new_pointers = []
    for p in pointers:
        q = moved(p)
        struct.pack_into("<I", out, q, moved(struct.unpack_from("<I", body, p)[0]))
        new_pointers.append(q)
    return bytes(out), new_pointers


# ---------------------------------------------------------------------------
# Chunk files
# ---------------------------------------------------------------------------

def is_chunk_file(data: bytes) -> bool:
    return len(data) >= 8 and data[:4] in CHUNK_TAGS and struct.unpack_from("<I", data, 4)[0] <= len(data) - 8


def convert_chunk_file(data: bytes, stats: dict | None = None) -> tuple[bytes, list[str]]:
    """The file with every body it knows converted, and the tags it left alone."""
    chunks = []
    pos = 0
    while pos + 8 <= len(data):
        tag = data[pos:pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        if not tag.isalnum() or pos + 8 + size > len(data):
            break
        chunks.append([tag, data[pos + 8:pos + 8 + size]])
        pos += 8 + size
    tail = data[pos:]
    skipped = []
    for i, (tag, body) in enumerate(chunks):
        if tag == b"POF0":
            continue
        pof = chunks[i + 1][1] if i + 1 < len(chunks) and chunks[i + 1][0] == b"POF0" else b""
        if tag == b"GJCM":
            from .ginja import convert_ginja
            chunks[i][1], new_pointers = convert_ginja(body, pof0_offsets(pof), stats)
            if pof:
                from .ginja import encode_pof0
                chunks[i + 1][1] = encode_pof0(new_pointers)
            continue
        b = Body(body, pof0_offsets(pof))
        if tag in NJ_TAGS_MODEL:
            convert_object_tree(b)
            from .skin import convert_skinned
            skinned = convert_skinned(body, pof0_offsets(pof), b.finish(), stats)
            if skinned is not None:
                from .ginja import encode_pof0
                chunks[i][1] = skinned[0]
                if pof:
                    chunks[i + 1][1] = encode_pof0(skinned[1])
                continue
        elif tag in NJ_TAGS_TEXLIST:
            convert_texlist(b)
        elif tag in NJ_TAGS_MOTION:
            convert_motion(b)
            cuts = reduce_motion_keys(b)
            if cuts and pof:
                from .ginja import encode_pof0
                chunks[i][1], new_pointers = compact_body(b.finish(), sorted(b.pointers), cuts)
                chunks[i + 1][1] = encode_pof0(new_pointers)
                continue
        else:
            skipped.append(tag.decode("latin-1"))
            continue
        chunks[i][1] = b.finish()
    out = b"".join(tag + struct.pack("<I", len(body)) + body for tag, body in chunks) + tail
    return out, skipped
