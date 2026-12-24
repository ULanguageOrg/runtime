/* u_map.h — Hash map with O(1) index-table lookup
 *
 * A map is three parallel slab-backed arrays — hashes, keys, and
 * values — in insertion order, plus an open-addressing index table
 * for O(1) lookup (allocated lazily when the map grows past 16 entries).
 *
 * Structure:
 *   UMap {
 *       hashes:  UList<uint64_t>  (8-byte stride, hash layer)
 *       keys:    UList<UVal>      (16-byte stride, equality confirm)
 *       vals:    UList<UVal>      (16-byte stride, payload)
 *       index:   open-addressing hash → slab position (lazy, > 16 entries)
 *       count:   live entries (excluding tombstones)
 *       tombstones: for compaction trigger
 *   }
 *
 * Insert:  append hash/key/val + insert into index. O(1) amortized.
 * Lookup:  ≤16 entries: linear scan (~23ns). >16: index table O(1).
 * Delete:  tombstone hash (0) + remove from index. O(1).
 * Iterate: sequential slab walk, skip tombstones. Insertion order.
 *
 * Per-entry cost: 8 (hash) + 16 (key) + 16 (val) = 40 bytes in slabs,
 *                 plus ~21 bytes amortized in the index table at 75% load.
 */

#ifndef U_MAP_H
#define U_MAP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "u_val.h"
#include "u_val_ops.h"
#include "u_list.h"

/* ── Index table configuration ───────────────────────────────────── */

/* Build the index table when live count exceeds this threshold.
 * Below this, linear scan is fast enough (~23ns for 16 entries). */
#ifndef UMAP_IDX_THRESHOLD
#define UMAP_IDX_THRESHOLD 16
#endif

/* Initial capacity of the index table (must be power of 2). */
#ifndef UMAP_IDX_INIT_CAP
#define UMAP_IDX_INIT_CAP  64
#endif

/* ── Index table types (Swiss-table style) ───────────────────────── */

/* Structure-of-Arrays layout with a dense control-byte array for
 * cache-friendly probing. The ctrl[] array is 1 byte per slot:
 *
 *   ctrl[i] < 0  →  special: EMPTY (-128/0x80) or DELETED (-2/0xFE)
 *   ctrl[i] >= 0 →  occupied, ctrl = h2 = (hash >> 57) & 0x7F
 *
 * The ctrl array for a 20K-slot table is 20KB — fits entirely in L1
 * cache. Most probes only touch ctrl[], accessing the hashes/indices
 * arrays only on the rare h2 match (1/128 probability per slot).
 *
 * With SSE2, 16 ctrl bytes are searched in parallel per probe step.
 * ctrl[] has GROUP_WIDTH extra sentinel bytes at the end for safe
 * unaligned SIMD loads near the boundary.
 */

#define UMAP_CTRL_EMPTY   ((int8_t)-128)  /* 0x80 */
#define UMAP_CTRL_DELETED ((int8_t)-2)    /* 0xFE */

/* h2: top 7 bits of hash, always in [0, 127] (non-negative int8_t) */
#define UMAP_H2(hash) ((int8_t)(((hash) >> 57) & 0x7F))

/* Group width for SIMD probing (16 for SSE2, scalar fallback ok) */
#define UMAP_GROUP_WIDTH 16

typedef struct {
    int8_t*   ctrl;      /* control bytes, capacity + GROUP_WIDTH sentinel */
    uint64_t* hashes;    /* full 64-bit hashes for verification */
    int32_t*  indices;   /* global slab indices */
    int32_t   capacity;  /* always power of 2, >= GROUP_WIDTH */
    int32_t   mask;      /* capacity - 1 */
    int32_t   count;     /* live entries (ctrl >= 0) */
    int32_t   used;      /* live + deleted (determines rehash trigger) */
} UMapIndex;

/* ── SIMD fingerprint probe (Swiss-table style) ─────────────────── */

/* For small maps (≤16 entries), we maintain a 16-byte fingerprint
 * table that can be searched in a single SIMD instruction.
 *
 * fingerprints[i] = (hash >> 56) | 1   for live entries
 *                 = 0x00                for empty/tombstone slots
 *
 * The | 1 ensures no valid fingerprint is 0x00, so 0 means empty.
 *
 * Lookup: broadcast needle → cmpeq → movemask → bitscan matches.
 * 16 comparisons in ~3 cycles. 80 bytes total, fits 1.25 cache lines.
 *
 * Falls back to portable scalar code when SIMD is unavailable.
 */

#if defined(__SSE2__) || defined(__AVX2__)
  #include <immintrin.h>
  #define UMAP_HAS_SIMD 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
  #include <arm_neon.h>
  #define UMAP_HAS_NEON 1
#endif

/* Extract 7-bit fingerprint from hash, with bit 0 set (never 0x00) */
#define UMAP_FINGERPRINT(hash) ((uint8_t)(((hash) >> 56) | 1))

typedef struct {
    uint8_t  fingerprints[16];  /* SIMD-searchable, 16 bytes, 1 XMM reg */
    int32_t  positions[16];     /* global slab index per slot */
    int32_t  slot_count;        /* entries stored (≤ 16) */
} UMapHintCache;

/* ── Secondary index: flat permutation array ─────────────────────── */

/* A secondary index is a flat array of slab indices in the desired
 * iteration order. Insert appends O(1); a dirty flag triggers lazy
 * sort (via the comparator) on first iteration after mutation.
 *
 * This replaces the earlier linked-list threading. Benefits:
 *   - Sequential memory scan on iteration (prefetcher works)
 *   - SIMD gather for key/val access (+V)
 *   - No dependent-load chain (the next index is ptr+4, not a load)
 *   - 4 bytes/entry instead of 8 (next+prev)
 *   - Sort is O(n log n) but runs once; old sorted insert was O(n) each
 *
 * The compiler drives which secondary index each `.on()` loop uses.
 */

/* Comparison function for sorted indices.
 * Returns <0 if a should come before b, >0 if after, 0 if equal.
 * Receives the map pointer and two global slab indices. */
typedef int (*UMapSecCmpFn)(const void* map, int32_t a_idx, int32_t b_idx);

/* Maximum secondary indices per map */
#ifndef UMAP_MAX_SECONDARY
#define UMAP_MAX_SECONDARY 4
#endif

typedef struct {
    int32_t*     order;      /* permutation: order[i] = slab index */
    int32_t      length;     /* live entries in this index */
    int32_t      capacity;   /* allocated slots in order[] */
    UMapSecCmpFn cmp;        /* sort comparator (NULL = append order) */
    uint32_t     id;         /* index identifier for the compiler */
    bool         dirty;      /* needs re-sort before iteration */
} UMapSecondary;

/* ── The map type ─────────────────────────────────────────────────── */

typedef struct {
    UList          hashes;       /* uint64_t hash values, 8-byte stride */
    UList          keys;         /* UVal keys, 16-byte stride */
    UList          vals;         /* UVal values, 16-byte stride */
    int32_t            count;        /* live entries (excluding tombstones) */
    int32_t            tombstones;   /* tombstone count */
    UMapHintCache* hints;        /* SIMD fingerprint table (small maps) */
    UMapIndex*     index;        /* lazily allocated when count > threshold */
    UMapSecondary* secondaries[UMAP_MAX_SECONDARY]; /* secondary indices */
    int32_t        sec_count;    /* number of active secondary indices */
} UMap;

/* ── Forward declarations ────────────────────────────────────────── */

static inline bool umap_index_build(UMap* map);
static inline void umap_sec_on_insert(UMap* map, int32_t new_idx);
static inline void umap_sec_on_delete(UMap* map, int32_t del_idx);

/* ── Initialize / Free ────────────────────────────────────────────── */

static inline bool umap_init(UMap* map) {
    if (!ulist_init_u64(&map->hashes)) return false;
    if (!ulist_init_uval(&map->keys)) {
        ulist_free(&map->hashes);
        return false;
    }
    if (!ulist_init_uval(&map->vals)) {
        ulist_free(&map->hashes);
        ulist_free(&map->keys);
        return false;
    }
    map->count = 0;
    map->tombstones = 0;
    map->hints = NULL;
    map->index = NULL;
    for (int i = 0; i < UMAP_MAX_SECONDARY; i++)
        map->secondaries[i] = NULL;
    map->sec_count = 0;
    return true;
}

