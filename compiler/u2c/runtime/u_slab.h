/* u_slab.h — Slab chain allocator for U
 *
 * Every owner in U has a slab chain. Allocations bump a pointer within
 * the current slab. When a slab fills, a new slab twice the size is
 * linked in.
 *
 * Layout:
 *   Owner
 *    └─ slab_ptrs: [ptr0, ptr1, ptr2, ...]
 *                    │      │      │
 *                    ▼      ▼      ▼
 *                  4KB    8KB   16KB   ...
 *
 * Allocation:  bump pointer, ~2.5ns. No per-object header.
 * Deallocation: walk chain, free each slab. O(log n) frees.
 *
 * The chain for n total bytes has at most ⌈log₂(n/initial)⌉ slabs.
 * Each slab is a power-of-2 allocation — exactly what system allocators
 * optimize for.
 */

#ifndef U_SLAB_H
#define U_SLAB_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* ── Configuration ────────────────────────────────────────────────── */

#ifndef USLAB_INITIAL_SIZE
#define USLAB_INITIAL_SIZE  4096   /* 4KB first slab */
#endif

#ifndef USLAB_MAX_SLABS
#define USLAB_MAX_SLABS     32     /* supports up to 4KB * 2^31 = 8TB */
#endif

/* Default alignment for slab allocations */
#ifndef USLAB_DEFAULT_ALIGN
#define USLAB_DEFAULT_ALIGN 16     /* matches UVal alignment */
#endif

/* ── Slab: one contiguous block ───────────────────────────────────── */

typedef struct USlab {
    uint8_t*      data;       /* the raw allocation */
    size_t        capacity;   /* total bytes in this slab */
    size_t        used;       /* bytes consumed so far (bump pointer) */
    struct USlab* next;       /* next slab in chain (newer, larger) */
} USlab;

/* ── Slab Chain: the owner's allocator ────────────────────────────── */

typedef struct {
    USlab*    head;            /* first (smallest) slab */
    USlab*    current;         /* slab currently being bumped */
    USlab**   slab_ptrs;       /* array of data pointers for O(1) index */
    int32_t   slab_count;      /* number of slabs in chain */
    int32_t   slab_cap;        /* capacity of slab_ptrs array */
    size_t    total_allocated;  /* total bytes across all slabs */
    size_t    total_used;       /* total bytes consumed */
} USlabChain;

/* ── Internal: create a single slab ───────────────────────────────── */

static inline USlab* uslab_create(size_t capacity) {
    USlab* s = (USlab*)malloc(sizeof(USlab));
    if (!s) return NULL;
    s->data = (uint8_t*)malloc(capacity);
    if (!s->data) {
        free(s);
        return NULL;
    }
    s->capacity = capacity;
    s->used = 0;
    s->next = NULL;
    return s;
}

/* ── Initialize a slab chain ──────────────────────────────────────── */

static inline bool uslab_chain_init(USlabChain* chain) {
    USlab* first = uslab_create(USLAB_INITIAL_SIZE);
    if (!first) return false;

    chain->slab_ptrs = (USlab**)malloc(sizeof(USlab*) * 4);
    if (!chain->slab_ptrs) {
        free(first->data);
        free(first);
        return false;
    }

    chain->head = first;
    chain->current = first;
    chain->slab_ptrs[0] = first;
    chain->slab_count = 1;
    chain->slab_cap = 4;
    chain->total_allocated = USLAB_INITIAL_SIZE;
    chain->total_used = 0;
    return true;
}

/* ── Internal: grow the slab_ptrs array ───────────────────────────── */

static inline bool uslab_chain_grow_ptrs(USlabChain* chain) {
    int32_t new_cap = chain->slab_cap * 2;
    USlab** new_ptrs = (USlab**)realloc(chain->slab_ptrs,
                                        sizeof(USlab*) * new_cap);
    if (!new_ptrs) return false;
    chain->slab_ptrs = new_ptrs;
    chain->slab_cap = new_cap;
    return true;
}

/* ── Internal: link a new slab (double the size) ──────────────────── */

static inline bool uslab_chain_extend(USlabChain* chain) {
    size_t new_size = chain->current->capacity * 2;
    USlab* s = uslab_create(new_size);
    if (!s) return false;

    /* grow slab_ptrs if needed */
    if (chain->slab_count >= chain->slab_cap) {
        if (!uslab_chain_grow_ptrs(chain)) {
            free(s->data);
            free(s);
            return false;
        }
    }

    chain->current->next = s;
    chain->current = s;
    chain->slab_ptrs[chain->slab_count] = s;
    chain->slab_count++;
    chain->total_allocated += new_size;
    return true;
}

/* ── Allocate from the slab chain ─────────────────────────────────── */

