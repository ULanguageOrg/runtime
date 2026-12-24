/* test_u_map.c — Tests for u_map.h
 *
 * Compile:
 *   cc -std=c11 -O2 -Wall -Wextra -I. -o test_u_map test_u_map.c -lm
 */

#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
  #undef  _POSIX_C_SOURCE
  #define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "u_val.h"
#include "u_val_ops.h"
#include "u_slab.h"
#include "u_list.h"
#include "u_map.h"

static int g_pass = 0;
static int g_fail = 0;

static void test_ok(const char* name, bool cond) {
    if (cond) {
        printf("  PASS: %s\n", name);
        g_pass++;
    } else {
        printf("  FAIL: %s\n", name);
        g_fail++;
    }
}

/* ── 1. Initialization ──────────────────────────────────────────── */

static void test_init(void) {
    printf("\n=== Initialization ===\n");

    UMap map;
    bool ok = umap_init(&map);
    test_ok("init: returns true", ok);
    test_ok("init: count is 0", umap_len(&map) == 0);
    test_ok("init: total entries is 0", umap_total_entries(&map) == 0);
    test_ok("init: tombstones is 0", map.tombstones == 0);
    test_ok("init: hints NULL", map.hints == NULL);
    test_ok("init: access_count 0", map.access_count == 0);
    umap_free(&map);
}

/* ── 2. Set and Get ─────────────────────────────────────────────── */

static void test_set_get(void) {
    printf("\n=== Set and Get ===\n");

    UMap map;
    umap_init(&map);

    /* Insert int value */
    bool ok = umap_set(&map, uval_str("age"), uval_int(42));
    test_ok("set int: returns true", ok);
    test_ok("set int: count is 1", umap_len(&map) == 1);

    UVal v = umap_get(&map, uval_str("age"));
    test_ok("get int: not none", !uval_is_none(v));
    test_ok("get int: is int", uval_is_int(v));
    test_ok("get int: value is 42", uval_as_int(v) == 42);

    /* Insert string value */
    ok = umap_set(&map, uval_str("name"), uval_str("Alice"));
    test_ok("set str: returns true", ok);
    test_ok("set str: count is 2", umap_len(&map) == 2);

    v = umap_get(&map, uval_str("name"));
    test_ok("get str: not none", !uval_is_none(v));
    test_ok("get str: is str", uval_is_str(v));
    test_ok("get str: value is Alice", strcmp(uval_as_str(v), "Alice") == 0);

    /* Insert double value */
    ok = umap_set(&map, uval_str("score"), uval_num(3.14));
    test_ok("set num: returns true", ok);
    test_ok("set num: count is 3", umap_len(&map) == 3);

    v = umap_get(&map, uval_str("score"));
    test_ok("get num: value is 3.14", uval_as_double(v) == 3.14);

    /* Insert bool value */
    ok = umap_set(&map, uval_str("active"), uval_bool(true));
    test_ok("set bool: returns true", ok);

    v = umap_get(&map, uval_str("active"));
    test_ok("get bool: is true", uval_as_bool(v) == true);

    /* Insert pointer value */
    int dummy = 99;
    ok = umap_set(&map, uval_str("ptr"), uval_ptr(&dummy));
    test_ok("set ptr: returns true", ok);

    v = umap_get(&map, uval_str("ptr"));
    test_ok("get ptr: value correct", uval_as_ptr(v) == &dummy);

    /* Get nonexistent key */
    v = umap_get(&map, uval_str("missing"));
    test_ok("get missing: is none", uval_is_none(v));

    umap_free(&map);
}

/* ── 3. Update (overwrite existing key) ──────────────────────────── */

