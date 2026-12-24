/* u_val_ops.h — Arithmetic, comparison, and hashing for UVal
 *
 * These are the operations the codegen emits for binary expressions
 * on UVal-typed operands (heterogeneous containers, Tree.Value, etc).
 *
 * For homogeneous typed code (known I, N, S), the compiler still
 * emits native C operators directly.  These functions are for the
 * dynamic path: Map values, List<Tree.Value>, function arguments
 * declared as Tree, etc.
 *
 * Design:
 *   - int op int → int  (overflow promotes to double)
 *   - int op double or double op int → double
 *   - double op double → double
 *   - string + string → string (concatenation, caller-owned)
 *   - all others → runtime error (returns none + prints to stderr)
 *
 * Requires: u_val.h
 */

#ifndef U_VAL_OPS_H
#define U_VAL_OPS_H

/* strdup requires POSIX.1-2008; bump if the includer set a lower level */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
  #undef  _POSIX_C_SOURCE
  #define _POSIX_C_SOURCE 200809L
#endif

#include "u_val.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Error reporting ──────────────────────────────────────────────
 *
 * For now, operations on incompatible types print to stderr and
 * return none.  When the runtime gets proper error handling,
 * these will set a thread-local error instead.
 */

static inline UVal uval_type_error(const char* op, UVal a, UVal b) {
    fprintf(stderr, "UVal type error: cannot %s %s and %s\n",
            op, uval_type_name(a), uval_type_name(b));
    return uval_none();
}

/* ── Integer overflow detection ──────────────────────────────────
 *
 * With the tagged union, integers are full 64-bit.  Overflow only
 * happens at the int64_t boundary.  We promote to double on overflow.
 */

/* Return int if no overflow, otherwise promote to double */
static inline UVal uval_int_or_promote_add(int64_t a, int64_t b) {
    int64_t result;
    if (__builtin_add_overflow(a, b, &result))
        return uval_num((double)a + (double)b);
    return uval_int(result);
}

static inline UVal uval_int_or_promote_sub(int64_t a, int64_t b) {
    int64_t result;
    if (__builtin_sub_overflow(a, b, &result))
        return uval_num((double)a - (double)b);
    return uval_int(result);
}

static inline UVal uval_int_or_promote_mul(int64_t a, int64_t b) {
    int64_t result;
    if (__builtin_mul_overflow(a, b, &result))
        return uval_num((double)a * (double)b);
    return uval_int(result);
}

/* ── Arithmetic ──────────────────────────────────────────────────── */

static inline UVal uval_add(UVal a, UVal b) {
    /* int + int → int (with overflow promotion) */
    if (uval_is_int(a) && uval_is_int(b)) {
        return uval_int_or_promote_add(a.i, b.i);
    }
    /* numeric + numeric → double */
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        return uval_num(uval_to_double(a) + uval_to_double(b));
    }
    /* string + string → concatenation */
    if (uval_is_str(a) && uval_is_str(b)) {
        const char* sa = a.s ? a.s : "";
        const char* sb = b.s ? b.s : "";
        size_t la = strlen(sa), lb = strlen(sb);
        char* result = (char*)malloc(la + lb + 1);
        if (!result) return uval_none();
        memcpy(result, sa, la);
        memcpy(result + la, sb, lb + 1);
        return uval_str(result);
    }
    return uval_type_error("+", a, b);
}

static inline UVal uval_sub(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b)) {
        return uval_int_or_promote_sub(a.i, b.i);
    }
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        return uval_num(uval_to_double(a) - uval_to_double(b));
    }
    return uval_type_error("-", a, b);
}

static inline UVal uval_mul(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b)) {
        return uval_int_or_promote_mul(a.i, b.i);
    }
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        return uval_num(uval_to_double(a) * uval_to_double(b));
    }
    return uval_type_error("*", a, b);
}

