// CodeWarrior C++ runtime and MSL internals the game calls or reads by name.
// The game's hand-written static initializers and array copies call these;
// GCC's own runtime has no equivalents under these names.

#include <string.h>

#include "types.h"
#include "pso/system/CxxRuntime.h"

extern "C" {

void __construct_array(void *block, ObjectConstructor ctor, ObjectDestructor dtor, size_t size, size_t n) {
    char *p = (char *)block;
    size_t i;
    (void)dtor;
    for (i = 0; i < n; i++, p += size) {
        ctor(p);
    }
}

void __destroy_arr(void *block, ObjectDestructor dtor, size_t size, size_t n) {
    char *p = (char *)block + size * n;
    while (n-- > 0) {
        p -= size;
        dtor(p, -1);
    }
}

void *__copy(void *to, void *from, size_t size) {
    if (to != NULL && size != 0) {
        memcpy(to, from, size);
    }
    return to;
}

// Float to unsigned conversion, saturating like the PowerPC runtime.
u32 __cvt_fp2unsigned(f64 d) {
    if (!(d > 0.0)) {
        return 0;
    }
    if (d >= 4294967296.0) {
        return 0xFFFFFFFF;
    }
    return (u32)d;
}

// MSL's quiet NaN, read as a float.
extern const u32 __float_nan[1] = {0x7FFFFFFF};

// MSL's character classes for the C locale (ctype_api.h's bits).
enum {
    CT_CONTROL = 0x01,
    CT_MOTION = 0x02,
    CT_SPACE = 0x04,
    CT_PUNCT = 0x08,
    CT_DIGIT = 0x10,
    CT_HEX = 0x20,
    CT_LOWER = 0x40,
    CT_UPPER = 0x80,
};

unsigned char __ctype_map[256];
unsigned char __upper_map[256];
unsigned char __lower_map[256];

__attribute__((constructor)) static void init_ctype_maps() {
    for (int c = 0; c < 256; c++) {
        unsigned char m = 0;
        if (c < 0x20 || c == 0x7F) {
            m |= CT_CONTROL;
        }
        if (c >= '\t' && c <= '\r') {
            m |= CT_MOTION;
        }
        if (c == ' ') {
            m |= CT_SPACE;
        }
        if (c > ' ' && c < 0x7F && !(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z')) {
            m |= CT_PUNCT;
        }
        if (c >= '0' && c <= '9') {
            m |= CT_DIGIT | CT_HEX;
        }
        if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            m |= CT_HEX;
        }
        if (c >= 'a' && c <= 'z') {
            m |= CT_LOWER;
        }
        if (c >= 'A' && c <= 'Z') {
            m |= CT_UPPER;
        }
        __ctype_map[c] = m;
        __upper_map[c] = (c >= 'a' && c <= 'z') ? (unsigned char)(c - 'a' + 'A') : (unsigned char)c;
        __lower_map[c] = (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : (unsigned char)c;
    }
}

int ansi_fp_abs(int x) { return x < 0 ? -x : x; }

}

// Texture names a GVM gives its entries, in a fixed pool: the same few hundred
// names come back on every load, so equal names share one copy.
extern "C" const char *psp_intern_texture_name(const char *name) {
    static char pool[16 * 1024];
    static size_t used;
    size_t n = strnlen(name, 28);
    char *p = pool;
    while (p < pool + used) {
        size_t len = strlen(p);
        if (len == n && memcmp(p, name, n) == 0) {
            return p;
        }
        p += len + 1;
    }
    if (used + n + 1 > sizeof(pool)) {
        psp_unimplemented("psp_intern_texture_name: pool full");
        return NULL;  // the caller keeps the name it had
    }
    memcpy(pool + used, name, n);
    pool[used + n] = 0;
    p = pool + used;
    used += n + 1;
    return p;
}
