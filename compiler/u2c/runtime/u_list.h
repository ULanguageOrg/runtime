/* u_list.h — Slab-backed list with CLZ O(1) random access
 *
 * Elements are stored contiguously within each slab. The first slab
 * holds elements 0–3, the second 4–11, the third 12–27, each slab
 * doubling. Random access uses a single `clz` instruction to find the
 * slab, then arithmetic for the offset within it.
 *
 * Indexing formula (element k):
 *   slab_index = 31 - clz((k >> 2) + 1)
 *   base       = (4 << slab_index) - 4
 *   address    = slab_data[slab_index] + (k - base) * stride
 *
 * Total: ~4–5 cycles. One clz, one shift, two adds, one load.
 *
 * Iteration: pointer + remaining per slab. No index computation.
 * Hardware prefetcher works within each slab.
 *
 * Append: O(1) always (not amortized). When the current slab fills,
 * a new slab is linked — no existing elements are copied.
 */

#ifndef U_LIST_H
#define U_LIST_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "u_slab.h"

/* ── Configuration ────────────────────────────────────────────────── */

/* Initial element count for the first slab (must be power of 2, >= 4) */
#ifndef ULIST_INIT_ELEMS
#define ULIST_INIT_ELEMS  4
#endif

/* Maximum number of slabs in one list */
#ifndef ULIST_MAX_SLABS
#define ULIST_MAX_SLABS   32
#endif

/* ── CLZ helper ───────────────────────────────────────────────────── */

/* Count leading zeros for uint32_t. Returns 32 for input 0. */
static inline int ulist_clz32(uint32_t x) {
    if (x == 0) return 32;
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clz(x);
#elif defined(_MSC_VER)
    unsigned long idx;
    _BitScanReverse(&idx, x);
    return 31 - (int)idx;
#else
    /* Portable fallback */
    int n = 0;
    if (x <= 0x0000FFFF) { n += 16; x <<= 16; }
    if (x <= 0x00FFFFFF) { n +=  8; x <<=  8; }
    if (x <= 0x0FFFFFFF) { n +=  4; x <<=  4; }
    if (x <= 0x3FFFFFFF) { n +=  2; x <<=  2; }
    if (x <= 0x7FFFFFFF) { n +=  1; }
    return n;
#endif
}

/* ── The slab list type ───────────────────────────────────────────── */

typedef struct {
    uint8_t**  slab_data;     /* array of data pointers, one per slab */
    int32_t**  slab_rc;       /* per-slab shared refcount pointers (NULL = all owned).
                               * When non-NULL, slab_rc[i] points to a heap-allocated
                               * int32_t shared by all lists that COW-share that slab.
                               * *slab_rc[i] == 1 means exclusively owned. */
    int32_t   slab_count;     /* number of slabs allocated */
    int32_t   slab_cap;       /* capacity of slab_data array */
    int32_t   count;          /* total elements stored */
    int32_t   capacity;       /* total element slots across all slabs */
    uint16_t  stride;         /* bytes per element (16 for UVal, 8 for hash) */
    uint16_t  init_elems;     /* elements in first slab (must be power of 2) */
    bool      is_flat;        /* explicit Flat: one contiguous, growable buffer */
} UList;

/* ── CLZ index computation ────────────────────────────────────────── */

/* Given element index k and init_elems (default 4), compute:
 *   slab_index: which slab the element is in
 *   local_index: offset within that slab
 *
 * For init_elems=4:
 *   slab 0: elements 0-3   (4 elements)
 *   slab 1: elements 4-11  (8 elements)
 *   slab 2: elements 12-27 (16 elements)
 *   slab 3: elements 28-59 (32 elements)
 *
 * The shift amount is log2(init_elems).
 */

static inline void ulist_locate(int32_t k, uint16_t init_elems,
                                      int32_t* slab_index,
                                      int32_t* local_index) {
    /* For init_elems=4: shift=2, so (k >> 2) + 1 gives:
     *   k=0..3  → 1     → slab 0
     *   k=4..11 → 2..3  → slab 1
     *   k=12..27 → 4..7 → slab 2
     *   etc. */
    int shift = __builtin_ctz(init_elems); /* log2(init_elems) */
    uint32_t group = ((uint32_t)k >> shift) + 1;
    int si = 31 - ulist_clz32(group);
    int32_t base = (int32_t)((uint32_t)init_elems << si) -
                   (int32_t)init_elems;
    *slab_index = si;
    *local_index = k - base;
}

/* ── Initialize ───────────────────────────────────────────────────── */

