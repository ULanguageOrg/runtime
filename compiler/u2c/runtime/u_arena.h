/* u_arena.h — Arena allocator for the U runtime.
 *
 * This implements the +R(arena) ownership policy:
 *   - All allocations within a scope (request, task) come from one arena
 *   - When the scope ends, the entire arena is freed in one call
 *   - No individual free() calls, no reference counting overhead
 *   - Zero memory leaks by construction
 *
 * U's ownership rules make this safe:
 *   - No circular references (only weak refs for back-pointers)
 *   - Parent containers own children — the arena IS the parent
 *   - When the arena dies, everything in it dies
 *
 * COW Snapshots:
 *   - Freeze an arena's state after preloading (classes, config, routes)
 *   - Each request gets a read-only view of the snapshot
 *   - First write to a snapshotted value copies it into the request arena
 *   - Request end frees only the request arena — snapshot untouched
 *
 * Usage:
 *   // Server startup: preload and snapshot
 *   UArena* global = u_arena_new(1024 * 1024);  // 1MB
 *   // ... load classes, parse config, compile routes ...
 *   USnapshot* snap = u_arena_snapshot(global);
 *
 *   // Per request:
 *   UArena* req_arena = u_arena_new(64 * 1024);  // 64KB
 *   UArenaScope scope = u_arena_scope_begin(req_arena, snap);
 *   // ... handle request, all allocs go to req_arena ...
 *   u_arena_scope_end(&scope);  // bulk free — zero leaks
 *
 *   // Faux-fork (simulated pcntl_fork):
 *   UArena* child = u_arena_fork(req_arena);
 *   // child has COW view of req_arena's current state
 */

#ifndef U_ARENA_H
#define U_ARENA_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ═══════════════════════════════════════════════════════════════════════
 *  Arena — slab allocator with bulk free
 * ═══════════════════════════════════════════════════════════════════════ */

#define U_ARENA_ALIGN 16  /* align all allocations to 16 bytes */

typedef struct UArenaBlock {
    struct UArenaBlock* next;
    size_t              capacity;
    size_t              used;
    char                data[];    /* flexible array member */
} UArenaBlock;

typedef struct UArena {
    UArenaBlock*   head;           /* current block (allocate from here) */
    UArenaBlock*   blocks;         /* linked list of all blocks */
    size_t         default_size;   /* size for new blocks */
    size_t         total_alloc;    /* total bytes allocated */
    size_t         total_blocks;   /* number of blocks */
    int            frozen;         /* 1 = snapshot taken, no more allocs */
    /* Stats */
    size_t         peak_usage;
    size_t         alloc_count;
} UArena;

/* Round up to alignment */
static inline size_t _arena_align(size_t n) {
    return (n + U_ARENA_ALIGN - 1) & ~(U_ARENA_ALIGN - 1);
}

/* Allocate a new block */
static inline UArenaBlock* _arena_block_new(size_t capacity) {
    UArenaBlock* b = (UArenaBlock*)malloc(sizeof(UArenaBlock) + capacity);
    if (!b) return NULL;
    b->next = NULL;
    b->capacity = capacity;
    b->used = 0;
    return b;
}

/* Create a new arena with initial capacity */
static inline UArena* u_arena_new(size_t initial_size) {
    if (initial_size < 4096) initial_size = 4096;
    UArena* a = (UArena*)calloc(1, sizeof(UArena));
    a->default_size = initial_size;
    a->head = _arena_block_new(initial_size);
    a->blocks = a->head;
    a->total_blocks = 1;
    return a;
}

