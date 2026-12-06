"""Weighted Ninja chunk models for the PSP's hardware skinning.

A chunk model draws in two steps per node (draw_chunk_vertices_cached): its
vertex list is transformed by the node's matrix into the vertex cache
(dispatch_chunk_vertex_list), weighted vertices (NJD_CV_NF, 0x2C) adding
their weight's share to entries other nodes write too, and its polygon list
draws strips of cache entries (dispatch_chunk_polygon_list). The GE can do
the weighting itself: each vertex once, in model space, with the weights of
up to eight bones, whose matrices it blends.

For a tree with weighted vertices, this:

- works out, by running the tree the way the game does, which nodes (bones)
  and local positions make up each cache entry a strip uses, and the rest
  pose of each node (the tree's own transforms);
- replaces each node's vertex list with a bone chunk (type 0xF0): its slot,
  and the inverse of its rest matrix. The game stores the node's matrix times
  that into the vertex cache, at entries 2 slot and 2 slot + 1, so the cache
  recording and replay the game does (chunk_vertex_cache_flags) carry bones
  as they carried vertices;
- keeps each polygon list byte for byte (the game edits them: texture
  scrolls, flags), copied to the end of the body with a skin map after its
  end chunk: for each strip chunk, the PspGeList blocks (see ginja.py) that
  draw it, each with up to eight bone slots. A vertex's position is its
  rest-pose position (the weighted sum of its bones' rest positions, which
  agree), so bone i's matrix is the node's current matrix times the inverse
  of its rest matrix.

Trees with other vertex types (colours) or a triangle needing more than
eight bones stay as they are, for the GX path.
"""

from __future__ import annotations

import bisect
import contextlib
import fnmatch
import math
import struct

from .ginja import _align  # noqa: F401
from .ninja import Body

BONE_CHUNK = 0xF0
MAP_MAGIC = b"PSKN"
BLOCK_MAGIC = b"PGEL"
HEADER_SIZE = 48
FLAG_NORMAL, FLAG_COLOR, FLAG_TEXTURE, FLAG_SKINNED = 1, 2, 4, 16
MAX_BONES = 8

GE_ORIGIN, GE_BASE, GE_VTYPE, GE_VADDR, GE_IADDR, GE_PRIM, GE_OFFSET, GE_RET = 0x14, 0x10, 0x12, 0x01, 0x02, 0x04, 0x13, 0x0B
GU_TEXTURE_16BIT = 2
GU_COLOR_8888 = 7 << 2
GU_NORMAL_8BIT = 1 << 5
GU_VERTEX_32BITF = 3 << 7
GU_WEIGHT_16BIT = 2 << 9
GU_INDEX_8BIT, GU_INDEX_16BIT = 1 << 11, 2 << 11
GU_TRIANGLE_STRIP = 4


class Unsupported(Exception):
    pass