static inline bool ulist_init_ex(UList* list, uint16_t stride,
                                       uint16_t init_elems) {
    if (!stride || init_elems < 4 || (init_elems & (init_elems - 1)))
        return false;
    list->slab_data = (uint8_t**)malloc(sizeof(uint8_t*) * 4);
    if (!list->slab_data) return false;

    /* Allocate the first slab */
    size_t first_size = (size_t)init_elems * stride;
    list->slab_data[0] = (uint8_t*)malloc(first_size);
    if (!list->slab_data[0]) {
        free(list->slab_data);
        return false;
    }

    list->slab_rc = NULL;     /* no COW sharing by default */
    list->slab_count = 1;
    list->slab_cap = 4;
    list->count = 0;
    list->capacity = init_elems;
    list->stride = stride;
    list->init_elems = init_elems;
    list->is_flat = false;
    return true;
}

/* Flat keeps the common list ABI, but addresses every element in one
 * allocation. Default lists retain their CLZ-indexed, non-moving slabs. */
static inline bool ulist_init_flat(UList* list, uint16_t stride, int32_t capacity) {
    if (!stride || capacity < 0) return false;
    if (capacity < 4) capacity = 4;
    if ((size_t)capacity > SIZE_MAX / stride) return false;
    uint8_t** data = (uint8_t**)malloc(4 * sizeof(uint8_t*));
    if (!data) return false;
    data[0] = (uint8_t*)malloc((size_t)capacity * stride);
    if (!data[0]) { free(data); return false; }
    *list = (UList){.slab_data=data, .slab_count=1, .slab_cap=4,
                   .capacity=capacity, .stride=stride, .init_elems=4,
                   .is_flat=true};
    return true;
}

static inline void ulist_release_slab(UList* list, int32_t index) {
    if (list->slab_rc && list->slab_rc[index]) {
        if (--*list->slab_rc[index] == 0) {
            free(list->slab_data[index]);
            free(list->slab_rc[index]);
        }
        list->slab_rc[index] = NULL;
    } else {
        free(list->slab_data[index]);
    }
    list->slab_data[index] = NULL;
}

static inline bool ulist_flat_extend(UList* list) {
    if (list->capacity <= 0 || list->capacity == INT32_MAX) return false;
    int32_t capacity = list->capacity > INT32_MAX / 2 ? INT32_MAX : list->capacity * 2;
    if ((size_t)capacity > SIZE_MAX / list->stride) return false;
    uint8_t* data = (uint8_t*)malloc((size_t)capacity * list->stride);
    if (!data) return false;
    memcpy(data, list->slab_data[0], (size_t)list->count * list->stride);
    ulist_release_slab(list, 0);
    list->slab_data[0] = data;
    list->capacity = capacity;
    return true;
}

static inline bool ulist_init(UList* list, uint16_t stride) {
    return ulist_init_ex(list, stride, ULIST_INIT_ELEMS);
}

/* ── Internal: extend with a new slab ─────────────────────────────── */

static inline bool ulist_extend(UList* list) {
    if (list->is_flat) return ulist_flat_extend(list);
    /* New slab has 2x the elements of the last one.
     * Slab i has init_elems * 2^i elements. */
    if (list->slab_count < 1 || list->slab_count >= ULIST_MAX_SLABS || list->slab_count >= 31 || list->capacity < 0)
        return false;
    uint64_t wide_elems = (uint64_t)list->init_elems << list->slab_count;
    if (!list->init_elems || !list->stride || wide_elems > (uint64_t)(INT32_MAX - list->capacity) || wide_elems > SIZE_MAX / list->stride)
        return false;
    int32_t new_elems = (int32_t)wide_elems;
    size_t new_size = (size_t)new_elems * list->stride;

    uint8_t* data = (uint8_t*)malloc(new_size);
    if (!data) return false;

    /* Grow slab_data array if needed */
    if (list->slab_count >= list->slab_cap) {
        int32_t new_cap = list->slab_cap * 2;
        uint8_t** new_ptrs = (uint8_t**)realloc(list->slab_data,
                                                  sizeof(uint8_t*) * new_cap);
        if (!new_ptrs) {
            free(data);
            return false;
        }
        list->slab_data = new_ptrs;
        /* Grow slab_rc array too if COW tracking is active */
        if (list->slab_rc) {
            int32_t** new_rc = (int32_t**)realloc(list->slab_rc,
                                                    sizeof(int32_t*) * new_cap);
            if (!new_rc) {
                free(data);
                return false;
            }
            /* Zero-init new slots */
            for (int32_t j = list->slab_cap; j < new_cap; j++)
                new_rc[j] = NULL;
            list->slab_rc = new_rc;
        }
        list->slab_cap = new_cap;
    }

    list->slab_data[list->slab_count] = data;
    if (list->slab_rc) list->slab_rc[list->slab_count] = NULL;
    list->slab_count++;
    list->capacity += new_elems;
    return true;
}