/* Aligned allocation — the workhorse. */
static inline void* uslab_alloc_aligned(USlabChain* chain, size_t size,
                                         size_t align) {
    if (!chain || !chain->current || !align || (align & (align - 1)) ||
        size > SIZE_MAX - align || size > SIZE_MAX - chain->total_used)
        return NULL;
    USlab* s = chain->current;
    for (;;) {
        uintptr_t base = (uintptr_t)s->data;
        if (s->used > s->capacity || base > UINTPTR_MAX - s->used ||
            base + s->used > UINTPTR_MAX - (align - 1)) return NULL;
        uintptr_t aligned = (base + s->used + align - 1) & ~(uintptr_t)(align - 1);
        size_t offset = (size_t)(aligned - base);
        if (offset <= s->capacity && size <= s->capacity - offset) {
            s->used = offset + size;
            chain->current = s;
            chain->total_used += size;
            return (void*)aligned;
        }
        /* Reset keeps slabs for reuse. Never overwrite a cached next link:
         * that loses the old allocation and defeats request reclamation. */
        if (!s->next) break;
        s = s->next;
    }
    size_t needed = size + align;
    size_t next_size = s->capacity <= SIZE_MAX / 2 ? s->capacity * 2 : SIZE_MAX;
    while (next_size < needed) {
        if (next_size > SIZE_MAX / 2) { next_size = needed; break; }
        next_size *= 2;
    }
    if (chain->slab_count >= USLAB_MAX_SLABS ||
        next_size > SIZE_MAX - chain->total_allocated) return NULL;
    USlab* fresh = uslab_create(next_size);
    if (!fresh) return NULL;
    if (chain->slab_count >= chain->slab_cap && !uslab_chain_grow_ptrs(chain)) {
        free(fresh->data); free(fresh); return NULL;
    }
    s->next = fresh;
    chain->slab_ptrs[chain->slab_count++] = fresh;
    chain->total_allocated += next_size;
    chain->current = fresh;
    uintptr_t base = (uintptr_t)fresh->data;
    uintptr_t aligned = (base + align - 1) & ~(uintptr_t)(align - 1);
    size_t offset = (size_t)(aligned - base);
    fresh->used = offset + size;
    chain->total_used += size;
    return (void*)aligned;
}

/* Default-aligned allocation. Returns NULL on OOM.
 * Typical cost: ~2.5ns (one add, one compare, one store). */
static inline void* uslab_alloc(USlabChain* chain, size_t size) {
    return uslab_alloc_aligned(chain, size, USLAB_DEFAULT_ALIGN);
}

/* ── Allocate and zero-fill ───────────────────────────────────────── */

static inline void* uslab_calloc(USlabChain* chain, size_t count,
                                  size_t elem_size) {
    if (elem_size && count > SIZE_MAX / elem_size) return NULL;
    size_t total = count * elem_size;
    void* p = uslab_alloc(chain, total);
    if (p) memset(p, 0, total);
    return p;
}

/* ── Allocate a copy of data ──────────────────────────────────────── */

static inline void* uslab_memdup(USlabChain* chain, const void* src,
                                  size_t size) {
    void* p = uslab_alloc(chain, size);
    if (p) memcpy(p, src, size);
    return p;
}

/* ── Duplicate a string into the slab chain ───────────────────────── */

static inline char* uslab_strdup(USlabChain* chain, const char* str) {
    size_t len = strlen(str) + 1;
    return (char*)uslab_memdup(chain, str, len);
}

/* ── Reset: reuse slabs without freeing ───────────────────────────── */

/* Resets all slabs to empty. The slab chain structure is preserved,
 * so no reallocation on the next use cycle. Good for request scoping. */
static inline void uslab_chain_reset(USlabChain* chain) {
    USlab* s = chain->head;
    while (s) {
        s->used = 0;
        s = s->next;
    }
    chain->current = chain->head;
    chain->total_used = 0;
}

/* ── Free: release all memory ─────────────────────────────────────── */

/* Walk the chain, free each slab. O(log n) frees for n total bytes. */
static inline void uslab_chain_free(USlabChain* chain) {
    USlab* s = chain->head;
    while (s) {
        USlab* next = s->next;
        free(s->data);
        free(s);
        s = next;
    }
    free(chain->slab_ptrs);

    chain->head = NULL;
    chain->current = NULL;
    chain->slab_ptrs = NULL;
    chain->slab_count = 0;
    chain->slab_cap = 0;
    chain->total_allocated = 0;
    chain->total_used = 0;
}

/* ── Query: chain statistics ──────────────────────────────────────── */

static inline size_t uslab_chain_allocated(const USlabChain* chain) {
    return chain->total_allocated;
}

static inline size_t uslab_chain_used(const USlabChain* chain) {
    return chain->total_used;
}

static inline int32_t uslab_chain_slab_count(const USlabChain* chain) {
    return chain->slab_count;
}

/* How much space remains in the current slab (before alignment) */
static inline size_t uslab_chain_remaining(const USlabChain* chain) {
    return chain->current->capacity - chain->current->used;
}

/* ── Thread-local slab chain (for request scoping) ────────────────── */

#ifdef USLAB_THREAD_LOCAL

static _Thread_local USlabChain* _uslab_tl_chain = NULL;

static inline void uslab_tl_set(USlabChain* chain) {
    _uslab_tl_chain = chain;
}

static inline USlabChain* uslab_tl_get(void) {
    return _uslab_tl_chain;
}

/* Allocate from the thread-local slab chain. Returns NULL if no chain. */
static inline void* uslab_tl_alloc(size_t size) {
    if (!_uslab_tl_chain) return NULL;
    return uslab_alloc(_uslab_tl_chain, size);
}

/* Request lifecycle helpers */
static inline bool uslab_request_begin(void) {
    USlabChain* chain = (USlabChain*)malloc(sizeof(USlabChain));
    if (!chain) return false;
    if (!uslab_chain_init(chain)) {
        free(chain);
        return false;
    }
    uslab_tl_set(chain);
    return true;
}

static inline void uslab_request_end(void) {
    USlabChain* chain = uslab_tl_get();
    if (chain) {
        uslab_chain_free(chain);
        free(chain);
        uslab_tl_set(NULL);
    }
}

#endif /* USLAB_THREAD_LOCAL */

#endif /* U_SLAB_H */
