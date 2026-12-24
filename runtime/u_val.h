/* u_val.h — 16-byte tagged union values for U
 *
 * Every value in heterogeneous containers (maps, lists, trees) is a
 * single UVal: a 16-byte struct with a tag byte and an 8-byte payload.
 *
 * Layout:
 *   struct UVal {
 *       uint8_t tag;       // UValTag enum
 *       uint8_t _pad[7];   // alignment padding
 *       union {
 *           int64_t  i;    // full 64-bit signed integer
 *           double   n;    // IEEE 754 double
 *           void*    p;    // full-width heap pointer
 *           const char* s; // string pointer
 *           bool     b;    // boolean
 *       };
 *   };  // 16 bytes, naturally aligned
 *
 * Tags:
 *   TAG_INT       = 1    full 64-bit signed integer
 *   TAG_NUM       = 2    IEEE 754 double
 *   TAG_PTR       = 3    heap pointer (map, list, bytes, typed obj)
 *   TAG_STR       = 4    char* pointer
 *   TAG_BOOL      = 5    boolean
 *   TAG_NONE      = 6    no payload
 *   TAG_TOMBSTONE = 7    map deletion sentinel
 *
 * For U's compiled code, local variables and struct fields of known
 * type (I, N, S, L) are still their native C types. UVal is for
 * heterogeneous containers: Tree, Map, List<Tree.Value>.
 */

#ifndef U_VAL_H
#define U_VAL_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

#include "u_rc.h"

/* ── Tag enum ──────────────────────────────────────────────────────── */

typedef enum {
    UVAL_TAG_NONE      = 0,  /* zero-initialized UVal is none */
    UVAL_TAG_INT       = 1,
    UVAL_TAG_NUM       = 2,
    UVAL_TAG_PTR       = 3,
    UVAL_TAG_STR       = 4,
    UVAL_TAG_BOOL      = 5,
    UVAL_TAG_TOMBSTONE = 7
} UValTag;

/* ── The value type ────────────────────────────────────────────────── */

/* Layout (16 bytes):
 *   byte  0:    tag (UValTag)
 *   byte  1:    _flags — bit 0: hash cached (for STR)
 *   bytes 2-3:  _str_len — cached strlen (uint16_t, for STR; max 65535)
 *   bytes 4-7:  _hash32  — low 32 bits of cached hash (for STR)
 *   bytes 8-15: union payload
 *
 * For non-STR types, bytes 1-7 are unused padding (zero).
 * For STR types, the cached length eliminates strlen() calls in hashing
 * and the 32-bit hash prefix enables fast rejection in index probes.
 */

typedef struct {
    uint8_t  tag;
    uint8_t  _flags;
    uint16_t _str_len;
    uint32_t _hash32;
    union {
        int64_t     i;   /* UVAL_TAG_INT */
        double      n;   /* UVAL_TAG_NUM */
        void*       p;   /* UVAL_TAG_PTR */
        const char* s;   /* UVAL_TAG_STR */
        bool        b;   /* UVAL_TAG_BOOL */
        uint64_t    raw; /* for bitwise operations / hashing */
    };
} UVal;

/* Flag bits */
#define UVAL_FLAG_HASH_CACHED  0x01

/* Verify size at compile time */
_Static_assert(sizeof(UVal) == 16, "UVal must be 16 bytes");

/* ── Type checks ───────────────────────────────────────────────────── */

static inline bool uval_is_int(UVal v)       { return v.tag == UVAL_TAG_INT; }
static inline bool uval_is_double(UVal v)    { return v.tag == UVAL_TAG_NUM; }
static inline bool uval_is_ptr(UVal v)       { return v.tag == UVAL_TAG_PTR; }
static inline bool uval_is_str(UVal v)       { return v.tag == UVAL_TAG_STR; }
static inline bool uval_is_bool(UVal v)      { return v.tag == UVAL_TAG_BOOL; }
static inline bool uval_is_none(UVal v)      { return v.tag == UVAL_TAG_NONE; }
static inline bool uval_is_tombstone(UVal v) { return v.tag == UVAL_TAG_TOMBSTONE; }

