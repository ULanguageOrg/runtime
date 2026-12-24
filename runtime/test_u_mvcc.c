/* test_u_mvcc.c — Tests for u_mvcc.h
 *
 * Compile:
 *   cc -std=c11 -O2 -Wall -Wextra -I/mnt/user-data/outputs \
 *      -o test_u_mvcc test_u_mvcc.c -lm
 */

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "u_mvcc.h"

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

/* ── 1. Slot Init and Read ──────────────────────────────────────── */

static void test_slot_init(void) {
    printf("\n=== Slot Init and Read ===\n");

    int value = 42;
    UMvccSlot slot;
    umvcc_slot_init(&slot, &value);

    UMvccSnapshot snap = umvcc_read(&slot);
    test_ok("init: ptr correct", snap.ptr == &value);
    test_ok("init: version 0", snap.version == 0);

    test_ok("get: correct", umvcc_slot_get(&slot) == &value);
    test_ok("version: 0", umvcc_slot_version(&slot) == 0);
}

/* ── 2. Basic CAS ───────────────────────────────────────────────── */

static void test_basic_cas(void) {
    printf("\n=== Basic CAS ===\n");

    int old_val = 1;
    int new_val = 2;
    UMvccSlot slot;
    umvcc_slot_init(&slot, &old_val);

    /* Successful CAS */
    UMvccCasResult r = umvcc_cas(&slot, &old_val, 0, &new_val);
    test_ok("cas success", r.success);
    test_ok("cas: new ptr", r.current_ptr == &new_val);
    test_ok("cas: version bumped", r.current_version == 1);

    /* Read after CAS */
    UMvccSnapshot snap = umvcc_read(&slot);
    test_ok("after cas: ptr updated", snap.ptr == &new_val);
    test_ok("after cas: version 1", snap.version == 1);
}

/* ── 3. CAS Failure (Wrong Pointer) ─────────────────────────────── */

static void test_cas_fail_ptr(void) {
    printf("\n=== CAS Failure (Wrong Pointer) ===\n");

    int val_a = 1, val_b = 2, val_c = 3;
    UMvccSlot slot;
    umvcc_slot_init(&slot, &val_a);

    /* First, someone else swaps a → b */
    umvcc_cas(&slot, &val_a, 0, &val_b);

    /* Our CAS expects a, but it's now b */
    UMvccCasResult r = umvcc_cas(&slot, &val_a, 0, &val_c);
    test_ok("cas fail: not success", !r.success);
    test_ok("cas fail: sees current (b)", r.current_ptr == &val_b);

    /* Slot unchanged */
    test_ok("slot still b", umvcc_slot_get(&slot) == &val_b);
}

/* ── 4. CAS Failure (Wrong Version) ─────────────────────────────── */

static void test_cas_fail_version(void) {
    printf("\n=== CAS Failure (Wrong Version) ===\n");

    int val_a = 1, val_b = 2, val_c = 3;
    UMvccSlot slot;
    umvcc_slot_init(&slot, &val_a);

    /* Swap a → b (version 0 → 1) */
    umvcc_cas(&slot, &val_a, 0, &val_b);

    /* Try with stale version 0 */
    UMvccCasResult r = umvcc_cas(&slot, &val_b, 0, &val_c);
    test_ok("version mismatch: fail", !r.success);
    test_ok("version mismatch: current_version = 1",
            r.current_version == 1);
}

/* ── 5. Multiple CAS in Sequence ────────────────────────────────── */

static void test_sequential_cas(void) {
    printf("\n=== Sequential CAS ===\n");

    int vals[5] = {10, 20, 30, 40, 50};
    UMvccSlot slot;
    umvcc_slot_init(&slot, &vals[0]);

    for (int i = 0; i < 4; i++) {
        UMvccSnapshot snap = umvcc_read(&slot);
        UMvccCasResult r = umvcc_cas(&slot, snap.ptr, snap.version,
                                       &vals[i + 1]);
        test_ok("seq cas success", r.success);
    }

    test_ok("final version = 4", umvcc_slot_version(&slot) == 4);
    test_ok("final ptr = vals[4]", umvcc_slot_get(&slot) == &vals[4]);
}

/* ── 6. Map CAS with Patch ──────────────────────────────────────── */