static inline void umap_free(UMap* map) {
    /* Release refcounted objects held in keys and values before freeing
     * the slab memory underneath them. Without this, heap objects
     * pointed to by TAG_PTR UVals leak (their refcount never reaches 0). */
    int32_t total = map->hashes.count;
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&map->hashes, i);
        if (h == 0) continue; /* skip tombstones */
        uval_release(ulist_get_uval(&map->keys, i));
        uval_release(ulist_get_uval(&map->vals, i));
    }
    ulist_free(&map->hashes);
    ulist_free(&map->keys);
    ulist_free(&map->vals);
    if (map->hints) {
        free(map->hints);
        map->hints = NULL;
    }
    if (map->index) {
        free(map->index->ctrl);
        free(map->index->hashes);
        free(map->index->indices);
        free(map->index);
        map->index = NULL;
    }
    for (int i = 0; i < map->sec_count; i++) {
        if (map->secondaries[i]) {
            free(map->secondaries[i]->order);
            free(map->secondaries[i]);
            map->secondaries[i] = NULL;
        }
    }
    map->sec_count = 0;
    map->count = 0;
    map->tombstones = 0;
}

/* ── Statistics ───────────────────────────────────────────────────── */

static inline int32_t umap_len(const UMap* map) {
    return map->count;
}

static inline int32_t umap_total_entries(const UMap* map) {
    return map->hashes.count;
}

/* ── Internal: ensure hint cache exists ───────────────────────────── */

static inline void umap_ensure_hints(UMap* map) {
    if (map->hints) return;
    map->hints = (UMapHintCache*)calloc(1, sizeof(UMapHintCache));
    /* calloc zeros fingerprints → all slots empty (0x00) */
}

/* ── Internal: SIMD fingerprint probe ────────────────────────────── */

/* Search all 16 fingerprint slots in parallel for matches.
 * Returns a bitmask where bit i is set if fingerprints[i] matches.
 * On match, caller verifies full hash + key equality from the slab. */

static inline uint32_t umap_hint_probe(const UMapHintCache* hints,
                                       uint8_t needle) {
#if defined(UMAP_HAS_SIMD)
    /* SSE2: load 16 fingerprints, broadcast needle, compare all 16 */
    __m128i haystack = _mm_loadu_si128(
        (const __m128i*)hints->fingerprints);
    __m128i cmp = _mm_set1_epi8((char)needle);
    __m128i eq = _mm_cmpeq_epi8(haystack, cmp);
    return (uint32_t)_mm_movemask_epi8(eq);
#elif defined(UMAP_HAS_NEON)
    /* NEON: same idea, different intrinsics */
    uint8x16_t haystack = vld1q_u8(hints->fingerprints);
    uint8x16_t cmp = vdupq_n_u8(needle);
    uint8x16_t eq = vceqq_u8(haystack, cmp);
    /* Pack comparison results to bitmask */
    static const uint8_t shifts[16] = {
        1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128
    };
    uint8x16_t bits = vld1q_u8(shifts);
    uint8x16_t masked = vandq_u8(eq, bits);
    uint8x8_t lo = vget_low_u8(masked);
    uint8x8_t hi = vget_high_u8(masked);
    uint8_t lo_sum = vaddv_u8(lo);
    uint8_t hi_sum = vaddv_u8(hi);
    return (uint32_t)lo_sum | ((uint32_t)hi_sum << 8);
#else
    /* Portable fallback: scalar comparison */
    uint32_t mask = 0;
    for (int i = 0; i < 16; i++) {
        if (hints->fingerprints[i] == needle)
            mask |= (1u << i);
    }
    return mask;
#endif
}

/* Full hint cache lookup: SIMD probe → verify full hash → return position */
static inline int32_t umap_hint_lookup(const UMap* map,
                                       uint64_t hash) {
    if (!map->hints) return -1;

    uint8_t fp = UMAP_FINGERPRINT(hash);
    uint32_t mask = umap_hint_probe(map->hints, fp);

    while (mask) {
        int slot = __builtin_ctz(mask);  /* first set bit */
        int32_t pos = map->hints->positions[slot];
        /* Verify: check full hash at that slab position */
        if (pos < map->hashes.count) {
            uint64_t stored_hash = ulist_get_u64(&map->hashes, pos);
            if (stored_hash == hash) {
                return pos;
            }
        }
        mask &= mask - 1;  /* clear lowest bit */
    }
    return -1;
}

/* ── Internal: hint cache insert/update ──────────────────────────── */

/* Add or update an entry in the fingerprint table.
 * For updates (same hash), overwrites the existing slot.
 * For new entries, appends if room (≤16), or evicts slot 0. */
static inline void umap_hint_update(UMap* map, uint64_t hash,
                                    int32_t global_idx) {
    if (!map->hints) return;

    uint8_t fp = UMAP_FINGERPRINT(hash);

    /* Check if this hash is already in the table */
    uint32_t mask = umap_hint_probe(map->hints, fp);
    while (mask) {
        int slot = __builtin_ctz(mask);
        if (map->hints->positions[slot] == global_idx) {
            return;  /* already tracked */
        }
        mask &= mask - 1;
    }

    /* Insert into next available slot */
    int32_t sc = map->hints->slot_count;
    if (sc < 16) {
        map->hints->fingerprints[sc] = fp;
        map->hints->positions[sc] = global_idx;
        map->hints->slot_count = sc + 1;
    }
    /* If full, don't evict — the index table will take over at >16 entries */
}

/* Invalidate any slot matching this hash */
static inline void umap_hint_invalidate(UMap* map, uint64_t hash) {
    if (!map->hints) return;

    uint8_t fp = UMAP_FINGERPRINT(hash);
    uint32_t mask = umap_hint_probe(map->hints, fp);
    while (mask) {
        int slot = __builtin_ctz(mask);
        map->hints->fingerprints[slot] = 0;  /* mark empty */
        mask &= mask - 1;
    }
}

/* ── Index table: initialization ─────────────────────────────────── */

static inline bool umap_index_init(UMapIndex* idx, int32_t capacity) {
    /* Ensure capacity is at least GROUP_WIDTH */
    if (capacity < UMAP_GROUP_WIDTH) capacity = UMAP_GROUP_WIDTH;

    /* Allocate ctrl with GROUP_WIDTH extra sentinel bytes for safe SIMD loads */
    idx->ctrl = (int8_t*)malloc((size_t)(capacity + UMAP_GROUP_WIDTH));
    if (!idx->ctrl) return false;

    idx->hashes = (uint64_t*)malloc((size_t)capacity * sizeof(uint64_t));
    if (!idx->hashes) { free(idx->ctrl); return false; }

    idx->indices = (int32_t*)malloc((size_t)capacity * sizeof(int32_t));
    if (!idx->indices) { free(idx->ctrl); free(idx->hashes); return false; }

    /* Fill ctrl with EMPTY (including sentinels) */
    memset(idx->ctrl, UMAP_CTRL_EMPTY, (size_t)(capacity + UMAP_GROUP_WIDTH));
    memset(idx->hashes, 0, (size_t)capacity * sizeof(uint64_t));
    memset(idx->indices, 0xFF, (size_t)capacity * sizeof(int32_t)); /* -1 = empty */

    idx->capacity = capacity;
    idx->mask = capacity - 1;
    idx->count = 0;
    idx->used = 0;
    return true;
}

/* ── Index table: insert hash→global_idx mapping ─────────────────── */

/* Insert a hash→index pair into the index table.
 * Assumes the caller has already checked/performed rehash if needed. */
static inline void umap_index_insert(UMapIndex* idx,
                                           uint64_t hash, int32_t global_idx) {
    int8_t h2 = UMAP_H2(hash);
    int32_t pos = (int32_t)(hash & (uint64_t)idx->mask);
    for (;;) {
        int8_t c = idx->ctrl[pos];
        if (c < 0) { /* EMPTY or DELETED */
            if (c == UMAP_CTRL_EMPTY) {
                idx->used++;
            }
            idx->ctrl[pos] = h2;
            idx->hashes[pos] = hash;
            idx->indices[pos] = global_idx;
            idx->count++;
            /* Mirror to sentinel zone if pos < GROUP_WIDTH */
            if (pos < UMAP_GROUP_WIDTH) {
                idx->ctrl[idx->capacity + pos] = h2;
            }
            return;
        }
        pos = (pos + 1) & idx->mask;
    }
}

/* ── Index table: find entry ─────────────────────────────────────── */

/* Probe the index table for a key. Returns global slab index or -1.
 *
 * Swiss-table style: scan ctrl[] with SIMD to find h2 matches, then
 * verify full hash + key equality only on the rare h2 match.
 * The ctrl array fits in L1 cache, so most probes never touch the
 * larger hashes/indices arrays. */

