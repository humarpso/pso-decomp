#include "types.h"
#include <string.h>
#include "pso/system/memory.h"
#include "pso/system/prs.h"

u8 PrsReader::prs_read_control_bit() {
    s32 bit;
    if (--bits_left == 0) {
        control_bits = prs_read_src_byte();
        bits_left = 8;
    }
    bit = control_bits;
    control_bits = bit >> 1;
    return bit & 1;
}

PrsReader::~PrsReader() {}

PrsReader::PrsReader() {
    src = NULL;
    dst_begin = NULL;
    dst_history = NULL;
    bits_left = 1;
}

u8 PrsReader::prs_read_src_byte() {
    return *src++;
}

void PrsDecoder::prs_release_window() {
    window = NULL;
}

#pragma push
#pragma opt_lifetimes off
s32 PrsDecoder::prs_decompress(u8 *out, u8 *in, s32 user_data) {
    s32 n;
    s32 off;
    u32 size;
    u8 *p;
    u32 hi;
    u8 a;
    n = 0;
    src = src_begin = in;
    dst = out;
    dst_begin = out;
    dst_history = out;
    this->user_data = user_data;
    window = prs_output_window;
    for (;;) {
        if (error != 0) break;
        while (prs_read_control_bit()) {
            p = prs_next_output_byte();
            *p = prs_read_src_byte();
            n++;
        }
        if (prs_read_control_bit()) {
            size = prs_read_src_byte();
            hi = prs_read_src_byte();
            if ((hi | size) == 0) break;
            off = (s32)(hi << 5) + (s32)(size >> 3) - 0x2000;
            size &= 7;
            if (size != 0) {
                size += 2;
            } else {
                size = prs_read_src_byte() + 1;
            }
        } else {
            a = prs_read_control_bit();
            size = (a << 1) + prs_read_control_bit() + 2;
            off = prs_read_src_byte() - 256;
        }
        off += n;
        while (size-- != 0) {
            p = prs_next_output_byte();
            *p = prs_read_byte_at(off);
            n++;
            off++;
        }
    }
    if (error != 0) {
        prs_release_window();
        return -1;
    }
    size = n;
    if (window_len != 0) {
        memmove(dst + (n - window_len), window, window_len);
        window_len = 0;
    }
    prs_release_window();
    return size;
}
#pragma pop

u8 PrsDecoder::prs_read_byte_at(u32 offset) {
    u32 window_offset;
    if (flushed > offset) {
        return dst_history[offset];
    }
    window_offset = offset - flushed;
    if (window_offset >= window_len) {
        error = 1;
        return 0;
    }
    return window[window_offset];
}

u8 *PrsDecoder::prs_next_output_byte() {
    if (window_len >= 0x17FF) {
        window_len = 0;
        memmove(dst + flushed, window, 0x17FF);
        flushed += 0x17FF;
    }
    u8 *p = window + window_len;
    window_len++;
    return p;
}

PrsDecoder::~PrsDecoder() {}

PrsDecoder::PrsDecoder() {
    window = NULL;
    src_begin = NULL;
    dst = NULL;
    window_len = 0;
    reserved = 0;
    flushed = 0;
    user_data = 0;
    error = 0;
}

#ifdef __PSP__
// The size PRS data at src decompresses to, without decompressing it: lets
// the PSP allocate what a file needs instead of the GameCube's fixed 1-2 MB
// scratch buffers (PrsTextureLoad.cpp).
u32 psp_prs_decompressed_size(const void *data) {
    const u8 *src = (const u8 *)data;
    u32 n = 0;
    u32 bits = 0;
    s32 left = 0;
    for (;;) {
        u32 bit;
        u32 size;
        // literal run
        for (;;) {
            if (left == 0) { bits = *src++; left = 8; }
            bit = bits & 1; bits >>= 1; left--;
            if (!bit) break;
            src++;
            n++;
        }
        if (left == 0) { bits = *src++; left = 8; }
        bit = bits & 1; bits >>= 1; left--;
        if (bit) {
            u32 lo = src[0];
            u32 hi = src[1];
            src += 2;
            if ((hi | lo) == 0) break;
            size = lo & 7;
            size = size != 0 ? size + 2 : (u32)(*src++) + 1;
        } else {
            u32 a, b;
            if (left == 0) { bits = *src++; left = 8; }
            a = bits & 1; bits >>= 1; left--;
            if (left == 0) { bits = *src++; left = 8; }
            b = bits & 1; bits >>= 1; left--;
            size = (a << 1) + b + 2;
            src++;
        }
        n += size;
    }
    return n;
}
#endif
