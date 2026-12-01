"""Streamed audio: CRI ADX to MP3 for the PSP's hardware decoder (sceMp3).

The MP3 keeps the ADX's file name (the game opens audio by the names it has),
so a .adx file on the UMD holds MPEG audio. Every stream becomes MPEG-1
Layer III, constant bit rate, at the ADX's own sample rate when MPEG-1 has it
(32, 44.1 and 48 kHz) and at 32 kHz otherwise, since the PSP decodes
MPEG-1 only. Constant bit rate keeps seeking to a loop start a matter of
arithmetic: every frame is 1152 samples.

Loops: the ADX's loop points, in samples of the MP3's rate, are in ID3v2 (Latin-1)
TXXX frames LOOPSTART and LOOPEND (no frames when the stream does not loop).
LAME prepends its encoder delay and appends padding; both are in the LAME tag
of the first frame (an "Info" frame of silence), and the player subtracts the
delay from the loop points and from any gapless join.

AFS archives whose entries are ADX streams (the music blocks, slbgm_*.afs)
get the same conversion entry by entry; the archive keeps its layout:
little-endian table, entries on 2048-byte boundaries, the same header size.
"""

from __future__ import annotations

import os
import struct
import subprocess
import tempfile

from ..core import Converted, Pending, converter
from ..native import tool

MPEG1_RATES = (32000, 44100, 48000)
FALLBACK_RATE = 32000
BITRATE = {1: 64, 2: 128}  # kbit/s by channel count
AFS_ALIGN = 0x800


def is_adx(data: bytes) -> bool:
    return len(data) >= 0x20 and data[0] == 0x80 and data[1] == 0x00 and data[4] == 3 and \
        data[struct.unpack_from(">H", data, 2)[0] - 2:struct.unpack_from(">H", data, 2)[0] + 4] == b"(c)CRI"


def adx_to_mp3(data: bytes) -> bytes:
    with tempfile.TemporaryDirectory(prefix="psp_resources_") as tmp:
        adx = os.path.join(tmp, "in.adx")
        wav = os.path.join(tmp, "in.wav")
        mp3 = os.path.join(tmp, "out.mp3")
        with open(adx, "wb") as f:
            f.write(data)
        info = subprocess.run([tool("adxdec"), adx, wav], check=True, capture_output=True, text=True).stdout
        channels, rate, samples, loop_flag, loop_start, loop_end = map(int, info.split())
        out_rate = rate if rate in MPEG1_RATES else FALLBACK_RATE
        cmd = ["lame", "--quiet", "--nohist", "-m", "j" if channels == 2 else "m", "--cbr",
               "-b", str(BITRATE.get(channels, 128)), "--id3v2-only", "--id3v2-latin1"]
        if out_rate != rate:
            cmd += ["--resample", f"{out_rate / 1000:g}"]
        if loop_flag:
            scale = out_rate / rate
            cmd += ["--tv", f"TXXX=LOOPSTART={round(loop_start * scale)}",
                    "--tv", f"TXXX=LOOPEND={round(loop_end * scale)}"]
        subprocess.run(cmd + [wav, mp3], check=True, capture_output=True)
        with open(mp3, "rb") as f:
            return f.read()


@converter("adx-mp3", ["*.adx"], version=2)
def adx(rel: str, data: bytes):
    """ADX stream: re-encoded as MP3 under the same name."""
    if not is_adx(data):
        return Pending("not a type 3 ADX stream")
    return Converted(adx_to_mp3(data))


@converter("afs-audio", ["slbgm_*.afs"], version=2)
def afs_audio(rel: str, data: bytes):
    """AFS archive of ADX streams: every entry re-encoded as MP3."""
    if data[:4] != b"AFS\0":
        return Pending("not an AFS archive")
    count = struct.unpack_from("<I", data, 4)[0]
    entries = [struct.unpack_from("<II", data, 8 + 8 * i) for i in range(count)]
    dir_offset, dir_size = struct.unpack_from("<II", data, 8 + 8 * count)
    bodies = []
    for offset, size in entries:
        body = data[offset:offset + size]
        bodies.append(adx_to_mp3(body) if is_adx(body) else body)

    header_size = entries[0][0] if entries else AFS_ALIGN
    out = bytearray(data[:header_size])
    table = []
    for body in bodies:
        table.append((len(out), len(body)))
        out += body
        out += bytes(-len(out) % AFS_ALIGN)
    if dir_offset:
        directory = bytearray(data[dir_offset:dir_offset + dir_size])
        # Each 0x30-byte record ends with the entry's size.
        for i, (_, size) in enumerate(table):
            if i * 0x30 + 0x30 <= len(directory):
                struct.pack_into("<I", directory, i * 0x30 + 0x2C, size)
        dir_offset = len(out)
        out += directory
        out += bytes(-len(out) % AFS_ALIGN)
    for i, (offset, size) in enumerate(table):
        struct.pack_into("<II", out, 8 + 8 * i, offset, size)
    struct.pack_into("<II", out, 8 + 8 * count, dir_offset, dir_size)
    return Converted(bytes(out))
