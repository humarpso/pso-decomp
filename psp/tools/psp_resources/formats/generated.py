"""Files of the PSP's own, made from disc files (core.generated).

PSP_LOADING.BIN: the game's NOW LOADING picture for the loading spinner
(psp/src/loading_indicator.c), which draws it with the CPU into the frame on
screen while the game loads behind a black one. The game's own copy
(NowLoading.prs) is loaded only around its own loading screen, so the
spinner has this one, already at the PSP's screen size:

  "PNLD", u16 version (1), u16 compass size (64)
  s16 x, y, width, height       the picture's place on the 480x272 screen
  f32 compass centre x, y       on the screen, in pixels
  f32 scale                     screen pixels per 640x480 layout unit
  u32 picture[width * height]   0x00BBGGRR, drawn over black
  u32 compass[64 * 64]          0xAABBGGRR, colour times alpha (it is added)

The places are the game's (draw_loading_compass, LoadingInfoIcon.cpp): the
two halves at x 368-497 and 496-624, y 352-480 of the 640x480 layout, the
compass (64x64) centred at 496, 416; the layout keeps its proportions on the
PSP's screen (272/480) and, being on its right side, moves to the screen's
right edge (gx_draw.c's UI anchoring).
"""

from __future__ import annotations

import ctypes
import struct

from ..core import generated
from ..native import library
from .. import prs

SCALE = 272.0 / 480.0
# The layout's left edge on the screen once moved to the right side.
OFFSET_X = 480.0 - 640.0 * SCALE

LEFT = (368.0, 497.0)
RIGHT = (496.0, 624.0)
TOP, BOTTOM = 352.0, 480.0
COMPASS_CENTRE = (496.0, 416.0)
COMPASS = 64


def _textures(gvm: bytes) -> list[tuple[int, int, int, bytes]]:
    """The GVM's textures in directory order: (format, width, height, texels)."""
    out = []
    pos = 0
    while True:
        i = gvm.find(b"GVRT", pos)
        if i < 0:
            return out
        size = struct.unpack_from("<I", gvm, i + 4)[0]
        fmt_word, w, h = struct.unpack_from(">IHH", gvm, i + 8)
        out.append((fmt_word & 0xFF, w, h, gvm[i + 16:i + 8 + size]))
        pos = i + 8 + size


def _rgba(fmt: int, w: int, h: int, texels: bytes) -> bytes:
    lib = library("texconv")
    lib.texconv_gc_rgba.restype = ctypes.c_int
    out = ctypes.create_string_buffer(w * h * 4)
    if lib.texconv_gc_rgba(fmt, w, h, texels, len(texels), out) != 0:
        raise ValueError(f"texture data too short ({w}x{h}, format {fmt:#x})")
    return out.raw


def _bilinear(img: bytes, w: int, h: int, u: float, v: float) -> tuple[float, float, float, float]:
    x = min(max(u * w - 0.5, 0.0), w - 1.0)
    y = min(max(v * h - 0.5, 0.0), h - 1.0)
    x0, y0 = int(x), int(y)
    x1, y1 = min(x0 + 1, w - 1), min(y0 + 1, h - 1)
    fx, fy = x - x0, y - y0
    out = []
    for c in range(4):
        a = img[(y0 * w + x0) * 4 + c] * (1 - fx) + img[(y0 * w + x1) * 4 + c] * fx
        b = img[(y1 * w + x0) * 4 + c] * (1 - fx) + img[(y1 * w + x1) * 4 + c] * fx
        out.append(a * (1 - fy) + b * fy)
    return out[0], out[1], out[2], out[3]


@generated("PSP_LOADING.BIN", ["NowLoading.prs"], version=1)
def loading_picture(sources: list[bytes]) -> bytes:
    textures = _textures(prs.decompress(sources[0]))
    if len(textures) < 3:
        raise ValueError(f"NowLoading.prs has {len(textures)} textures, not 3")
    (lf, lw, lh, lt), (rf, rw, rh, rt), (cf, cw, ch, ct) = textures[:3]
    left, right, compass = _rgba(lf, lw, lh, lt), _rgba(rf, rw, rh, rt), _rgba(cf, cw, ch, ct)
    if (cw, ch) != (COMPASS, COMPASS):
        raise ValueError(f"the compass is {cw}x{ch}, not {COMPASS}x{COMPASS}")

    x0 = int(LEFT[0] * SCALE + OFFSET_X)
    x1 = int(RIGHT[1] * SCALE + OFFSET_X + 0.999)
    y0 = int(TOP * SCALE)
    y1 = min(272, int(BOTTOM * SCALE + 0.999))
    width, height = x1 - x0, y1 - y0

    picture = bytearray()
    n = 4  # samples a side per screen pixel
    for py in range(y0, y1):
        for px in range(x0, x1):
            acc = [0.0, 0.0, 0.0]
            for sy in range(n):
                for sx in range(n):
                    gx = (px + (sx + 0.5) / n - OFFSET_X) / SCALE
                    gy = (py + (sy + 0.5) / n) / SCALE
                    if gy < TOP or gy >= BOTTOM or gx < LEFT[0] or gx >= RIGHT[1]:
                        continue
                    if gx < RIGHT[0] + 0.5:
                        r, g, b, a = _bilinear(left, lw, lh, (gx - LEFT[0]) / (LEFT[1] - LEFT[0]), (gy - TOP) / (BOTTOM - TOP))
                    else:
                        r, g, b, a = _bilinear(right, rw, rh, (gx - RIGHT[0]) / (RIGHT[1] - RIGHT[0]), (gy - TOP) / (BOTTOM - TOP))
                    acc[0] += r * a / 255.0
                    acc[1] += g * a / 255.0
                    acc[2] += b * a / 255.0
            r, g, b = (min(255, int(c / (n * n) + 0.5)) for c in acc)
            picture += struct.pack("<I", r | g << 8 | b << 16)

    wheel = bytearray()
    for i in range(COMPASS * COMPASS):
        r, g, b, a = compass[i * 4:i * 4 + 4]
        wheel += struct.pack("<I", (r * a // 255) | (g * a // 255) << 8 | (b * a // 255) << 16 | a << 24)

    header = b"PNLD" + struct.pack("<HHhhhhfff", 1, COMPASS, x0, y0, width, height,
                                   COMPASS_CENTRE[0] * SCALE + OFFSET_X, COMPASS_CENTRE[1] * SCALE, SCALE)
    return header + bytes(picture) + bytes(wheel)