/* Numeric: either a double or an int */
static inline bool uval_is_numeric(UVal v)   { return v.tag == UVAL_TAG_INT || v.tag == UVAL_TAG_NUM; }

/* Any heap-allocated object (ptr or string) */
static inline bool uval_is_heap(UVal v)      { return v.tag == UVAL_TAG_PTR || v.tag == UVAL_TAG_STR; }

/* ── Constructors ──────────────────────────────────────────────────── */

static inline UVal uval_int(int64_t i) {
    UVal v = {0};
    v.tag = UVAL_TAG_INT;
    v.i = i;
    return v;
}

static inline UVal uval_num(double d) {
    UVal v = {0};
    v.tag = UVAL_TAG_NUM;
    v.n = d;
    return v;
}

static inline UVal uval_ptr(void* p) {
    UVal v = {0};
    v.tag = UVAL_TAG_PTR;
    v.p = p;
    return v;
}

static inline UVal uval_str(const char* s) {
    UVal v = {0};
    v.tag = UVAL_TAG_STR;
    v.s = s;
    /* Cache string length for fast hashing (avoids strlen in hot path) */
    if (s) {
        size_t len = strlen(s);
        v._str_len = (uint16_t)(len > 65535 ? 65535 : len);
        v._flags = UVAL_FLAG_HASH_CACHED; /* marks _str_len as valid */
    }
    return v;
}

static inline UVal uval_bool(bool b) {
    UVal v = {0};
    v.tag = UVAL_TAG_BOOL;
    v.b = b;
    return v;
}

static inline UVal uval_none(void) {
    UVal v = {0};
    /* tag is already UVAL_TAG_NONE (0) from zero-init */
    return v;
}

static inline UVal uval_tombstone(void) {
    UVal v = {0};
    v.tag = UVAL_TAG_TOMBSTONE;
    return v;
}

/* ── Extractors ────────────────────────────────────────────────────── */

/* Caller must check the tag before calling these. */

static inline int64_t     uval_as_int(UVal v)    { return v.i; }
static inline double      uval_as_double(UVal v) { return v.n; }
static inline void*       uval_as_ptr(UVal v)    { return v.p; }
static inline const char* uval_as_str(UVal v)    { return v.s; }
static inline bool        uval_as_bool(UVal v)   { return v.b; }

/* ── Coercion (for arithmetic) ─────────────────────────────────────── */

/* Numeric UVal → double.  Works for both doubles and ints. */
static inline double uval_to_double(UVal v) {
    if (v.tag == UVAL_TAG_INT) return (double)v.i;
    return v.n;
}

/* Numeric UVal → int64_t.  Truncates doubles. */
static inline int64_t uval_to_int(UVal v) {
    if (v.tag == UVAL_TAG_NUM) return (int64_t)v.n;
    return v.i;
}

/* ── Truthiness (U semantics) ──────────────────────────────────────── */

/* U's truthiness: false, none, 0, 0.0, "" are falsy. Everything else truthy. */
static inline bool uval_truthy(UVal v) {
    switch (v.tag) {
        case UVAL_TAG_NONE:      return false;
        case UVAL_TAG_BOOL:      return v.b;
        case UVAL_TAG_INT:       return v.i != 0;
        case UVAL_TAG_NUM:       return v.n != 0.0;
        case UVAL_TAG_STR:       return v.s && v.s[0] != '\0';
        case UVAL_TAG_PTR:       return v.p != NULL;
        case UVAL_TAG_TOMBSTONE: return true;
        default:                 return false;
    }
}

/* ── Equality (structural, not identity) ───────────────────────────── */

