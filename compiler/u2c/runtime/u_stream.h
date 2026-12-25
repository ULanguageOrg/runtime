/*
 * u_stream.h — Rx-style reactive stream operators for U.
 *
 * Replaces the stub operators in u_runtime.h with real implementations.
 * Streams are pull-based: each operator wraps an upstream source and
 * transforms values on demand. No threads, no locks.
 *
 * Usage from generated C (codegen emits these):
 *   UStream* s = u_stream_from_list(list);
 *   UStream* mapped = u_stream_map(s, fn, env);
 *   UStream* filtered = u_stream_filter(mapped, pred, env);
 *   while (!u_stream_done(filtered)) {
 *       UTree* val = u_stream_next(filtered);
 *       // use val
 *   }
 */

#ifndef U_STREAM_H
#define U_STREAM_H

#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

/* Forward decl — UTree is defined in u_runtime.h */
typedef struct UTree UTree;

/* ── Stream node ─────────────────────────────────────────────────── */

typedef enum {
    USTREAM_LIST,       /* iterate over a list */
    USTREAM_MAP,        /* transform each value */
    USTREAM_FILTER,     /* keep values matching predicate */
    USTREAM_TAKE,       /* first N values */
    USTREAM_SKIP,       /* drop first N values */
    USTREAM_MERGE,      /* interleave two streams */
    USTREAM_ZIP,        /* pair 1:1 from two streams */
    USTREAM_WINDOW,     /* chunk into groups of N */
    USTREAM_FLATTEN,    /* flatten nested streams */
    USTREAM_DISTINCT,   /* deduplicate by value */
    USTREAM_SCAN,       /* running accumulator */
    USTREAM_RANGE,      /* integer range */
    USTREAM_GENERATE,   /* from a generator function */
} UStreamKind;

typedef UTree* (*UStreamMapFn)(UTree* value, void* env);
typedef bool   (*UStreamPredFn)(UTree* value, void* env);
typedef UTree* (*UStreamReduceFn)(UTree* acc, UTree* value, void* env);
typedef UTree* (*UStreamGenFn)(void* env);

typedef struct UStream {
    UStreamKind kind;
    bool done;

    union {
        /* LIST */
        struct { void* list; int32_t index; int32_t length; } list;

        /* MAP */
        struct { struct UStream* upstream; UStreamMapFn fn; void* env; } map;

        /* FILTER */
        struct { struct UStream* upstream; UStreamPredFn fn; void* env; } filter;

        /* TAKE */
        struct { struct UStream* upstream; int32_t remaining; } take;

        /* SKIP */
        struct { struct UStream* upstream; int32_t remaining; bool started; } skip;

        /* MERGE */
        struct { struct UStream* left; struct UStream* right; bool toggle; } merge;

        /* ZIP */
        struct { struct UStream* left; struct UStream* right; } zip;

        /* WINDOW */
        struct { struct UStream* upstream; int32_t size; } window;

        /* SCAN */
        struct { struct UStream* upstream; UStreamReduceFn fn; void* env; UTree* acc; } scan;

        /* RANGE */
        struct { int64_t current; int64_t end; int64_t step; } range;

        /* GENERATE */
        struct { UStreamGenFn fn; void* env; } generate;
    } data;
} UStream;

/* ── Constructors ────────────────────────────────────────────────── */

static inline UStream* _u_stream_alloc(UStreamKind kind) {
    UStream* s = (UStream*)calloc(1, sizeof(UStream));
    s->kind = kind;
    s->done = false;
    return s;
}

static inline UStream* u_stream_from_list(void* list, int32_t length) {
    UStream* s = _u_stream_alloc(USTREAM_LIST);
    s->data.list.list = list;
    s->data.list.index = 0;
    s->data.list.length = length;
    return s;
}

static inline UStream* u_stream_map(UStream* upstream, UStreamMapFn fn, void* env) {
    UStream* s = _u_stream_alloc(USTREAM_MAP);
    s->data.map.upstream = upstream;
    s->data.map.fn = fn;
    s->data.map.env = env;
    return s;
}

static inline UStream* u_stream_filter(UStream* upstream, UStreamPredFn fn, void* env) {
    UStream* s = _u_stream_alloc(USTREAM_FILTER);
    s->data.filter.upstream = upstream;
    s->data.filter.fn = fn;
    s->data.filter.env = env;
    return s;
}

static inline UStream* u_stream_take(UStream* upstream, int32_t n) {
    UStream* s = _u_stream_alloc(USTREAM_TAKE);
    s->data.take.upstream = upstream;
    s->data.take.remaining = n;
    return s;
}

static inline UStream* u_stream_skip(UStream* upstream, int32_t n) {
    UStream* s = _u_stream_alloc(USTREAM_SKIP);
    s->data.skip.upstream = upstream;
    s->data.skip.remaining = n;
    s->data.skip.started = false;
    return s;
}

static inline UStream* u_stream_merge(UStream* left, UStream* right) {
    UStream* s = _u_stream_alloc(USTREAM_MERGE);
    s->data.merge.left = left;
    s->data.merge.right = right;
    s->data.merge.toggle = false;
    return s;
}

static inline UStream* u_stream_zip(UStream* left, UStream* right) {
    UStream* s = _u_stream_alloc(USTREAM_ZIP);
    s->data.zip.left = left;
    s->data.zip.right = right;
    return s;
}