#if defined(UMAP_HAS_SIMD)
static inline int32_t umap_index_find(const UMapIndex* idx,
                                      const UList* keys,
                                      UVal key, uint64_t hash) {
    int8_t h2 = UMAP_H2(hash);
    int32_t pos = (int32_t)(hash & (uint64_t)idx->mask);

    __m128i h2_vec = _mm_set1_epi8(h2);
    __m128i empty_vec = _mm_set1_epi8(UMAP_CTRL_EMPTY);

    /* Linear group probing: scan 16 ctrl bytes at a time, contiguously.
     * Insert uses linear probing, so find must too. */
    for (int32_t stride = 0; stride < idx->capacity;
         stride += UMAP_GROUP_WIDTH) {
        int32_t p = (pos + stride) & idx->mask;

        /* Load 16 ctrl bytes — safe due to sentinel bytes at end */
        __m128i ctrl_group = _mm_loadu_si128(
            (const __m128i*)(idx->ctrl + p));

        /* Find h2 matches in this group */
        uint32_t match_mask = (uint32_t)_mm_movemask_epi8(
            _mm_cmpeq_epi8(ctrl_group, h2_vec));
        /* Find empty slots in this group */
        uint32_t empty_mask = (uint32_t)_mm_movemask_epi8(
            _mm_cmpeq_epi8(ctrl_group, empty_vec));

        /* For linear probing: only check matches BEFORE the first empty
         * in this group, since the probe chain can't extend past it */
        if (empty_mask) {
            int first_empty = __builtin_ctz(empty_mask);
            match_mask &= (1u << first_empty) - 1;
        }

        while (match_mask) {
            int bit = __builtin_ctz(match_mask);
            int32_t slot = (p + bit) & idx->mask;
            if (idx->hashes[slot] == hash) {
                UVal stored_key = ulist_get_uval(keys, idx->indices[slot]);
                if (uval_equal(stored_key, key)) {
                    return idx->indices[slot];
                }
            }
            match_mask &= match_mask - 1;
        }

        /* If any empty slot in this group, probe terminates */
        if (empty_mask) return -1;
    }
}
#else
/* Scalar fallback: linear probe with 1-byte ctrl check */
static inline int32_t umap_index_find(const UMapIndex* idx,
                                      const UList* keys,
                                      UVal key, uint64_t hash) {
    int8_t h2 = UMAP_H2(hash);
    int32_t pos = (int32_t)(hash & (uint64_t)idx->mask);
    for (;;) {
        int8_t c = idx->ctrl[pos];
        if (c == UMAP_CTRL_EMPTY) {
            return -1;
        }
        if (c == h2 && idx->hashes[pos] == hash) {
            UVal stored_key = ulist_get_uval(keys, idx->indices[pos]);
            if (uval_equal(stored_key, key)) {
                return idx->indices[pos];
            }
        }
        pos = (pos + 1) & idx->mask;
    }
}
#endif

/* ── Index table: remove entry ───────────────────────────────────── */

/* Mark the slot matching (hash, global_idx) as deleted.
 * Does NOT break probe chains — uses DELETED tombstone. */
static inline void umap_index_remove(UMapIndex* idx,
                                           uint64_t hash, int32_t global_idx) {
    int8_t h2 = UMAP_H2(hash);
    int32_t pos = (int32_t)(hash & (uint64_t)idx->mask);
    for (;;) {
        int8_t c = idx->ctrl[pos];
        if (c == UMAP_CTRL_EMPTY) {
            return; /* not found */
        }
        if (c == h2 && idx->hashes[pos] == hash
            && idx->indices[pos] == global_idx) {
            idx->ctrl[pos] = UMAP_CTRL_DELETED;
            idx->hashes[pos] = 0;
            idx->count--;
            /* Mirror sentinel zone */
            if (pos < UMAP_GROUP_WIDTH) {
                idx->ctrl[idx->capacity + pos] = UMAP_CTRL_DELETED;
            }
            return;
        }
        pos = (pos + 1) & idx->mask;
    }
}

/* ── Index table: rehash (grow) ──────────────────────────────────── */

/* Double the index table capacity and reinsert all live entries.
 * Deleted slots are cleaned up in the process. */
static inline bool umap_index_rehash(UMapIndex* idx) {
    int32_t old_cap = idx->capacity;
    int8_t*   old_ctrl    = idx->ctrl;
    uint64_t* old_hashes  = idx->hashes;
    int32_t*  old_indices = idx->indices;

    int32_t new_cap = old_cap * 2;

    /* Allocate new arrays */
    idx->ctrl = (int8_t*)malloc((size_t)(new_cap + UMAP_GROUP_WIDTH));
    if (!idx->ctrl) {
        idx->ctrl = old_ctrl;
        return false;
    }
    idx->hashes = (uint64_t*)malloc((size_t)new_cap * sizeof(uint64_t));
    if (!idx->hashes) {
        free(idx->ctrl);
        idx->ctrl = old_ctrl; idx->hashes = old_hashes;
        return false;
    }
    idx->indices = (int32_t*)malloc((size_t)new_cap * sizeof(int32_t));
    if (!idx->indices) {
        free(idx->ctrl); free(idx->hashes);
        idx->ctrl = old_ctrl; idx->hashes = old_hashes; idx->indices = old_indices;
        return false;
    }

    memset(idx->ctrl, UMAP_CTRL_EMPTY, (size_t)(new_cap + UMAP_GROUP_WIDTH));
    memset(idx->hashes, 0, (size_t)new_cap * sizeof(uint64_t));
    memset(idx->indices, 0xFF, (size_t)new_cap * sizeof(int32_t));

    idx->capacity = new_cap;
    idx->mask = new_cap - 1;
    idx->count = 0;
    idx->used = 0;

    /* Reinsert all live entries from old table */
    for (int32_t i = 0; i < old_cap; i++) {
        if (old_ctrl[i] >= 0) { /* occupied */
            umap_index_insert(idx, old_hashes[i], old_indices[i]);
        }
    }

    free(old_ctrl);
    free(old_hashes);
    free(old_indices);
    return true;
}

/* ── Index table: build from existing slab entries ───────────────── */

/* Allocate and populate the index table from the map's current
 * slab arrays. Called when count exceeds UMAP_IDX_THRESHOLD. */
static inline bool umap_index_build(UMap* map) {
    int32_t total = map->hashes.count;

    /* Choose capacity: next power of 2 >= total * 2, min INIT_CAP.
     * At total * 2, load factor is ~50% — room to grow before rehash. */
    int32_t cap = UMAP_IDX_INIT_CAP;
    while (cap < total * 2) cap *= 2;

    map->index = (UMapIndex*)malloc(sizeof(UMapIndex));
    if (!map->index) return false;

    if (!umap_index_init(map->index, cap)) {
        free(map->index);
        map->index = NULL;
        return false;
    }

    /* Insert all non-tombstoned entries */
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&map->hashes, i);
        if (h != 0) { /* skip tombstones */
            umap_index_insert(map->index, h, i);
        }
    }

    return true;
}

/* ── Internal: probe — find entry index by key ────────────────────── */

/* Uses the index table for O(1) when available, otherwise falls back
 * to linear scan (fast for ≤16 entries). */
static inline int32_t umap_find(const UMap* map, UVal key,
                                      uint64_t hash) {
    /* Fast path: O(1) index table lookup */
    if (map->index) {
        return umap_index_find(map->index, &map->keys, key, hash);
    }

    /* Slow path: linear scan (only used for small maps ≤ threshold) */
    int32_t total = map->hashes.count;
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&map->hashes, i);
        if (h == hash) {
            /* Hash match — confirm with key equality */
            UVal stored_key = ulist_get_uval(&map->keys, i);
            if (uval_equal(stored_key, key)) {
                return i;
            }
        }
    }
    return -1; /* not found */
}

/* ── Get: lookup by key ───────────────────────────────────────────── */

/* Returns the value for key, or uval_none() if not found. */
static inline UVal umap_get(UMap* map, UVal key) {
    uint64_t hash = uval_hash(key);

    /* Fast path: O(1) index table lookup */
    if (map->index) {
        int32_t idx = umap_index_find(map->index, &map->keys,
                                            key, hash);
        if (idx < 0) return uval_none();
        return ulist_get_uval(&map->vals, idx);
    }

    /* Small-map path: SIMD fingerprint probe → linear fallback */
    if (map->hints) {
        int32_t hint_idx = umap_hint_lookup(map, hash);
        if (hint_idx >= 0) {
            UVal stored_key = ulist_get_uval(&map->keys, hint_idx);
            if (uval_equal(stored_key, key)) {
                return ulist_get_uval(&map->vals, hint_idx);
            }
        }
    }

    /* Full linear probe (fallback for collisions or no hints yet) */
    int32_t idx = umap_find(map, key, hash);
    if (idx < 0) return uval_none();

    return ulist_get_uval(&map->vals, idx);
}

