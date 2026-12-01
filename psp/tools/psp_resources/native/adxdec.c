/* Decodes a CRI ADX stream (type 3, unencrypted) to a 16-bit PCM WAV file, the way the game's own decoder does
 * (src/pso/audio/AdxDecode4.cpp, AdxHeader.cpp calc_adx_predictor_coeffs).
 *
 * Usage: adxdec [--stereo] in.adx out.wav   (--stereo: a mono stream on both channels)
 * Prints "channels rate samples loop_flag loop_start loop_end" on stdout. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned be16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static unsigned long be32(const unsigned char *p) {
    return (unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 | (unsigned long)p[2] << 8 | p[3];
}

static int clip16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

int main(int argc, char **argv) {
    FILE *f;
    unsigned char *buf;
    long size;
    unsigned data, block, channels, rate, cutoff, version;
    unsigned long samples, done = 0;
    unsigned long loop_flag = 0, loop_start = 0, loop_end = 0;
    double c, a, b, x;
    int k0, k1;
    int hist[8][2] = {{0}};
    int16_t *out;
    long pos;

    int stereo = 0;
    unsigned out_channels;

    if (argc == 4 && strcmp(argv[1], "--stereo") == 0) {
        stereo = 1;
        argv++;
        argc--;
    }
    if (argc != 3) {
        fprintf(stderr, "usage: adxdec [--stereo] in.adx out.wav\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(size);
    if (fread(buf, 1, size, f) != (size_t)size) {
        fprintf(stderr, "%s: short read\n", argv[1]);
        return 1;
    }
    fclose(f);

    if (size < 0x20 || be16(buf) != 0x8000 || buf[4] != 3) {
        fprintf(stderr, "%s: not a type 3 ADX stream\n", argv[1]);
        return 1;
    }
    data = be16(buf + 2) + 4;
    block = buf[5];
    channels = buf[7];
    rate = be32(buf + 8);
    samples = be32(buf + 12);
    cutoff = be16(buf + 16);
    version = buf[18];
    if (block != 18 || buf[6] != 4 || channels < 1 || channels > 8 || buf[19] != 0) {
        fprintf(stderr, "%s: unsupported ADX layout (block %u, bits %u, channels %u, flags %u)\n", argv[1], block,
                buf[6], channels, buf[19]);
        return 1;
    }
    if (version == 3 && data >= 0x2C) {
        loop_flag = be32(buf + 0x18);
        loop_start = be32(buf + 0x1C);
        loop_end = be32(buf + 0x24);
    } else if (version == 4 && data >= 0x38) {
        loop_flag = be32(buf + 0x24);
        loop_start = be32(buf + 0x28);
        loop_end = be32(buf + 0x30);
    }

    c = cos(2.0 * M_PI * cutoff / rate);
    a = sqrt(2.0) - c;
    b = sqrt(2.0) - 1.0;
    x = (a - sqrt((a + b) * (a - b))) / b;
    k0 = (int16_t)(4096.0 * (2.0 * x));
    k1 = (int16_t)(4096.0 * (-x * x));

    out = malloc(samples * channels * sizeof(int16_t));
    pos = data;
    while (done < samples && pos + (long)(block * channels) <= size) {
        unsigned ch;
        int n = 32;
        if (samples - done < 32) {
            n = (int)(samples - done);
        }
        for (ch = 0; ch < channels; ch++) {
            const unsigned char *frame = buf + pos + ch * block;
            unsigned word = be16(frame);
            int scale, i;
            if (word & 0x8000) {
                goto end; /* end-of-stream frame */
            }
            scale = (int)(word & 0x1FFF) + 1;
            for (i = 0; i < n; i++) {
                int byte = (signed char)frame[2 + i / 2];
                int nibble = (i & 1) ? ((byte & 0xF) ^ 8) - 8 : byte >> 4;
                int v = clip16(nibble * scale + ((k0 * hist[ch][0] + k1 * hist[ch][1]) >> 12));
                hist[ch][1] = hist[ch][0];
                hist[ch][0] = v;
                out[(done + i) * channels + ch] = (int16_t)v;
            }
        }
        done += n;
        pos += block * channels;
    }
end:
    /* A canonical 44-byte WAV header, then little-endian PCM regardless of the host. */
    f = fopen(argv[2], "wb");
    if (!f) {
        perror(argv[2]);
        return 1;
    }
    out_channels = (stereo && channels == 1) ? 2 : channels;
    {
        unsigned long bytes = done * out_channels * 2;
        unsigned char h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0};
        unsigned long fields[][2] = {{4, bytes + 36}, {24, rate}, {28, rate * out_channels * 2}, {40, bytes}};
        unsigned i, k;
        h[22] = (unsigned char)out_channels;
        h[32] = (unsigned char)(out_channels * 2);
        h[34] = 16;
        h[36] = 'd';
        h[37] = 'a';
        h[38] = 't';
        h[39] = 'a';
        for (i = 0; i < 4; i++) {
            for (k = 0; k < 4; k++) {
                h[fields[i][0] + k] = (unsigned char)(fields[i][1] >> (8 * k));
            }
        }
        fwrite(h, 1, sizeof(h), f);
    }
    {
        unsigned long i;
        for (i = 0; i < done * channels; i++) {
            unsigned char le[2] = {(unsigned char)(out[i] & 0xFF), (unsigned char)((uint16_t)out[i] >> 8)};
            fwrite(le, 1, 2, f);
            if (out_channels != channels) {
                fwrite(le, 1, 2, f);
            }
        }
    }
    fclose(f);
    printf("%u %u %lu %lu %lu %lu\n", channels, rate, done, loop_flag, loop_start, loop_end);
    return 0;
}