# Archive entries ("file:entry", fnmatch on lower-case names) whose unweighted
# trees get GE blocks too: every vertex one bone, its node's, at weight 1, so
# the CPU no longer decodes their strips each frame. Only models no game code
# reads or edits the vertex lists of (a converted tree's vertex lists become
# bone chunks; its polygon lists stay, with their material and texture
# commands, so edits to those still show), and drawn often enough to pay for
# blocks a half bigger than the lists.
UNWEIGHTED_FILES = (
    # Checked: their code leaves the lists alone, or only edits material
    # colours (kept) or scrolls every UV of a strip alike (scroll_chunk_plist_
    # uvs: the blocks follow their first UV). Not here: Barba Ray (bm_boss7,
    # TBoss7DeRolLeC moves polygon lists between nodes) and the Fly
    # (bm_ene_bm3_fly, TObjEneBm3FlyNest rewrites its vertices).
    "darkfalz_dat.bml:*",          # Dark Falz: its minions, dozens a frame (TBoss4ZakoDraw)
    "boss06_plotfalz_dat.bml:*",   # Olga Flow's laser, mines and sword (TBoss6Type2 scrolls)
    "bm_boss2_de_rol_le*.bml:*",   # De Rol Le's fins, sting, helm and shell (material colours)
    "bm_boss3_volopt*.bml:*",      # Vol Opt (TBoss3VoloptP01/P02: material colours)
    "bm_ene_dubchik*.bml:*",       # Dubchik, the Mines' robots: ~20 ms for four
    "bm_ene_gyaranzo*.bml:*",
    "bm_ene_recobox*.bml:*",
    "bm_ene_me1_gee*.bml:*",       # Gee (material colour)
    "bm_ene_me1_mb*.bml:*",        # Canadine (material colours)
    "bm_ene_me3_*.bml:*",          # Shinowa, Sinow Zoa and Beril (material colours)
    "bm_ene_morfos*.bml:*",        # Morfos (scrolls)
    "bm_ene_epsilon.bml:*",        # Epsilon (material colours)
    "bm_ene_darkgunner.bml:*",     # Dark Gunner's effects (scrolls)
    "bm_ene_gi_gue*.bml:*",
    "bm_ene_del_depth*.bml:*",
    "bm_ene_re4_sorcerer*.bml:*",
    "bm_ene_cgrass*.bml:*",
    "bm_ene_common_all.bml:*",
    # the Dragon fight's flying rocks, dozens at once (TObjBoss1Rock; its
    # mounds' grid stays: TObjBoss1MokoHill rewrites its vertices)
    "bm_obj_boss1_common*.bml:dokutu_fe_obj001_draiwa*.nj",
    # Gol Dragon's pillars, 30+ at once (TObjBoss8Piller: motion only), and its
    # intro room (TObjBoss8DemoRoom: scroll_chunk_plist_uvs)
    "bm_obj_boss8_piller.bml:*",
    "bm_obj_boss8_demoroom.bml:*",
)
_unweighted_file = ""  # the archive being converted (unweighted_for)
_entry = ""            # the entry being converted (set_entry)


def set_entry(name: str) -> None:
    """The archive entry the next trees come from."""
    global _entry
    _entry = name.lower()


def _unweighted() -> bool:
    key = f"{_unweighted_file}:{_entry}"
    return any(fnmatch.fnmatch(key, p) for p in UNWEIGHTED_FILES)


@contextlib.contextmanager
def unweighted_for(rel: str):
    """Converts unweighted trees too inside the block if rel (a disc file)
    is one of UNWEIGHTED_FILES."""
    global _unweighted_file
    previous = _unweighted_file
    _unweighted_file = rel.replace("\\", "/").split("/")[-1].lower()
    try:
        yield
    finally:
        _unweighted_file = previous


def _f32(x: float) -> float:
    return struct.unpack("<f", struct.pack("<f", x))[0]


_PI = _f32(3.14159203)


def _sin_cos(index: int) -> tuple[float, float]:
    """sin_cos_table[index] (init_sin_cos_table)."""
    a = _f32(_f32(_PI * _f32(2 * index)) / 65536.0)
    return _f32(math.sin(a)), _f32(math.cos(a))


def _node_matrix(b: Body, o: int, parent: list[list[float]]) -> list[list[float]]:
    """transform_chunk_object_tree's matrix for node o under parent."""
    m = [row[:] for row in parent]
    flags = b.u32(o)
    if (flags & 7) == 7:
        return m
    f = lambda off: struct.unpack_from(">f", b.orig, off)[0]  # noqa: E731
    if not flags & 1:
        p = [f(o + 8 + 4 * k) for k in range(3)]
        for i in range(3):
            m[i][3] += m[i][0] * p[0] + m[i][1] * p[1] + m[i][2] * p[2]
    if not flags & 2:
        if flags & (0x1000 | 0x400):
            raise Unsupported("captured or quaternion rotation")
        ang = [struct.unpack_from(">i", b.orig, o + 20 + 4 * k)[0] for k in range(3)]
        for axis in ((1, 0, 2) if flags & 0x20 else (2, 1, 0)):
            index = ang[axis] & 0xFFFF
            if not index:
                continue
            s, c = _sin_cos(index)
            a, bb = (1, 2, 0)[axis], (2, 0, 1)[axis]
            for i in range(3):
                x, y = m[i][a], m[i][bb]
                m[i][a], m[i][bb] = c * x + s * y, c * y - s * x
    if not flags & 4:
        for j in range(3):
            s = f(o + 32 + 4 * j)
            for i in range(3):
                m[i][j] *= s
    return m


