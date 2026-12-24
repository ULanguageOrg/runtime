/* u_mvcc.h — MVCC (Multi-Version Concurrency Control) for U
 *
 * Implements the << (swap) operator from the U language spec.
 * The << operator performs an atomic CAS (Compare-And-Swap) on
 * a shared field, enabling lock-free concurrent updates.
 *
 * U's MVCC model:
 *   1. Read current version (snapshot)
 *   2. Build new version (COW — copy on write)
 *   3. CAS: atomically swap old → new
 *   4. On failure: re-read and retry (the runtime loop)
 *
 * Integration with slab allocation:
 *   - Request-scoped values live in the slab chain
 *   - Values that escape via << must be promoted to heap first
 *   - u_request_is_slab_ptr() detects slab pointers
 *   - u_request_promote() copies to heap
 *
 * This header provides:
 *   - UMvccSlot: an atomic pointer slot for versioned values
 *   - CAS operations on UVal and UMap*
 *   - Automatic slab→heap promotion
 *   - Version counting for ABA prevention
 *   - __patch__ support for partial map updates
 */

#ifndef U_MVCC_H
#define U_MVCC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* C11 atomics */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
#define UMVCC_HAS_ATOMICS 1
#else
#define UMVCC_HAS_ATOMICS 0
#endif

#include "u_val.h"
#include "u_map.h"
#include "u_request.h"

/* ── MVCC Slot: versioned atomic pointer ─────────────────────────── */

/* Each shared field in U that supports << is backed by a UMvccSlot.
 * The slot holds a pointer to the current version and a version
 * counter for ABA detection. */

typedef struct {
#if UMVCC_HAS_ATOMICS
    _Atomic(void*)    ptr;       /* current version pointer */
    _Atomic(uint64_t) version;   /* monotonic version counter */
#else
    void*             ptr;
    uint64_t          version;
#endif
} UMvccSlot;

/* ── Initialize ──────────────────────────────────────────────────── */

static inline void umvcc_slot_init(UMvccSlot* slot, void* initial) {
#if UMVCC_HAS_ATOMICS
    atomic_store_explicit(&slot->ptr, initial, memory_order_release);
    atomic_store_explicit(&slot->version, 0, memory_order_release);
#else
    slot->ptr = initial;
    slot->version = 0;
#endif
}

/* ── Read: snapshot the current version ──────────────────────────── */

typedef struct {
    void*    ptr;       /* pointer to current version */
    uint64_t version;   /* version at time of read */
} UMvccSnapshot;

static inline UMvccSnapshot umvcc_read(const UMvccSlot* slot) {
    UMvccSnapshot snap;
#if UMVCC_HAS_ATOMICS
    snap.version = atomic_load_explicit(
        (volatile _Atomic(uint64_t)*)&slot->version, memory_order_acquire);
    snap.ptr = atomic_load_explicit(
        (volatile _Atomic(void*)*)&slot->ptr, memory_order_acquire);
#else
    snap.ptr = slot->ptr;
    snap.version = slot->version;
#endif
    return snap;
}

/* ── CAS: compare-and-swap ───────────────────────────────────────── */

/* Attempt to swap the slot from expected_ptr to new_ptr.
 * Returns true on success, false if someone else changed it.
 * On failure, out_current is filled with the current value. */

typedef struct {
    bool     success;
    void*    current_ptr;       /* value after attempt */
    uint64_t current_version;   /* version after attempt */
} UMvccCasResult;

static inline UMvccCasResult umvcc_cas(UMvccSlot* slot,
                                         void* expected_ptr,
                                         uint64_t expected_version,
                                         void* new_ptr) {
    UMvccCasResult result;

#if UMVCC_HAS_ATOMICS
    /* Double-check: version must match AND ptr must match.
     * We use version to prevent ABA. */
    uint64_t cur_ver = atomic_load_explicit(&slot->version,
                                              memory_order_acquire);
    if (cur_ver != expected_version) {
        result.success = false;
        result.current_ptr = atomic_load_explicit(&slot->ptr,
                                                    memory_order_acquire);
        result.current_version = cur_ver;
        return result;
    }

    /* CAS on the pointer */
    void* expected = expected_ptr;
    bool ok = atomic_compare_exchange_strong_explicit(
        &slot->ptr, &expected, new_ptr,
        memory_order_acq_rel, memory_order_acquire);

    if (ok) {
        /* Bump version */
        atomic_fetch_add_explicit(&slot->version, 1, memory_order_release);
        result.success = true;
        result.current_ptr = new_ptr;
        result.current_version = expected_version + 1;
    } else {
        result.success = false;
        result.current_ptr = expected; /* was updated by CAS failure */
        result.current_version = atomic_load_explicit(&slot->version,
                                                        memory_order_acquire);
    }
#else
    /* Non-atomic fallback (single-threaded) */
    if (slot->ptr == expected_ptr && slot->version == expected_version) {
        slot->ptr = new_ptr;
        slot->version++;
        result.success = true;
        result.current_ptr = new_ptr;
        result.current_version = slot->version;
    } else {
        result.success = false;
        result.current_ptr = slot->ptr;
        result.current_version = slot->version;
    }
#endif

    return result;
}

/* ── Map CAS with auto-promotion ─────────────────────────────────── */

/* The << operator on a map field:
 *   obj.field << patch_fn
 *
 * This reads the current map, applies patch_fn to build a new
 * version, promotes it out of the slab if needed, and CAS-swaps.
 * Retries on contention. */

/* Patch function: takes old map, returns new map (COW).
 * The returned map may be slab-allocated — promotion happens
 * automatically. user_data is closure context. */
typedef UMap* (*UMvccPatchFn)(const UMap* old_map, void* user_data);

