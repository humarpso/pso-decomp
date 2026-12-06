"""Ginja models (GJCM chunks) for the PSP: every draw record's GX display
list becomes a GE display list the game draws with one sceGuCallList.

A GJCM body is an NJS_OBJECT tree whose models are GinjaModel structures:

  GinjaModel (0x24)       vertex arrays, reserved word, primary and secondary
                          draw records, 16-bit counts, bounding sphere (4 f32)
  GinjaVertexArray (16)   attribute, stride, 16-bit count, a word, data, size
  GinjaDrawRecord (16)    parameters, count, display list, its size
  GinjaParameter (8)      kind byte, 3 bytes, value word

All of it becomes little-endian. The material parameters stay: the game
applies them (apply_ginja_material_params), and the GX state they set
carries from one record to the next, so the records are decoded in the order
the game draws them, primary then secondary, keeping the vertex format (kind
0) and descriptor (kind 1) as it goes.

A converted record's display list points at a block appended to the body:

  PspGeList header (32)   magic "PGEL", list offset, block size, flags,
                          texture coordinate fraction bits, a flag the
                          runtime sets once it has flushed the block, the
                          offset (from the block) of the model's texture
                          scroll pair (0: none), a word, and the s16 pair
                          the u16 texture coordinates are above
                          (FLAG_UV_BASE)
  16-bit positions (16)   FLAG_POS16 or FLAG_CUTTABLE: offset (f32 x3) and
                          grid step (f32); a position is offset + value * step
  bounding sphere (16)    FLAG_CUTTABLE only (an area scene block with edges
                          the runtime cuts near the camera): centre (f32
                          x3), radius (f32), in the model's coordinates
  GE commands             ORIGIN, BASE 0, VTYPE, VADDR, IADDR, PRIMs,
                          OFFSET 0, RET: addresses are relative to the ORIGIN
                          command, so the block needs no relocation
  vertices                each distinct vertex once, GE order (texture
                          coordinates u16 or f32, colour 8888 or 565 (all
                          opaque), normal s8,
                          position s16 or f32)
  indices                 u8 or u16

When every record of the body converts, the GX display lists and vertex
arrays are dropped and the body is laid out again without them (pointers and
POF0 rebuilt). The game still scrolls textures by adding to a model's
texture coordinate array (scroll_ginja_mesh_uvs, UvScrollBuffer): the model
keeps one texture coordinate array entry of one element, whose data is the
entry's own spare word, and that s16 pair is the scroll offset the GE list's
draw applies.

Otherwise (a command or attribute this does not handle) the body keeps its
arrays, big-endian, and the records that did not convert their GX display
lists, for the runtime's GX path.
"""

from __future__ import annotations

import bisect
import contextlib
import math
import struct

from .ninja import Body, pof0_offsets

MAGIC = b"PGEL"
HEADER_SIZE = 32
FLAG_NORMAL, FLAG_COLOR, FLAG_TEXTURE, FLAG_TEXTURE_FLOAT = 1, 2, 4, 8
# (16 is the skinned blocks' flag, formats/skin.py)
FLAG_POS16 = 32    # positions s16: offset (f32 x3) + value * step (f32), at 32
FLAG_UV_BASE = 64  # texture coordinates u16 above a base: the s16 pair at 24
POS16_HEADER_SIZE = 48
FLAG_CUTTABLE = 128  # an area scene block with edges over MAX_EDGE: bounding sphere at 48
CUTTABLE_HEADER_SIZE = 64
# The 16-bit positions' grid: a step the same in every block (a vertex two
# blocks share lands on the same point in both, so no seams open between
# them), the smallest that spans the block, from 1/32 of a unit (65536
# steps: 2048 units) up.
POS16_STEPS = [1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4]

