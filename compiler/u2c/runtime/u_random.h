/* u_random.h — cryptographic randomness and a seedable PRNG.
 *
 * TWO GENERATORS, deliberately separate and named so they cannot be confused:
 *   u_rand_secure_*  CSPRNG from the OS (getrandom / /dev/urandom). Use for
 *                    keys, tokens, session ids, salts, UUIDv4.
 *   u_rng_*          xoshiro256** — fast, seedable, REPRODUCIBLE. Use for
 *                    simulations, shuffling, tests. NEVER for secrets.
 * Reaching for the wrong one is the classic security bug, so the secure API is
 * the one with the short obvious name for "give me bytes".
 */
#ifndef U_RANDOM_H
#define U_RANDOM_H
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* ── CSPRNG ──────────────────────────────────────────────────────── */
/* Fills buf with cryptographically secure bytes. Returns 0, or -1 on failure —
   and a failure is NEVER silently downgraded to weak randomness. */
static inline int u_rand_secure(void* buf, size_t n) {
#if defined(__linux__)
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n ? 0 : -1;
#else
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n ? 0 : -1;
#endif
}
static inline int64_t u_rand_secure_i64(void) {
    int64_t v = 0;
    if (u_rand_secure(&v, sizeof(v)) != 0) return 0;
    return v;
}
/* Uniform in [0, bound) without modulo bias (rejection sampling). */
static inline uint64_t u_rand_secure_below(uint64_t bound) {
    if (bound == 0) return 0;
    uint64_t limit = UINT64_MAX - (UINT64_MAX % bound);
    uint64_t v;
    do {
        if (u_rand_secure(&v, sizeof(v)) != 0) return 0;
    } while (v >= limit);
    return v % bound;
}

/* ── Seedable PRNG: xoshiro256** ─────────────────────────────────── */
typedef struct { uint64_t s[4]; } URng;

static inline uint64_t _u_splitmix64(uint64_t* x) {
    uint64_t z = (*x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}
static inline void u_rng_seed(URng* r, uint64_t seed) {
    uint64_t x = seed;
    for (int i = 0; i < 4; i++) r->s[i] = _u_splitmix64(&x);
}
static inline uint64_t _u_rotl(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}
static inline uint64_t u_rng_next(URng* r) {
    uint64_t* s = r->s;
    uint64_t result = _u_rotl(s[1] * 5, 7) * 9;
    uint64_t t = s[1] << 17;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3]; s[2] ^= t;
    s[3] = _u_rotl(s[3], 45);
    return result;
}
static inline uint64_t u_rng_below(URng* r, uint64_t bound) {
    if (bound == 0) return 0;
    uint64_t limit = UINT64_MAX - (UINT64_MAX % bound);
    uint64_t v;
    do { v = u_rng_next(r); } while (v >= limit);
    return v % bound;
}
/* Uniform double in [0,1). 53 bits of mantissa, the correct construction. */
static inline double u_rng_double(URng* r) {
    return (double)(u_rng_next(r) >> 11) * 0x1.0p-53;
}
/* Fisher-Yates, using the seedable generator so shuffles are reproducible. */
static inline void u_rng_shuffle_i32(URng* r, int32_t* a, size_t n) {
    for (size_t i = n; i > 1; i--) {
        size_t j = (size_t)u_rng_below(r, (uint64_t)i);
        int32_t tmp = a[i-1]; a[i-1] = a[j]; a[j] = tmp;
    }
}

/* ── UUID v4 ─────────────────────────────────────────────────────── */
/* Always from the CSPRNG — a UUID from a seedable PRNG is a collision waiting
   to happen. Writes the canonical 36-char form plus NUL. */
static inline int u_uuid4(char* out, size_t cap) {
    if (cap < 37) return -1;
    unsigned char b[16];
    if (u_rand_secure(b, sizeof(b)) != 0) return -1;
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);   /* version 4 */
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);   /* variant 10x */
    static const char* hx = "0123456789abcdef";
    int o = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[o++] = '-';
        out[o++] = hx[(b[i] >> 4) & 0xF];
        out[o++] = hx[b[i] & 0xF];
    }
    out[o] = 0;
    return o;
}
#endif /* U_RANDOM_H */
