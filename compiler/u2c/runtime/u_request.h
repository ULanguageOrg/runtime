/* u_request.h — Request-scoped slab-chain allocator
 *
 * Wire the slab-chain allocator into per-request lifecycles.
 * Each worker thread gets a thread-local slab chain. The
 * worker loop calls:
 *
 *   u_request_begin()  — create/reset slab chain for this request
 *   ... handler code ... (all allocations go to request slab)
 *   u_request_end()    — free the slab chain (instant dealloc)
 *
 * For MVCC (<< operator), values that escape request scope
 * must be promoted to heap before CAS. u_request_promote()
 * copies a slab-allocated value to malloc'd memory.
 *
 * Design:
 *   - Thread-local USlabChain* for request-scoped allocation
 *   - u_request_alloc() is the fast path (~2.5ns bump pointer)
 *   - u_request_end() frees entire chain in one shot
 *   - Promotion API for MVCC escape analysis
 *   - Stats tracking for benchmarking
 */

#ifndef U_REQUEST_H
#define U_REQUEST_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "u_slab.h"
#include "u_val.h"
#include "u_map.h"

/* ── Thread-local request context ────────────────────────────────── */

/* Stats for benchmarking request-scoped allocation. */
typedef struct {
    uint64_t alloc_count;       /* number of allocations this request */
    uint64_t alloc_bytes;       /* total bytes allocated this request */
    uint64_t promote_count;     /* number of values promoted to heap */
    uint64_t promote_bytes;     /* total bytes promoted */
    uint64_t slab_count;        /* number of slabs used this request */
} URequestStats;

/* Hook function types — set by u_php_sapi.h after it's included.
 * This avoids a hard dependency on u_php_sapi.h from u_request.h. */
typedef void (*URequestHookFn)(void);

/* A resource has a request lifetime even when its payload uses malloc.
 * Records live in the request arena; cancellation is O(1), and callbacks run
 * before that arena is reset. No callback may inspect a prior request. */
typedef struct URequestResource {
    struct URequestResource* previous;
    void (*destroy)(void*);
    void* value;
} URequestResource;

/* Per-request context. One per thread. */
typedef struct {
    USlabChain*    chain;       /* the slab chain for this request */
    URequestResource* resources; /* non-arena payloads owned by this request */
    bool           active;      /* true between begin/end */
    URequestStats  stats;       /* per-request stats */
    URequestStats  lifetime;    /* cumulative stats across requests */
    uint64_t       request_count; /* total requests handled */
    /* SAPI lifecycle hooks — wired up by u_request_wire_sapi() */
    URequestHookFn on_begin;    /* called after slab init (e.g. u_php_sapi_init) */
    URequestHookFn on_before_end; /* called before slab reset (e.g. run shutdown fns) */
    URequestHookFn on_end;      /* called after shutdown (e.g. u_php_sapi_shutdown) */
} URequestContext;

/* ── Thread-local storage ────────────────────────────────────────── */

/* Using C11 _Thread_local. For older compilers, use __thread (GCC/Clang)
 * or __declspec(thread) (MSVC). */

#ifndef U_THREAD_LOCAL
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define U_THREAD_LOCAL _Thread_local
#elif defined(__GNUC__) || defined(__clang__)
#define U_THREAD_LOCAL __thread
#elif defined(_MSC_VER)
#define U_THREAD_LOCAL __declspec(thread)
#else
#define U_THREAD_LOCAL /* fallback: not thread-safe */
#endif
#endif

static U_THREAD_LOCAL URequestContext _u_request_ctx = {
    .chain = NULL,
    .active = false,
    .stats = {0},
    .lifetime = {0},
    .request_count = 0,
};

/* ── Access the current request context ──────────────────────────── */

static inline URequestContext* u_request_context(void) {
    return &_u_request_ctx;
}

static inline bool u_request_active(void) {
    return _u_request_ctx.active;
}

static inline void u_request_release_resources(void) {
    URequestContext* ctx = &_u_request_ctx;
    while (ctx->resources) {
        URequestResource* resource = ctx->resources;
        ctx->resources = resource->previous;
        void* value = resource->value;
        resource->value = NULL;
        if (value) resource->destroy(value);
    }
}

static inline URequestResource* u_request_register_resource(void (*destroy)(void*), void* value) {
    URequestContext* ctx = &_u_request_ctx;
    if (!ctx->active || !ctx->chain || !destroy) return NULL;
    URequestResource* resource = uslab_alloc(ctx->chain, sizeof(*resource));
    if (!resource) return NULL;
    *resource = (URequestResource){.previous=ctx->resources, .destroy=destroy, .value=value};
    ctx->resources = resource;
    return resource;
}

static inline void u_request_cancel_resource(URequestResource* resource) {
    if (resource) resource->value = NULL;
}

/* ── Begin request ───────────────────────────────────────────────── */

/* Called at the start of each request handler.
 * Creates a fresh slab chain (or reuses the existing one). */
static inline bool u_request_begin(void) {
    URequestContext* ctx = &_u_request_ctx;

    /* Complete an unfinished request before reusing its resource records. */
    u_request_release_resources();

    /* If we still have a chain from a previous request, reset it */
    if (ctx->chain) {
        uslab_chain_reset(ctx->chain);
    } else {
        /* First request on this thread — allocate the chain struct itself
         * on the heap (it persists across requests). */
        ctx->chain = (USlabChain*)malloc(sizeof(USlabChain));
        if (!ctx->chain) return false;
        if (!uslab_chain_init(ctx->chain)) {
            free(ctx->chain);
            ctx->chain = NULL;
            return false;
        }
    }

    ctx->active = true;

    /* Reset per-request stats */
    memset(&ctx->stats, 0, sizeof(URequestStats));
    ctx->request_count++;

    /* Fire SAPI begin hook (initializes thread-local PHP state) */
    if (ctx->on_begin) ctx->on_begin();

    return true;
}