/* Get with precomputed hash — for compiler-emitted literal keys where
 * the hash is known at compile time (a constant). Skips uval_hash(). */
static inline UVal umap_get_hashed(UMap* map, UVal key, uint64_t hash) {
    /* Fast path: O(1) index table lookup */
    if (map->index) {
        int32_t idx = umap_index_find(map->index, &map->keys,
                                            key, hash);
        if (idx < 0) return uval_none();
        return ulist_get_uval(&map->vals, idx);
    }

    /* Small-map path: SIMD fingerprint probe → linear fallback */
    if (map->hints) {
        int32_t hint_idx = umap_hint_lookup(map, hash);
        if (hint_idx >= 0) {
            UVal stored_key = ulist_get_uval(&map->keys, hint_idx);
            if (uval_equal(stored_key, key)) {
                return ulist_get_uval(&map->vals, hint_idx);
            }
        }
    }

    /* Full linear probe (fallback for collisions or no hints yet) */
    int32_t idx = umap_find(map, key, hash);
    if (idx < 0) return uval_none();

    return ulist_get_uval(&map->vals, idx);
}

/* Has: check if key exists. */
static inline bool umap_has(UMap* map, UVal key) {
    uint64_t hash = uval_hash(key);
    return umap_find(map, key, hash) >= 0;
}

/* Has with precomputed hash. */
static inline bool umap_has_hashed(UMap* map, UVal key, uint64_t hash) {
    return umap_find(map, key, hash) >= 0;
}

/* ── Set: insert or update ────────────────────────────────────────── */

/* Insert key-value pair, or update if key already exists.
 * Returns true on success, false on OOM. */
static inline bool umap_set(UMap* map, UVal key, UVal val) {
    uint64_t hash = uval_hash(key);

    /* Check if key already exists */
    int32_t idx = umap_find(map, key, hash);
    if (idx >= 0) {
        /* Release old value before overwrite (balances the retain that
         * was done when this value was inserted or cloned in) */
        uval_release(ulist_get_uval(&map->vals, idx));
        /* Update existing entry */
        ulist_set_uval(&map->vals, idx, val);
        return true;
    }

    /* Append new entry to all three lists */
    if (ulist_push_u64(&map->hashes, hash) < 0) return false;
    if (ulist_push_uval(&map->keys, key) < 0) {
        /* Rollback: pop the hash we just pushed */
        ulist_pop(&map->hashes, NULL);
        return false;
    }
    if (ulist_push_uval(&map->vals, val) < 0) {
        ulist_pop(&map->hashes, NULL);
        ulist_pop(&map->keys, NULL);
        return false;
    }

    int32_t new_idx = map->hashes.count - 1;
    map->count++;

    /* Maintain secondary indices */
    if (map->sec_count > 0) {
        umap_sec_on_insert(map, new_idx);
    }

    /* Maintain index table */
    if (map->index) {
        /* Check if rehash needed before insert (load factor > 75%) */
        if (map->index->used >= map->index->capacity * 3 / 4) {
            umap_index_rehash(map->index);
            /* If rehash fails, we still function — just higher load */
        }
        umap_index_insert(map->index, hash, new_idx);
    } else if (map->count > UMAP_IDX_THRESHOLD) {
        /* Threshold crossed — build the index table.
         * This scans all existing entries (including the one just appended). */
        umap_index_build(map);
        /* If build fails, we still function via linear scan */
    } else {
        /* Small map — maintain SIMD fingerprint table */
        umap_ensure_hints(map);
        umap_hint_update(map, hash, new_idx);
    }

    return true;
}

/* Set with precomputed hash — for compiler-emitted literal keys. */
static inline bool umap_set_hashed(UMap* map, UVal key, UVal val,
                                   uint64_t hash) {
    /* Check if key already exists */
    int32_t idx = umap_find(map, key, hash);
    if (idx >= 0) {
        /* Release old value before overwrite */
        uval_release(ulist_get_uval(&map->vals, idx));
        /* Update existing entry */
        ulist_set_uval(&map->vals, idx, val);
        return true;
    }

    /* Append new entry to all three lists */
    if (ulist_push_u64(&map->hashes, hash) < 0) return false;
    if (ulist_push_uval(&map->keys, key) < 0) {
        ulist_pop(&map->hashes, NULL);
        return false;
    }
    if (ulist_push_uval(&map->vals, val) < 0) {
        ulist_pop(&map->hashes, NULL);
        ulist_pop(&map->keys, NULL);
        return false;
    }

    int32_t new_idx = map->hashes.count - 1;
    map->count++;

    /* Maintain secondary indices */
    if (map->sec_count > 0) {
        umap_sec_on_insert(map, new_idx);
    }

    /* Maintain index table */
    if (map->index) {
        if (map->index->used >= map->index->capacity * 3 / 4) {
            umap_index_rehash(map->index);
        }
        umap_index_insert(map->index, hash, new_idx);
    } else if (map->count > UMAP_IDX_THRESHOLD) {
        umap_index_build(map);
    } else {
        umap_ensure_hints(map);
        umap_hint_update(map, hash, new_idx);
    }

    return true;
}

/* ── Delete: tombstone ────────────────────────────────────────────── */

/* Delete key by writing tombstone. Returns true if key was found. */
static inline bool umap_delete(UMap* map, UVal key) {
    uint64_t hash = uval_hash(key);
    int32_t idx = umap_find(map, key, hash);
    if (idx < 0) return false;

    /* Release refcounted objects in the deleted entry */
    uval_release(ulist_get_uval(&map->keys, idx));
    uval_release(ulist_get_uval(&map->vals, idx));

    /* Write tombstone hash (0) */
    ulist_set_u64(&map->hashes, idx, 0);
    map->count--;
    map->tombstones++;

    /* Unlink from secondary indices */
    if (map->sec_count > 0) {
        umap_sec_on_delete(map, idx);
    }

    /* Remove from index table */
    if (map->index) {
        umap_index_remove(map->index, hash, idx);
    }

    /* Invalidate hint cache entry */
    umap_hint_invalidate(map, hash);

    return true;
}

/* ── Compact: rebuild without tombstones ──────────────────────────── */

/* Triggered when tombstones > count / 2. Copies live entries into
 * fresh lists. O(n) but rare. */
static inline bool umap_needs_compact(const UMap* map) {
    return map->tombstones > 0 && map->tombstones > map->count / 2;
}

static inline bool umap_compact(UMap* map) {
    UMap new_map;
    if (!umap_init(&new_map)) return false;

    int32_t total = map->hashes.count;
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&map->hashes, i);
        if (h == 0) continue; /* skip tombstones */
        UVal key = ulist_get_uval(&map->keys, i);
        UVal val = ulist_get_uval(&map->vals, i);
        if (!umap_set(&new_map, key, val)) {
            umap_free(&new_map);
            return false;
        }
    }

    /* Swap contents */
    umap_free(map);
    *map = new_map;
    return true;
}

/* ── Iterator ─────────────────────────────────────────────────────── */

/* Insertion-order iteration, skipping tombstones. */

typedef struct {
    int32_t current;     /* current entry index */
    int32_t total;       /* total entries (including tombstones) */
    const UMap* map; /* back-pointer */
} UMapIter;

static inline UMapIter umap_iter_begin(const UMap* map) {
    UMapIter it;
    it.map = map;
    it.total = map->hashes.count;
    it.current = -1;
    /* Advance to first non-tombstone */
    for (int32_t i = 0; i < it.total; i++) {
        if (ulist_get_u64(&map->hashes, i) != 0) {
            it.current = i;
            break;
        }
    }
    if (it.current < 0) it.current = it.total; /* empty */
    return it;
}

static inline bool umap_iter_valid(const UMapIter* it) {
    return it->current < it->total;
}

static inline UVal umap_iter_key(const UMapIter* it) {
    return ulist_get_uval(&it->map->keys, it->current);
}

static inline UVal umap_iter_val(const UMapIter* it) {
    return ulist_get_uval(&it->map->vals, it->current);
}

static inline void umap_iter_next(UMapIter* it) {
    /* Advance past tombstones */
    for (int32_t i = it->current + 1; i < it->total; i++) {
        if (ulist_get_u64(&it->map->hashes, i) != 0) {
            it->current = i;
            return;
        }
    }
    it->current = it->total; /* done */
}