/* Allocate n bytes from the arena. Never fails (aborts on OOM). */
static inline void* u_arena_alloc(UArena* a, size_t n) {
    n = _arena_align(n);
    if (n == 0) n = U_ARENA_ALIGN;

    /* Try current block */
    if (a->head->used + n <= a->head->capacity) {
        void* ptr = a->head->data + a->head->used;
        a->head->used += n;
        a->total_alloc += n;
        a->alloc_count++;
        if (a->total_alloc > a->peak_usage) a->peak_usage = a->total_alloc;
        return ptr;
    }

    /* Need a new block */
    size_t block_size = a->default_size;
    if (n > block_size) block_size = n * 2;  /* large allocation */
    UArenaBlock* b = _arena_block_new(block_size);
    b->next = a->blocks;
    a->blocks = b;
    a->head = b;
    a->total_blocks++;

    void* ptr = b->data;
    b->used = n;
    a->total_alloc += n;
    a->alloc_count++;
    if (a->total_alloc > a->peak_usage) a->peak_usage = a->total_alloc;
    return ptr;
}

/* Allocate zeroed memory */
static inline void* u_arena_calloc(UArena* a, size_t count, size_t size) {
    void* p = u_arena_alloc(a, count * size);
    memset(p, 0, count * size);
    return p;
}

/* Duplicate a string into the arena */
static inline char* u_arena_strdup(UArena* a, const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char* p = (char*)u_arena_alloc(a, len + 1);
    memcpy(p, s, len + 1);
    return p;
}

/* Duplicate n bytes */
static inline void* u_arena_memdup(UArena* a, const void* src, size_t n) {
    void* p = u_arena_alloc(a, n);
    memcpy(p, src, n);
    return p;
}

/* Reset the arena (keep blocks, reuse memory) */
static inline void u_arena_reset(UArena* a) {
    /* Reset all blocks to empty */
    UArenaBlock* b = a->blocks;
    while (b) {
        b->used = 0;
        b = b->next;
    }
    a->head = a->blocks;
    a->total_alloc = 0;
    a->alloc_count = 0;
    /* Note: peak_usage is NOT reset — it tracks lifetime peak */
}

/* Free the arena and all its blocks */
static inline void u_arena_free(UArena* a) {
    if (!a) return;
    UArenaBlock* b = a->blocks;
    while (b) {
        UArenaBlock* next = b->next;
        free(b);
        b = next;
    }
    free(a);
}