static inline UVal uval_div(UVal a, UVal b) {
    /* Division always produces double (like Python 3's /) */
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        double db = uval_to_double(b);
        /* Division by zero → ±infinity or NaN per IEEE 754 */
        return uval_num(uval_to_double(a) / db);
    }
    return uval_type_error("/", a, b);
}

static inline UVal uval_idiv(UVal a, UVal b) {
    /* Integer division (like Python's //) — truncates toward zero */
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        int64_t ib = uval_to_int(b);
        if (ib == 0) {
            fprintf(stderr, "UVal: integer division by zero\n");
            return uval_none();
        }
        int64_t ia = uval_to_int(a);
        return uval_int(ia / ib);
    }
    return uval_type_error("//", a, b);
}

static inline UVal uval_mod(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b)) {
        int64_t ib = b.i;
        if (ib == 0) {
            fprintf(stderr, "UVal: modulo by zero\n");
            return uval_none();
        }
        /* C remainder; U semantics TBD (Python-style vs C-style) */
        return uval_int(a.i % ib);
    }
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        double db = uval_to_double(b);
        if (db == 0.0) return uval_num(0.0 / 0.0); /* NaN */
        return uval_num(fmod(uval_to_double(a), db));
    }
    return uval_type_error("%", a, b);
}

static inline UVal uval_neg(UVal a) {
    if (uval_is_int(a)) {
        /* INT64_MIN negation overflows */
        if (a.i == INT64_MIN) return uval_num(-(double)a.i);
        return uval_int(-a.i);
    }
    if (uval_is_double(a)) {
        return uval_num(-a.n);
    }
    fprintf(stderr, "UVal type error: cannot negate %s\n", uval_type_name(a));
    return uval_none();
}

/* ── Comparison ──────────────────────────────────────────────────── */

/* Returns -1, 0, +1 for ordering, or -2 for incomparable types. */
static inline int uval_cmp(UVal a, UVal b) {
    /* Numeric comparison */
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        /* Fast path: int vs int */
        if (uval_is_int(a) && uval_is_int(b)) {
            return (a.i > b.i) - (a.i < b.i);
        }
        /* Mixed or double vs double */
        double da = uval_to_double(a), db = uval_to_double(b);
        if (isnan(da) || isnan(db)) return -2; /* NaN is incomparable */
        return (da > db) - (da < db);
    }
    /* String comparison */
    if (uval_is_str(a) && uval_is_str(b)) {
        const char* sa = a.s ? a.s : "";
        const char* sb = b.s ? b.s : "";
        int c = strcmp(sa, sb);
        return (c > 0) - (c < 0);
    }
    /* Bool: false < true */
    if (uval_is_bool(a) && uval_is_bool(b)) {
        return (int)a.b - (int)b.b;
    }
    return -2; /* incomparable */
}

static inline UVal uval_lt(UVal a, UVal b) {
    int c = uval_cmp(a, b);
    if (c == -2) return uval_type_error("<", a, b);
    return uval_bool(c < 0);
}

static inline UVal uval_le(UVal a, UVal b) {
    int c = uval_cmp(a, b);
    if (c == -2) return uval_type_error("<=", a, b);
    return uval_bool(c <= 0);
}

static inline UVal uval_gt(UVal a, UVal b) {
    int c = uval_cmp(a, b);
    if (c == -2) return uval_type_error(">", a, b);
    return uval_bool(c > 0);
}

static inline UVal uval_ge(UVal a, UVal b) {
    int c = uval_cmp(a, b);
    if (c == -2) return uval_type_error(">=", a, b);
    return uval_bool(c >= 0);
}

static inline UVal uval_eq(UVal a, UVal b) {
    return uval_bool(uval_equal(a, b));
}

static inline UVal uval_ne(UVal a, UVal b) {
    return uval_bool(!uval_equal(a, b));
}