/* ── Get: O(1) random access ─────────────────────────────────────── */

/* Returns pointer to element at index k. No bounds check. */
static inline void* ulist_get_ptr(const UList* list, int32_t k) {
    if (list->is_flat) return list->slab_data[0] + (size_t)k * list->stride;
    int32_t si, li;
    ulist_locate(k, list->init_elems, &si, &li);
    return list->slab_data[si] + (size_t)li * list->stride;
}

/* Prefetch element at index k into L1 cache for reading.
 * No bounds check — caller must ensure k is valid. */
static inline void ulist_prefetch(const UList* list, int32_t k) {
    __builtin_prefetch(ulist_get_ptr(list, k), 0, 1);
}

/* Bounds-checked version. Returns NULL if out of range. */
static inline void* ulist_get_ptr_checked(const UList* list,
                                                int32_t k) {
    if (k < 0 || k >= list->count) return NULL;
    return ulist_get_ptr(list, k);
}

/* Explicit slab-to-Flat transfer. The source's allocation and aliases are
 * unchanged. Callers must establish shallow element ownership separately. */
static inline bool ulist_copy_flat(const UList* source, UList* target) {
    UList fresh;
    if (!ulist_init_flat(&fresh, source->stride, source->count)) return false;
    for (int32_t i = 0; i < source->count; i++)
        memcpy(fresh.slab_data[0] + (size_t)i * source->stride,
               ulist_get_ptr(source, i), source->stride);
    fresh.count = source->count;
    *target = fresh;
    return true;
}

/* ── COW slab separation ─────────────────────────────────────────── */

/* If slab at slab_index is shared (rc > 1), copy it and decrement
 * the old slab's refcount. After this, the slab is exclusively owned. */
static inline bool ulist_cow_separate_slab(UList* list, int32_t slab_index) {
    if (!list->slab_rc) return true;  /* no COW → nothing to do */
    if (!list->slab_rc[slab_index]) return true;  /* no tracking → owned */
    if (*list->slab_rc[slab_index] <= 1) return true;  /* already exclusive */

    /* Compute slab size: slab i has init_elems * 2^i elements */
    int32_t slab_elems = list->is_flat ? list->capacity : (int32_t)list->init_elems << slab_index;
    size_t slab_bytes = (size_t)slab_elems * list->stride;

    uint8_t* copy = (uint8_t*)malloc(slab_bytes);
    if (!copy) return false;
    memcpy(copy, list->slab_data[slab_index], slab_bytes);

    /* New copy gets its own refcount */
    int32_t* new_rc = (int32_t*)malloc(sizeof(int32_t));
    if (!new_rc) { free(copy); return false; }
    *new_rc = 1;

    /* Commit only after every allocation succeeds. */
    (*list->slab_rc[slab_index])--;

    list->slab_data[slab_index] = copy;
    list->slab_rc[slab_index] = new_rc;
    return true;
}

/* ── Set: write element at index ──────────────────────────────────── */

/* Write element data at index k. No bounds check.
 * If the target slab is COW-shared, separates it first. */
static inline bool ulist_set(UList* list, int32_t k,
                                   const void* elem) {
    /* COW write barrier: separate shared slab before writing */
    if (list->slab_rc) {
        int32_t si, li;
        if (list->is_flat) si = 0;
        else ulist_locate(k, list->init_elems, &si, &li);
        if (!ulist_cow_separate_slab(list, si)) return false;
    }
    void* dst = ulist_get_ptr(list, k);
    memcpy(dst, elem, list->stride);
    return true;
}

/* ── Push: O(1) append ────────────────────────────────────────────── */