static void test_map_patch_single(void) {
    printf("\n=== Map Patch (Single Key) ===\n");

    /* Create initial map on heap */
    UMap* initial = (UMap*)malloc(sizeof(UMap));
    umap_init(initial);
    umap_set(initial, uval_str("count"), uval_int(0));
    umap_set(initial, uval_str("name"), uval_str("test"));

    UMvccSlot slot;
    umvcc_slot_init(&slot, initial);

    /* Patch: count = 1 */
    UMvccMapResult r = umvcc_patch_single(&slot,
                                            uval_str("count"), uval_int(1));
    test_ok("patch single: success", r.success);
    test_ok("patch single: 0 retries", r.retries == 0);
    test_ok("patch single: new_version not null", r.new_version != NULL);

    /* Verify new version */
    UVal count = umap_get(r.new_version, uval_str("count"));
    test_ok("patch: count = 1", uval_as_int(count) == 1);

    /* Verify name preserved */
    UVal name = umap_get(r.new_version, uval_str("name"));
    test_ok("patch: name preserved",
            strcmp(uval_as_str(name), "test") == 0);

    /* Original unchanged */
    UVal old_count = umap_get(initial, uval_str("count"));
    test_ok("original: count still 0", uval_as_int(old_count) == 0);

    /* Cleanup */
    umap_free(r.new_version);
    free(r.new_version);
    umap_free(initial);
    free(initial);
}

/* ── 7. Map Patch (Multi Key) ───────────────────────────────────── */

static void test_map_patch_multi(void) {
    printf("\n=== Map Patch (Multi Key) ===\n");

    UMap* initial = (UMap*)malloc(sizeof(UMap));
    umap_init(initial);
    umap_set(initial, uval_str("a"), uval_int(1));
    umap_set(initial, uval_str("b"), uval_int(2));
    umap_set(initial, uval_str("c"), uval_int(3));

    UMvccSlot slot;
    umvcc_slot_init(&slot, initial);

    /* Patch a=10, b=20 */
    UVal keys[2] = { uval_str("a"), uval_str("b") };
    UVal vals[2] = { uval_int(10), uval_int(20) };
    UMvccMapResult r = umvcc_patch_multi(&slot, keys, vals, 2);

    test_ok("multi patch: success", r.success);

    UVal a = umap_get(r.new_version, uval_str("a"));
    UVal b = umap_get(r.new_version, uval_str("b"));
    UVal c = umap_get(r.new_version, uval_str("c"));
    test_ok("multi: a = 10", uval_as_int(a) == 10);
    test_ok("multi: b = 20", uval_as_int(b) == 20);
    test_ok("multi: c = 3 (unchanged)", uval_as_int(c) == 3);

    umap_free(r.new_version);
    free(r.new_version);
    umap_free(initial);
    free(initial);
}

/* ── 8. Map Swap with Custom Patch Function ─────────────────────── */

static UMap* increment_counter(const UMap* old, void* user_data) {
    (void)user_data;
    UVal count = umap_get((UMap*)old, uval_str("count"));
    int64_t n = (count.tag == UVAL_TAG_INT) ? uval_as_int(count) : 0;
    return umap_set_cow(old, uval_str("count"), uval_int(n + 1));
}

static void test_map_swap_custom(void) {
    printf("\n=== Map Swap (Custom Patch) ===\n");

    UMap* initial = (UMap*)malloc(sizeof(UMap));
    umap_init(initial);
    umap_set(initial, uval_str("count"), uval_int(0));

    UMvccSlot slot;
    umvcc_slot_init(&slot, initial);

    /* Increment 5 times */
    UMap* prev = initial;
    for (int i = 0; i < 5; i++) {
        UMvccMapResult r = umvcc_map_swap(&slot, increment_counter, NULL);
        test_ok("increment: success", r.success);
        /* Free previous version (no longer in slot) */
        if (prev != initial || i > 0) {
            /* The prev from the last iteration */
        }
        prev = r.new_version;
    }

    /* Check final value */
    UMap* final_map = (UMap*)umvcc_slot_get(&slot);
    UVal count = umap_get(final_map, uval_str("count"));
    test_ok("after 5 increments: count = 5", uval_as_int(count) == 5);
    test_ok("version = 5", umvcc_slot_version(&slot) == 5);

    /* Note: in a real system, old versions would be GC'd.
     * For this test, we just leak them (test cleanup). */
}