/* ── Hashing ─────────────────────────────────────────────────────
 *
 * wyhash-inspired fast hash for UVal keys in maps.
 * Requirements:
 *   - uval_equal(a, b) → uval_hash(a) == uval_hash(b)
 *   - int 42 and double 42.0 must hash the same (cross-type equality)
 *   - NaN hashes to a fixed value (all NaNs are "equal" for map purposes)
 *   - Good distribution for small integers and short strings
 *   - Must never return 0 (0 is the tombstone hash sentinel)
 */

/* wyhash mixing constants */
#define UVAL_WY_P0 0xa0761d6478bd642fULL
#define UVAL_WY_P1 0xe7037ed1a0b428dbULL
#define UVAL_WY_P2 0x8ebc6af09c88c6e3ULL
#define UVAL_WY_P3 0x589965cc75374cc3ULL

static inline uint64_t uval_wymix(uint64_t a, uint64_t b) {
    __uint128_t r = (__uint128_t)a * b;
    return (uint64_t)(r >> 64) ^ (uint64_t)r;
}

/* Ensure hash is never 0 (tombstone sentinel) */
static inline uint64_t uval_hash_finalize(uint64_t h) {
    return h ? h : 1;
}

static inline uint64_t uval_hash(UVal v) {
    uint64_t h;
    switch (v.tag) {
        case UVAL_TAG_INT: {
            /* Normalize: if this int equals a double, they must hash the same.
             * All 64-bit ints that fit exactly in double are hashed as their
             * double representation.  Very large ints that lose precision in
             * double conversion won't compare equal to any double, so the
             * hash inconsistency is harmless. */
            double d = (double)v.i;
            if ((int64_t)d == v.i) {
                /* Fits exactly in double — hash as double for consistency */
                uint64_t bits;
                if (d == 0.0) d = 0.0; /* normalize ±0 */
                memcpy(&bits, &d, 8);
                h = uval_wymix(bits ^ UVAL_WY_P0, UVAL_WY_P1);
            } else {
                /* Large int that doesn't round-trip through double */
                h = uval_wymix((uint64_t)v.i ^ UVAL_WY_P0, UVAL_WY_P1);
            }
            return uval_hash_finalize(h);
        }
        case UVAL_TAG_NUM: {
            double d = v.n;
            if (isnan(d)) return uval_hash_finalize(UVAL_WY_P2);
            if (d == 0.0) d = 0.0; /* normalize ±0 */
            uint64_t bits;
            memcpy(&bits, &d, 8);
            h = uval_wymix(bits ^ UVAL_WY_P0, UVAL_WY_P1);
            return uval_hash_finalize(h);
        }
        case UVAL_TAG_STR: {
            const char* s = v.s;
            if (!s) return uval_hash_finalize(UVAL_WY_P3);
            h = UVAL_WY_P0;
            /* Use cached length when available (set by uval_str()),
             * otherwise fall back to strlen. Avoids double-strlen. */
            size_t len = (v._flags & UVAL_FLAG_HASH_CACHED)
                         ? (size_t)v._str_len
                         : strlen(s);
            size_t orig_len = len;
            const uint8_t* p = (const uint8_t*)s;
            while (len >= 8) {
                uint64_t w;
                memcpy(&w, p, 8);
                h = uval_wymix(h ^ w, UVAL_WY_P1);
                p += 8;
                len -= 8;
            }
            if (len > 0) {
                uint64_t w = 0;
                memcpy(&w, p, len);
                h = uval_wymix(h ^ w, UVAL_WY_P1);
            }
            h ^= (uint64_t)orig_len;
            return uval_hash_finalize(h);
        }
        case UVAL_TAG_BOOL:
            h = uval_wymix((uint64_t)v.b ^ UVAL_WY_P0, UVAL_WY_P1);
            return uval_hash_finalize(h);
        case UVAL_TAG_PTR:
            h = uval_wymix((uint64_t)(uintptr_t)v.p ^ UVAL_WY_P0, UVAL_WY_P1);
            return uval_hash_finalize(h);
        case UVAL_TAG_NONE:
            return uval_hash_finalize(UVAL_WY_P2 ^ UVAL_WY_P3);
        case UVAL_TAG_TOMBSTONE:
            return uval_hash_finalize(UVAL_WY_P3 ^ UVAL_WY_P0);
        default:
            return uval_hash_finalize(UVAL_WY_P1);
    }
}

