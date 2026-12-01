/* MusyX samples for the PSP's sceSas: GameCube DSP ADPCM decoded, resampled
 * to a lower rate, and encoded as VAG (PSX ADPCM), whose loops sceSas plays
 * from frame flags.
 *
 * VAG frames hold 28 samples, so a loop has to start and end on a frame: the
 * sound is padded with silence in front until the loop starts on a frame, and
 * the loop body is repeated until it fills whole frames (or, when that would
 * take too much memory, resampled to the nearest whole number of frames).
 *
 *   int musyx_convert(const unsigned char *adpcm, int samples, const short coef[16],
 *                     int src_rate, int dst_rate, int loop_start, int loop_length,
 *                     unsigned char *out, int out_capacity, int result[3]);
 *
 * returns the VAG bytes written (-1: out too small) and stores the VAG's
 * sample count (frames * 28), loop start and loop length in result. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FRAME 28
#define UNROLL_LIMIT 16384
#define TAPS 24 /* resampler half width, in output samples */

static short clamp16(long v) {
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (short)v;
}

static void decode_dsp_adpcm(const unsigned char *in, int n, const short *coef, float *out) {
    long h1 = 0, h2 = 0;
    int i;
    for (i = 0; i < n; i++) {
        const unsigned char *frame = in + (i / 14) * 8;
        int j = i % 14, header = frame[0];
        int nib = (frame[1 + j / 2] >> ((j & 1) ? 0 : 4)) & 15;
        int pred = (header >> 4) & 7;
        long scale = 1L << (header & 15);
        long v;
        if (nib >= 8) {
            nib -= 16;
        }
        v = ((nib * scale) << 11) + 1024 + coef[pred * 2] * h1 + coef[pred * 2 + 1] * h2;
        v >>= 11;
        v = clamp16(v);
        h2 = h1;
        h1 = v;
        out[i] = (float)v;
    }
}

/* Band-limited resampling (Blackman-windowed sinc) of in[0..n) to *out_n samples. */
static float *resample(const float *in, int n, double ratio, int *out_n) {
    int m = (int)floor(n / ratio + 0.5), i, k;
    double cutoff = ratio > 1.0 ? 0.92 / ratio : 0.92;
    float *out = malloc(sizeof(float) * (m > 0 ? m : 1));
    int half = (int)ceil(TAPS * (ratio > 1.0 ? ratio : 1.0));
    for (i = 0; i < m; i++) {
        double center = i * ratio, sum = 0.0, wsum = 0.0;
        int first = (int)floor(center) - half, last = (int)floor(center) + half;
        for (k = first; k <= last; k++) {
            double x = k - center, s, w;
            if (k < 0 || k >= n) {
                continue;
            }
            s = x == 0.0 ? 1.0 : sin(M_PI * x * cutoff) / (M_PI * x * cutoff);
            w = 0.42 + 0.5 * cos(M_PI * x / (half + 1)) + 0.08 * cos(2 * M_PI * x / (half + 1));
            sum += in[k] * s * w;
            wsum += s * w;
        }
        out[i] = (float)(wsum != 0.0 ? sum / wsum : 0.0);
    }
    *out_n = m;
    return out;
}