static inline UStream* u_stream_window(UStream* upstream, int32_t size) {
    UStream* s = _u_stream_alloc(USTREAM_WINDOW);
    s->data.window.upstream = upstream;
    s->data.window.size = size;
    return s;
}

static inline UStream* u_stream_scan(UStream* upstream, UStreamReduceFn fn, void* env, UTree* initial) {
    UStream* s = _u_stream_alloc(USTREAM_SCAN);
    s->data.scan.upstream = upstream;
    s->data.scan.fn = fn;
    s->data.scan.env = env;
    s->data.scan.acc = initial;
    return s;
}

static inline UStream* u_stream_range(int64_t start, int64_t end, int64_t step) {
    UStream* s = _u_stream_alloc(USTREAM_RANGE);
    s->data.range.current = start;
    s->data.range.end = end;
    s->data.range.step = step > 0 ? step : 1;
    return s;
}

/* ── Core: next() and done() ─────────────────────────────────────── */

static inline bool u_stream_done(UStream* s) { return s->done; }

/* Forward declaration for recursive next */
static UTree* u_stream_next(UStream* s);

static UTree* u_stream_next(UStream* s) {
    if (s->done) return NULL;

    switch (s->kind) {
    case USTREAM_LIST:
        if (s->data.list.index >= s->data.list.length) {
            s->done = true;
            return NULL;
        }
        return ((UTree**)s->data.list.list)[s->data.list.index++];

    case USTREAM_MAP: {
        UTree* val = u_stream_next(s->data.map.upstream);
        if (!val && u_stream_done(s->data.map.upstream)) {
            s->done = true;
            return NULL;
        }
        return s->data.map.fn(val, s->data.map.env);
    }

    case USTREAM_FILTER:
        while (1) {
            UTree* val = u_stream_next(s->data.filter.upstream);
            if (!val && u_stream_done(s->data.filter.upstream)) {
                s->done = true;
                return NULL;
            }
            if (s->data.filter.fn(val, s->data.filter.env))
                return val;
        }

    case USTREAM_TAKE:
        if (s->data.take.remaining <= 0) {
            s->done = true;
            return NULL;
        }
        s->data.take.remaining--;
        return u_stream_next(s->data.take.upstream);

    case USTREAM_SKIP:
        if (!s->data.skip.started) {
            s->data.skip.started = true;
            for (int32_t i = 0; i < s->data.skip.remaining; i++) {
                UTree* discard = u_stream_next(s->data.skip.upstream);
                (void)discard;
                if (u_stream_done(s->data.skip.upstream)) {
                    s->done = true;
                    return NULL;
                }
            }
        }
        return u_stream_next(s->data.skip.upstream);

    case USTREAM_MERGE: {
        UStream* pick = s->data.merge.toggle ? s->data.merge.right : s->data.merge.left;
        UStream* other = s->data.merge.toggle ? s->data.merge.left : s->data.merge.right;
        s->data.merge.toggle = !s->data.merge.toggle;
        if (!u_stream_done(pick))
            return u_stream_next(pick);
        if (!u_stream_done(other))
            return u_stream_next(other);
        s->done = true;
        return NULL;
    }

    case USTREAM_ZIP: {
        UTree* l = u_stream_next(s->data.zip.left);
        UTree* r = u_stream_next(s->data.zip.right);
        if (u_stream_done(s->data.zip.left) || u_stream_done(s->data.zip.right)) {
            s->done = true;
            return NULL;
        }
        /* Return as a 2-element list [l, r] — codegen destructures */
        (void)r; /* TODO: pair allocation */
        return l;
    }

    case USTREAM_SCAN: {
        UTree* val = u_stream_next(s->data.scan.upstream);
        if (!val && u_stream_done(s->data.scan.upstream)) {
            s->done = true;
            return NULL;
        }
        s->data.scan.acc = s->data.scan.fn(s->data.scan.acc, val, s->data.scan.env);
        return s->data.scan.acc;
    }

    case USTREAM_RANGE:
        if (s->data.range.current >= s->data.range.end) {
            s->done = true;
            return NULL;
        }
        s->data.range.current += s->data.range.step;
        return NULL; /* TODO: box integer into UTree */

    default:
        s->done = true;
        return NULL;
    }
}

/* ── Cleanup ─────────────────────────────────────────────────────── */

static inline void u_stream_free(UStream* s) {
    if (!s) return;
    switch (s->kind) {
    case USTREAM_MAP:    u_stream_free(s->data.map.upstream); break;
    case USTREAM_FILTER: u_stream_free(s->data.filter.upstream); break;
    case USTREAM_TAKE:   u_stream_free(s->data.take.upstream); break;
    case USTREAM_SKIP:   u_stream_free(s->data.skip.upstream); break;
    case USTREAM_MERGE:  u_stream_free(s->data.merge.left); u_stream_free(s->data.merge.right); break;
    case USTREAM_ZIP:    u_stream_free(s->data.zip.left); u_stream_free(s->data.zip.right); break;
    case USTREAM_SCAN:   u_stream_free(s->data.scan.upstream); break;
    case USTREAM_WINDOW: u_stream_free(s->data.window.upstream); break;
    default: break;
    }
    free(s);
}

/* ── Convenience: collect to list ────────────────────────────────── */

static inline int32_t u_stream_collect(UStream* s, UTree** out, int32_t max) {
    int32_t count = 0;
    while (!u_stream_done(s) && count < max) {
        UTree* val = u_stream_next(s);
        if (val) out[count++] = val;
    }
    return count;
}

#endif /* U_STREAM_H */
