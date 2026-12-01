"""Sega REL data files (.rel) for the PSP.

A REL data file (not a Dolphin REL module) is a data image, then a table of
u16 deltas in words to every pointer word in the image, then a 0x20-byte
trailer at the end (RelFileTrailer: u32 table offset, u32 entry count, u32,
u32, u32 root offset, 12 bytes). The game adds the image's address to each
pointer word on load (apply_rel_relocations, relocate_data_block_pointers).

The pointer words are known from the table; every other field's width comes
from the structure the game reads it as, so each family of files has a walker
(FAMILIES, by file name) that converts its structures from the root, reusing
the Ninja walkers (ninja.py) for the models and motions files embed. Bytes no
walker claims are reported (coverage), never swapped by guess.
"""

from __future__ import annotations

import fnmatch
import struct
from typing import Callable

from . import ninja
from .ninja import Body

TRAILER = 0x20


def parse(data: bytes):
    """(image, pointer offsets, root offset, trailer words 2-3)."""
    if len(data) < TRAILER:
        raise ValueError("too short for a REL trailer")
    table, count, extra0, extra1, root = struct.unpack_from(">5I", data, len(data) - TRAILER)
    if table + 2 * count > len(data) - TRAILER or root >= table:
        raise ValueError("not a REL data file")
    pointers, pos = [], 0
    for i in range(count):
        pos += struct.unpack_from(">H", data, table + 2 * i)[0] * 4
        pointers.append(pos)
    return data[:table], pointers, root, (extra0, extra1)


def pack(image: bytes, pointers: list[int], root: int, extra: tuple[int, int]) -> bytes:
    out = bytearray(image)
    out += bytes(-len(out) % 4)
    table = len(out)
    prev = 0
    for p in sorted(set(pointers)):
        delta = (p - prev) // 4
        if (p - prev) % 4 or delta > 0xFFFF:
            raise ValueError(f"pointer at 0x{p:x} cannot be encoded")
        out += struct.pack("<H", delta)
        prev = p
    out += bytes(-len(out) % 0x20)
    out += struct.pack("<5I", table, len(set(pointers)), extra[0], extra[1], root) + bytes(12)
    return bytes(out)


# ---------------------------------------------------------------------------
# Families: walker(body, root) converts the structures reachable from root.
# Pointer-ness comes from the relocation table (b.ptr), never from a value:
# a relocated 0 points at the start of the data.
# ---------------------------------------------------------------------------

def _string(b: Body, off: int | None) -> None:
    if off is not None and b.valid(off, 1):
        end = b.orig.find(b"\0", off)
        b.keep(off, (end if end >= 0 else len(b.orig)) - off + 1)


def _orphan_texlists(b: Body) -> None:
    """NJS_TEXLISTs no pointer reaches (NPC, effect files): the relocated
    word p whose target + 12 n == p, with n at p + 4."""
    for p in sorted(b.pointers):
        names = b.ptr(p)
        if names is None or not b.valid(p + 4):
            continue
        n = b.u32(p + 4)
        if 0 < n < 256 and names + 12 * n == p:
            ninja.convert_texlist(b, p)


def walk_object_pointer_array(b: Body, root: int) -> None:
    """Effect_*.rel, npc_*.rel: NJS_OBJECT pointers up to the next pointer
    target (one, in practice), and the file's texture list."""
    for off in range(root, b.region_end(root) - 3, 4):
        target = b.ptr(off)
        if target is not None:
            ninja.convert_object_tree(b, target)
    _orphan_texlists(b)


def walk_pointers_and_strings(b: Body, root: int) -> None:
    """String tables (TextShop*, judgemes*, ShopMes_*, QtOffChallenge_j,
    AdEnding): nested tables of char pointers; every byte that is not in a
    pointer word is single-byte text (Shift-JIS or ISO-8859-1) or padding."""
    b.keep_all_but_pointers()  # finish() swaps the pointer words