/* ── Allocate from request slab ──────────────────────────────────── */

/* Fast-path allocation from the request's slab chain.
 * Falls back to malloc if no request is active. */
static inline void* u_request_alloc(size_t size) {
    URequestContext* ctx = &_u_request_ctx;

    if (ctx->active && ctx->chain) {
        void* ptr = uslab_alloc(ctx->chain, size);
        if (ptr) {
            ctx->stats.alloc_count++;
            ctx->stats.alloc_bytes += size;
            return ptr;
        }
    }

    /* Fallback to heap */
    return malloc(size);
}

/* Allocate zeroed memory from request slab. */
static inline void* u_request_calloc(size_t count, size_t size) {
    if (size && count > SIZE_MAX / size) return NULL;
    size_t total = count * size;
    void* ptr = u_request_alloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

/* ── Promote: copy slab-allocated data to heap (MVCC escape) ────── */

/* When a value created during a request needs to survive past
 * u_request_end() (e.g., for MVCC << CAS), promote it to heap.
 *
 * The promote functions copy data to malloc'd memory. The caller
 * is responsible for freeing the heap copy. */

/* Promote a raw block of memory. */
static inline void* u_request_promote(const void* slab_ptr, size_t size) {
    URequestContext* ctx = &_u_request_ctx;

    void* heap_ptr = malloc(size);
    if (!heap_ptr) return NULL;
    memcpy(heap_ptr, slab_ptr, size);

    ctx->stats.promote_count++;
    ctx->stats.promote_bytes += size;

    return heap_ptr;
}

/* Promote a UMap to a heap-allocated copy.
 * Returns a new UMap* that uses malloc'd storage. */
static inline UMap* u_request_promote_map(const UMap* slab_map) {
    URequestContext* ctx = &_u_request_ctx;

    UMap* heap_map = (UMap*)malloc(sizeof(UMap));
    if (!heap_map) return NULL;
    if (!umap_clone(slab_map, heap_map)) {
        free(heap_map);
        return NULL;
    }

    ctx->stats.promote_count++;
    ctx->stats.promote_bytes += sizeof(UMap);

    return heap_map;
}

/* ── End request ─────────────────────────────────────────────────── */

/* Called at the end of each request handler.
 * Resets the slab chain (instant deallocation of everything). */
static inline void u_request_end(void) {
    URequestContext* ctx = &_u_request_ctx;
    if (!ctx->active) return;

    /* Run shutdown functions before tearing down (like PHP) */
    if (ctx->on_before_end) ctx->on_before_end();

    /* Record slab count for stats */
    if (ctx->chain) {
        ctx->stats.slab_count = (uint64_t)ctx->chain->slab_count;
    }

    /* Accumulate into lifetime stats */
    ctx->lifetime.alloc_count += ctx->stats.alloc_count;
    ctx->lifetime.alloc_bytes += ctx->stats.alloc_bytes;
    ctx->lifetime.promote_count += ctx->stats.promote_count;
    ctx->lifetime.promote_bytes += ctx->stats.promote_bytes;
    ctx->lifetime.slab_count += ctx->stats.slab_count;

    /* SAPI shutdown (frees OB buffer etc.) — after stats, before slab reset */
    if (ctx->on_end) ctx->on_end();

    u_request_release_resources();

    /* Reset the chain (keeps the first slab for reuse) */
    if (ctx->chain) {
        uslab_chain_reset(ctx->chain);
    }

    ctx->active = false;
}

/* ── Shutdown: free thread resources ─────────────────────────────── */

/* Called when a worker thread exits. Frees the chain struct itself. */
static inline void u_request_shutdown(void) {
    URequestContext* ctx = &_u_request_ctx;
    u_request_release_resources();
    if (ctx->chain) {
        uslab_chain_free(ctx->chain);
        free(ctx->chain);
        ctx->chain = NULL;
    }
    ctx->active = false;
}

/* ── Stats access ────────────────────────────────────────────────── */

static inline const URequestStats* u_request_current_stats(void) {
    return &_u_request_ctx.stats;
}

static inline const URequestStats* u_request_lifetime_stats(void) {
    return &_u_request_ctx.lifetime;
}

static inline uint64_t u_request_total_count(void) {
    return _u_request_ctx.request_count;
}

/* ── Convenience: check if pointer is in request slab ────────────── */

/* Returns true if ptr falls within one of the current request's slabs.
 * Used by MVCC to determine if a value needs promotion. */
static inline bool u_request_is_slab_ptr(const void* ptr) {
    URequestContext* ctx = &_u_request_ctx;
    if (!ctx->active || !ctx->chain) return false;

    const uint8_t* p = (const uint8_t*)ptr;
    for (int i = 0; i < ctx->chain->slab_count; i++) {
        const uint8_t* base = (const uint8_t*)ctx->chain->slab_ptrs[i]->data;
        size_t cap = ctx->chain->slab_ptrs[i]->capacity;
        if (p >= base && p < base + cap) {
            return true;
        }
    }
    return false;
}

#endif /* U_REQUEST_H */