def _invert(m: list[list[float]]) -> list[list[float]]:
    a = [r[:3] for r in m]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
           + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    if abs(det) < 1e-12:
        raise Unsupported("singular rest matrix")
    inv = [[0.0] * 3 for _ in range(3)]
    for i in range(3):
        for j in range(3):
            r = [x for x in range(3) if x != j]
            c = [x for x in range(3) if x != i]
            minor = a[r[0]][c[0]] * a[r[1]][c[1]] - a[r[0]][c[1]] * a[r[1]][c[0]]
            inv[i][j] = (-1) ** (i + j) * minor / det
    t = [-(inv[i][0] * m[0][3] + inv[i][1] * m[1][3] + inv[i][2] * m[2][3]) for i in range(3)]
    return [inv[i] + [t[i]] for i in range(3)]


def _apply(m, v, w=1.0):
    return [m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2] + m[i][3] * w for i in range(3)]


class Tree:
    """One NJCM tree, run the way the game draws it."""

    def __init__(self, b: Body):
        self.b = b
        self.nodes = []          # (object offset, rest matrix), in draw order
        self.models = {}         # model offset -> node index (first drawing it)
        self.writes = {}         # cache index -> [generation: [(slot, weight, pos, nrm)]], in order
        self.strip_users = []    # (node index, plist offset, write count at the time)
        self.weighted = False
        identity = [[1.0, 0, 0, 0], [0, 1.0, 0, 0], [0, 0, 1.0, 0]]
        self._write_count = 0
        self._run(0, identity)

    def _run(self, o, parent):
        b = self.b
        while o is not None and b.valid(o, 52):
            flags, model = b.u32(o), b.u32(o + 4)
            m = _node_matrix(b, o, parent)
            slot = len(self.nodes)
            self.nodes.append((o, m))
            if model and not flags & 8 and b.valid(model, 24):
                self.models.setdefault(model, slot)
                vlist, plist = b.u32(model), b.u32(model + 4)
                if vlist:
                    self._vertices(vlist, slot, m)
                if plist:
                    self.strip_users.append((slot, plist, dict((k, len(v)) for k, v in self.writes.items())))
            child = b.u32(o + 44)
            if not flags & 0x10 and child:
                self._run(child, m)
            o = b.u32(o + 48) or None

    def _vertices(self, v, slot, m):
        b = self.b
        while b.valid(v, 8):
            head = b.u32(v)
            kind = head & 0xFF
            if kind == 0xFF or head >> 16 == 0:
                return
            info = b.u32(v + 4)
            count, base, d = info >> 16, info & 0xFFFF, v + 8
            f = lambda off: struct.unpack_from(">3f", b.orig, off)  # noqa: E731
            if kind == 0x29:
                for i in range(count):
                    e = d + 24 * i
                    self.writes.setdefault(base + i, []).append([(slot, 1.0, _apply(m, f(e)), _apply(m, f(e + 12), 0.0), None)])
            elif kind == 0x23:  # NJD_CV_D8: position and diffuse colour (0xAARRGGBB), no normal
                for i in range(count):
                    e = d + 16 * i
                    self.writes.setdefault(base + i, []).append([(slot, 1.0, _apply(m, f(e)), None, b.u32(e + 12))])
            elif kind == 0x2C:
                self.weighted = True
                accumulate = (head >> 8) & 0x7F
                for i in range(count):
                    e = d + 28 * i
                    w, index = struct.unpack_from(">hH", b.orig, e + 24)
                    c = (slot, w / 256.0, _apply(m, f(e)), _apply(m, f(e + 12), 0.0), None)
                    gens = self.writes.setdefault(base + index, [])
                    if accumulate == 0 or not gens:
                        gens.append([c])
                    else:
                        gens[-1].append(c)
            else:
                raise Unsupported(f"vertex chunk 0x{kind:02x}")
            v += 4 + 4 * (head >> 16)

    def entry(self, index: int, seen: dict):
        """The bones making up cache entry `index` for a strip drawn when the
        writes counts were `seen`: the generation current then, or (two-pass
        drawing: a record pass, then the replay) the last one."""
        gens = self.writes.get(index)
        if not gens:
            raise Unsupported(f"cache entry {index} never written")
        n = seen.get(index, 0)
        return gens[n - 1] if n else gens[-1]