# ginja_vertex_attributes, ginja_vertex_component_counts, ginja_vertex_component_types
GX_VA = [9, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 0xFF]  # PNMTXIDX..TEX7 as GXAttr
ATTR_PNMTX, ATTR_POS, ATTR_NRM, ATTR_CLR0, ATTR_CLR1, ATTR_TEX0 = 0, 1, 2, 3, 4, 5
COUNT_TABLE = ["xy", "xyz", "nrm", "nbt", "nbt3", "rgb", "rgba", "s", "st"]
TYPE_TABLE = ["u8", "s8", "u16", "s16", "f32", "rgb565", "rgb8", "rgbx8", "rgba4", "rgba6", "rgba8"]
COMP = {"u8": ("B", 1), "s8": ("b", 1), "u16": ("H", 2), "s16": ("h", 2), "f32": ("f", 4)}
COLOR_SIZE = {"rgb565": 2, "rgb8": 3, "rgbx8": 4, "rgba4": 2, "rgba6": 3, "rgba8": 4}

# The vertex format the game's models use, for a model that inherits it.
DEFAULT_FORMATS = {ATTR_POS: ("xyz", "f32", 0), ATTR_NRM: ("nrm", "f32", 0),
                   ATTR_CLR0: ("rgba", "rgba8", 0), ATTR_TEX0: ("st", "s16", 8)}

# GE commands and vertex type bits (pspgu.h)
GE_ORIGIN, GE_BASE, GE_VTYPE, GE_VADDR, GE_IADDR, GE_PRIM, GE_OFFSET, GE_RET = 0x14, 0x10, 0x12, 0x01, 0x02, 0x04, 0x13, 0x0B
GU_TEXTURE_16BIT, GU_TEXTURE_32BITF = 2 << 0, 3 << 0
GU_COLOR_5650, GU_COLOR_8888 = 4 << 2, 7 << 2
GU_NORMAL_8BIT = 1 << 5
GU_VERTEX_16BIT, GU_VERTEX_32BITF = 2 << 7, 3 << 7
GU_INDEX_8BIT, GU_INDEX_16BIT = 1 << 11, 2 << 11
GU_POINTS, GU_LINES, GU_LINE_STRIP, GU_TRIANGLES, GU_TRIANGLE_STRIP, GU_TRIANGLE_FAN = range(6)
GX_PRIMS = {0x80: "quads", 0x88: "quads", 0x90: GU_TRIANGLES, 0x98: GU_TRIANGLE_STRIP, 0xA0: GU_TRIANGLE_FAN,
            0xA8: GU_LINES, 0xB0: GU_LINE_STRIP, 0xB8: GU_POINTS}


class Unsupported(Exception):
    pass


def _align(buf: bytearray, n: int) -> None:
    buf += bytes(-len(buf) % n)


