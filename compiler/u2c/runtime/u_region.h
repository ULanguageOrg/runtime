/*
 * u_region.h — the region (arena) allocator for +R(pool) objects, and
 * Tree.Bloom, the 64-bit field-membership filter over a Tree node's keys.
 * Bump allocation in chunks that double; the whole region is freed at
 * once. Objects get refcount -1 ("region-owned, do not free singly").
 *
 * Extracted from _recovered/webserver-build-2026-09-17/u_runtime-15057.h (the release_25
 * runtime, Sep 18) with tools/extract_archive_runtime.py on 2026-10-05; changes from
 * the archive text are marked CHANGED.
 * CHANGED: the refcount sentinel is written only when the block can hold
 * a URcHeader; a 1- to 7-byte allocation used to have 8 bytes written
 * into it (into the next object, or past the chunk on the last block).
 * Tested by tests/runtime/test_u_extras.c under ASan.
 */
#ifndef U_REGION_H
#define U_REGION_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define U_REGION_DEFAULT_SIZE (64 * 1024)   /* 64 KB initial chunk */
typedef struct URegionChunk {
    struct URegionChunk* next;
    size_t               capacity;
    size_t               used;
    char                 data[];
} URegionChunk;
typedef struct {
    URegionChunk* current;
    URegionChunk* head;        /* first chunk, for freeing */
} URegion;
static inline URegion* u_region_new(size_t initial_size) {
    if (initial_size == 0) initial_size = U_REGION_DEFAULT_SIZE;
    URegion* r = (URegion*)malloc(sizeof(URegion));
    URegionChunk* c = (URegionChunk*)malloc(sizeof(URegionChunk) + initial_size);
    if (!r || !c) { fprintf(stderr, "u_region: out of memory\n"); abort(); }
    c->capacity = initial_size;
    c->used = 0;
    c->next = NULL;
    r->current = c;
    r->head = c;
    return r;
}
static inline void* u_region_alloc(URegion* region, size_t size) {
    /* Align to 8 bytes */
    size = (size + 7) & ~(size_t)7;
    URegionChunk* c = region->current;
    if (c->used + size > c->capacity) {
        /* Allocate a new chunk, at least 2x the requested size */
        size_t new_cap = c->capacity * 2;
        if (new_cap < size) new_cap = size * 2;
        URegionChunk* nc = (URegionChunk*)malloc(sizeof(URegionChunk) + new_cap);
        if (!nc) { fprintf(stderr, "u_region: out of memory\n"); abort(); }
        nc->capacity = new_cap;
        nc->used = 0;
        nc->next = NULL;
        c->next = nc;
        region->current = nc;
        c = nc;
    }
    void* ptr = c->data + c->used;
    c->used += size;
    memset(ptr, 0, size);
    /* Region objects get refcount = -1: sentinel meaning "region-owned, don't free individually" */
    if (size >= sizeof(URcHeader)) ((URcHeader*)ptr)->refcount = -1;   /* CHANGED: only if it fits */
    return ptr;
}
static inline void u_region_free(URegion* region) {
    URegionChunk* c = region->head;
    while (c) {
        URegionChunk* next = c->next;
        free(c);
        c = next;
    }
    free(region);
}

/* ---------- Tree.Bloom: probabilistic field membership ---------- */
#define U_BLOOM_BITS 64
#define U_BLOOM_K 3
typedef struct {
    uint64_t bits;
    int32_t n;    /* count of elements inserted */
} UTreeBloom;
static inline uint32_t _bloom_hash(const char* key, int seed) {
    uint32_t h = (uint32_t)seed * 2654435761u;
    while (*key) { h ^= (uint32_t)*key++; h *= 16777619u; }
    return h;
}
static inline void u_bloom_add(UTreeBloom* b, const char* key) {
    for (int i = 0; i < U_BLOOM_K; i++)
        b->bits |= (1ULL << (_bloom_hash(key, i+1) % U_BLOOM_BITS));
    b->n++;
}
static inline bool u_bloom_has(UTreeBloom* b, const char* key) {
    for (int i = 0; i < U_BLOOM_K; i++)
        if (!(b->bits & (1ULL << (_bloom_hash(key, i+1) % U_BLOOM_BITS))))
            return false;
    return true;
}
static inline UTreeBloom u_bloom_from_tree(UTree* t) {
    UTreeBloom b = {0, 0};
    if (t && t->kind == U_TREE_NODE)
        for (int32_t i = 0; i < t->as.node.len; i++)
            u_bloom_add(&b, t->as.node.keys[i]);
    return b;
}

#endif /* U_REGION_H */