CHUNK_CACHE_LIST, CHUNK_DRAW_LIST = 4, 5  # NJD_CB_CP, NJD_CB_DP


def _cache_chunks(b: Body, plist: int):
    """(type, cache number, offset) of each NJD_CB_CP and NJD_CB_DP chunk.
    A list's chunks after a CP n are kept and drawn where a later list has
    DP n (dispatch_chunk_polygon_list): the game's player bodies have all
    their strips on the root, drawn once the children wrote the vertices."""
    out, q = [], plist
    while b.valid(q, 2):
        head = b.u16(q)
        t = head & 0xFF
        if t == 0xFF:
            break
        if t < 8:
            if t in (CHUNK_CACHE_LIST, CHUNK_DRAW_LIST):
                out.append((t, head >> 8, q))
            q += 2
        elif t < 16:
            q += 4
        else:
            q += 4 + 2 * b.u16(q + 2)
    return out


def _strip_chunks(b: Body, plist: int):
    """(chunk offset, type, strips) for each strip chunk; strips are lists of
    (cache index, u, v, offset of u in the body or None)."""
    out, q = [], plist
    while b.valid(q, 2):
        head = b.u16(q)
        t = head & 0xFF
        if t == 0xFF:
            return out, q + 2
        if t < 8:
            q += 2
            continue
        if t < 16:
            q += 4
            continue
        size = b.u16(q + 2)
        if t >= 64:
            if t not in (64, 65, 66):
                raise Unsupported(f"strip chunk 0x{t:02x}")
            info = struct.unpack_from(">h", b.orig, q + 4)[0]
            n, skip = info & 0x3FFF, (info >> 14) & 3
            uv = t != 64
            r, strips = q + 6, []
            for _ in range(n):
                ln = abs(struct.unpack_from(">h", b.orig, r)[0])
                r += 2
                verts = []
                for _ in range(ln):
                    index = b.u16(r)
                    if uv:
                        u, v = struct.unpack_from(">hh", b.orig, r + 2)
                        verts.append((index, u, v, r + 2))
                    else:
                        verts.append((index, 0, 0, None))
                    r += 2 * (1 + (2 if uv else 0) + skip)
                strips.append(verts)
            out.append((q, t, strips))
        q += 4 + 2 * size
    raise Unsupported("polygon list without an end")


def _vertex_data(entry):
    """Rest-pose position, normal (None without one) and colour (None without
    one) of a cache entry, and its weights by slot."""
    total = sum(w for _, w, _, _, _ in entry) or 1.0
    pos = [sum(w * p[k] for _, w, p, _, _ in entry) / total for k in range(3)]
    nrm = None
    if all(n is not None for _, _, _, n, _ in entry):
        nrm = [sum(w * n[k] for _, w, _, n, _ in entry) for k in range(3)]
        length = math.sqrt(sum(c * c for c in nrm)) or 1.0
        nrm = [c / length for c in nrm]
    color = entry[0][4] if all(c is not None for _, _, _, _, c in entry) else None
    weights = {}
    for slot, w, _, _, _ in entry:
        weights[slot] = weights.get(slot, 0.0) + w
    return pos, nrm, color, weights