class Decoder:
    """Reads one record's GX display list into primitives of vertex tuples."""

    def __init__(self, body: bytes, arrays: dict[int, tuple[int, int]], vcd: int, formats: dict):
        self.body = body
        self.arrays = arrays
        self.vcd = vcd
        self.formats = formats
        self.attrs = []
        for a in range(14):
            kind = (vcd >> (a * 2)) & 3
            if kind:
                if a not in (ATTR_POS, ATTR_NRM, ATTR_CLR0, ATTR_TEX0):
                    raise Unsupported(f"attribute {a}")
                if a not in formats:
                    raise Unsupported(f"no format for attribute {a}")
                if kind != 1 and a not in arrays:
                    raise Unsupported(f"no array for attribute {a}")
                self.attrs.append((a, kind))
        if not any(a == ATTR_POS for a, _ in self.attrs):
            raise Unsupported("no positions")

    def element_size(self, a: int) -> int:
        cnt, typ, _ = self.formats[a]
        if a == ATTR_CLR0:
            return COLOR_SIZE[typ]
        n = {"xy": 2, "xyz": 3, "nrm": 3, "s": 1, "st": 2}.get(cnt)
        if n is None or typ not in COMP:
            raise Unsupported(f"format {cnt}/{typ}")
        return n * COMP[typ][1]

    def element(self, a: int, data: bytes, off: int):
        cnt, typ, frac = self.formats[a]
        if a == ATTR_CLR0:
            return _color(data, off, typ)
        code, size = COMP[typ]
        n = {"xy": 2, "xyz": 3, "nrm": 3, "s": 1, "st": 2}[cnt]
        raw = struct.unpack_from(">" + code * n, data, off)
        if a == ATTR_TEX0:
            if typ == "s16" and n == 2:
                return ("raw", raw[0], raw[1])
            scale = 1.0 if typ == "f32" else 1.0 / (1 << frac)
            return ("f", raw[0] * scale, (raw[1] if n == 2 else 0) * scale)
        if a == ATTR_NRM:
            scale = {"s8": 1 / 64, "s16": 1 / 16384}.get(typ, 1.0)
            return tuple(v * scale for v in raw)
        scale = 1.0 if typ == "f32" else 1.0 / (1 << frac)
        v = [x * scale for x in raw]
        return tuple(v + [0.0] * (3 - len(v)))

    def vertex(self, dl: bytes, p: int):
        out = {}
        for a, kind in self.attrs:
            if kind == 1:
                out[a] = self.element(a, dl, p)
                p += self.element_size(a)
            else:
                index = dl[p] if kind == 2 else struct.unpack_from(">H", dl, p)[0]
                p += 1 if kind == 2 else 2
                base, stride = self.arrays[a]
                off = base + index * stride
                if off + self.element_size(a) > len(self.body):
                    raise Unsupported("index past its array")
                out[a] = self.element(a, self.body, off)
        return out, p

    def primitives(self, dl: bytes):
        prims, p = [], 0
        while p < len(dl):
            op = dl[p]
            if op == 0:
                p += 1
                continue
            if op < 0x80 or op >= 0xC0:
                raise Unsupported(f"display list command 0x{op:02x}")
            if op & 7:
                raise Unsupported("vertex format other than 0")
            if p + 3 > len(dl):
                break
            count = struct.unpack_from(">H", dl, p + 1)[0]
            p += 3
            verts = []
            for _ in range(count):
                v, p = self.vertex(dl, p)
                verts.append(v)
            prims.append((GX_PRIMS[op & 0xF8], verts))
        return prims