/* Convenience macro */
#define UMAP_FOREACH(map, kvar, vvar) \
    for (UMapIter _mit = umap_iter_begin(map); \
         umap_iter_valid(&_mit); \
         umap_iter_next(&_mit)) \
        for (UVal kvar = umap_iter_key(&_mit), \
                  vvar = umap_iter_val(&_mit), \
                  *_monce = &kvar; \
             _monce; _monce = NULL)

/* ── Tree interface (Map<String, UVal>) ───────────────────────────── */

/* Convenience functions for tree-style string-keyed maps.
 * A tree IS a map where keys are strings and values can be nested maps. */

static inline bool umap_set_str(UMap* map, const char* key,
                                      UVal val) {
    return umap_set(map, uval_str(key), val);
}

static inline UVal umap_get_str(UMap* map, const char* key) {
    return umap_get(map, uval_str(key));
}

static inline bool umap_has_str(UMap* map, const char* key) {
    return umap_has(map, uval_str(key));
}

static inline bool umap_delete_str(UMap* map, const char* key) {
    return umap_delete(map, uval_str(key));
}

/* ── Path-copy (COW) for tree operations ──────────────────────────── */

/* Clone a map — deep copy via element-by-element copy.
 * Nested maps are shared but properly retained (refcount bumped for
 * TAG_PTR values). The cloned map lazily builds its own index. */
static inline bool umap_clone(const UMap* src, UMap* dst) {
    if (!umap_init(dst)) return false;

    int32_t total = src->hashes.count;
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&src->hashes, i);
        if (h == 0) continue; /* skip tombstones */
        UVal key = ulist_get_uval(&src->keys, i);
        UVal val = ulist_get_uval(&src->vals, i);
        /* Retain heap objects: the clone holds a new reference to the
         * same pointed-to map/list/object. Without this, two maps share
         * a pointer with only one refcount → use-after-free. */
        uval_retain(key);
        uval_retain(val);
        if (!umap_set(dst, key, val)) {
            /* Release what we just retained — set failed */
            uval_release(key);
            uval_release(val);
            umap_free(dst);
            return false;
        }
    }
    return true;
}

/* COW clone a map — shares slab data with the source via per-slab
 * refcounts. Only the slab being written to is copied (on first write).
 * O(slab_count) instead of O(entry_count). Nested TAG_PTR values are
 * retained because both maps reference them. */
static inline bool umap_clone_cow(const UMap* src, UMap* dst) {
    memset(dst, 0, sizeof(UMap));

    /* COW-share the three parallel slab lists */
    if (!ulist_clone_cow(&src->hashes, &dst->hashes)) return false;
    if (!ulist_clone_cow(&src->keys, &dst->keys)) {
        ulist_free(&dst->hashes);
        return false;
    }
    if (!ulist_clone_cow(&src->vals, &dst->vals)) {
        ulist_free(&dst->hashes);
        ulist_free(&dst->keys);
        return false;
    }

    dst->count = src->count;
    dst->tombstones = src->tombstones;
    /* Index and hints are NOT shared — they're rebuilt lazily.
     * Secondary indices are not cloned either. */
    dst->hints = NULL;
    dst->index = NULL;
    dst->sec_count = 0;

    /* Retain all TAG_PTR values in keys and vals.
     * We walk the shared data (read-only, no COW trigger). */
    int32_t total = src->hashes.count;
    for (int32_t i = 0; i < total; i++) {
        uint64_t h = ulist_get_u64(&src->hashes, i);
        if (h == 0) continue;
        uval_retain(ulist_get_uval(&src->keys, i));
        uval_retain(ulist_get_uval(&src->vals, i));
    }

    return true;
}

/* set_cow: return a new map with key=val changed. Original unchanged.
 * Uses slab-level COW: only the slab containing the changed entry is
 * copied. For a 1000-entry map, this copies ~one slab (~256 entries)
 * instead of all 1000. */
static inline UMap* umap_set_cow(const UMap* src,
                                            UVal key, UVal val) {
    UMap* new_map = (UMap*)malloc(sizeof(UMap));
    if (!new_map) return NULL;
    if (!umap_clone_cow(src, new_map)) {
        free(new_map);
        return NULL;
    }
    /* umap_set triggers COW separation on the slab being written */
    if (!umap_set(new_map, key, val)) {
        umap_free(new_map);
        free(new_map);
        return NULL;
    }
    return new_map;
}

/* ── Secondary index: create ─────────────────────────────────────── */

/* Add a secondary index to the map. cmp=NULL means append order
 * (iteration follows insertion order). Returns the index slot
 * (0-based), or -1 on failure. */
static inline int32_t umap_add_secondary(UMap* map, uint32_t id,
                                         UMapSecCmpFn cmp) {
    if (map->sec_count >= UMAP_MAX_SECONDARY) return -1;

    UMapSecondary* sec = (UMapSecondary*)malloc(sizeof(UMapSecondary));
    if (!sec) return -1;

    /* Count live entries for initial capacity */
    int32_t total = map->hashes.count;
    int32_t live = 0;
    for (int32_t i = 0; i < total; i++) {
        if (ulist_get_u64(&map->hashes, i) != 0) live++;
    }

    int32_t cap = live > 16 ? live * 2 : 32;
    sec->order = (int32_t*)malloc(sizeof(int32_t) * cap);
    if (!sec->order) {
        free(sec);
        return -1;
    }

    sec->length = 0;
    sec->capacity = cap;
    sec->cmp = cmp;
    sec->id = id;
    sec->dirty = (cmp != NULL && live > 1); /* sorted needs initial sort */

    /* Backfill: append all live entries */
    for (int32_t i = 0; i < total; i++) {
        if (ulist_get_u64(&map->hashes, i) == 0) continue;
        sec->order[sec->length++] = i;
    }

    /* Sort immediately if comparator is provided and we have entries */
    if (cmp != NULL && sec->length > 1) {
        /* Sort using the comparator — need to pass map context.
         * We use a thread-local for qsort context since qsort_r
         * is not portable. */
        extern __thread const void* _umap_sort_ctx;
        extern __thread UMapSecCmpFn _umap_sort_cmp;
        _umap_sort_ctx = map;
        _umap_sort_cmp = cmp;

        extern int _umap_sort_wrapper(const void*, const void*);
        qsort(sec->order, sec->length, sizeof(int32_t),
              _umap_sort_wrapper);
        sec->dirty = false;
    }

    int32_t slot = map->sec_count;
    map->secondaries[slot] = sec;
    map->sec_count++;
    return slot;
}

/* ── Secondary index: sort context (thread-local for qsort) ─────── */

__thread const void* _umap_sort_ctx = NULL;
__thread UMapSecCmpFn _umap_sort_cmp = NULL;

int _umap_sort_wrapper(const void* a, const void* b) {
    int32_t ia = *(const int32_t*)a;
    int32_t ib = *(const int32_t*)b;
    return _umap_sort_cmp(_umap_sort_ctx, ia, ib);
}

/* ── Secondary index: ensure sorted before iteration ─────────────── */

static inline void umap_sec_ensure_sorted(const UMap* map,
                                          UMapSecondary* sec) {
    if (!sec->dirty || sec->cmp == NULL) return;
    if (sec->length <= 1) {
        sec->dirty = false;
        return;
    }

    _umap_sort_ctx = map;
    _umap_sort_cmp = sec->cmp;
    qsort(sec->order, sec->length, sizeof(int32_t),
          _umap_sort_wrapper);
    sec->dirty = false;
}

/* ── Secondary index: internal insert/delete on mutation ─────────── */

/* Called after a new entry is appended at global index new_idx. */
static inline void umap_sec_on_insert(UMap* map, int32_t new_idx) {
    for (int32_t s = 0; s < map->sec_count; s++) {
        UMapSecondary* sec = map->secondaries[s];
        if (!sec) continue;

        /* Grow if needed */
        if (sec->length >= sec->capacity) {
            int32_t new_cap = sec->capacity * 2;
            int32_t* new_order = (int32_t*)realloc(
                sec->order, sizeof(int32_t) * new_cap);
            if (!new_order) continue; /* best-effort */
            sec->order = new_order;
            sec->capacity = new_cap;
        }

        /* Append to end. For sorted indices, mark dirty. */
        sec->order[sec->length++] = new_idx;
        if (sec->cmp != NULL) {
            sec->dirty = true;
        }
    }
}