static inline bool uval_equal(UVal a, UVal b) {
    /* Same tag required for most types */
    if (a.tag == b.tag) {
        switch (a.tag) {
            case UVAL_TAG_NONE:
            case UVAL_TAG_TOMBSTONE:
                return true;
            case UVAL_TAG_BOOL:
                return a.b == b.b;
            case UVAL_TAG_INT:
                return a.i == b.i;
            case UVAL_TAG_NUM:
                /* NaN != NaN per IEEE 754 */
                return a.n == b.n;
            case UVAL_TAG_STR: {
                if (a.s == b.s) return true;
                if (!a.s || !b.s) return false;
                return strcmp(a.s, b.s) == 0;
            }
            case UVAL_TAG_PTR:
                return a.p == b.p;
            default:
                return false;
        }
    }
    /* Cross-type numeric comparison: int vs double */
    if (uval_is_numeric(a) && uval_is_numeric(b)) {
        return uval_to_double(a) == uval_to_double(b);
    }
    return false;
}

/* ── Debug: type name string ───────────────────────────────────────── */

static inline const char* uval_type_name(UVal v) {
    switch (v.tag) {
        case UVAL_TAG_NONE:      return "none";
        case UVAL_TAG_TOMBSTONE: return "tombstone";
        case UVAL_TAG_BOOL:      return "bool";
        case UVAL_TAG_INT:       return "int";
        case UVAL_TAG_NUM:       return "double";
        case UVAL_TAG_STR:       return "string";
        case UVAL_TAG_PTR:       return "pointer";
        default:                 return "unknown";
    }
}

/* ── Bridge: UTree* → UVal conversion ─────────────────────────────
 *
 * These functions convert between the old UTree* representation
 * and the new UVal representation.  They exist for the transition
 * period while codegen is updated to emit UVal directly.
 *
 * After the transition, UTree* disappears entirely for scalar values.
 * Container types (lists, maps) become heap objects referenced by
 * uval_ptr().
 */

#ifdef U_TREE_DEFINED  /* set by u_runtime.h after UTree is defined */

static inline UVal uval_from_tree(UTree* t) {
    if (!t) return uval_none();
    switch (t->kind) {
        case U_TREE_NONE:  return uval_none();
        case U_TREE_BOOL:  return uval_bool(t->as.b);
        case U_TREE_INT:   return uval_int(t->as.i);
        case U_TREE_NUM:   return uval_num(t->as.n);
        case U_TREE_STR:   return uval_str(t->as.s);
        case U_TREE_LIST:  return uval_ptr(t);
        case U_TREE_NODE:  return uval_ptr(t);
        case U_TREE_BYTES: return uval_ptr(t);
        case U_TREE_TYPED: return uval_ptr(t);
        default:           return uval_none();
    }
}

static inline UTree* uval_to_tree(UVal v) {
    switch (v.tag) {
        case UVAL_TAG_NONE:  return u_tree_null();
        case UVAL_TAG_BOOL:  return u_tree_bool(v.b);
        case UVAL_TAG_INT:   return u_tree_int(v.i);
        case UVAL_TAG_NUM:   return u_tree_num(v.n);
        case UVAL_TAG_STR:   return u_tree_str(v.s);
        case UVAL_TAG_PTR:   return (UTree*)v.p;
        default:             return u_tree_null();
    }
}

#endif /* U_TREE_DEFINED */

/* ── ARC helpers for UVal ─────────────────────────────────────────── */

/* Retain the heap object inside a UVal, if it holds one (TAG_PTR).
 * Strings (TAG_STR) are raw char* without URcHeader and are NOT
 * refcounted — they are owned by the slab/arena or are literals.
 * Returns the UVal unchanged. */
static inline UVal uval_retain(UVal v) {
    if (v.tag == UVAL_TAG_PTR && v.p)
        u_retain(v.p);
    return v;
}

/* Release the heap object inside a UVal, if it holds one (TAG_PTR).
 * May free the pointed-to object if its refcount drops to zero. */
static inline void uval_release(UVal v) {
    if (v.tag == UVAL_TAG_PTR && v.p)
        u_release(v.p);
}

#endif /* U_VAL_H */