#ifndef UMVCC_MAX_RETRIES
#define UMVCC_MAX_RETRIES 64
#endif

typedef struct {
    bool      success;
    int32_t   retries;       /* number of CAS retries before success */
    UMap* new_version;   /* the version that was installed (heap) */
} UMvccMapResult;

static inline UMvccMapResult umvcc_map_swap(UMvccSlot* slot,
                                              UMvccPatchFn patch_fn,
                                              void* user_data) {
    UMvccMapResult result;
    result.success = false;
    result.retries = 0;
    result.new_version = NULL;

    for (int32_t attempt = 0; attempt < UMVCC_MAX_RETRIES; attempt++) {
        /* 1. Read current version */
        UMvccSnapshot snap = umvcc_read(slot);
        const UMap* old_map = (const UMap*)snap.ptr;

        /* 2. Apply patch to build new version */
        UMap* new_map = patch_fn(old_map, user_data);
        if (!new_map) {
            /* Patch function failed (OOM or logic error) */
            return result;
        }

        /* 3. Promote if slab-allocated */
        UMap* heap_map;
        if (u_request_active() && u_request_is_slab_ptr(new_map)) {
            heap_map = u_request_promote_map(new_map);
            /* Free the slab version? No — slab frees all at request end. */
            if (!heap_map) {
                return result; /* OOM */
            }
        } else {
            /* Already heap-allocated (or no request active) */
            heap_map = new_map;
        }

        /* 4. CAS */
        UMvccCasResult cas = umvcc_cas(slot, (void*)old_map,
                                         snap.version, heap_map);
        if (cas.success) {
            result.success = true;
            result.retries = attempt;
            result.new_version = heap_map;
            /* Note: old_map is now unreferenced. In a GC'd system,
             * it would be collected. For now, callers manage lifetime
             * (the old version was heap-allocated by a prior swap). */
            return result;
        }

        /* CAS failed — free our promoted map and retry */
        if (heap_map != new_map) {
            /* We promoted it — free the heap copy */
            umap_free(heap_map);
            free(heap_map);
        }
        /* If heap_map == new_map and it was heap-allocated by patch_fn,
         * the caller is responsible for cleanup on failure. For COW maps,
         * the clone made by set_cow should be freed. In practice, the
         * retry loop re-creates from the new snapshot. */

        result.retries = attempt + 1;
    }

    /* Exhausted retries */
    return result;
}

/* ── Simple value CAS (for scalar fields) ────────────────────────── */

/* For atomic scalar fields (not maps). Uses a UMvccSlot holding a
 * boxed UVal pointer. Simpler than map CAS — no promotion needed
 * for scalars (they're 16 bytes, copied by value). */

/* UVal slot: stores UVal directly via tagged pointer encoding.
 * For simplicity, we store a pointer to a heap-allocated UVal. */

static inline UMvccCasResult umvcc_val_cas(UMvccSlot* slot,
                                             UVal* expected,
                                             UVal* new_val) {
    UMvccSnapshot snap = umvcc_read(slot);
    return umvcc_cas(slot, expected, snap.version, new_val);
}

/* ── __patch__ dunder support ────────────────────────────────────── */

/* The __patch__ dunder in U:
 *   obj.field << {key: value}
 * translates to:
 *   1. Read old_map = obj.field
 *   2. new_map = old_map.set_cow(key, value)
 *   3. CAS(obj.field, old_map, new_map)
 *
 * u_patch_single_key implements the common case of patching one key. */

typedef struct {
    UVal key;
    UVal val;
} UPatchSingleCtx;

static inline UMap* u_patch_single_fn(const UMap* old_map,
                                            void* user_data) {
    UPatchSingleCtx* ctx = (UPatchSingleCtx*)user_data;
    return umap_set_cow(old_map, ctx->key, ctx->val);
}

static inline UMvccMapResult umvcc_patch_single(UMvccSlot* slot,
                                                   UVal key, UVal val) {
    UPatchSingleCtx ctx = { .key = key, .val = val };
    return umvcc_map_swap(slot, u_patch_single_fn, &ctx);
}

/* Multi-key patch: apply several key-value pairs atomically. */

typedef struct {
    UVal*   keys;
    UVal*   vals;
    int32_t count;
} UPatchMultiCtx;

static inline UMap* u_patch_multi_fn(const UMap* old_map,
                                           void* user_data) {
    UPatchMultiCtx* ctx = (UPatchMultiCtx*)user_data;

    /* Clone the old map */
    UMap* new_map = (UMap*)malloc(sizeof(UMap));
    if (!new_map) return NULL;
    if (!umap_clone(old_map, new_map)) {
        free(new_map);
        return NULL;
    }

    /* Apply all patches */
    for (int32_t i = 0; i < ctx->count; i++) {
        if (!umap_set(new_map, ctx->keys[i], ctx->vals[i])) {
            umap_free(new_map);
            free(new_map);
            return NULL;
        }
    }

    return new_map;
}

static inline UMvccMapResult umvcc_patch_multi(UMvccSlot* slot,
                                                  UVal* keys, UVal* vals,
                                                  int32_t count) {
    UPatchMultiCtx ctx = { .keys = keys, .vals = vals, .count = count };
    return umvcc_map_swap(slot, u_patch_multi_fn, &ctx);
}

/* ── Query ───────────────────────────────────────────────────────── */

static inline void* umvcc_slot_get(const UMvccSlot* slot) {
    UMvccSnapshot snap = umvcc_read(slot);
    return snap.ptr;
}

static inline uint64_t umvcc_slot_version(const UMvccSlot* slot) {
    UMvccSnapshot snap = umvcc_read(slot);
    return snap.version;
}

#endif /* U_MVCC_H */
