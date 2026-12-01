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
from .containers import rebuild_afs

RATE = 44100
BITRATE = 128
FRAME_SAMPLES = 1152
ENCODER_DELAY = 576  # LAME's, for MPEG-1 Layer III
DECODER_DELAY = 529  # a standard Layer III decoder's (528 + 1)
RESTART_FRAMES = 3   # frames decoded before a loop start: reservoir (<= 511 bytes) and overlap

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


@converter("afs-audio", ["slbgm_*.afs"], version=4)
def afs_audio(rel: str, data: bytes):
    """AFS archive of ADX streams: every entry re-encoded as MP3."""
    converted = rebuild_afs(data, lambda name, body: adx_to_mp3(body) if is_adx(body) else None)
    if converted is None:
        return Pending("AFS archive without ADX streams")
    return Converted(converted)


# Stream containers (*.acx: start_bgm_stream's bass, map1, map2 and quest):
# u32 0, u32 count, {u32 offset, u32 size} per entry, big-endian, each entry
# an ADX stream. On the PSP: the same table little-endian, each entry the
# stream's MP3 on a 2048-byte boundary (psp_adxt_start_container plays it from
# the disc).

ACX_ALIGN = 2048


def convert_acx(data: bytes) -> bytes:
    zero, count = struct.unpack_from(">II", data, 0)
    if zero != 0 or not 0 < count < 256 or 8 + 8 * count > len(data):
        raise ValueError("not a stream container")
    entries = [struct.unpack_from(">II", data, 8 + 8 * i) for i in range(count)]
    streams = []
    for off, size in entries:
        body = data[off:off + size]
        if not is_adx(body):
            raise ValueError(f"entry at {off:#x} is not a type 3 ADX stream")
        streams.append(adx_to_mp3(body))
    table = bytearray(struct.pack("<II", 0, count))
    pos = (8 + 8 * count + ACX_ALIGN - 1) // ACX_ALIGN * ACX_ALIGN
    body = bytearray()
    for mp3 in streams:
        table += struct.pack("<II", pos + len(body), len(mp3))
        body += mp3 + bytes(-len(mp3) % ACX_ALIGN)
    return bytes(table) + bytes(pos - len(table)) + bytes(body)


@converter("acx-mp3", ["*.acx"], version=1)
def acx(rel: str, data: bytes):
    """Stream containers: every ADX entry re-encoded as MP3, little-endian table."""
    try:
        return Converted(convert_acx(data))
    except (ValueError, struct.error) as e:
        return Pending(f"stream container: {e}")