static int gcd(int a, int b) {
    while (b) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static const int vag_filter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

/* One 28-sample frame; *h1, *h2 carry the decoder's history. */
static void encode_frame(const float *pcm, unsigned char *out, int flags, int *h1, int *h2) {
    int best_f = 0, best_s = 0, f, s, i;
    double best_err = 1e300;
    for (f = 0; f < 5; f++) {
        for (s = 0; s <= 12; s++) {
            int a = *h1, b = *h2;
            double err = 0.0;
            for (i = 0; i < FRAME; i++) {
                double target = pcm[i];
                int pred = (a * vag_filter[f][0] + b * vag_filter[f][1] + 32) >> 6;
                long q = lround((target - pred) * (1 << s) / 4096.0);
                int v;
                if (q > 7) q = 7;
                if (q < -8) q = -8;
                v = clamp16(((q << 12) >> s) + pred);
                err += (target - v) * (target - v);
                b = a;
                a = v;
                if (err >= best_err) {
                    break;
                }
            }
            if (err < best_err) {
                best_err = err;
                best_f = f;
                best_s = s;
            }
        }
    }
    out[0] = (unsigned char)(best_f << 4 | best_s);
    out[1] = (unsigned char)flags;
    memset(out + 2, 0, 14);
    for (i = 0; i < FRAME; i++) {
        int pred = (*h1 * vag_filter[best_f][0] + *h2 * vag_filter[best_f][1] + 32) >> 6;
        long q = lround((pcm[i] - pred) * (1 << best_s) / 4096.0);
        int v;
        if (q > 7) q = 7;
        if (q < -8) q = -8;
        v = clamp16(((q << 12) >> best_s) + pred);
        *h2 = *h1;
        *h1 = v;
        out[2 + i / 2] |= (unsigned char)((q & 15) << ((i & 1) ? 4 : 0));
    }
}

int musyx_convert(const unsigned char *adpcm, int samples, const short coef[16], int src_rate, int dst_rate,
                  int loop_start, int loop_length, unsigned char *out, int out_capacity, int result[3]) {
    float *pcm = malloc(sizeof(float) * (samples > 0 ? samples : 1)), *res, *final;
    int n, i, total, pad = 0, ls = 0, ll = 0, frames, h1 = 0, h2 = 0, bytes;
    double ratio = (double)src_rate / dst_rate;
    decode_dsp_adpcm(adpcm, samples, coef, pcm);
    if (dst_rate < src_rate) {
        res = resample(pcm, samples, ratio, &n);
        free(pcm);
    } else {
        res = pcm;
        n = samples;
        ratio = 1.0;
    }
    if (loop_length > 0) {
        float *body;
        int body_n, k;
        ls = (int)floor(loop_start / ratio + 0.5);
        ll = (int)floor(loop_length / ratio + 0.5);
        if (ll < 1) ll = 1;
        if (ls > n) ls = n;
        if (ls + ll > n) ll = n - ls > 0 ? n - ls : 1;
        pad = (FRAME - ls % FRAME) % FRAME;
        k = FRAME / gcd(ll, FRAME);
        if ((long)k * ll <= UNROLL_LIMIT) {
            body_n = k * ll;
            body = malloc(sizeof(float) * body_n);
            for (i = 0; i < body_n; i++) {
                int src = ls + i % ll;
                body[i] = src < n ? res[src] : 0.0f;
            }
        } else {
            body_n = ((ll + FRAME / 2) / FRAME) * FRAME;
            body = malloc(sizeof(float) * body_n);
            for (i = 0; i < body_n; i++) {
                double x = (double)i * ll / body_n;
                int a = (int)x;
                double t = x - a;
                float va = ls + a < n ? res[ls + a] : 0.0f;
                float vb = ls + (a + 1) % ll < n ? res[ls + (a + 1) % ll] : va;
                body[i] = (float)(va + (vb - va) * t);
            }
        }
        total = pad + ls + body_n;
        final = calloc(total, sizeof(float));
        memcpy(final + pad, res, sizeof(float) * ls);
        memcpy(final + pad + ls, body, sizeof(float) * body_n);
        free(body);
        ls += pad;
        ll = body_n;
    } else {
        total = ((n + FRAME - 1) / FRAME) * FRAME;
        if (total == 0) total = FRAME;
        final = calloc(total, sizeof(float));
        memcpy(final, res, sizeof(float) * n);
    }
    free(res);
    frames = total / FRAME;
    bytes = frames * 16;
    if (bytes > out_capacity) {
        free(final);
        return -1;
    }
    for (i = 0; i < frames; i++) {
        int flags = 0;
        if (loop_length > 0) {
            int first = ls / FRAME, last = (ls + ll) / FRAME - 1;
            if (i == first) flags = 6;
            else if (i > first && i < last) flags = 2;
            if (i == last) flags = (i == first) ? 7 : 3;
        } else if (i == frames - 1) {
            flags = 1;
        }
        encode_frame(final + i * FRAME, out + i * 16, flags, &h1, &h2);
    }
    free(final);
    result[0] = frames * FRAME;
    result[1] = ls;
    result[2] = ll;
    return bytes;
}
