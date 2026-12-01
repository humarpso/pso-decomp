"""MusyX sound banks (sound.bin) for the PSP.

sound.bin is an AFS of banks, four files each (SoundControlState.cpp):

  project   groups (s_data.c SynthGroupData): next offset, id, type, the
            offsets of their ID lists (u16, 0xFFFF-terminated, ranges as two
            u16) and of their FX table (u16 count, u16, FX_TAB entries); a
            next offset of 0xFFFFFFFF ends the list
  pool      four lists (SynthPoolData) of SynthPoolMemData entries (next
            offset, id, u16, data): macros (u32 command pairs), curves (byte
            tables, which hold the ADSR tables MusyX reads as little-endian:
            left as they are), keymaps (8-byte SynthKeymap entries), layers
            (u32 count, 12-byte SynthLayer entries)
  sdir      32-byte SynthSDirData entries up to id 0xFFFF, then their
            SNDADPCMinfo blocks
  samples   GameCube DSP ADPCM

All of it becomes little-endian, and the samples VAG (PSX ADPCM) for sceSas,
at most MAX_RATE (native/musyxconv.c), the sample directory following:
offset, rate, length (VAG frames * 28, which hardware.c's hwSaveSample turns
into the VAG's size), loop start and length.
"""

from __future__ import annotations

import ctypes
import struct

from ..core import Converted, Pending, converter
from ..native import library
from .containers import rebuild_afs

MAX_RATE = 22050
SAMPLE_ALIGN = 64


def _swap(buf: bytearray, off: int, fmt: str) -> None:
    """Rewrites the big-endian fields at off as little-endian."""
    struct.pack_into("<" + fmt, buf, off, *struct.unpack_from(">" + fmt, buf, off))


def _id_list(buf: bytearray, off: int) -> None:
    while off + 2 <= len(buf):
        v = struct.unpack_from(">H", buf, off)[0]
        _swap(buf, off, "H")
        off += 2
        if v == 0xFFFF:
            return


def convert_project(data: bytes) -> bytes:
    buf = bytearray(data)
    g = 0
    while g + 4 <= len(buf):
        nxt = struct.unpack_from(">I", buf, g)[0]
        _swap(buf, g, "I")
        if nxt == 0xFFFFFFFF:
            break
        gid, gtype, *offs = struct.unpack_from(">HH5I", buf, g + 4)
        _swap(buf, g + 4, "HH5I")
        for off in offs:
            _id_list(buf, off)
        if gtype == 1:
            table = struct.unpack_from(">I", buf, g + 28)[0]
            _swap(buf, g + 28, "I")
            num = struct.unpack_from(">H", buf, table)[0]
            _swap(buf, table, "HH")
            for i in range(num):
                _swap(buf, table + 4 + 10 * i, "HH")
        else:
            _swap(buf, g + 28, "3I")
        g = nxt
    return bytes(buf)


def convert_pool(data: bytes) -> bytes:
    buf = bytearray(data)
    heads = struct.unpack_from(">4I", buf, 0)
    _swap(buf, 0, "4I")
    for kind, m in enumerate(heads):
        if m == 0:
            continue  # no such list (an offset of 0 would read the header)
        while m + 4 <= len(buf):
            nxt = struct.unpack_from(">I", buf, m)[0]
            _swap(buf, m, "I")
            if nxt == 0xFFFFFFFF:
                break
            _swap(buf, m + 4, "HH")
            body, end = m + 8, m + nxt
            if kind == 0:  # macros
                for off in range(body, end - 3, 4):
                    _swap(buf, off, "I")
            elif kind == 2:  # keymaps
                for off in range(body, end - 7, 8):
                    _swap(buf, off, "H")
                    _swap(buf, off + 4, "h")
            elif kind == 3:  # layers
                num = struct.unpack_from(">I", buf, body)[0]
                _swap(buf, body, "I")
                for i in range(num):
                    e = body + 4 + 12 * i
                    _swap(buf, e, "H")
                    _swap(buf, e + 6, "h")
            m = end
    return bytes(buf)


def convert_samples(sdir: bytes, samples: bytes, stats: dict | None = None) -> tuple[bytes, bytes]:
    """(sdir, samples) for the PSP."""
    lib = library("musyxconv")
    lib.musyx_convert.restype = ctypes.c_int
    out_sdir = bytearray(sdir)
    out_samples = bytearray()
    extra_done = set()
    e = 0
    while e + 32 <= len(sdir) and struct.unpack_from(">H", sdir, e)[0] != 0xFFFF:
        sid, ref, offset, addr, info, length, loop, loop_len, extra = struct.unpack_from(">HHIIIIIII", sdir, e)
        fmt, n = length >> 24, length & 0xFFFFFF
        rate = info & 0xFFFF
        if fmt != 0:
            raise ValueError(f"sample {sid}: format {fmt} (only DSP ADPCM is converted)")
        coef = struct.unpack_from(">16h", sdir, extra + 8)
        dst = min(rate, MAX_RATE)
        nbytes = (n + 13) // 14 * 8
        cap = (n * 2 + 0x40000) // 28 * 16 + 0x40000
        out = ctypes.create_string_buffer(cap)
        result = (ctypes.c_int * 3)()
        written = lib.musyx_convert(samples[offset:offset + nbytes], n, (ctypes.c_short * 16)(*coef), rate, dst,
                                    loop, loop_len, out, cap, result)
        if written < 0:
            raise ValueError(f"sample {sid}: VAG larger than expected")
        out_samples += bytes(-len(out_samples) % SAMPLE_ALIGN)
        new_offset = len(out_samples)
        out_samples += out.raw[:written]
        new_info = (info & 0xFFFF0000) | dst
        new_len, new_loop, new_loop_len = result[0], result[1], result[2] if loop_len else 0
        struct.pack_into("<HHIIIIIII", out_sdir, e, sid, ref, new_offset, addr, new_info, new_len,
                         new_loop if loop_len else 0, new_loop_len, extra)
        if extra not in extra_done:
            extra_done.add(extra)
            _swap(out_sdir, extra, "H")      # numCoef; initialPS and loopPS are bytes
            _swap(out_sdir, extra + 4, "18h")  # loop history, coefficients
        if stats is not None:
            stats["samples"] = stats.get("samples", 0) + 1
            stats["bytes in"] = stats.get("bytes in", 0) + nbytes
            stats["bytes out"] = stats.get("bytes out", 0) + written
        e += 32
    _swap(out_sdir, e, "H")
    return bytes(out_sdir), bytes(out_samples)


def convert_sound_bin(data: bytes, stats: dict | None = None) -> bytes:
    count = struct.unpack_from("<I", data, 4)[0]
    entries = [struct.unpack_from("<II", data, 8 + 8 * i) for i in range(count)]
    files = [data[o:o + s] for o, s in entries]
    new = {}
    for b in range(0, count - 3, 4):
        new[b] = convert_project(files[b])
        new[b + 1] = convert_pool(files[b + 1])
        new[b + 2], new[b + 3] = convert_samples(files[b + 2], files[b + 3], stats)
    out = rebuild_afs(data, lambda name, body: new.get(int(name[1:])))
    return out if out is not None else data


@converter("musyx-banks", ["sound.bin"], version=1)
def sound_bin(rel: str, data: bytes):
    """MusyX sound banks: little-endian data, VAG samples for sceSas."""
    if data[:4] != b"AFS\0":
        return Pending("not an AFS")
    return Converted(convert_sound_bin(data))