/* Called when entry at del_idx is tombstoned. */
static inline void umap_sec_on_delete(UMap* map, int32_t del_idx) {
    for (int32_t s = 0; s < map->sec_count; s++) {
        UMapSecondary* sec = map->secondaries[s];
        if (!sec) continue;

        /* Find del_idx in order[] and swap-remove */
        for (int32_t i = 0; i < sec->length; i++) {
            if (sec->order[i] == del_idx) {
                sec->order[i] = sec->order[sec->length - 1];
                sec->length--;
                /* If sorted: swap broke the order */
                if (sec->cmp != NULL) {
                    sec->dirty = true;
                }
                break;
            }
        }
    }
}

/* ── Secondary index: iterator (flat array scan) ─────────────────── */

/* The secondary iterator walks sec->order[] sequentially, which is
 * contiguous memory — the hardware prefetcher handles it. For each
 * entry, we prefetch the NEXT entry's key/val slab positions so that
 * by the time we advance, the data is in L1.
 *
 * No dependent-load chain: the next index is at order[pos+1], which
 * is ptr+4 — pure pointer arithmetic, no data dependency. */

typedef struct {
    const UMap*          map;
    const UMapSecondary* sec;
    int32_t              pos;      /* current position in order[], 0-based */
    int32_t              length;   /* total entries */
} UMapSecIter;

/* Internal: prefetch key/val for a slab index we'll access soon */
static inline void umap_sec_prefetch_entry(const UMap* map,
                                           int32_t slab_idx) {
    if (slab_idx < 0) return;
    ulist_prefetch(&map->keys, slab_idx);
    ulist_prefetch(&map->vals, slab_idx);
}

static inline UMapSecIter umap_sec_iter_begin(const UMap* map,
                                              int32_t sec_slot) {
    UMapSecIter it;
    it.map = map;
    it.sec = NULL;
    it.pos = 0;
    it.length = 0;

    if (sec_slot >= 0 && sec_slot < map->sec_count &&
        map->secondaries[sec_slot] != NULL) {
        UMapSecondary* sec = map->secondaries[sec_slot];
        /* Ensure sorted before iteration */
        umap_sec_ensure_sorted(map, sec);
        it.sec = sec;
        it.length = sec->length;
        /* Prefetch first entry's key/val data */
        if (it.length > 0) {
            umap_sec_prefetch_entry(map, sec->order[0]);
            /* Prefetch second entry so first iter_next is warm */
            if (it.length > 1) {
                umap_sec_prefetch_entry(map, sec->order[1]);
            }
        }
    }
    return it;
}

static inline bool umap_sec_iter_valid(const UMapSecIter* it) {
    return it->pos < it->length;
}

static inline int32_t umap_sec_iter_slab_idx(const UMapSecIter* it) {
    return it->sec->order[it->pos];
}

static inline UVal umap_sec_iter_key(const UMapSecIter* it) {
    return ulist_get_uval(&it->map->keys, it->sec->order[it->pos]);
}

static inline UVal umap_sec_iter_val(const UMapSecIter* it) {
    return ulist_get_uval(&it->map->vals, it->sec->order[it->pos]);
}

static inline void umap_sec_iter_next(UMapSecIter* it) {
    it->pos++;
    /* Prefetch 2 entries ahead: by the time we consume pos+1,
     * pos+2's key/val data should already be in L1. */
    if (it->pos + 1 < it->length) {
        umap_sec_prefetch_entry(it->map,
                                it->sec->order[it->pos + 1]);
    }
}

/* Reverse iteration: walk order[] from length-1 down to 0 */
static inline UMapSecIter umap_sec_iter_rbegin(const UMap* map,
                                               int32_t sec_slot) {
    UMapSecIter it;
    it.map = map;
    it.sec = NULL;
    it.pos = -1;
    it.length = 0;

    if (sec_slot >= 0 && sec_slot < map->sec_count &&
        map->secondaries[sec_slot] != NULL) {
        UMapSecondary* sec = map->secondaries[sec_slot];
        umap_sec_ensure_sorted(map, sec);
        it.sec = sec;
        it.length = sec->length;
        it.pos = sec->length - 1;
        /* Prefetch last and second-to-last entries */
        if (it.pos >= 0) {
            umap_sec_prefetch_entry(map, sec->order[it.pos]);
            if (it.pos > 0) {
                umap_sec_prefetch_entry(map, sec->order[it.pos - 1]);
            }
        }
    }
    return it;
}

static inline bool umap_sec_iter_rvalid(const UMapSecIter* it) {
    return it->pos >= 0;
}

static inline void umap_sec_iter_prev(UMapSecIter* it) {
    it->pos--;
    /* Prefetch 2 entries behind */
    if (it->pos - 1 >= 0) {
        umap_sec_prefetch_entry(it->map,
                                it->sec->order[it->pos - 1]);
    }
}

/* Convenience macro for secondary-order iteration */
#define UMAP_FOREACH_SEC(map, sec_slot, kvar, vvar) \
    for (UMapSecIter _sit = umap_sec_iter_begin(map, sec_slot); \
         umap_sec_iter_valid(&_sit); \
         umap_sec_iter_next(&_sit)) \
        for (UVal kvar = umap_sec_iter_key(&_sit), \
                  vvar = umap_sec_iter_val(&_sit), \
                  *_sonce = &kvar; \
             _sonce; _sonce = NULL)

/* Convenience macro for reverse secondary-order iteration */
#define UMAP_FOREACH_SEC_REV(map, sec_slot, kvar, vvar) \
    for (UMapSecIter _sit = umap_sec_iter_rbegin(map, sec_slot); \
         umap_sec_iter_rvalid(&_sit); \
         umap_sec_iter_prev(&_sit)) \
        for (UVal kvar = umap_sec_iter_key(&_sit), \
                  vvar = umap_sec_iter_val(&_sit), \
                  *_sonce = &kvar; \
             _sonce; _sonce = NULL)

/* ── Secondary index: intersection (two-pointer merge) ──────────── */

/* Intersect two sorted secondary indices on the SAME map.
 * Both must have a comparator that produces a compatible total order.
 * The iterator yields entries present in both indices, in sorted order.
 *
 * Algorithm: two-pointer merge on sorted order[] arrays.
 * Both arrays are walked sequentially — prefetcher handles the scan,
 * only key/val access is scattered (and prefetched ahead).
 *
 * O(n+m) where n,m are the sizes of the two indices.
 *
 * Usage:
 *   UMapSecIntersectIter it = umap_sec_intersect_begin(&map, 0, 1);
 *   while (umap_sec_intersect_valid(&it)) {
 *       UVal k = umap_sec_intersect_key(&it);
 *       UVal v = umap_sec_intersect_val(&it);
 *       umap_sec_intersect_next(&it);
 *   }
 */

typedef struct {
    const UMap*          map;
    const UMapSecondary* sec_a;
    const UMapSecondary* sec_b;
    UMapSecCmpFn         cmp;
    int32_t              pos_a;    /* current position in A's order[] */
    int32_t              pos_b;    /* current position in B's order[] */
    int32_t              len_a;    /* length of A */
    int32_t              len_b;    /* length of B */
    int32_t              matched;  /* slab index of current match, or -1 */
} UMapSecIntersectIter;

/* Internal: find next matching pair from current positions */
static inline void umap_isect_find_match(UMapSecIntersectIter* it) {
    while (it->pos_a < it->len_a && it->pos_b < it->len_b) {
        int32_t idx_a = it->sec_a->order[it->pos_a];
        int32_t idx_b = it->sec_b->order[it->pos_b];
        int c = it->cmp(it->map, idx_a, idx_b);
        if (c == 0) {
            /* Match found */
            it->matched = idx_a;
            return;
        } else if (c < 0) {
            it->pos_a++;
        } else {
            it->pos_b++;
        }
    }
    it->matched = -1;
}

static inline UMapSecIntersectIter umap_sec_intersect_begin(
    const UMap* map, int32_t sec_slot_a, int32_t sec_slot_b)
{
    UMapSecIntersectIter it;
    it.map = map;
    it.matched = -1;

    bool valid_a = (sec_slot_a >= 0 && sec_slot_a < map->sec_count &&
                    map->secondaries[sec_slot_a] != NULL);
    bool valid_b = (sec_slot_b >= 0 && sec_slot_b < map->sec_count &&
                    map->secondaries[sec_slot_b] != NULL);

    if (!valid_a || !valid_b) {
        it.sec_a = it.sec_b = NULL;
        it.cmp = NULL;
        it.pos_a = it.pos_b = 0;
        it.len_a = it.len_b = 0;
        return it;
    }

    it.sec_a = map->secondaries[sec_slot_a];
    it.sec_b = map->secondaries[sec_slot_b];
    it.cmp = it.sec_a->cmp;

    /* Require a comparator for sorted merge */
    if (!it.cmp) {
        it.pos_a = it.pos_b = 0;
        it.len_a = it.len_b = 0;
        return it;
    }

    /* Ensure both are sorted before intersection */
    umap_sec_ensure_sorted(map, (UMapSecondary*)it.sec_a);
    umap_sec_ensure_sorted(map, (UMapSecondary*)it.sec_b);

    it.pos_a = 0;
    it.pos_b = 0;
    it.len_a = it.sec_a->length;
    it.len_b = it.sec_b->length;

    /* Find first match */
    umap_isect_find_match(&it);
    return it;
}

