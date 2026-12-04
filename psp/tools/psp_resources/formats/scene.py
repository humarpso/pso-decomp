"""Small per-map scene data files.

Texture animations (*.tam, TScene::find_uv_animation and
load_texture_sequence_frame): s16 chunks {type, payload bytes, payload...}
ending with a type of -1 (0xFFFF), the payload following the 4-byte header:

  type & 1  UV scrolling: s16 count, s16 pad, count TextureUvAnimation
            records {u16 id, u16 texture, f32 u, v, du, dv}
  type & 2  a texture sequence: s16 id, s16 frames, frames {s16 texture,
            s16 timer}

The game stops at the first chunk with neither bit and never reads past it,
so the converter swaps that type and leaves the rest as it is (map_aboss01.tam
is little-endian already: the GameCube ignores it, and so must the PSP).
"""

from __future__ import annotations

import struct

from ..core import Converted, Native, Pending, converter


def _swap(buf: bytearray, off: int, fmt: str) -> None:
    struct.pack_into("<" + fmt, buf, off, *struct.unpack_from(">" + fmt, buf, off))


def convert_tam(data: bytes) -> bytes:
    """Raises ValueError for data the game would not read as a .tam."""
    buf = bytearray(data)
    off = 0
    while True:
        if off + 2 > len(buf):
            raise ValueError("no end marker")
        kind = struct.unpack_from(">H", buf, off)[0]
        _swap(buf, off, "H")
        if kind == 0xFFFF or not kind & 3:
            return bytes(buf)
        if off + 4 > len(buf):
            raise ValueError(f"chunk at 0x{off:x} cut short")
        size = struct.unpack_from(">H", buf, off + 2)[0]
        _swap(buf, off + 2, "H")
        body, end = off + 4, off + 4 + size
        if end > len(buf) or size % 2:
            raise ValueError(f"chunk at 0x{off:x}: bad size {size}")
        if kind & 1:
            count = struct.unpack_from(">H", buf, body)[0]
            _swap(buf, body, "HH")
            if 4 + 20 * count > size:
                raise ValueError(f"chunk at 0x{off:x}: {count} records do not fit")
            for i in range(count):
                _swap(buf, body + 4 + 20 * i, "HHffff")
        else:
            _swap(buf, body, f"{size // 2}H")
        off = end


@converter("texture-animation", ["*.tam"], version=1)
def tam_file(rel: str, data: bytes):
    """Map texture animations: UV scrolls and texture sequences, little-endian."""
    try:
        return Converted(convert_tam(data))
    except (ValueError, struct.error) as e:
        return Pending(f"texture animation: {e}")


# ---------------------------------------------------------------------------
# Material info (<floor>i.bin / im.bin, TScene::find_material_entry_by_id):
# the bytes "ind0", s32 count, count SceneMaterialInfo {u16 id, u8 texture,
# u8 scale, u8 effect, u8 pad[3]}.

def convert_material_info(data: bytes) -> bytes:
    buf = bytearray(data)
    count = struct.unpack_from(">i", buf, 4)[0]
    if count < 0 or 8 + 8 * count > len(buf):
        raise ValueError(f"{count} entries do not fit")
    _swap(buf, 4, "i")
    for i in range(count):
        _swap(buf, 8 + 8 * i, "H")
    return bytes(buf)


@converter("material-info", ["Scene/*i.bin", "Scene/*im.bin"], version=1)
def material_info_file(rel: str, data: bytes):
    """Floor material info: the indirect-texture effect of each material id."""
    try:
        return Converted(convert_material_info(data))
    except (ValueError, struct.error) as e:
        return Pending(f"material info: {e}")


# ---------------------------------------------------------------------------
# screen.bin (TObjBoss2Tunnel.h ScreenSnapshot): the snapshot buffer's
# starting contents, u32 checksum, u16 width, u16 height, the pixels, u8 bpp,
# u8 format, u16 player count (where the file ends). Every capture rewrites
# the pixels before they are used, so they stay as they are.

SNAPSHOT_PIXELS = 0x18000


@converter("snapshot-template", ["screen.bin"], version=1)
def screen_file(rel: str, data: bytes):
    """The Derolle tunnel snapshot's starting buffer: its header, little-endian."""
    if len(data) < 8 + SNAPSHOT_PIXELS + 4:
        return Pending("shorter than a snapshot header")
    buf = bytearray(data)
    _swap(buf, 0, "IHH")
    _swap(buf, 8 + SNAPSHOT_PIXELS + 2, "H")
    return Converted(bytes(buf))


# Room visibility (<floor>b.bin / bm.bin, floor_bin_buffer, read by
# TScene::update_room_visibility_from_camera): a tag ("vrbb"), s32 count,
# count entries {s32 room id, s32 count, s32 start}, then the s16 room ids
# the entries' [start, start + count) ranges index.

@converter("room-visibility", ["Scene/*b.bin", "Scene/*bm.bin"], version=1)
def room_visibility(rel: str, data: bytes):
    if len(data) < 8:
        return Pending("shorter than the header")
    count = struct.unpack_from(">i", data, 4)[0]
    ids_at = 8 + 12 * count
    if count < 0 or ids_at > len(data):
        return Pending(f"{count} entries do not fit in {len(data)} bytes")
    buf = bytearray(data)
    _swap(buf, 4, "i")
    needed = 0
    for i in range(count):
        _, n, start = struct.unpack_from(">iii", buf, 8 + 12 * i)
        needed = max(needed, start + n)
        _swap(buf, 8 + 12 * i, "iii")
    if ids_at + 2 * needed > len(buf):
        return Pending(f"the entries index {needed} room ids past the end")
    for off in range(ids_at, len(buf) - 1, 2):
        _swap(buf, off, "h")
    return Converted(bytes(buf))