static void test_update(void) {
    printf("\n=== Update ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_str("x"), uval_int(10));
    test_ok("before update: x is 10", uval_as_int(umap_get(&map, uval_str("x"))) == 10);

    umap_set(&map, uval_str("x"), uval_int(20));
    test_ok("after update: x is 20", uval_as_int(umap_get(&map, uval_str("x"))) == 20);
    test_ok("after update: count still 1", umap_len(&map) == 1);

    /* Overwrite with different type */
    umap_set(&map, uval_str("x"), uval_str("hello"));
    UVal v = umap_get(&map, uval_str("x"));
    test_ok("type change: now string", uval_is_str(v));
    test_ok("type change: value is hello", strcmp(uval_as_str(v), "hello") == 0);
    test_ok("type change: count still 1", umap_len(&map) == 1);

    umap_free(&map);
}

/* ── 4. Has ──────────────────────────────────────────────────────── */

static void test_has(void) {
    printf("\n=== Has ===\n");

    UMap map;
    umap_init(&map);

    test_ok("has empty: false", !umap_has(&map, uval_str("key")));

    umap_set(&map, uval_str("key"), uval_int(1));
    test_ok("has after set: true", umap_has(&map, uval_str("key")));
    test_ok("has other: false", !umap_has(&map, uval_str("other")));

    umap_free(&map);
}

/* ── 5. Delete ───────────────────────────────────────────────────── */

static void test_delete(void) {
    printf("\n=== Delete ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_str("a"), uval_int(1));
    umap_set(&map, uval_str("b"), uval_int(2));
    umap_set(&map, uval_str("c"), uval_int(3));
    test_ok("before delete: count 3", umap_len(&map) == 3);

    bool ok = umap_delete(&map, uval_str("b"));
    test_ok("delete b: returns true", ok);
    test_ok("delete b: count 2", umap_len(&map) == 2);
    test_ok("delete b: tombstones 1", map.tombstones == 1);
    test_ok("delete b: has b false", !umap_has(&map, uval_str("b")));
    test_ok("delete b: has a true", umap_has(&map, uval_str("a")));
    test_ok("delete b: has c true", umap_has(&map, uval_str("c")));

    /* Get deleted key */
    UVal v = umap_get(&map, uval_str("b"));
    test_ok("get deleted: is none", uval_is_none(v));

    /* Delete nonexistent */
    ok = umap_delete(&map, uval_str("missing"));
    test_ok("delete missing: returns false", !ok);

    /* Re-insert after delete */
    umap_set(&map, uval_str("b"), uval_int(22));
    test_ok("re-insert: count 3", umap_len(&map) == 3);
    test_ok("re-insert: value is 22", uval_as_int(umap_get(&map, uval_str("b"))) == 22);

    umap_free(&map);
}

/* ── 6. String convenience functions ─────────────────────────────── */

static void test_string_api(void) {
    printf("\n=== String API ===\n");

    UMap map;
    umap_init(&map);

    bool ok = umap_set_str(&map, "host", uval_str("localhost"));
    test_ok("set_str: returns true", ok);

    UVal v = umap_get_str(&map, "host");
    test_ok("get_str: correct value", strcmp(uval_as_str(v), "localhost") == 0);

    test_ok("has_str: true", umap_has_str(&map, "host"));
    test_ok("has_str missing: false", !umap_has_str(&map, "port"));

    ok = umap_delete_str(&map, "host");
    test_ok("delete_str: returns true", ok);
    test_ok("delete_str: now gone", !umap_has_str(&map, "host"));

    umap_free(&map);
}

/* ── 7. Iterator ─────────────────────────────────────────────────── */

static void test_iterator(void) {
    printf("\n=== Iterator ===\n");

    UMap map;
    umap_init(&map);

    /* Empty map iteration */
    {
        UMapIter it = umap_iter_begin(&map);
        test_ok("empty iter: not valid", !umap_iter_valid(&it));
    }

    /* Three entries */
    umap_set(&map, uval_str("first"), uval_int(1));
    umap_set(&map, uval_str("second"), uval_int(2));
    umap_set(&map, uval_str("third"), uval_int(3));

    /* Verify insertion order */
    {
        UMapIter it = umap_iter_begin(&map);
        test_ok("iter 0: valid", umap_iter_valid(&it));
        test_ok("iter 0: key is first", strcmp(uval_as_str(umap_iter_key(&it)), "first") == 0);
        test_ok("iter 0: val is 1", uval_as_int(umap_iter_val(&it)) == 1);

        umap_iter_next(&it);
        test_ok("iter 1: valid", umap_iter_valid(&it));
        test_ok("iter 1: key is second", strcmp(uval_as_str(umap_iter_key(&it)), "second") == 0);

        umap_iter_next(&it);
        test_ok("iter 2: valid", umap_iter_valid(&it));
        test_ok("iter 2: key is third", strcmp(uval_as_str(umap_iter_key(&it)), "third") == 0);

        umap_iter_next(&it);
        test_ok("iter 3: done", !umap_iter_valid(&it));
    }

    /* Iteration skips tombstones */
    umap_delete(&map, uval_str("second"));
    {
        int count = 0;
        UMapIter it = umap_iter_begin(&map);
        while (umap_iter_valid(&it)) {
            count++;
            umap_iter_next(&it);
        }
        test_ok("iter after delete: count 2", count == 2);
    }

    umap_free(&map);
}

/* ── 8. FOREACH macro ────────────────────────────────────────────── */

static void test_foreach(void) {
    printf("\n=== FOREACH ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_str("a"), uval_int(10));
    umap_set(&map, uval_str("b"), uval_int(20));
    umap_set(&map, uval_str("c"), uval_int(30));

    int64_t sum = 0;
    int count = 0;
    UMAP_FOREACH(&map, k, v) {
        (void)k;
        sum += uval_as_int(v);
        count++;
    }
    test_ok("foreach: count 3", count == 3);
    test_ok("foreach: sum 60", sum == 60);

    umap_free(&map);
}

/* ── 9. Clone ────────────────────────────────────────────────────── */

static void test_clone(void) {
    printf("\n=== Clone ===\n");

    UMap src;
    umap_init(&src);

    umap_set(&src, uval_str("x"), uval_int(1));
    umap_set(&src, uval_str("y"), uval_int(2));
    umap_set(&src, uval_str("z"), uval_int(3));

    UMap dst;
    bool ok = umap_clone(&src, &dst);
    test_ok("clone: returns true", ok);
    test_ok("clone: same count", umap_len(&dst) == umap_len(&src));
    test_ok("clone: x=1", uval_as_int(umap_get(&dst, uval_str("x"))) == 1);
    test_ok("clone: y=2", uval_as_int(umap_get(&dst, uval_str("y"))) == 2);
    test_ok("clone: z=3", uval_as_int(umap_get(&dst, uval_str("z"))) == 3);

    /* Modify clone, verify original unchanged */
    umap_set(&dst, uval_str("x"), uval_int(100));
    test_ok("clone independence: dst x=100", uval_as_int(umap_get(&dst, uval_str("x"))) == 100);
    test_ok("clone independence: src x=1", uval_as_int(umap_get(&src, uval_str("x"))) == 1);

    /* Clone skips tombstones */
    umap_delete(&src, uval_str("y"));
    UMap dst2;
    umap_clone(&src, &dst2);
    test_ok("clone tombstone: count 2", umap_len(&dst2) == 2);
    test_ok("clone tombstone: no tombstones", dst2.tombstones == 0);

    umap_free(&src);
    umap_free(&dst);
    umap_free(&dst2);
}

/* ── 10. COW (set_cow) ───────────────────────────────────────────── */

static void test_cow(void) {
    printf("\n=== COW (set_cow) ===\n");

    UMap src;
    umap_init(&src);
    umap_set(&src, uval_str("a"), uval_int(1));
    umap_set(&src, uval_str("b"), uval_int(2));

    UMap* cow = umap_set_cow(&src, uval_str("b"), uval_int(99));
    test_ok("cow: not NULL", cow != NULL);
    test_ok("cow: new b=99", uval_as_int(umap_get(cow, uval_str("b"))) == 99);
    test_ok("cow: new a=1", uval_as_int(umap_get(cow, uval_str("a"))) == 1);
    test_ok("cow: src b=2", uval_as_int(umap_get(&src, uval_str("b"))) == 2);

    /* COW with new key */
    UMap* cow2 = umap_set_cow(&src, uval_str("c"), uval_int(3));
    test_ok("cow new key: count 3", umap_len(cow2) == 3);
    test_ok("cow new key: src count 2", umap_len(&src) == 2);

    umap_free(&src);
    umap_free(cow);
    free(cow);
    umap_free(cow2);
    free(cow2);
}

/* ── 11. Compact ─────────────────────────────────────────────────── */

static void test_compact(void) {
    printf("\n=== Compact ===\n");

    UMap map;
    umap_init(&map);

    /* Use string literals so pointers stay valid after compact.
     * uval_str() stores the pointer, not a copy. */
    static const char* keys[] = {
        "key0", "key1", "key2", "key3", "key4",
        "key5", "key6", "key7", "key8", "key9"
    };

    for (int i = 0; i < 10; i++) {
        umap_set(&map, uval_str(keys[i]), uval_int(i));
    }
    test_ok("before delete: count 10", umap_len(&map) == 10);

    /* Delete 8 of 10 — tombstones > count/2 */
    for (int i = 0; i < 8; i++) {
        umap_delete(&map, uval_str(keys[i]));
    }
    test_ok("after delete: count 2", umap_len(&map) == 2);
    test_ok("after delete: tombstones 8", map.tombstones == 8);
    test_ok("needs compact: true", umap_needs_compact(&map));

    bool ok = umap_compact(&map);
    test_ok("compact: returns true", ok);
    test_ok("compact: count still 2", umap_len(&map) == 2);
    test_ok("compact: tombstones 0", map.tombstones == 0);
    test_ok("compact: total entries 2", umap_total_entries(&map) == 2);

    /* Verify surviving entries */
    test_ok("compact: key8 present", umap_has(&map, uval_str("key8")));
    test_ok("compact: key9 present", umap_has(&map, uval_str("key9")));
    test_ok("compact: key8 val", uval_as_int(umap_get(&map, uval_str("key8"))) == 8);
    test_ok("compact: key9 val", uval_as_int(umap_get(&map, uval_str("key9"))) == 9);

    umap_free(&map);
}

/* ── 12. Hint cache ──────────────────────────────────────────────── */

static void test_hint_cache(void) {
    printf("\n=== Hint Cache ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_str("key"), uval_int(42));

    /* First access: no hints yet */
    test_ok("before hints: hints NULL", map.hints == NULL);

    UVal v1 = umap_get(&map, uval_str("key"));
    test_ok("1st access: correct value", uval_as_int(v1) == 42);
    test_ok("1st access: access_count 1", map.access_count == 1);
    test_ok("1st access: hints still NULL", map.hints == NULL);

    UVal v2 = umap_get(&map, uval_str("key"));
    test_ok("2nd access: correct value", uval_as_int(v2) == 42);
    test_ok("2nd access: hints allocated", map.hints != NULL);

    /* Third access should use hint cache */
    UVal v3 = umap_get(&map, uval_str("key"));
    test_ok("3rd access: correct value (via hint)", uval_as_int(v3) == 42);

    umap_free(&map);
}

/* ── 13. Integer keys ────────────────────────────────────────────── */

static void test_int_keys(void) {
    printf("\n=== Integer Keys ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_int(1), uval_str("one"));
    umap_set(&map, uval_int(2), uval_str("two"));
    umap_set(&map, uval_int(3), uval_str("three"));

    test_ok("int key 1", strcmp(uval_as_str(umap_get(&map, uval_int(1))), "one") == 0);
    test_ok("int key 2", strcmp(uval_as_str(umap_get(&map, uval_int(2))), "two") == 0);
    test_ok("int key 3", strcmp(uval_as_str(umap_get(&map, uval_int(3))), "three") == 0);
    test_ok("int key 4: none", uval_is_none(umap_get(&map, uval_int(4))));

    umap_free(&map);
}

/* ── 14. Many entries (stress test) ──────────────────────────────── */

static void test_many_entries(void) {
    printf("\n=== Many Entries ===\n");

    UMap map;
    umap_init(&map);

    /* Use integer keys to avoid stack-allocated string pointer issues */
    const int N = 1000;
    for (int i = 0; i < N; i++) {
        bool ok = umap_set(&map, uval_int(i), uval_int(i * 10));
        if (!ok) {
            printf("  FAIL: insert at %d\n", i);
            g_fail++;
            umap_free(&map);
            return;
        }
    }
    test_ok("1000 inserts: count correct", umap_len(&map) == N);

    /* Verify random lookups */
    bool all_found = true;
    for (int i = 0; i < N; i += 37) {
        UVal v = umap_get(&map, uval_int(i));
        if (uval_is_none(v) || uval_as_int(v) != i * 10) {
            all_found = false;
            break;
        }
    }
    test_ok("1000 entries: spot-check lookups", all_found);

    /* Count via iterator */
    int count = 0;
    UMAP_FOREACH(&map, k, v) {
        (void)k; (void)v;
        count++;
    }
    test_ok("1000 entries: iter count matches", count == N);

    umap_free(&map);
}

/* ── 15. Mixed key types ─────────────────────────────────────────── */

static void test_mixed_keys(void) {
    printf("\n=== Mixed Key Types ===\n");

    UMap map;
    umap_init(&map);

    umap_set(&map, uval_str("name"), uval_str("map"));
    umap_set(&map, uval_int(42), uval_str("answer"));
    umap_set(&map, uval_bool(true), uval_str("yes"));
    umap_set(&map, uval_num(3.14), uval_str("pi"));

    test_ok("mixed: count 4", umap_len(&map) == 4);
    test_ok("mixed: str key", strcmp(uval_as_str(umap_get(&map, uval_str("name"))), "map") == 0);
    test_ok("mixed: int key", strcmp(uval_as_str(umap_get(&map, uval_int(42))), "answer") == 0);
    test_ok("mixed: bool key", strcmp(uval_as_str(umap_get(&map, uval_bool(true))), "yes") == 0);
    test_ok("mixed: num key", strcmp(uval_as_str(umap_get(&map, uval_num(3.14))), "pi") == 0);

    umap_free(&map);
}

/* ── 16. Free idempotence ────────────────────────────────────────── */

static void test_free(void) {
    printf("\n=== Free ===\n");

    UMap map;
    umap_init(&map);
    umap_set(&map, uval_str("key"), uval_int(1));
    umap_free(&map);
    test_ok("free: count zeroed", map.count == 0);
    test_ok("free: tombstones zeroed", map.tombstones == 0);
    test_ok("free: hints NULL", map.hints == NULL);
}

/* ── main ────────────────────────────────────────────────────────── */

int main(void) {
    printf("=== u_map.h Test Suite ===\n");

    test_init();
    test_set_get();
    test_update();
    test_has();
    test_delete();
    test_string_api();
    test_iterator();
    test_foreach();
    test_clone();
    test_cow();
    test_compact();
    test_hint_cache();
    test_int_keys();
    test_many_entries();
    test_mixed_keys();
    test_free();

    printf("\n========================================\n");
    printf("  TOTAL: %d passed, %d failed\n", g_pass, g_fail);
    printf("========================================\n");

    return g_fail > 0 ? 1 : 0;
}