def walk_words(b: Body, root: int) -> None:
    """QtOffChallenge.rel: 12-byte entries of u32s and {entries, u32 count}."""
    b.swap32(0, len(b.orig) // 4)


def walk_quest_title_list(b: Body, root: int) -> None:
    """QtOffTitleList_*.rel: {Rec *recs, u32 count}; Rec (0x1D8): char title[0x20],
    short[0x80], long[0x120], file[0x10], s16 unlock, s16 clear, u32 flags
    (TQuestListOffline.h OfflineQuestEntry)."""
    recs, count = b.u32(root), b.u32(root + 4)
    b.swap32(root + 4)
    for i in range(count):
        r = recs + 0x1D8 * i
        b.keep(r, 0x1D0)
        b.swap16(r + 0x1D0, 2)
        b.swap32(r + 0x1D4)


def walk_camera_bank(b: Body, root: int) -> None:
    """*Cam.rel (TCameraScripted.h CameraMotionDirectory): {NJS_MOTION **motions,
    u16 count, u16}; each motion is followed by an NJS_CACTION {camera, motion}
    and its NJS_CAMERA (10 words), which nothing reads."""
    motions, count = b.ptr(root), b.u16(root + 4)
    b.swap16(root + 4, 2)
    for i in range(count if motions is not None else 0):
        m = b.ptr(motions + 4 * i)
        if m is None:
            continue
        ninja.convert_motion(b, m)
        camera = b.ptr(m + 12)
        if camera is not None:
            b.swap32(camera, 10)


def walk_bml_motions(b: Body, root: int) -> None:
    """PlyEndingMotionData.rel, PlyMotionNpcTown, PlyMotionData.rlc chunks:
    root -> BmlMotionEntry[] {u32, NJS_MOTION *} up to the root."""
    entries = b.ptr(root)
    if entries is None:
        return
    for e in range(entries, root, 8):
        b.swap32(e)
        m = b.ptr(e + 4)
        if m is not None:
            ninja.convert_motion(b, m)


def walk_creation_samples(b: Body, root: int) -> None:
    """pl?smp.rel (TCMCharacter.cpp load_creation_shape_rel): a run of
    pointers from the root, each to 7 NJS_OBJECT pointers."""
    off = root
    while b.valid(off) and b.ptr(off) is not None:
        block = b.ptr(off)
        for i in range(7):
            tree = b.ptr(block + 4 * i)
            if tree is not None:
                ninja.convert_object_tree(b, tree)
        off += 4


def walk_weapon_random(b: Body, root: int) -> None:
    """WeaponRandom*.rel (ShopWeaponStock.h ShopWeaponRandomTables): tiers of
    {entries, u8 count} (entries: bytes), then s32 pool and range tables."""
    tiers = b.ptr(root)
    for t in range(tiers, b.region_end(tiers), 8):
        b.keep(t + 4, 4)
    for k in range(1, 8):
        table = b.ptr(root + 4 * k)
        if table is not None:
            b.swap32(table, (b.region_end(table) - table) // 4)
    b.keep_all_but_pointers()


def walk_bytes(b: Body, root: int) -> None:
    """ArmorRandom.rel, ToolRandom.rel: pointers, u8 counts and u8 tables."""
    b.keep_all_but_pointers()


def walk_judge_item(b: Body, root: int) -> None:
    """JudgeItem.rel (ItemAppraisalRules): three {entries, s32 count} roll
    tables; everything else is bytes."""
    for k in range(3):
        table = b.ptr(root + 4 * k)
        if table is not None:
            b.swap32(table + 4)
    b.keep_all_but_pointers()


def walk_item_pt(b: Body, root: int) -> None:
    """ItemPT*.rel in itempt.gsl (TItemDrop.h ItemDropTable): u16 meseta ranges
    and weight tables; the rest bytes."""
    for field, count in ((0x18, 200), (0x24, 20), (0x28, 138), (0x3C, 280)):
        table = b.ptr(root + field)
        if table is not None:
            b.swap16(table, count)
    b.keep_all_but_pointers()


def walk_item_rt(b: Body, root: int) -> None:
    """ItemRT*.rel in itemrt.gsl (ItemDropRareTable): s32 box_count at +4."""
    b.swap32(root + 4)
    b.keep_all_but_pointers()


def walk_set_data_table(b: Body, root: int) -> None:
    """SetDataTable*.rel (MapSetArchive.h MapSetModule): 36 {variants, s32 count},
    each variant {entries, s32 count}, entries of three char pointers."""
    areas = b.ptr(root)
    for a in range(areas, root, 8):
        b.swap32(a + 4)
        variants, nv = b.ptr(a), b.u32(a + 4)
        for v in range(nv if variants is not None else 0):
            b.swap32(variants + 8 * v + 4)
    b.keep_all_but_pointers()


def walk_level_table(b: Body, root: int) -> None:
    """PlyLevelTbl (PlayerLevelTable.h): 12 classes x 200 rows {u8[8], s32 experience}."""
    table = b.ptr(root)
    for c in range(12):
        rows = b.ptr(table + 4 * c)
        for r in range(200 if rows is not None else 0):
            b.swap32(rows + 12 * r + 8)
    b.keep_all_but_pointers()


def walk_chat_sensor(b: Body, root: int) -> None:
    """ChatSensor.prs: {s32 count, char **texts}."""
    b.swap32(root)
    b.keep_all_but_pointers()


def walk_mag_edit(b: Body, root: int) -> None:
    """ItemMagEdit.prs (TItemMag.h MagEditData): 21 oscillations
    {s8, s8, s16, s16, s16} and 18 NJS_ARGB colours; the rest bytes."""
    osc = b.ptr(root + 8)
    for i in range(21 if osc is not None else 0):
        b.swap16(osc + 8 * i + 2, 3)
    colors = b.ptr(root + 16)
    if colors is not None:
        b.swap32(colors, 18 * 4)
    b.keep(0, 0x1C)  # never read
    b.keep_all_but_pointers()


def walk_item_pmt(b: Body, root: int) -> None:
    """ItemPMT.prs (item_pmt.h ItemPmt): 23 pointers to the item parameter tables."""
    P = lambda k: b.ptr(root + 4 * k)  # noqa: E731

    def lists(head, n, record, conv):
        for i in range(n):
            h = head + 8 * i
            count, recs = b.u32(h), b.ptr(h + 4)
            b.swap32(h)
            for r in range(count if recs is not None else 0):
                conv(recs + record * r)

    def weapon(r):
        b.swap32(r)
        b.swap16(r + 4, 9)

    def armor(r):
        b.swap32(r)
        b.swap16(r + 4, 4)
        b.swap16(r + 0xE)

    def unit(r):
        b.swap32(r)
        b.swap16(r + 4, 5)

    def tool(r):
        b.swap32(r)
        b.swap16(r + 4, 4)
        b.swap32(r + 0xC, 2)

    def mag(r):
        b.swap32(r)
        b.swap16(r + 4, 3)
        b.swap16(r + 0x14)

    lists(P(0), 171, 0x28, weapon)
    lists(P(1), 2, 0x1C, armor)
    lists(P(2), 1, 0x10, unit)
    lists(P(3), 25, 0x14, tool)
    lists(P(4), 1, 0x18, mag)
    b.swap32(P(6), 20 * 9)                 # photon colours: s32 mode, 8 f32
    b.swap32(P(7), 176 * 5)                # weapon ranges
    b.swap32(P(8), 165)                    # weapon price coefficients
    b.swap32(P(9), 4)                      # price coefficients
    b.swap16(P(12), 41 * 2)                # weapon specials
    b.swap32(P(13), 170 * 8)               # weapon sounds
    for i in range(52):                    # stat boosts {u8, u8, s16, s16}
        b.swap16(P(14) + 6 * i + 2, 2)
    b.swap32(P(15), 82 * 2)                # shield sounds
    comb = P(17)
    b.swap32(comb)
    remap = P(18)
    b.swap32(remap)
    recs = b.ptr(remap + 4)
    for i in range(b.u32(remap) if recs is not None else 0):
        r = recs + 12 * i
        b.swap32(r)
        for k, n in ((4, 88), (8, 12)):
            arr = b.ptr(r + k)
            if arr is not None:
                b.swap32(arr, n)
    for i in range(34 * 3):                # technique boosts {s8, u8, pad, f32}
        b.swap32(P(19) + 8 * i + 4)
    rnd = P(20)
    b.swap32(rnd)
    lst = b.ptr(rnd + 4)
    for i in range(b.u32(rnd) if lst is not None else 0):
        b.swap32(lst + 8 * i)
    for k in (21, 22):
        b.swap32(P(k))
    b.keep(0, 0x40)                        # never read (an unreferenced table)
    b.keep_all_but_pointers()


def walk_texlist_and_objects(b: Body, root: int) -> None:
    """technic.rel: {NJS_TEXLIST *, NJS_OBJECT * x 3}."""
    texlist = b.ptr(root)
    if texlist is not None:
        ninja.convert_texlist(b, texlist)
    for k in range(1, 4):
        tree = b.ptr(root + 4 * k)
        if tree is not None:
            ninja.convert_object_tree(b, tree)


Walker = Callable[[Body, int], None]
FAMILIES: list[tuple[str, Walker]] = [
    ("effect_*.rel", walk_object_pointer_array),
    ("npc_*.rel", walk_object_pointer_array),
    ("textshop*.rel", walk_pointers_and_strings),
    ("judgemes*.rel", walk_pointers_and_strings),
    ("shopmes_*.rel", walk_pointers_and_strings),
    ("adending.rel", walk_pointers_and_strings),
    ("qtoffchallenge_*.rel", walk_pointers_and_strings),
    ("qtoffchallenge.rel", walk_words),
    ("qtofftitlelist_*.rel", walk_quest_title_list),
    ("*cam.rel", walk_camera_bank),
    ("plyendingmotiondata.rel", walk_bml_motions),
    ("plymotionnpctown.*", walk_bml_motions),
    ("plymotiondata#*", walk_bml_motions),
    ("pl?smp.rel", walk_creation_samples),
    ("weaponrandom*.rel", walk_weapon_random),
    ("armorrandom.rel", walk_bytes),
    ("toolrandom.rel", walk_bytes),
    ("judgeitem.rel", walk_judge_item),
    ("itempt*.rel", walk_item_pt),
    ("itemrt*.rel", walk_item_rt),
    ("setdatatable*.rel", walk_set_data_table),
    ("plyleveltbl.cpt", walk_level_table),
    ("chatsensor.prs", walk_chat_sensor),
    ("itemmagedit.prs", walk_mag_edit),
    ("itempmt.prs", walk_item_pmt),
]  # technic.rel (never loaded) leaves two bytes unexplained: not listed


def family(name: str) -> Walker | None:
    base = name.replace("\\", "/").split("/")[-1].lower()
    for pattern, walker in FAMILIES:
        if fnmatch.fnmatch(base, pattern):
            return walker
    return None


def convert_rel(name: str, data: bytes, stats: dict | None = None) -> bytes | None:
    """The file for the PSP, or None if its family has no walker yet."""
    walker = family(name)
    if walker is None:
        return None
    image, pointers, root, extra = parse(data)
    b = Body(image, pointers)
    walker(b, root)
    out = b.finish()
    if stats is not None:
        stats["uncovered"] = [(o, n) for o, n in b.uncovered() if o not in b.pointers]
    return pack(out, pointers, root, extra)


# ---------------------------------------------------------------------------
# Converter
# ---------------------------------------------------------------------------

from ..core import Converted, Pending, converter  # noqa: E402


@converter("rel", ["*.rel"], version=1)
def rel_file(rel: str, data: bytes):
    """REL data files: structures converted by family; a file whose walker
    leaves bytes unexplained stays pending (listing them) rather than half
    converted."""
    try:
        stats: dict = {}
        out = convert_rel(rel, data, stats)
    except (ValueError, struct.error) as e:
        return Pending(f"REL: {e}")
    if out is None:
        return Pending("REL family without a walker yet")
    gaps = stats.get("uncovered", [])
    if gaps:
        listed = ", ".join(f"0x{o:x}+{n}" for o, n in gaps[:6])
        return Pending(f"REL walker leaves {sum(n for _, n in gaps)} bytes unexplained: {listed}")
    return Converted(out)