def _batches(strips, entries):
    """Strips grouped into batches of at most eight bones; a strip needing
    more is cut into its triangles."""
    units = []
    for verts in strips:
        bones = set()
        for v in verts:
            bones |= set(entries[v[0]][3])
        if len(bones) <= MAX_BONES:
            units.append((verts, bones))
            continue
        for k in range(len(verts) - 2):
            tri = [verts[k], verts[k + 1], verts[k + 2]] if k % 2 == 0 else [verts[k + 1], verts[k], verts[k + 2]]
            tb = set()
            for v in tri:
                tb |= set(entries[v[0]][3])
            if len(tb) > MAX_BONES:
                raise Unsupported("a triangle with more than eight bones")
            units.append((tri, tb))
    batches = []
    for verts, bones in units:
        if batches and len(batches[-1][1] | bones) <= MAX_BONES:
            batches[-1][0].append(verts)
            batches[-1][1].update(bones)
        else:
            batches.append(([verts], set(bones)))
    return batches


def _block(strips, bones, entries, frac, uv, uv_ref):
    slots = sorted(bones)
    n = len(slots)
    used = [entries[index] for verts in strips for index, _, _, _ in verts]
    has_nrm = all(e[1] is not None for e in used)
    has_clr = all(e[2] is not None for e in used)
    if has_nrm == has_clr:
        raise Unsupported("strips mixing coloured and lit vertices")
    vertex_bytes, index_of, draws = [], {}, []
    for verts in strips:
        idx = []
        for index, u, v, _ in verts:
            pos, nrm, color, weights = entries[index]
            out = bytearray()
            out += struct.pack(f"<{n}H", *(min(65535, round(weights.get(s, 0.0) * 32768)) for s in slots))
            if uv:
                out += bytes(-len(out) % 2) + struct.pack("<hh", u, v)
            if has_clr:  # the GE's 8888: R, G, B, A bytes
                out += bytes(-len(out) % 4) + bytes(((color >> 16) & 255, (color >> 8) & 255, color & 255, color >> 24))
            if has_nrm:
                out += struct.pack("<bbb", *(max(-127, min(127, round(c * 127))) for c in nrm))
            out += bytes(-len(out) % 4) + struct.pack("<fff", *pos)
            out += bytes(-len(out) % 4)
            key = bytes(out)
            if key not in index_of:
                index_of[key] = len(vertex_bytes)
                vertex_bytes.append(key)
            idx.append(index_of[key])
        draws.append(idx)
    small = len(vertex_bytes) <= 256
    vtype = GU_VERTEX_32BITF | GU_WEIGHT_16BIT | ((n - 1) << 14) | (GU_NORMAL_8BIT if has_nrm else 0) | \
        (GU_COLOR_8888 if has_clr else 0) | (GU_INDEX_8BIT if small else GU_INDEX_16BIT) | (GU_TEXTURE_16BIT if uv else 0)
    commands = 8 + len(draws)
    vert_off = HEADER_SIZE + commands * 4
    vert_off += -vert_off % 16
    index_off = vert_off + sum(len(v) for v in vertex_bytes)
    index_off += -index_off % 4
    origin = HEADER_SIZE
    cmd = lambda op, arg=0: struct.pack("<I", op << 24 | (arg & 0xFFFFFF))  # noqa: E731
    block = bytearray(HEADER_SIZE)
    block += cmd(GE_ORIGIN) + cmd(GE_BASE) + cmd(GE_VTYPE, vtype)
    block += cmd(GE_VADDR, vert_off - origin) + cmd(GE_IADDR, index_off - origin)
    indices = bytearray()
    for idx in draws:
        block += cmd(GE_PRIM, GU_TRIANGLE_STRIP << 16 | len(idx))
        indices += bytes(idx) if small else struct.pack(f"<{len(idx)}H", *idx)
    block += cmd(GE_OFFSET) + cmd(GE_RET)
    block += bytes(vert_off - len(block))
    block += b"".join(vertex_bytes)
    block += bytes(index_off - len(block))
    block += indices
    block += bytes(-len(block) % 16)
    flags = FLAG_SKINNED | (FLAG_NORMAL if has_nrm else 0) | (FLAG_COLOR if has_clr else 0) | (FLAG_TEXTURE if uv else 0)
    struct.pack_into("<4sIIHBBiihh", block, 0, BLOCK_MAGIC, HEADER_SIZE, len(block), flags, frac, 0, 0,
                     0, uv_ref[1] if uv_ref else 0, uv_ref[2] if uv_ref else 0)
    struct.pack_into("<B8B", block, 32, n, *(slots + [0] * (MAX_BONES - n)))
    return block, (uv_ref[0] if uv_ref else None)