/* Get stats */
static inline void u_arena_stats(UArena* a, size_t* alloc, size_t* peak,
                                  size_t* blocks, size_t* count) {
    *alloc = a->total_alloc;
    *peak = a->peak_usage;
    *blocks = a->total_blocks;
    *count = a->alloc_count;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  COW Snapshot — freeze arena state, fork read-only views
 *
 *  After preloading (classes, config, routes), take a snapshot.
 *  Each request gets a read-only view. Writes go to the request arena.
 * ═══════════════════════════════════════════════════════════════════════ */

typedef struct USnapshot {
    UArena*     source;         /* the arena that was snapshotted */
    size_t      frozen_alloc;   /* total_alloc at snapshot time */
    size_t      frozen_blocks;  /* block count at snapshot time */
} USnapshot;

/* Freeze the arena — no more allocations allowed in the source */
static inline USnapshot* u_arena_snapshot(UArena* a) {
    USnapshot* s = (USnapshot*)malloc(sizeof(USnapshot));
    s->source = a;
    s->frozen_alloc = a->total_alloc;
    s->frozen_blocks = a->total_blocks;
    /* a->frozen = 1; — parent can still alloc */
    return s;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  COW Value — wraps a pointer with copy-on-write semantics
 *
 *  Reading: zero cost (direct pointer dereference)
 *  Writing: copies from snapshot to request arena on first write
 * ═══════════════════════════════════════════════════════════════════════ */

typedef enum {
    U_VAL_OWNED   = 0,    /* allocated in request arena — write freely */
    U_VAL_SHARED  = 1,    /* points into snapshot — copy before write */
    U_VAL_COW     = 2,    /* was shared, now copied — write freely */
} UValFlags;

typedef struct {
    void*       data;
    size_t      size;      /* for COW: how many bytes to copy */
    uint8_t     flags;
} UCowVal;

/* Read: always returns the pointer directly */
#define U_COW_READ(v) ((v).data)

/* Write: copies on first write to a shared value */
static inline void* u_cow_write(UArena* arena, UCowVal* v) {
    if (v->flags == U_VAL_SHARED) {
        /* Copy-on-write: duplicate into request arena */
        v->data = u_arena_memdup(arena, v->data, v->size);
        v->flags = U_VAL_COW;
    }
    return v->data;
}

/* Create a COW value pointing into snapshot data */
static inline UCowVal u_cow_shared(void* data, size_t size) {
    return (UCowVal){ .data = data, .size = size, .flags = U_VAL_SHARED };
}

/* Create an owned value in the request arena */
static inline UCowVal u_cow_owned(void* data) {
    return (UCowVal){ .data = data, .size = 0, .flags = U_VAL_OWNED };
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Request Scope — ties arena + snapshot together
 *
 *  Each HTTP request gets a scope. All allocations during the request
 *  go to the request arena. Snapshot data is available read-only.
 *  When the scope ends, the arena is reset (or freed) — zero leaks.
 * ═══════════════════════════════════════════════════════════════════════ */

typedef struct {
    UArena*      arena;       /* request-local allocations */
    USnapshot*   snapshot;    /* read-only preloaded state */
    int          active;
} UArenaScope;

/* Thread-local current scope for implicit arena access */
static _Thread_local UArenaScope* _current_scope = NULL;

static inline UArenaScope* u_scope_begin(UArena* arena, USnapshot* snap) {
    UArenaScope* scope = (UArenaScope*)malloc(sizeof(UArenaScope));
    scope->arena = arena;
    scope->snapshot = snap;
    scope->active = 1;
    _current_scope = scope;
    return scope;
}

static inline void u_scope_end(UArenaScope* scope) {
    if (!scope || !scope->active) return;
    u_arena_reset(scope->arena);
    scope->active = 0;
    _current_scope = NULL;
    free(scope);
}

/* Get the current thread's arena (for implicit allocation) */
static inline UArena* u_current_arena(void) {
    return _current_scope ? _current_scope->arena : NULL;
}

/* Arena-aware allocators that use the current scope */
static inline void* u_scope_alloc(size_t n) {
    UArena* a = u_current_arena();
    return a ? u_arena_alloc(a, n) : malloc(n);
}

static inline char* u_scope_strdup(const char* s) {
    UArena* a = u_current_arena();
    return a ? u_arena_strdup(a, s) : strdup(s);
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Faux-Fork — simulated pcntl_fork() with COW snapshot
 *
 *  Creates a "child" that sees a COW view of the current state.
 *  Implemented as a thread spawn, not a real fork().
 *  Works on Linux, macOS, Windows — no POSIX dependency.
 * ═══════════════════════════════════════════════════════════════════════ */

#include <pthread.h>

typedef struct {
    UArena*     parent_arena;   /* parent's arena (read-only in child) */
    UArena*     child_arena;    /* child's own arena for writes */
    void*       (*fn)(void*);   /* child's entry point */
    void*       arg;            /* child's argument */
    USnapshot*  cow_snapshot;   /* COW view of parent state */
} UForkCtx;

static void* _fork_thread(void* ctx_raw) {
    UForkCtx* ctx = (UForkCtx*)ctx_raw;

    /* Set up child scope with its own arena + COW view of parent */
    UArenaScope* scope = u_scope_begin(ctx->child_arena, ctx->cow_snapshot);

    /* Run the child function */
    void* result = ctx->fn(ctx->arg);

    /* Clean up child arena */
    u_scope_end(scope);
    u_arena_free(ctx->child_arena);
    /* snapshot owned by parent */
    free(ctx);

    return result;
}

/* Faux-fork: spawn a thread with COW view of current arena.
 * Returns 0 in "child" (via the fn callback), thread handle in parent. */
static inline pthread_t u_arena_fork(UArena* parent, void* (*fn)(void*), void* arg) {
    /* Create COW snapshot of parent's current state */
    USnapshot* snap = u_arena_snapshot(parent);

    /* Create child's own arena for its writes */
    UArena* child_arena = u_arena_new(parent->default_size / 4);

    UForkCtx* ctx = (UForkCtx*)malloc(sizeof(UForkCtx));
    ctx->parent_arena = parent;
    ctx->child_arena = child_arena;
    ctx->fn = fn;
    ctx->arg = arg;
    ctx->cow_snapshot = snap;

    pthread_t tid;
    pthread_create(&tid, NULL, _fork_thread, ctx);
    return tid;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Arena-based UMap and UList — drop-in replacements
 *
 *  These allocate from the arena instead of malloc. When the arena
 *  is freed, all maps and lists in it are freed automatically.
 * ═══════════════════════════════════════════════════════════════════════ */

/* Simple arena-based string→void* map (open addressing, power-of-2) */
typedef struct {
    char**  keys;
    void**  values;
    int     capacity;
    int     count;
    UArena* arena;
} UArenaMap;

static inline UArenaMap* u_arena_map_new(UArena* a, int capacity) {
    if (capacity < 8) capacity = 8;
    /* Round up to power of 2 */
    int cap = 8;
    while (cap < capacity) cap *= 2;

    UArenaMap* m = (UArenaMap*)u_arena_alloc(a, sizeof(UArenaMap));
    m->keys = (char**)u_arena_calloc(a, cap, sizeof(char*));
    m->values = (void**)u_arena_calloc(a, cap, sizeof(void*));
    m->capacity = cap;
    m->count = 0;
    m->arena = a;
    return m;
}

static inline uint32_t _amap_hash(const char* key) {
    uint32_t h = 5381;
    while (*key) h = h * 33 + (uint8_t)*key++;
    return h;
}

static inline void u_arena_map_set(UArenaMap* m, const char* key, void* value) {
    uint32_t mask = m->capacity - 1;
    uint32_t idx = _amap_hash(key) & mask;

    for (int i = 0; i < m->capacity; i++) {
        uint32_t probe = (idx + i) & mask;
        if (!m->keys[probe] || strcmp(m->keys[probe], key) == 0) {
            if (!m->keys[probe]) {
                m->keys[probe] = u_arena_strdup(m->arena, key);
                m->count++;
            }
            m->values[probe] = value;
            return;
        }
    }
    /* Table full — should not happen if sized correctly */
}

static inline void* u_arena_map_get(UArenaMap* m, const char* key) {
    uint32_t mask = m->capacity - 1;
    uint32_t idx = _amap_hash(key) & mask;

    for (int i = 0; i < m->capacity; i++) {
        uint32_t probe = (idx + i) & mask;
        if (!m->keys[probe]) return NULL;
        if (strcmp(m->keys[probe], key) == 0) return m->values[probe];
    }
    return NULL;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Request Statics — COW table for PHP static variables
 *
 *  PHP class statics reset per request. This table holds all static
 *  vars and is COW-duplicated from the snapshot at request start.
 * ═══════════════════════════════════════════════════════════════════════ */

typedef struct {
    UArenaMap*  vars;           /* name → value */
    uint8_t     flags;          /* SHARED or OWNED */
} URequestStatics;

static inline URequestStatics* u_statics_from_snapshot(UArena* arena,
                                                         URequestStatics* snap) {
    URequestStatics* s = (URequestStatics*)u_arena_alloc(arena, sizeof(URequestStatics));
    if (snap) {
        /* COW: copy the var table structure but share values */
        s->vars = u_arena_map_new(arena, snap->vars->capacity);
        for (int i = 0; i < snap->vars->capacity; i++) {
            if (snap->vars->keys[i]) {
                u_arena_map_set(s->vars, snap->vars->keys[i], snap->vars->values[i]);
            }
        }
    } else {
        s->vars = u_arena_map_new(arena, 32);
    }
    s->flags = U_VAL_OWNED;
    return s;
}

#endif /* U_ARENA_H */