/* ── 9. Promotion During Swap ───────────────────────────────────── */

static UMap* slab_patch_fn(const UMap* old, void* user_data) {
    (void)user_data;
    /* Build new version — umap_set_cow allocates via malloc */
    return umap_set_cow(old, uval_str("x"), uval_int(99));
}

static void test_promotion(void) {
    printf("\n=== Promotion During Swap ===\n");

    UMap* initial = (UMap*)malloc(sizeof(UMap));
    umap_init(initial);
    umap_set(initial, uval_str("x"), uval_int(0));

    UMvccSlot slot;
    umvcc_slot_init(&slot, initial);

    /* Start a request context */
    u_request_begin();

    UMvccMapResult r = umvcc_map_swap(&slot, slab_patch_fn, NULL);
    test_ok("swap during request: success", r.success);
    test_ok("new version exists", r.new_version != NULL);

    /* The new version should be on the heap (set_cow uses malloc) */
    UVal x = umap_get(r.new_version, uval_str("x"));
    test_ok("promoted value correct", uval_as_int(x) == 99);

    u_request_end();

    /* Value should still be accessible after request end
     * (it was promoted to heap) */
    UMap* current = (UMap*)umvcc_slot_get(&slot);
    UVal x2 = umap_get(current, uval_str("x"));
    test_ok("survives request end", uval_as_int(x2) == 99);

    umap_free(r.new_version);
    free(r.new_version);
    umap_free(initial);
    free(initial);
    u_request_shutdown();
}

/* ── 10. NULL Slot ──────────────────────────────────────────────── */

static void test_null_slot(void) {
    printf("\n=== NULL Slot ===\n");

    UMvccSlot slot;
    umvcc_slot_init(&slot, NULL);

    test_ok("null slot: ptr is null", umvcc_slot_get(&slot) == NULL);
    test_ok("null slot: version 0", umvcc_slot_version(&slot) == 0);

    int val = 1;
    UMvccCasResult r = umvcc_cas(&slot, NULL, 0, &val);
    test_ok("cas null→val: success", r.success);
    test_ok("cas null→val: ptr updated", umvcc_slot_get(&slot) == &val);
}

/* ── 11. Stress: Sequential Swaps ───────────────────────────────── */

static UMap* stress_patch(const UMap* old, void* user_data) {
    int64_t* counter = (int64_t*)user_data;
    (*counter)++;
    return umap_set_cow(old, uval_str("n"), uval_int(*counter));
}

static void test_stress(void) {
    printf("\n=== Stress: Sequential Swaps ===\n");

    UMap* initial = (UMap*)malloc(sizeof(UMap));
    umap_init(initial);
    umap_set(initial, uval_str("n"), uval_int(0));

    UMvccSlot slot;
    umvcc_slot_init(&slot, initial);

    int64_t counter = 0;
    int swaps = 1000;
    bool all_ok = true;

    /* We can't easily free intermediate versions in this loop without
     * a GC. Track the last one to verify. */
    for (int i = 0; i < swaps; i++) {
        UMvccMapResult r = umvcc_map_swap(&slot, stress_patch, &counter);
        if (!r.success) { all_ok = false; break; }
    }

    test_ok("stress: 1000 swaps all succeeded", all_ok);
    test_ok("stress: version = 1000",
            umvcc_slot_version(&slot) == 1000);

    UMap* final_map = (UMap*)umvcc_slot_get(&slot);
    UVal n = umap_get(final_map, uval_str("n"));
    test_ok("stress: n = 1000", uval_as_int(n) == 1000);

    /* Note: intermediate map versions are leaked in this test.
     * A real system would GC them. */
}

/* ── Main ───────────────────────────────────────────────────────── */

int main(void) {
    printf("test_u_mvcc\n");

    test_slot_init();
    test_basic_cas();
    test_cas_fail_ptr();
    test_cas_fail_version();
    test_sequential_cas();
    test_map_patch_single();
    test_map_patch_multi();
    test_map_swap_custom();
    test_promotion();
    test_null_slot();
    test_stress();

    printf("\n========================================\n");
    printf("Results: %d passed, %d failed, %d total\n",
           g_pass, g_fail, g_pass + g_fail);
    printf("========================================\n");

    return g_fail > 0 ? 1 : 0;
}