def convert_skinned(body: bytes, pointers: list[int], out: bytes, stats: dict | None = None):
    """For an NJCM body with weighted vertices: (new body, pointer offsets),
    given `out`, the body already little-endian (ninja.convert_object_tree).
    None when the tree has no weighted vertices or cannot be converted."""
    b = Body(body, pointers)
    try:
        tree = Tree(b)
        if not tree.weighted and not _unweighted():
            return None
        if len(tree.nodes) * 2 > 0xFFFF:
            raise Unsupported("too many nodes")
        plans = []  # (model, plist, plist end, [(chunk, [(block, uv_ref offset)])])
        # The cache entries as they are where each cached list draws: what
        # the cache holds at its DP, not at its CP (entries are reused).
        # A CP pairs with the next DP of its number in drawing order (the
        # numbers are reused).
        drawn_with, waiting = {}, {}  # CP offset -> state at its DP; number -> CP offsets
        for slot, plist, seen in tree.strip_users:
            for kind, number, q in _cache_chunks(b, plist):
                if kind == CHUNK_CACHE_LIST:
                    waiting.setdefault(number, []).append(q)
                else:
                    for cp in waiting.pop(number, []):
                        drawn_with[cp] = seen
        done_plists = set()
        for slot, plist, seen in tree.strip_users:
            if plist in done_plists:
                continue
            done_plists.add(plist)
            chunks, end = _strip_chunks(b, plist)
            cached = [q for kind, _, q in _cache_chunks(b, plist) if kind == CHUNK_CACHE_LIST]
            chunk_blocks = []
            for chunk, t, strips in chunks:
                state = seen
                if cached and chunk > cached[0]:
                    if cached[0] not in drawn_with:
                        raise Unsupported("a cached polygon list never drawn")
                    state = drawn_with[cached[0]]
                entries = {}
                for verts in strips:
                    for index, _, _, _ in verts:
                        if index not in entries:
                            entries[index] = _vertex_data(tree.entry(index, state))
                uv = t != 64
                frac = 12 if t == 66 else 8
                blocks = []
                for bstrips, bones in _batches(strips, entries):
                    first = bstrips[0][0]
                    uv_ref = (first[3], first[1], first[2]) if uv else None
                    blocks.append(_block(bstrips, bones, entries, frac, uv, uv_ref))
                chunk_blocks.append((chunk, blocks))
            plans.append((plist, end, chunk_blocks))
    except (Unsupported, struct.error, KeyError, IndexError) as e:
        if stats is not None:
            stats.setdefault("skin kept", []).append(str(e))
        return None

    data = bytearray(out)
    ptrs = set(b.pointers)
    model_of = {}
    for model, slot in tree.models.items():
        model_of[model] = slot
    cuts = []
    # Vertex lists: bone chunks appended; polygon lists: copied, with their maps.
    appended = bytearray()
    base = len(data) + (-len(data) % 16)

    def place(chunk: bytes, align: int = 16) -> int:
        appended.extend(bytes(-(base + len(appended)) % align))
        at = base + len(appended)
        appended.extend(chunk)
        return at

    vlist_cut, plist_new = {}, {}
    for model, slot in tree.models.items():
        vlist = b.u32(model)
        if vlist:
            inv = _invert(tree.nodes[slot][1])
            chunk = struct.pack("<II", BONE_CHUNK | 13 << 16, slot) + struct.pack("<12f", *(x for row in inv for x in row))
            chunk += struct.pack("<I", 0xFF)
            vlist_cut[model] = place(chunk, 4)
            cuts.append((vlist, _vlist_end(b, vlist)))
    for plist, end, chunk_blocks in plans:
        new_plist = place(body_slice(data, plist, end), 4)
        map_entries = [(chunk, blk) for chunk, blocks in chunk_blocks for blk in blocks]
        map_at = place(MAP_MAGIC + struct.pack("<I", len(map_entries)) + bytes(8 * len(map_entries)), 4)
        plist_new[plist] = (new_plist, map_at, map_entries)
        cuts.append((plist, end))
    for plist, (new_plist, map_at, map_entries) in plist_new.items():
        for i, (chunk, (block, uv_off)) in enumerate(map_entries):
            at = place(bytes(block), 16)
            rel_chunk = new_plist + (chunk - plist) - map_at
            struct.pack_into("<ii", appended, map_at - base + 8 + 8 * i, rel_chunk, at - map_at)
            if uv_off is not None:
                struct.pack_into("<i", appended, at - base + 20, new_plist + (uv_off - plist) - at)
    data.extend(bytes(base - len(data)))
    data.extend(appended)
    for model, at in vlist_cut.items():
        struct.pack_into("<I", data, model, at)
    for model in tree.models:
        plist = b.u32(model + 4)
        if plist in plist_new:
            struct.pack_into("<I", data, model + 4, plist_new[plist][0])

    # Drop the replaced lists, 16-byte aligned so everything keeps its alignment.
    trimmed = []
    for start, end in sorted(cuts):
        start, end = start + (-start % 16), end - end % 16
        if end <= start:
            continue
        if trimmed and start <= trimmed[-1][1]:
            trimmed[-1][1] = max(trimmed[-1][1], end)
        else:
            trimmed.append([start, end])
    starts = [c[0] for c in trimmed]
    before = [0]
    for s, e in trimmed:
        before.append(before[-1] + e - s)

    def moved(off: int) -> int:
        i = bisect.bisect_right(starts, off) - 1
        if i < 0:
            return off
        s, e = trimmed[i]
        return s - before[i] if off < e else off - before[i + 1]

    new = bytearray()
    pos = 0
    for s, e in trimmed:
        new += data[pos:s]
        pos = e
    new += data[pos:]
    inside = lambda p: any(s <= p < e for s, e in trimmed)  # noqa: E731
    new_ptrs = []
    for p in sorted(ptrs):
        if inside(p):
            continue
        v = struct.unpack_from("<I", data, p)[0]
        struct.pack_into("<I", new, moved(p), moved(v))
        new_ptrs.append(moved(p))
    if stats is not None:
        stats["skinned trees"] = stats.get("skinned trees", 0) + 1
        stats["skinned blocks"] = stats.get("skinned blocks", 0) + sum(len(e[2]) for e in plist_new.values())
    return bytes(new), new_ptrs


def body_slice(data: bytes, start: int, end: int) -> bytes:
    return bytes(data[start:end])


def _vlist_end(b: Body, v: int) -> int:
    while b.valid(v, 4):
        head = b.u32(v)
        if head & 0xFF == 0xFF:
            return v + 4
        v += 4 + 4 * (head >> 16)
    return v
