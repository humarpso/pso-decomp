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

from ..core import Converted, Pending, converter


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