/* Append element to end. Returns pointer to the new slot, or NULL on OOM. */
static inline void* ulist_push(UList* list, const void* elem) {
    /* A direct runtime caller may append an element from this same Flat
     * buffer. Preserve its offset across growth/COW relocation. */
    uintptr_t offset = 0;
    bool aliases = false;
    if (elem && list->is_flat) {
        uintptr_t base = (uintptr_t)list->slab_data[0], address = (uintptr_t)elem;
        aliases = address >= base && address - base < (size_t)list->count * list->stride;
        if (aliases) offset = address - base;
    }
    if (list->count >= list->capacity) {
        if (!ulist_extend(list)) return NULL;
    }
    if(list->slab_rc){
        int32_t slab_index,local_index;
        if (list->is_flat) slab_index = 0;
        else ulist_locate(list->count,list->init_elems,&slab_index,&local_index);
        if(!ulist_cow_separate_slab(list,slab_index))return NULL;
    }
    if (aliases) elem = list->slab_data[0] + offset;
    void* dst = ulist_get_ptr(list, list->count);
    if (elem) {
        memcpy(dst, elem, list->stride);
    }
    list->count++;
    return dst;
}

/* Push and return the index of the new element. Returns -1 on OOM. */
static inline int32_t ulist_push_idx(UList* list, const void* elem) {
    int32_t idx = list->count;
    if (!ulist_push(list, elem)) return -1;
    return idx;
}

/* ── Pop: remove last element ─────────────────────────────────────── */

/* Remove and optionally copy out the last element. Returns false if empty. */
static inline bool ulist_pop(UList* list, void* out) {
    if (list->count <= 0) return false;
    list->count--;
    if (out) {
        void* src = ulist_get_ptr(list, list->count);
        memcpy(out, src, list->stride);
    }

    /* Shrink: free last slab when count drops below its start.
     * Slab i starts at base = init_elems * (2^i - 1).
     * We keep at least slab 0. */
    while (!list->is_flat && list->slab_count > 1) {
        int32_t last_slab_start = (int32_t)(
            (uint32_t)list->init_elems *
            (((uint32_t)1 << (list->slab_count - 1)) - 1)
        );
        if (list->count > last_slab_start) break;
        list->slab_count--;
        int32_t freed_elems = (int32_t)list->init_elems << list->slab_count;
        list->capacity -= freed_elems;
        ulist_release_slab(list, list->slab_count);
    }

    return true;
}

/* ── Length ────────────────────────────────────────────────────────── */

static inline int32_t ulist_len(const UList* list) {
    return list->count;
}

/* ── Clear: remove all elements, keep first slab ──────────────────── */

static inline void ulist_clear(UList* list) {
    if (list->is_flat) { list->count = 0; return; }
    /* Free all slabs except the first, respecting COW sharing */
    for (int32_t i = 1; i < list->slab_count; i++) {
        ulist_release_slab(list, i);
    }
    /* Count alone is private metadata. A later write separates slab 0. */
    list->slab_count = 1;
    list->count = 0;
    list->capacity = list->init_elems;
}

/* ── Free: release all memory ─────────────────────────────────────── */

static inline void ulist_free(UList* list) {
    for (int32_t i = 0; i < list->slab_count; i++) {
        ulist_release_slab(list, i);
    }
    free(list->slab_data);
    free(list->slab_rc);  /* NULL-safe */
    list->slab_data = NULL;
    list->slab_rc = NULL;
    list->slab_count = 0;
    list->slab_cap = 0;
    list->count = 0;
    list->capacity = 0;
    list->is_flat = false;
}

/* ── COW clone: share slabs by refcount ──────────────────────────── */

/* Clone a list, sharing all slab data via refcounts. The clone's
 * slab_data pointers alias the source's. On write (via ulist_set),
 * the COW barrier copies the slab being written. O(slab_count) rather
 * than O(element_count). For a 1000-element list with init_elems=4,
 * that's ~8 slabs vs 1000 elements. */
static inline bool ulist_clone_cow(const UList* src, UList* dst) {
    if (src == dst) return false;
    int32_t slab_cap = src->slab_count > 4 ? src->slab_count : 4;
    UList fresh = *src;
    fresh.slab_cap = slab_cap;
    fresh.slab_data = (uint8_t**)malloc(sizeof(uint8_t*) * slab_cap);
    if (!fresh.slab_data) return false;
    fresh.slab_rc = (int32_t**)calloc(slab_cap, sizeof(int32_t*));
    if (!fresh.slab_rc) { free(fresh.slab_data); return false; }
    int32_t** source_rc = src->slab_rc;
    if (!source_rc) source_rc = (int32_t**)calloc(src->slab_cap, sizeof(int32_t*));
    if (!source_rc) { free(fresh.slab_rc); free(fresh.slab_data); return false; }
    UList* mut_src = (UList*)src;

    /* Stage all tracking before changing either list. A failed clone must
     * not attach partial tracking to a borrowed source or overwrite dst. */
    for (int32_t i = 0; i < src->slab_count; i++) {
        fresh.slab_rc[i] = source_rc[i];
        if (!fresh.slab_rc[i]) {
            fresh.slab_rc[i] = (int32_t*)malloc(sizeof(int32_t));
            if (!fresh.slab_rc[i]) goto failed;
            *fresh.slab_rc[i] = 1;
        } else if (*fresh.slab_rc[i] == INT32_MAX) {
            goto failed;
        }
    }

    /* Only successful tracking is attached. */
    mut_src->slab_rc = source_rc;
    for (int32_t i = 0; i < src->slab_count; i++) {
        source_rc[i] = fresh.slab_rc[i];
        (*source_rc[i])++;
        fresh.slab_data[i] = src->slab_data[i];
    }
    *dst = fresh;
    return true;

failed:
    for (int32_t i = 0; i < src->slab_count; i++)
        if (!source_rc[i]) free(fresh.slab_rc[i]);
    if (!src->slab_rc) free(source_rc);
    free(fresh.slab_rc);
    free(fresh.slab_data);
    return false;
}

