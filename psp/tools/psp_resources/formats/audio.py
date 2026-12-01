"""Streamed audio: CRI ADX to MP3 for the PSP's hardware decoder (sceMp3),
played by psp/src/audio/mp3_stream.cpp in place of CRI's ADX player.

The MP3 keeps the ADX's file name (the game opens audio by the names it has),
so a .adx file on the UMD holds MPEG audio.

Every stream becomes MPEG-1 Layer III at 44.1 kHz, stereo (a mono stream on
both channels), 128 kbit/s constant bit rate: the PSP mixes several streams
only on its 44.1 kHz output channels (it has one resampling channel), and a
fixed layout keeps the player simple.

The file is an ID3v2.3 tag followed by the MPEG frames, without LAME's Info
frame. The tag holds Latin-1 TXXX frames with what a player needs to be
sample-exact, as decimal numbers:

  SAMPLES      samples of audio in the stream
  SKIP         samples to drop at the start of decoding: LAME's encoder delay
               (576) plus the decoder's (529)
  BYTES        bytes of MPEG frames after the tag (anything after is padding)
  LOOPSTART    loop start and end, in samples of audio (only when the stream
  LOOPEND      loops); playback continues at LOOPSTART after LOOPEND
  LOOPOFFSET   where to restart decoding for the loop: the byte offset (from
               the first frame) of a frame early enough that the decoder's bit
               reservoir and overlap are filled again by the loop start
  LOOPDISCARD  samples to drop after restarting at LOOPOFFSET to reach
               LOOPSTART exactly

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

RATE = 44100
BITRATE = 128
FRAME_SAMPLES = 1152
ENCODER_DELAY = 576  # LAME's, for MPEG-1 Layer III
DECODER_DELAY = 529  # a standard Layer III decoder's (528 + 1)
RESTART_FRAMES = 3   # frames decoded before a loop start: reservoir (<= 511 bytes) and overlap
AFS_ALIGN = 0x800

_BITRATES = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0]
_RATES = [44100, 48000, 32000, 0]


def is_adx(data: bytes) -> bool:
    if len(data) < 0x20 or data[0] != 0x80 or data[1] != 0x00 or data[4] != 3:
        return False
    copyright = struct.unpack_from(">H", data, 2)[0]
    return data[copyright - 2:copyright + 4] == b"(c)CRI"


def mpeg_frames(data: bytes) -> list[int]:
    """Offsets of the MPEG-1 Layer III frames in data, which must be nothing else."""
    offsets = []
    pos = 0
    while pos + 4 <= len(data):
        h = struct.unpack_from(">I", data, pos)[0]
        if h >> 21 != 0x7FF or (h >> 19) & 3 != 3 or (h >> 17) & 3 != 1:
            raise ValueError(f"no MPEG-1 Layer III frame at byte {pos}")
        bitrate = _BITRATES[(h >> 12) & 15] * 1000
        rate = _RATES[(h >> 10) & 3]
        if not bitrate or not rate:
            raise ValueError(f"bad frame header at byte {pos}")
        offsets.append(pos)
        pos += 144 * bitrate // rate + ((h >> 9) & 1)
    if pos != len(data):
        raise ValueError("trailing bytes after the last frame")
    return offsets


def id3_tag(fields: dict[str, int]) -> bytes:
    """An ID3v2.3 tag of Latin-1 TXXX frames."""
    body = b""
    for name, value in fields.items():
        payload = b"\0" + name.encode("latin-1") + b"\0" + str(value).encode("latin-1")
        body += b"TXXX" + struct.pack(">I", len(payload)) + b"\0\0" + payload
    size = len(body)
    syncsafe = bytes([(size >> 21) & 0x7F, (size >> 14) & 0x7F, (size >> 7) & 0x7F, size & 0x7F])
    return b"ID3\x03\x00\x00" + syncsafe + body


def adx_to_mp3(data: bytes) -> bytes:
    with tempfile.TemporaryDirectory(prefix="psp_resources_") as tmp:
        adx = os.path.join(tmp, "in.adx")
        wav = os.path.join(tmp, "in.wav")
        mp3 = os.path.join(tmp, "out.mp3")
        with open(adx, "wb") as f:
            f.write(data)
        info = subprocess.run([tool("adxdec"), "--stereo", adx, wav], check=True, capture_output=True,
                              text=True).stdout
        channels, rate, samples, loop_flag, loop_start, loop_end = map(int, info.split())
        cmd = ["lame", "--quiet", "--nohist", "-t", "-m", "j", "--cbr", "-b", str(BITRATE)]
        if rate != RATE:
            cmd += ["--resample", f"{RATE / 1000:g}"]
        subprocess.run(cmd + [wav, mp3], check=True, capture_output=True)
        with open(mp3, "rb") as f:
            frames_data = f.read()

    frames = mpeg_frames(frames_data)
    scale = RATE / rate
    out_samples = round(samples * scale)
    skip = ENCODER_DELAY + DECODER_DELAY
    if len(frames) * FRAME_SAMPLES < skip + out_samples - DECODER_DELAY:
        raise ValueError("fewer MPEG frames than samples")
    fields = {"SAMPLES": out_samples, "SKIP": skip, "BYTES": len(frames_data)}
    if loop_flag and loop_end > loop_start:
        start = round(loop_start * scale)
        end = min(round(loop_end * scale), out_samples)
        target = start + skip  # the loop start as a sample of decoder output
        restart = max(0, target // FRAME_SAMPLES - RESTART_FRAMES)
        fields.update({"LOOPSTART": start, "LOOPEND": end, "LOOPOFFSET": frames[restart],
                       "LOOPDISCARD": target - restart * FRAME_SAMPLES})
    return id3_tag(fields) + frames_data


@converter("adx-mp3", ["*.adx"], version=3)
def adx(rel: str, data: bytes):
    """ADX stream: re-encoded as MP3 under the same name."""
    if not is_adx(data):
        return Pending("not a type 3 ADX stream")
    return Converted(adx_to_mp3(data))


@converter("afs-audio", ["slbgm_*.afs"], version=3)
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