static inline bool umap_sec_intersect_valid(
    const UMapSecIntersectIter* it)
{
    return it->matched >= 0;
}

static inline int32_t umap_sec_intersect_index(
    const UMapSecIntersectIter* it)
{
    return it->matched;
}

static inline UVal umap_sec_intersect_key(
    const UMapSecIntersectIter* it)
{
    return ulist_get_uval(&it->map->keys, it->matched);
}

static inline UVal umap_sec_intersect_val(
    const UMapSecIntersectIter* it)
{
    return ulist_get_uval(&it->map->vals, it->matched);
}

static inline void umap_sec_intersect_next(
    UMapSecIntersectIter* it)
{
    if (it->matched < 0) return;
    /* Advance both cursors past the current match */
    it->pos_a++;
    it->pos_b++;
    /* Find next match */
    umap_isect_find_match(it);
}

/* Convenience macro for intersection iteration */
#define UMAP_FOREACH_INTERSECT(map, sec_a, sec_b, kvar, vvar) \
    for (UMapSecIntersectIter _iit = \
             umap_sec_intersect_begin(map, sec_a, sec_b); \
         umap_sec_intersect_valid(&_iit); \
         umap_sec_intersect_next(&_iit)) \
        for (UVal kvar = umap_sec_intersect_key(&_iit), \
                  vvar = umap_sec_intersect_val(&_iit), \
                  *_ionce = &kvar; \
             _ionce; _ionce = NULL)

/* Find a secondary index by id. Returns slot index or -1. */
static inline int32_t umap_find_secondary(const UMap* map, uint32_t id) {
    for (int32_t i = 0; i < map->sec_count; i++) {
        if (map->secondaries[i] && map->secondaries[i]->id == id)
            return i;
    }
    return -1;
}

/* Remove a secondary index by slot. */
static inline void umap_remove_secondary(UMap* map, int32_t slot) {
    if (slot < 0 || slot >= map->sec_count) return;
    UMapSecondary* sec = map->secondaries[slot];
    if (!sec) return;
    free(sec->order);
    free(sec);
    /* Shift remaining indices down */
    for (int32_t i = slot; i < map->sec_count - 1; i++) {
        map->secondaries[i] = map->secondaries[i + 1];
    }
    map->secondaries[map->sec_count - 1] = NULL;
    map->sec_count--;
}

/* ══════════════════════════════════════════════════════════════════
 * +V: SIMD-ACCELERATED SECONDARY ITERATION (AVX2)
 *
 * The order[] array gives sequential index access (prefetcher works).
 * Data access into slabs is scattered, but within any one slab the
 * layout is contiguous. We exploit this with two strategies:
 *
 * 1. Batch iteration with ILP: process 4 entries per loop body.
 *    All 4 pointer lookups are independent → CPU issues them in
 *    parallel. The loop also prefetches the NEXT batch's slab
 *    positions. This gives ~2-3× over scalar for reduction loops.
 *
 * 2. Materialize: copy values into a contiguous buffer, then
 *    iterate with pure SIMD (AVX2 256-bit ops). Worth it when
 *    the loop body is a reduction (sum, min, max) and N is large.
 *    The copy is O(n) but subsequent passes are SIMD-fast.
 *
 * The compiler chooses which strategy to emit based on the loop
 * body analysis and the +V annotation.
 * ══════════════════════════════════════════════════════════════════ */

/* ── +V Strategy 1: Batch iteration with ILP ─────────────────────── */

/* Process entries 4 at a time. All 4 slab lookups are independent
 * loads — no data dependency between them — so the CPU's out-of-order
 * engine can issue them in parallel. Software prefetch covers the
 * next batch. */

typedef struct {
    const UMap*          map;
    const UMapSecondary* sec;
    int32_t              pos;      /* current position in order[] */
    int32_t              length;   /* total entries */
    int32_t              batch_end; /* length rounded down to multiple of 4 */
} UMapSecBatchIter;

static inline UMapSecBatchIter umap_sec_batch_begin(const UMap* map,
                                                     int32_t sec_slot) {
    UMapSecBatchIter it;
    it.map = map;
    it.sec = NULL;
    it.pos = 0;
    it.length = 0;
    it.batch_end = 0;

    if (sec_slot >= 0 && sec_slot < map->sec_count &&
        map->secondaries[sec_slot] != NULL) {
        UMapSecondary* sec = map->secondaries[sec_slot];
        umap_sec_ensure_sorted(map, sec);
        it.sec = sec;
        it.length = sec->length;
        it.batch_end = sec->length & ~3; /* round down to 4 */
        /* Prefetch first batch */
        int32_t pf_end = (it.length < 4) ? it.length : 4;
        for (int32_t i = 0; i < pf_end; i++) {
            umap_sec_prefetch_entry(map, sec->order[i]);
        }
    }
    return it;
}

/* Get 4 UVal values at positions pos..pos+3 in one batch.
 * All 4 loads are independent — CPU issues them in parallel.
 * Returns the number of valid entries (4 for full batch, <4 for tail). */
static inline int32_t umap_sec_batch_get4(const UMapSecBatchIter* it,
                                           UVal vals[4]) {
    int32_t n = it->length - it->pos;
    if (n > 4) n = 4;
    for (int32_t i = 0; i < n; i++) {
        int32_t slab_idx = it->sec->order[it->pos + i];
        vals[i] = ulist_get_uval(&it->map->vals, slab_idx);
    }
    return n;
}

/* Get 4 key-value pairs at positions pos..pos+3. */
static inline int32_t umap_sec_batch_get4_kv(const UMapSecBatchIter* it,
                                              UVal keys[4], UVal vals[4]) {
    int32_t n = it->length - it->pos;
    if (n > 4) n = 4;
    for (int32_t i = 0; i < n; i++) {
        int32_t slab_idx = it->sec->order[it->pos + i];
        keys[i] = ulist_get_uval(&it->map->keys, slab_idx);
        vals[i] = ulist_get_uval(&it->map->vals, slab_idx);
    }
    return n;
}

static inline void umap_sec_batch_advance(UMapSecBatchIter* it) {
    it->pos += 4;
    /* Prefetch batch at pos+4..pos+7 */
    if (it->pos + 4 < it->length) {
        for (int32_t i = 0; i < 4; i++) {
            umap_sec_prefetch_entry(it->map,
                                    it->sec->order[it->pos + 4 + i]);
        }
    }
}

static inline bool umap_sec_batch_valid(const UMapSecBatchIter* it) {
    return it->pos < it->length;
}

/* ── +V Strategy 2: Materialize values into contiguous buffer ───── */

/* Copy values from secondary order into a flat int64_t array.
 * After materialization, pure SIMD loops can process the buffer.
 * The caller provides the buffer (stack or heap). Returns count. */

static inline int32_t umap_sec_materialize_i64(const UMap* map,
                                                int32_t sec_slot,
                                                int64_t* out,
                                                int32_t max_out) {
    if (sec_slot < 0 || sec_slot >= map->sec_count) return 0;
    UMapSecondary* sec = map->secondaries[sec_slot];
    if (!sec) return 0;
    umap_sec_ensure_sorted(map, sec);

    int32_t n = sec->length;
    if (n > max_out) n = max_out;
    for (int32_t i = 0; i < n; i++) {
        UVal v = ulist_get_uval(&map->vals, sec->order[i]);
        out[i] = v.i;
    }
    return n;
}

/* ── +V: AVX2 reduction on materialized buffer ───────────────────── */

#if defined(__AVX2__)

/* Sum an array of int64_t using AVX2 (4 lanes × 64-bit).
 * Processes 4 elements per cycle. Handles tail. */