/* ── Iterator ─────────────────────────────────────────────────────── */

/* No per-element index computation. Hold current slab pointer and
 * remaining count. Advance pointer by stride, decrement count. When
 * count hits zero, load next slab. Within each slab, elements are
 * contiguous — the hardware prefetcher works. */

typedef struct {
    const uint8_t*   ptr;          /* current element pointer */
    int32_t          remaining;    /* elements left in current slab */
    int32_t          slab_idx;     /* current slab index */
    int32_t          total_left;   /* elements left total */
    const UList* list;         /* back-pointer for slab transitions */
} UListIter;

static inline UListIter ulist_iter_begin(const UList* list) {
    UListIter it;
    it.list = list;
    it.total_left = list->count;
    it.slab_idx = 0;
    if (list->count > 0) {
        it.ptr = list->slab_data[0];
        /* Elements in slab 0 */
        int32_t slab0_cap = list->is_flat ? list->capacity : list->init_elems;
        it.remaining = (list->count < slab0_cap) ? list->count : slab0_cap;
    } else {
        it.ptr = NULL;
        it.remaining = 0;
    }
    return it;
}

static inline bool ulist_iter_valid(const UListIter* it) {
    return it->total_left > 0;
}

static inline const void* ulist_iter_get(const UListIter* it) {
    return it->ptr;
}

static inline void ulist_iter_next(UListIter* it) {
    it->total_left--;
    it->remaining--;
    if (it->remaining > 0) {
        it->ptr += it->list->stride;
    } else if (it->total_left > 0) {
        /* Move to next slab */
        it->slab_idx++;
        it->ptr = it->list->slab_data[it->slab_idx];
        /* Elements in slab i = init_elems * 2^i */
        int32_t slab_cap = (int32_t)it->list->init_elems << it->slab_idx;
        it->remaining = (it->total_left < slab_cap) ?
                        it->total_left : slab_cap;
    }
}

/* Convenience macro for iteration */
#define ULIST_FOREACH(list, type, var) \
    for (UListIter _it = ulist_iter_begin(list); \
         ulist_iter_valid(&_it); \
         ulist_iter_next(&_it)) \
        for (type* var = (type*)ulist_iter_get(&_it), *_once = var; \
             _once; _once = NULL)

/* ── Typed accessors for common element types ─────────────────────── */

/* UVal list (stride=16) */
#ifdef U_VAL_H

static inline bool ulist_init_uval(UList* list) {
    return ulist_init(list, sizeof(UVal));
}

static inline UVal ulist_get_uval(const UList* list, int32_t k) {
    UVal result;
    memcpy(&result, ulist_get_ptr(list, k), sizeof(UVal));
    return result;
}

static inline void ulist_set_uval(UList* list, int32_t k, UVal v) {
    ulist_set(list, k, &v);
}

static inline int32_t ulist_push_uval(UList* list, UVal v) {
    return ulist_push_idx(list, &v);
}

#endif /* U_VAL_H */

/* uint64_t hash list (stride=8) */

static inline bool ulist_init_u64(UList* list) {
    return ulist_init(list, sizeof(uint64_t));
}

static inline uint64_t ulist_get_u64(const UList* list, int32_t k) {
    uint64_t result;
    memcpy(&result, ulist_get_ptr(list, k), sizeof(uint64_t));
    return result;
}

static inline void ulist_set_u64(UList* list, int32_t k, uint64_t v) {
    ulist_set(list, k, &v);
}

static inline int32_t ulist_push_u64(UList* list, uint64_t v) {
    return ulist_push_idx(list, &v);
}

#endif /* U_LIST_H */