# ---------------------------------------------------------------------------
# Files the PSP reads as they are on the disc.
#   Quest/*.bin, map_<area>_<lang>[_u].bin  quest scripts: little-endian, and
#       the GameCube swaps what it reads (init_quest_script_context,
#       stream_read_be32...) with bswap_16/32, which do nothing on the PSP
#   lightentry.bin  little-endian, swapped field by field (LightEntry::bswap_data)
#   dummy.bin  not loaded

@converter("native-bin", ["Quest/*.bin", "map_*_?.bin", "map_*_?_u.bin", "lightentry.bin",
                          "dummy.bin"], version=2)
def native_bin(rel: str, data: bytes):
    """Files the PSP reads unchanged (little-endian already, or never read)."""
    return Native()


# ---------------------------------------------------------------------------
# Big-endian tables read raw.

def _swap_records(data: bytes, size: int, words: tuple[int, int]) -> bytes:
    """Swaps the 32-bit words from words[0] to words[1] (exclusive) of every
    size-byte record."""
    if len(data) % size:
        raise ValueError(f"{len(data)} bytes is not a whole number of {size:#x}-byte records")
    buf = bytearray(data)
    first, end = words
    for r in range(0, len(buf), size):
        _swap(buf, r + first, f"{(end - first) // 4}I")
    return bytes(buf)


@converter("particle-entries", ["particleentry*.dat"], version=1)
def particle_entry_file(rel: str, data: bytes):
    """Particle generators (ParticleResources.cpp): 0x98-byte records, char
    name[16], then s32/f32 words to 0x88, then a u8 flags byte and padding."""
    try:
        return Converted(_swap_records(data, 0x98, (0x10, 0x88)))
    except (ValueError, struct.error) as e:
        return Pending(f"particle entries: {e}")


@converter("fog-entries", ["fogentry*.dat"], version=1)
def fog_entry_file(rel: str, data: bytes):
    """Fog settings (TFogCtrl.cpp): 0x40-byte records, u32 flags, u32 colour
    0x00RRGGBB, f32 end, start, rate, u32, f32 waves[8], u8 wave_phases[8]."""
    try:
        return Converted(_swap_records(data, 0x40, (0x00, 0x38)))
    except (ValueError, struct.error) as e:
        return Pending(f"fog entries: {e}")


@converter("indirect-sources", ["indirect.dat"], version=1)
def indirect_file(rel: str, data: bytes):
    """Indirect-texture sources (TEffIndirectCtrl.cpp load_indirect_dat): 8
    records of 0x1020 bytes, a GBIX/GVRT header then 64x64 I8 texels. The
    game reads one header word, the texture id at +8; the texels stay in the
    GX tiling the effect code addresses them in (calc_i8_tiled_texel_offset),
    and GX indirect texturing has no PSP equivalent yet."""
    if len(data) != 8 * 0x1020:
        return Pending(f"{len(data)} bytes, not 8 sources")
    buf = bytearray(data)
    for r in range(0, len(buf), 0x1020):
        _swap(buf, r + 8, "i")
    return Converted(bytes(buf))


# Little-endian tables the GameCube swaps field by field after loading, with
# bswap_16/32 (nothing on the PSP), or files never loaded.
#   map_*d.dat, map_*ad.dat  decorations (load_map_decoration_rows)
#   map set data e/o and variants  (MapSetData.cpp; most live in the GSLs)
#   BattleParamEntry*.dat, ItemMagMotion.dat, ItemShieldEntry.dat,
#   npcplayerchar.dat, symbolchat.dat, indinfo.dat (bytes only)
#   quest*_j.dat, *_mlt_stg*_j.dat  offline quest data (QuestFloorDesignation.cpp)
#   gameshowchar.dat  not loaded

@converter("native-dat", ["map_*.dat", "set/map_*.dat", "battleparamentry*.dat", "itemmagmotion.dat", "itemshieldentry.dat",
                          "npcplayerchar.dat", "symbolchat.dat", "indinfo.dat", "quest*_j.dat",
                          "*_mlt_stg*_j.dat", "gameshowchar.dat"], version=1)
def native_dat(rel: str, data: bytes):
    """Data files the PSP reads unchanged (little-endian already, or never read)."""
    return Native()


# Other files the PSP reads as they are:
#   *.evt  floor event sets, little-endian (bswap_floor_event_set)
#   *.fon  2-bit glyph bitmaps, bytes (TNECFontEORFunction.cpp)
#   *.tp, *.tpl  memory card banners and icons, only copied into save files
#   opening.bnr  the disc banner, which the game does not load
#   fe_obj_hira_kage.bml  a PC-format archive the game does not load (Volopt
#       takes fe_obj_hira_kage.nj from its own archive)

@converter("native-misc", ["*.evt", "*.fon", "*.tp", "*.tpl", "opening.bnr", "fe_obj_hira_kage.bml"], version=1)
def native_misc(rel: str, data: bytes):
    """Files the PSP reads unchanged (bytes, little-endian, or never read)."""
    return Native()
