/* u_rc.h — Minimal ARC (Automatic Reference Counting) primitives.
 *
 * Extracted so that u_val.h and u_map.h can call retain/release
 * without pulling in all of u_runtime.h (which includes u_map.h,
 * creating a circular dependency).
 *
 * Every heap-allocated struct embeds URcHeader as its first member.
 * A pointer to the struct IS a valid URcHeader* (C struct aliasing
 * guarantee), so retain/release work uniformly on any heap type.
 */

#ifndef U_RC_H
#define U_RC_H

#include <stdint.h>
#include <stdlib.h>

/* Sentinel: slab-allocated objects have this refcount and are
 * never individually freed — the arena frees them in bulk. */
#define U_RC_SLAB INT32_MAX

typedef struct {
    int32_t refcount;
    int32_t type_id;   /* interval-encoded type id for Type.d(x) tests;
                          0 for non-hierarchy objects (lists, etc.) */
} URcHeader;

static inline void* u_retain(void* p) {
    if (!p) return NULL;
    URcHeader* h = (URcHeader*)p;
    if (h->refcount != U_RC_SLAB)
        h->refcount++;
    return p;
}

static inline void u_release(void* p) {
    if (!p) return;
    URcHeader* h = (URcHeader*)p;
    if (h->refcount == U_RC_SLAB) return;
    if (--h->refcount <= 0) {
        free(p);
    }
}

#endif /* U_RC_H */