static inline int64_t umap_simd_sum_i64(const int64_t* data, int32_t n) {
    __m256i acc = _mm256_setzero_si256();
    int32_t i = 0;

    /* Main loop: 4 elements per iteration */
    for (; i + 3 < n; i += 4) {
        __m256i v = _mm256_loadu_si256((const __m256i*)(data + i));
        acc = _mm256_add_epi64(acc, v);
    }

    /* Horizontal sum of 4 lanes */
    __m128i lo = _mm256_castsi256_si128(acc);
    __m128i hi = _mm256_extracti128_si256(acc, 1);
    __m128i sum2 = _mm_add_epi64(lo, hi);
    int64_t result = _mm_extract_epi64(sum2, 0) + _mm_extract_epi64(sum2, 1);

    /* Scalar tail */
    for (; i < n; i++) {
        result += data[i];
    }
    return result;
}

/* Sum values of a secondary index using AVX2.
 * Materializes to stack buffer for small N, heap for large N.
 * This is the fast path the compiler emits for:
 *   sum = 0; foreach +V (k, v in map.on(idx)) { sum += v; } */
static inline int64_t umap_sec_sum_vals_simd(const UMap* map,
                                              int32_t sec_slot) {
    if (sec_slot < 0 || sec_slot >= map->sec_count) return 0;
    UMapSecondary* sec = map->secondaries[sec_slot];
    if (!sec || sec->length == 0) return 0;

    int32_t n = sec->length;

    /* Stack buffer for small N, heap for large */
    int64_t stack_buf[256];
    int64_t* buf = (n <= 256) ? stack_buf : (int64_t*)malloc(n * sizeof(int64_t));
    if (!buf) {
        /* Fallback to scalar */
        int64_t sum = 0;
        umap_sec_ensure_sorted(map, sec);
        for (int32_t i = 0; i < n; i++) {
            UVal v = ulist_get_uval(&map->vals, sec->order[i]);
            sum += v.i;
        }
        return sum;
    }

    int32_t count = umap_sec_materialize_i64(map, sec_slot, buf, n);
    int64_t result = umap_simd_sum_i64(buf, count);

    if (buf != stack_buf) free(buf);
    return result;
}

#else /* no AVX2 */

static inline int64_t umap_simd_sum_i64(const int64_t* data, int32_t n) {
    int64_t sum = 0;
    for (int32_t i = 0; i < n; i++) sum += data[i];
    return sum;
}

static inline int64_t umap_sec_sum_vals_simd(const UMap* map,
                                              int32_t sec_slot) {
    if (sec_slot < 0 || sec_slot >= map->sec_count) return 0;
    UMapSecondary* sec = map->secondaries[sec_slot];
    if (!sec || sec->length == 0) return 0;
    umap_sec_ensure_sorted(map, sec);
    int64_t sum = 0;
    for (int32_t i = 0; i < sec->length; i++) {
        UVal v = ulist_get_uval(&map->vals, sec->order[i]);
        sum += v.i;
    }
    return sum;
}

#endif /* __AVX2__ */

/* ══════════════════════════════════════════════════════════════════
 * +R: GPU-ACCELERATED INTERSECTION (Baxter & Harris 2012)
 *
 * For large sorted indices (N > threshold), the compiler can emit
 * a GPU-accelerated intersection using the merge-path algorithm:
 *
 *   Baxter & Harris, "Merge Path — A Visually Intuitive Approach
 *   to Parallel Merging", 2012.
 *
 * Algorithm:
 *   1. Two sorted order[] arrays A[0..n-1] and B[0..m-1] are DMA'd
 *      to GPU global memory.
 *   2. The merge-path diagonal partitions [0..n+m] into P equal
 *      segments (P = number of GPU threads). Each thread finds its
 *      starting point on the merge path using binary search: O(log(n+m)).
 *   3. Each thread processes its segment of the merge, finding local
 *      intersections (where A[i] == B[j] under the comparator).
 *   4. Results are written to a per-thread output buffer, then
 *      compacted with a prefix-sum scan.
 *
 * The merge-path ensures perfect load balance regardless of data
 * distribution — each thread does exactly (n+m)/P comparisons.
 *
 * Integration point: the UMap runtime provides sorted order[] arrays
 * and the comparator. The GPU kernel is generated by the U compiler
 * from the foreach body. The runtime handles:
 *   - DMA of order[] + slab data to GPU
 *   - Kernel launch with merge-path partitioning
 *   - Result compaction and DMA back
 *
 * This section provides the CPU-side data preparation functions.
 * The actual CUDA/OpenCL kernel is emitted by the compiler.
 * ══════════════════════════════════════════════════════════════════ */

/* Threshold: use GPU intersection when both indices exceed this size */
#ifndef UMAP_GPU_THRESHOLD
#define UMAP_GPU_THRESHOLD 100000
#endif

/* Prepare sorted index data for GPU transfer.
 * Returns a contiguous buffer of key int64_t values in sorted order.
 * The GPU kernel works on these rather than the slab arrays.
 * Caller must free() the returned buffer. */
static inline int64_t* umap_sec_prepare_gpu_keys(const UMap* map,
                                                   int32_t sec_slot,
                                                   int32_t* out_count) {
    *out_count = 0;
    if (sec_slot < 0 || sec_slot >= map->sec_count) return NULL;
    UMapSecondary* sec = map->secondaries[sec_slot];
    if (!sec) return NULL;
    umap_sec_ensure_sorted(map, sec);

    int32_t n = sec->length;
    int64_t* buf = (int64_t*)malloc(n * sizeof(int64_t));
    if (!buf) return NULL;

    for (int32_t i = 0; i < n; i++) {
        UVal k = ulist_get_uval(&map->keys, sec->order[i]);
        buf[i] = k.i;
    }
    *out_count = n;
    return buf;
}

/* Compute merge-path partition points for P threads.
 * Given sorted arrays A[0..n-1] and B[0..m-1], computes P+1 diagonal
 * crossing points. Thread t processes diagonals[t]..diagonals[t+1]-1.
 *
 * Each partition point (a_start, b_start) is found by binary search
 * along the anti-diagonal: O(log(n+m)) per thread. */
typedef struct {
    int32_t a_start;
    int32_t b_start;
} UMapMergePathPoint;

static inline void umap_merge_path_partition(
    const int64_t* A, int32_t n,
    const int64_t* B, int32_t m,
    int32_t num_threads,
    UMapMergePathPoint* points /* size: num_threads + 1 */)
{
    int32_t total = n + m;

    for (int32_t t = 0; t <= num_threads; t++) {
        /* Diagonal index for thread t */
        int32_t diag = (int32_t)((int64_t)t * total / num_threads);

        /* Binary search along the anti-diagonal to find (a, b) where
         * a + b = diag and A[a-1] <= B[b] (merge-path crossing point) */
        int32_t lo = (diag > m) ? diag - m : 0;
        int32_t hi = (diag < n) ? diag : n;

        while (lo < hi) {
            int32_t mid = lo + (hi - lo) / 2;
            int32_t b_idx = diag - mid - 1;
            if (b_idx >= 0 && b_idx < m && A[mid] > B[b_idx]) {
                hi = mid;
            } else {
                lo = mid + 1;
            }
        }

        points[t].a_start = lo;
        points[t].b_start = diag - lo;
    }
}

/* CPU-side merge-path intersection (reference implementation).
 * This is what the GPU kernel does per-thread, but run on CPU.
 * Used as fallback when GPU is unavailable, and as test oracle.
 *
 * Returns count of matches written to out_indices (caller allocates). */
static inline int32_t umap_merge_path_intersect(
    const int64_t* A, int32_t n,
    const int64_t* B, int32_t m,
    int32_t* out_indices_a,  /* A indices of matches */
    int32_t max_out)
{
    int32_t ia = 0, ib = 0;
    int32_t count = 0;

    while (ia < n && ib < m && count < max_out) {
        if (A[ia] < B[ib]) {
            ia++;
        } else if (A[ia] > B[ib]) {
            ib++;
        } else {
            out_indices_a[count++] = ia;
            ia++;
            ib++;
        }
    }
    return count;
}

/* Check if GPU intersection should be used based on index sizes */
static inline bool umap_should_use_gpu(const UMap* map,
                                        int32_t sec_a, int32_t sec_b) {
    if (sec_a < 0 || sec_a >= map->sec_count ||
        sec_b < 0 || sec_b >= map->sec_count) return false;
    const UMapSecondary* a = map->secondaries[sec_a];
    const UMapSecondary* b = map->secondaries[sec_b];
    if (!a || !b) return false;
    return a->length > UMAP_GPU_THRESHOLD && b->length > UMAP_GPU_THRESHOLD;
}

#endif /* U_MAP_H */
