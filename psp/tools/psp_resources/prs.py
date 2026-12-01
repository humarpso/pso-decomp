"""Sega PRS compression, as the game's decompressor (src/pso/system/prs.h)
reads it.

The stream is a sequence of commands, each introduced by control bits read
least-significant first from control bytes that sit in the stream where the
decoder runs out of bits:

  1            literal: the next byte
  0 0 b1 b0    short copy: 2-5 bytes (b1 b0 + 2) from offset byte - 256
  0 1 w16      long copy: w = little-endian 16-bit word; offset (w >> 3) - 8192;
               length (w & 7) + 2 for 3-9, or (w & 7) == 0 and a byte: length - 1
  0 1 00 00    end of stream
"""

from __future__ import annotations

SHORT_WINDOW = 0x100
LONG_WINDOW = 0x1FFF  # (w >> 3) - 8192 reaches -8192, but 0 offset bits mean the end marker
MAX_LENGTH = 0x100
CHAIN_LIMIT = 48


def decompress(data: bytes, max_output_size: int = 64 << 20) -> bytes:
    out = bytearray()
    pos = 0
    ctrl = 0
    bits = 0
    n = len(data)

    while True:
        if bits == 0:
            ctrl = data[pos]
            pos += 1
            bits = 8
        bit = ctrl & 1
        ctrl >>= 1
        bits -= 1
        if bit:
            out.append(data[pos])
            pos += 1
            continue
        if bits == 0:
            ctrl = data[pos]
            pos += 1
            bits = 8
        bit = ctrl & 1
        ctrl >>= 1
        bits -= 1
        if bit:
            w = data[pos] | (data[pos + 1] << 8)
            pos += 2
            if w == 0:
                break
            offset = (w >> 3) - 0x2000
            amount = w & 7
            if amount == 0:
                amount = data[pos] + 1
                pos += 1
            else:
                amount += 2
        else:
            amount = 0
            for _ in range(2):
                if bits == 0:
                    ctrl = data[pos]
                    pos += 1
                    bits = 8
                amount = (amount << 1) | (ctrl & 1)
                ctrl >>= 1
                bits -= 1
            amount += 2
            offset = data[pos] - 0x100
            pos += 1
        start = len(out) + offset
        if start < 0 or len(out) + amount > max_output_size:
            raise ValueError("invalid PRS back-reference")
        for i in range(amount):
            out.append(out[start + i])
        if pos > n:
            raise ValueError("truncated PRS stream")
    return bytes(out)


class _Writer:
    """Places control bytes where the decoder will look for them."""

    def __init__(self) -> None:
        self.out = bytearray()
        self.ctrl_pos = -1
        self.ctrl_bits = 8

    def bit(self, b: int) -> None:
        if self.ctrl_bits == 8:
            self.ctrl_pos = len(self.out)
            self.out.append(0)
            self.ctrl_bits = 0
        if b:
            self.out[self.ctrl_pos] |= 1 << self.ctrl_bits
        self.ctrl_bits += 1

    def byte(self, b: int) -> None:
        self.out.append(b)


def compress(data: bytes) -> bytes:
    """Greedy LZ77 over hash chains (3-byte prefixes for long matches, the
    latest 2-byte prefix for short ones) with one step of lazy matching."""
    n = len(data)
    w = _Writer()
    heads3: dict[int, int] = {}
    heads2: dict[int, int] = {}
    prev = [-1] * n
    inserted = 0

    def insert_upto(end: int) -> None:
        nonlocal inserted
        end = min(end, n - 1)
        while inserted < end:
            i = inserted
            heads2[data[i] | (data[i + 1] << 8)] = i
            if i + 2 < n:
                key = data[i] | (data[i + 1] << 8) | (data[i + 2] << 16)
                prev[i] = heads3.get(key, -1)
                heads3[key] = i
            inserted += 1

    def find(i: int) -> tuple[int, int]:
        """(length, distance) of the best earlier match at i; positions before i are indexed."""
        limit = min(MAX_LENGTH, n - i)
        if limit < 2:
            return 0, 0
        best_len, best_off = 0, 0
        if limit >= 3:
            j = heads3.get(data[i] | (data[i + 1] << 8) | (data[i + 2] << 16), -1)
            chain = 0
            while j >= 0 and i - j <= LONG_WINDOW and chain < CHAIN_LIMIT:
                length = 3
                while length < limit and data[j + length] == data[i + length]:
                    length += 1
                if length > best_len:
                    best_len, best_off = length, i - j
                    if length == limit:
                        break
                j = prev[j]
                chain += 1
        if best_len < 3:
            j = heads2.get(data[i] | (data[i + 1] << 8), -1)
            if j >= 0 and i - j <= SHORT_WINDOW:
                return 2, i - j
            return 0, 0
        return best_len, best_off

    i = 0
    while i < n:
        insert_upto(i)
        length, off = find(i)
        if 3 <= length < MAX_LENGTH and i + 1 < n:
            insert_upto(i + 1)
            if find(i + 1)[0] > length + 1:
                w.bit(1)
                w.byte(data[i])
                i += 1
                continue
        if 2 <= length <= 5 and off <= SHORT_WINDOW:
            v = length - 2
            w.bit(0)
            w.bit(0)
            w.bit(v >> 1)
            w.bit(v & 1)
            w.byte(0x100 - off)
        elif length >= 3:
            word = (0x2000 - off) << 3
            if length <= 9:
                word |= length - 2
            w.bit(0)
            w.bit(1)
            w.byte(word & 0xFF)
            w.byte(word >> 8)
            if length > 9:
                w.byte(length - 1)
        else:
            w.bit(1)
            w.byte(data[i])
            length = 1
        i += length

    w.bit(0)
    w.bit(1)
    w.byte(0)
    w.byte(0)
    return bytes(w.out)