/* ── Logical operators ───────────────────────────────────────────── */

/* Short-circuit && and || return one of their operands, not bool.
 * The codegen emits these for dynamic-typed && and ||. */

static inline UVal uval_and(UVal a, UVal b) {
    return uval_truthy(a) ? b : a;
}

static inline UVal uval_or(UVal a, UVal b) {
    return uval_truthy(a) ? a : b;
}

static inline UVal uval_not(UVal a) {
    return uval_bool(!uval_truthy(a));
}

/* ── Bitwise operators (int only) ────────────────────────────────── */

static inline UVal uval_bitand(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b))
        return uval_int(a.i & b.i);
    return uval_type_error("&", a, b);
}

static inline UVal uval_bitor(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b))
        return uval_int(a.i | b.i);
    return uval_type_error("|", a, b);
}

static inline UVal uval_bitxor(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b))
        return uval_int(a.i ^ b.i);
    return uval_type_error("^", a, b);
}

static inline UVal uval_bitnot(UVal a) {
    if (uval_is_int(a))
        return uval_int(~a.i);
    fprintf(stderr, "UVal type error: cannot bitwise-not %s\n", uval_type_name(a));
    return uval_none();
}

static inline UVal uval_shl(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b)) {
        int64_t shift = b.i;
        if (shift < 0 || shift > 63) {
            fprintf(stderr, "UVal: shift amount %lld out of range 0..63\n",
                    (long long)shift);
            return uval_none();
        }
        /* Left shift can overflow — promote if needed */
        int64_t result;
        if (shift >= 63 || __builtin_mul_overflow(a.i, (int64_t)(1LL << shift), &result))
            return uval_num((double)a.i * (double)(1ULL << shift));
        return uval_int(a.i << shift);
    }
    return uval_type_error("<<", a, b);
}

static inline UVal uval_shr(UVal a, UVal b) {
    if (uval_is_int(a) && uval_is_int(b)) {
        int64_t shift = b.i;
        if (shift < 0 || shift > 63) {
            fprintf(stderr, "UVal: shift amount %lld out of range 0..63\n",
                    (long long)shift);
            return uval_none();
        }
        /* Arithmetic shift (sign-preserving) */
        return uval_int(a.i >> shift);
    }
    return uval_type_error(">>", a, b);
}

/* ── String conversion ───────────────────────────────────────────
 *
 * uval_to_string: convert any UVal to a string representation.
 * The returned string is malloc'd; caller must free.
 */

static inline char* uval_to_string(UVal v) {
    char buf[64];
    switch (v.tag) {
        case UVAL_TAG_NONE:
            return strdup("none");
        case UVAL_TAG_BOOL:
            return strdup(v.b ? "true" : "false");
        case UVAL_TAG_INT:
            snprintf(buf, sizeof(buf), "%lld", (long long)v.i);
            return strdup(buf);
        case UVAL_TAG_NUM: {
            double d = v.n;
            if (isnan(d)) return strdup("NaN");
            if (isinf(d)) return strdup(d > 0 ? "infinity" : "-infinity");
            snprintf(buf, sizeof(buf), "%g", d);
            return strdup(buf);
        }
        case UVAL_TAG_STR:
            return strdup(v.s ? v.s : "");
        case UVAL_TAG_PTR:
            snprintf(buf, sizeof(buf), "<ptr %p>", v.p);
            return strdup(buf);
        case UVAL_TAG_TOMBSTONE:
            return strdup("<tombstone>");
        default:
            return strdup("<unknown>");
    }
}

#endif /* U_VAL_OPS_H */