def _color(data: bytes, off: int, typ: str) -> int:
    """A GX colour as the GE's 0xAABBGGRR."""
    if typ in ("rgba8", "rgbx8"):
        r, g, b, a = data[off:off + 4]
        if typ == "rgbx8":
            a = 255
    elif typ == "rgb8":
        r, g, b = data[off:off + 3]
        a = 255
    elif typ == "rgb565":
        v = struct.unpack_from(">H", data, off)[0]
        r, g, b, a = (v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31, 255
    elif typ == "rgba4":
        v = struct.unpack_from(">H", data, off)[0]
        r, g, b, a = ((v >> 12) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17
    else:  # rgba6
        v = data[off] << 16 | data[off + 1] << 8 | data[off + 2]
        r, g, b, a = (((v >> s) & 63) * 255 // 63 for s in (18, 12, 6, 0))
    return r | g << 8 | b << 16 | a << 24


# The GE culls a whole triangle when one of its corners lands far outside the
# screen (more than 2048 pixels from the centre, after near clipping): a big
# triangle near the camera (a stretch of ground under it, a long wall beside
# it) drops out and leaves a hole as the camera moves. Cutting every big
# triangle here took too much memory (the Lab ran out), so the runtime cuts
# the blocks near the camera into a small cache (psp/src/dolphin/gx_cut.c),
# to edges of at most this many units (the player is about 18 tall: 56,
# after 80 left holes). An area scene's blocks (map_*n.rel) with a longer
# edge are marked FLAG_CUTTABLE and carry their bounding sphere.
MAX_EDGE = 56.0
_scene = False


@contextlib.contextmanager
def scene_blocks(on: bool):
    """Marks the blocks built inside the block that the runtime may cut
    (the area scenes' models: map_*n.rel)."""
    global _scene
    previous = _scene
    _scene = on
    try:
        yield
    finally:
        _scene = previous


def _triangles(prim, verts):
    """A primitive's triangles, each in its drawing order (the GE culls by
    winding), or None for lines and points."""
    if prim == "quads":
        return [t for k in range(0, len(verts) - 3, 4)
                for t in ([verts[k], verts[k + 1], verts[k + 2]], [verts[k], verts[k + 2], verts[k + 3]])]
    if prim == GU_TRIANGLES:
        return [verts[k:k + 3] for k in range(0, len(verts) - 2, 3)]
    if prim == GU_TRIANGLE_STRIP:
        return [[verts[k], verts[k + 1], verts[k + 2]] if k % 2 == 0 else [verts[k + 1], verts[k], verts[k + 2]]
                for k in range(len(verts) - 2)]
    if prim == GU_TRIANGLE_FAN:
        return [[verts[0], verts[k], verts[k + 1]] for k in range(1, len(verts) - 1)]
    return None


def _edge(a, b) -> float:
    pa, pb = a[ATTR_POS], b[ATTR_POS]
    return math.sqrt(sum((x - y) * (x - y) for x, y in zip(pa, pb)))


def _max_edge(prims) -> float:
    longest = 0.0
    for prim, verts in prims:
        for t in _triangles(prim, verts) or []:
            if len(t) == 3:
                longest = max(longest, _edge(t[0], t[1]), _edge(t[1], t[2]), _edge(t[2], t[0]))
    return longest


def _bounding_sphere(verts):
    """Centre (the box's) and radius of the vertices' positions."""
    lo = [min(v[ATTR_POS][i] for v in verts) for i in range(3)]
    hi = [max(v[ATTR_POS][i] for v in verts) for i in range(3)]
    centre = [(lo[i] + hi[i]) * 0.5 for i in range(3)]
    radius = max(math.sqrt(sum((v[ATTR_POS][i] - centre[i]) ** 2 for i in range(3))) for v in verts)
    return centre, radius


def build_block(prims, frac: int) -> bytes:
    """The PspGeList block for a record's primitives."""
    attrs = set()
    for _, verts in prims:
        for v in verts:
            attrs |= set(v)
    has_tex, has_clr, has_nrm = ATTR_TEX0 in attrs, ATTR_CLR0 in attrs, ATTR_NRM in attrs
    all_verts = [v for _, verts in prims for v in verts]
    # The GE reads 16-bit texture coordinates unsigned: a block with negative
    # GX coordinates stores them above its lowest (u16, any s16 range fits)
    # and the draw adds the base back in the texture offset. Coordinates
    # already fractional (a cut triangle's midpoints) stay floats.
    tex_float = has_tex and any(v[ATTR_TEX0][0] == "f" for v in all_verts if ATTR_TEX0 in v)
    uv_base = (0, 0)
    if has_tex and not tex_float:
        us = [v[ATTR_TEX0][1] for v in all_verts if ATTR_TEX0 in v]
        ts = [v[ATTR_TEX0][2] for v in all_verts if ATTR_TEX0 in v]
        if min(us) < 0 or min(ts) < 0:
            uv_base = (min(min(us), 0), min(min(ts), 0))
    # Positions as s16 on a grid, through a scaled model matrix (the draw
    # composes it). Only unlit blocks: the scale would reach the normals too,
    # and the GE's lighting may not normalise them again.
    pos16 = None
    if not has_nrm and all_verts:
        lo = [min(v[ATTR_POS][i] for v in all_verts) for i in range(3)]
        hi = [max(v[ATTR_POS][i] for v in all_verts) for i in range(3)]
        for step in POS16_STEPS:
            base = [math.floor(lo[i] / step) * step + 32768 * step for i in range(3)]
            if all(round((hi[i] - base[i]) / step) <= 32767 for i in range(3)):
                pos16 = (base, step)
                break

    # Opaque vertex colours as RGB565: with 16-bit coordinates and positions a
    # vertex is 12 bytes instead of 16 (the scenes are a fifth smaller). A
    # block with any translucent vertex keeps RGBA8888.
    clr16 = has_clr and all((v.get(ATTR_CLR0, 0xFFFFFFFF) >> 24) == 0xFF for v in all_verts)
    tex_size = 0 if not has_tex else (8 if tex_float else 4)
    layout = []  # (attribute, offset)
    offset = 0
    for attr, size, align in ((ATTR_TEX0, tex_size, 4 if tex_float else 2),
                              (ATTR_CLR0, (2 if clr16 else 4) if has_clr else 0, 2 if clr16 else 4),
                              (ATTR_NRM, 3 if has_nrm else 0, 1),
                              (ATTR_POS, 6 if pos16 else 12, 2 if pos16 else 4)):
        if size:
            offset += -offset % align
            layout.append((attr, offset))
            offset += size
    # A GE vertex is padded to its largest component.
    biggest = max(4 if (has_clr and not clr16) or tex_float or not pos16 else 2, 1)
    stride = offset + (-offset % biggest)

    def pack(v) -> bytes:
        out = bytearray(stride)
        for attr, at in layout:
            if attr == ATTR_TEX0:
                t = v.get(ATTR_TEX0, ("raw", 0, 0))
                if tex_float:
                    st = (t[1] / (1 << frac), t[2] / (1 << frac)) if t[0] == "raw" else (t[1], t[2])
                    struct.pack_into("<ff", out, at, *st)
                else:
                    struct.pack_into("<HH", out, at, t[1] - uv_base[0], t[2] - uv_base[1])
            elif attr == ATTR_CLR0:
                c = v.get(ATTR_CLR0, 0xFFFFFFFF)
                if clr16:
                    r, gr, b = c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF
                    struct.pack_into("<H", out, at, (r * 31 + 127) // 255 | ((gr * 63 + 127) // 255) << 5 |
                                     ((b * 31 + 127) // 255) << 11)
                else:
                    struct.pack_into("<I", out, at, c)
            elif attr == ATTR_NRM:
                n = v.get(ATTR_NRM, (0.0, 0.0, 1.0))
                struct.pack_into("<bbb", out, at, *(max(-127, min(127, round(c * 127))) for c in n))
            elif pos16:
                base, step = pos16
                struct.pack_into("<hhh", out, at, *(max(-32768, min(32767, round((v[ATTR_POS][i] - base[i]) / step)))
                                                 for i in range(3)))
            else:
                struct.pack_into("<fff", out, at, *v[ATTR_POS])
        return bytes(out)

    vertex_bytes, index_of, draws = [], {}, []
    for prim, verts in prims:
        packed = [pack(v) for v in verts]
        if prim == "quads":
            prim = GU_TRIANGLES
            packed = [q[i] for k in range(0, len(packed) - 3, 4) for q in [packed[k:k + 4]] for i in (0, 1, 2, 0, 2, 3)]
        idx = []
        for pv in packed:
            if pv not in index_of:
                index_of[pv] = len(vertex_bytes)
                vertex_bytes.append(pv)
            idx.append(index_of[pv])
        if idx:
            draws.append((prim, idx))
    if len(vertex_bytes) > 0xFFFF:
        raise Unsupported("more than 65535 vertices")
    small = len(vertex_bytes) <= 256

    vtype = (GU_VERTEX_16BIT if pos16 else GU_VERTEX_32BITF) | (GU_INDEX_8BIT if small else GU_INDEX_16BIT)
    if has_tex:
        vtype |= GU_TEXTURE_32BITF if tex_float else GU_TEXTURE_16BIT
    if has_clr:
        vtype |= GU_COLOR_5650 if clr16 else GU_COLOR_8888
    if has_nrm:
        vtype |= GU_NORMAL_8BIT
    commands = 8 + sum((len(i) + 0xFFFE) // 0xFFFF for _, i in draws)
    list_size = commands * 4
    cuttable = _scene and all_verts and _max_edge(prims) > MAX_EDGE
    header_size = CUTTABLE_HEADER_SIZE if cuttable else POS16_HEADER_SIZE if pos16 else HEADER_SIZE
    vert_off = header_size + list_size
    vert_off += -vert_off % 16
    vert_size = stride * len(vertex_bytes)
    index_off = vert_off + vert_size
    index_off += -index_off % 4

    origin = header_size  # the ORIGIN command's offset in the block
    cmd = lambda op, arg=0: struct.pack("<I", op << 24 | (arg & 0xFFFFFF))
    lst = bytearray()
    lst += cmd(GE_ORIGIN) + cmd(GE_BASE, 0) + cmd(GE_VTYPE, vtype)
    lst += cmd(GE_VADDR, vert_off - origin) + cmd(GE_IADDR, index_off - origin)
    indices = bytearray()
    for prim, idx in draws:
        for k in range(0, len(idx), 0xFFFF):
            part = idx[k:k + 0xFFFF]
            lst += cmd(GE_PRIM, prim << 16 | len(part))
        indices += bytes(idx) if small else struct.pack(f"<{len(idx)}H", *idx)
    lst += cmd(GE_OFFSET, 0) + cmd(GE_RET)
    lst += bytes(list_size - len(lst))

    flags = (FLAG_NORMAL if has_nrm else 0) | (FLAG_COLOR if has_clr else 0) | \
            (FLAG_TEXTURE if has_tex else 0) | (FLAG_TEXTURE_FLOAT if tex_float else 0) | \
            (FLAG_POS16 if pos16 else 0) | (FLAG_UV_BASE if uv_base != (0, 0) else 0) | \
            (FLAG_CUTTABLE if cuttable else 0)
    block = bytearray(header_size)
    block += lst
    _align(block, 16)
    block += b"".join(vertex_bytes)
    _align(block, 4)
    block += indices
    _align(block, 16)
    struct.pack_into("<4sIIHBBi", block, 0, MAGIC, header_size, len(block), flags, frac, 0, 0)
    struct.pack_into("<hh", block, 24, *uv_base)
    if pos16:
        struct.pack_into("<ffff", block, 32, *pos16[0], pos16[1])
    if cuttable:
        centre, radius = _bounding_sphere(all_verts)
        struct.pack_into("<ffff", block, 48, *centre, radius)
    return bytes(block)


def encode_pof0(offsets: list[int]) -> bytes:
    out, pos = bytearray(), 0
    for off in sorted(set(offsets)):
        v = (off - pos) >> 2
        pos = off
        if v < 0x40:
            out.append(0x40 | v)
        elif v < 0x4000:
            out += bytes((0x80 | v >> 8, v & 0xFF))
        else:
            out += bytes((0xC0 | (v >> 24) & 0x3F, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF))
    _align(out, 4)
    return bytes(out)


def _objects(b: Body, root: int = 0):
    stack, seen = [root], []
    while stack:
        off = stack.pop()
        if off in seen or not b.valid(off, 52):
            continue
        seen.append(off)
        child, sibling = b.ptr(off + 44), b.ptr(off + 48)
        if sibling is not None:
            stack.append(sibling)
        if child is not None:
            stack.append(child)
    return seen


class GinjaConverter:
    """Converts Ginja object trees in a body (convert_tree, any number, at any
    offset), then lays the body out again (finish): the GX data the GE blocks
    replace is cut, the blocks appended. finish returns the new body, its
    pointer word offsets and moved(), mapping old offsets to new ones."""

    def __init__(self, b: Body, stats: dict | None = None):
        self.b = b
        self.stats = stats
        self.blocks: list[tuple[int, int, bytes]] = []  # (record, model's array list, block)
        self.dead: list[tuple[int, int]] = []           # GX data the blocks replace
        self.tex_entry: dict[int, int] = {}             # array list -> its texture coordinate entry
        self.all_converted = True
        self.vcd, self.formats = 0, dict(DEFAULT_FORMATS)
        self.done_models: set[int] = set()
        # Model -> the radius its bounding sphere (model + 0x14: centre, radius)
        # needs to hold every vertex its records draw, where the exported one
        # falls short (by up to a third, in De Rol Le's tunnel): the PSP culls
        # nodes by it (GinjaMaterial.cpp), so it must cover the model.
        self.radius_fix: dict[int, float] = {}

    def convert_tree(self, root: int) -> None:
        b = self.b
        for obj in _objects(b, root):
            model = b.ptr(obj + 4)
            b.swap32(obj, 13)
            if model is not None:
                self.convert_model(model)

    def convert_model(self, model: int) -> None:
        b, stats = self.b, self.stats
        if model in self.done_models or not b.valid(model, 0x24):
            return
        self.done_models.add(model)
        varrays, primary, secondary = b.ptr(model), b.ptr(model + 8), b.ptr(model + 12)
        counts = (b.u16(model + 16), b.u16(model + 18))
        b.swap32(model, 4)
        b.swap16(model + 16, 2)
        b.swap32(model + 20, 4)
        centre, radius = struct.unpack_from(">3f", b.orig, model + 20), struct.unpack_from(">f", b.orig, model + 32)[0]
        reach, whole = 0.0, True
        arrays = {}
        a = varrays
        while a is not None and b.valid(a, 16):
            attr = b.orig[a]
            b.keep(a, 2)  # attribute, stride
            b.swap16(a + 2)
            if attr == 0xFF:
                break
            b.swap32(a + 4, 3)
            arrays[attr] = (b.u32(a + 8), b.orig[a + 1])
            self.dead.append((b.u32(a + 8), b.u32(a + 8) + b.u32(a + 12)))
            b.keep(b.u32(a + 8), b.u32(a + 12))  # GX data: cut, or kept big-endian
            if attr in (ATTR_TEX0, ATTR_TEX0 + 1):
                self.tex_entry[varrays] = a
            a += 16
        for records, count in ((primary, counts[0]), (secondary, counts[1])):
            for r in range(count if records is not None else 0):
                rec = records + 16 * r
                if not b.valid(rec, 16):
                    break
                params, pcount, dl, dsize = (b.u32(rec + 4 * i) for i in range(4))
                b.swap32(rec, 4)
                for k in range(pcount if b.valid(params, 8 * pcount) else 0):
                    kind, value = b.orig[params + 8 * k], b.u32(params + 8 * k + 4)
                    b.keep(params + 8 * k, 4)  # kind, 3 bytes
                    b.swap32(params + 8 * k + 4)
                    if kind == 0:
                        attr = (value >> 16) & 0xFF
                        cnt, typ = (value >> 12) & 15, (value >> 8) & 15
                        if cnt < len(COUNT_TABLE) and typ < len(TYPE_TABLE):
                            self.formats[attr] = (COUNT_TABLE[cnt], TYPE_TABLE[typ], value & 0xFF)
                    elif kind == 1:
                        self.vcd = value
                try:
                    if not b.valid(dl, dsize):
                        raise Unsupported("display list out of the body")
                    dec = Decoder(b.orig, arrays, self.vcd, self.formats)
                    prims = dec.primitives(b.orig[dl:dl + dsize])
                    for _, verts in prims:
                        for v in verts:
                            p = v[ATTR_POS]
                            d = (p[0] - centre[0]) ** 2 + (p[1] - centre[1]) ** 2 + (p[2] - centre[2]) ** 2
                            if d > reach:
                                reach = d
                    frac = self.formats.get(ATTR_TEX0, ("st", "s16", 8))[2]
                    self.blocks.append((rec, varrays, build_block(prims, frac)))
                    self.dead.append((dl, dl + dsize))
                    b.keep(dl, dsize)
                    if stats is not None:
                        stats["converted"] = stats.get("converted", 0) + 1
                except (Unsupported, struct.error, KeyError, IndexError) as e:
                    self.all_converted = False
                    whole = False
                    if stats is not None:
                        stats.setdefault("kept", []).append(str(e))
        reach = math.sqrt(reach)
        if not whole:
            # Not every vertex was seen: a sphere no cull can fail (drawn always).
            self.radius_fix[model] = 1.0e6
        elif reach > radius:
            self.radius_fix[model] = reach * 1.001 + 0.01

    def finish(self):
        b, blocks, tex_entry, all_converted = self.b, self.blocks, self.tex_entry, self.all_converted
        out = bytearray(b.finish())
        ptrs = sorted(b.pointers)

        # The ranges to drop, trimmed to 16 bytes so everything after keeps its alignment.
        cuts = []
        if all_converted:
            for start, end in sorted(self.dead):
                start, end = start + (-start % 16), end - end % 16
                if end <= start:
                    continue
                if cuts and start <= cuts[-1][1]:
                    cuts[-1][1] = max(cuts[-1][1], end)
                else:
                    cuts.append([start, end])
        cut_starts = [c[0] for c in cuts]
        cut_before = [0]
        for start, end in cuts:
            cut_before.append(cut_before[-1] + end - start)

        def moved(off: int) -> int:
            """An offset once the cuts are made (inside a cut: where it was)."""
            i = bisect.bisect_right(cut_starts, off) - 1
            if i < 0:
                return off
            start, end = cuts[i]
            return start - cut_before[i] if off < end else off - cut_before[i + 1]

        if all_converted:
            # Each model's array list: its texture coordinate entry (if any) as the
            # scroll pair, then the end.
            for varrays in {v for _, v, _ in blocks if v is not None}:
                entry = tex_entry.get(varrays)
                if entry is None:
                    out[varrays] = 0xFF
                    continue
                # attribute, stride 4, one element, the pair (the spare word),
                # data -> the pair, 4 bytes; the next entry ends the list
                out[varrays:varrays + 16] = struct.pack("<BBHIII", ATTR_TEX0, 4, 1, 0, varrays + 4, 4)
                out[varrays + 16] = 0xFF
                if varrays + 8 not in b.pointers:
                    ptrs.append(varrays + 8)
                tex_entry[varrays] = varrays + 4
            new = bytearray()
            pos = 0
            for start, end in cuts:
                new += out[pos:start]
                pos = end
            new += out[pos:]
            inside = lambda p: any(s <= p < e for s, e in cuts)  # noqa: E731
            for p in ptrs:
                if inside(p):
                    continue
                v = struct.unpack_from("<I", out, p)[0]
                struct.pack_into("<I", new, moved(p), moved(v))
            ptrs = [moved(p) for p in ptrs if not inside(p)]
            out = new
        else:
            moved = lambda off: off  # noqa: E731

        for model, r in self.radius_fix.items():
            struct.pack_into("<f", out, moved(model) + 32, r)
        for rec, varrays, block in blocks:
            _align(out, 16)
            at = len(out)
            struct.pack_into("<II", out, moved(rec) + 8, at, len(block))
            block = bytearray(block)
            pair = tex_entry.get(varrays) if all_converted else None
            if pair is not None and pair == varrays + 4:
                struct.pack_into("<i", block, 16, moved(pair) - at)
            out += block
        return bytes(out), sorted(set(ptrs)), moved


def convert_ginja(body: bytes, pointers: list[int], stats: dict | None = None) -> tuple[bytes, list[int]]:
    """A GJCM body for the PSP and its pointer word offsets (for POF0)."""
    c = GinjaConverter(Body(body, pointers), stats)
    c.convert_tree(0)
    out, ptrs, _ = c.finish()
    return out, ptrs
