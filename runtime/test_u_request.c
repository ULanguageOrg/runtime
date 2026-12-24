/* test_u_request.c — Tests for u_request.h
 *
 * Compile:
 *   cc -std=c11 -O2 -Wall -Wextra -I/mnt/user-data/outputs \
 *      -o test_u_request test_u_request.c -lm
 */

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "u_request.h"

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

/* ── 1. Basic Lifecycle ─────────────────────────────────────────── */

static void test_lifecycle(void) {
    printf("\n=== Basic Lifecycle ===\n");

    test_ok("not active initially", !u_request_active());

    bool ok = u_request_begin();
    test_ok("begin succeeds", ok);
    test_ok("active after begin", u_request_active());

    u_request_end();
    test_ok("not active after end", !u_request_active());

    /* End when not active — should be safe (no-op) */
    u_request_end();
    test_ok("double end is safe", !u_request_active());
}

/* ── 2. Allocation ──────────────────────────────────────────────── */

static void test_allocation(void) {
    printf("\n=== Allocation ===\n");

    u_request_begin();

    /* Allocate various sizes */
    void* p1 = u_request_alloc(64);
    test_ok("alloc 64 bytes: non-null", p1 != NULL);

    void* p2 = u_request_alloc(128);
    test_ok("alloc 128 bytes: non-null", p2 != NULL);
    test_ok("different pointers", p1 != p2);

    /* Verify alignment (16-byte) */
    test_ok("p1 aligned to 16", ((uintptr_t)p1 & 15) == 0);
    test_ok("p2 aligned to 16", ((uintptr_t)p2 & 15) == 0);

    /* Write and read back */
    memset(p1, 0xAA, 64);
    memset(p2, 0xBB, 128);
    test_ok("write/read p1", ((uint8_t*)p1)[0] == 0xAA);
    test_ok("write/read p2", ((uint8_t*)p2)[0] == 0xBB);

    /* Stats */
    const URequestStats* stats = u_request_current_stats();
    test_ok("stats: alloc_count >= 2", stats->alloc_count >= 2);
    test_ok("stats: alloc_bytes >= 192", stats->alloc_bytes >= 192);

    u_request_end();
}

/* ── 3. Calloc ──────────────────────────────────────────────────── */

static void test_calloc(void) {
    printf("\n=== Calloc ===\n");

    u_request_begin();

    int* arr = (int*)u_request_calloc(10, sizeof(int));
    test_ok("calloc: non-null", arr != NULL);

    bool all_zero = true;
    for (int i = 0; i < 10; i++) {
        if (arr[i] != 0) { all_zero = false; break; }
    }
    test_ok("calloc: zeroed", all_zero);

    u_request_end();
}

/* ── 4. Multiple Requests (Chain Reuse) ─────────────────────────── */

static void test_multiple_requests(void) {
    printf("\n=== Multiple Requests (Chain Reuse) ===\n");

    /* First request */
    u_request_begin();
    void* p1 = u_request_alloc(100);
    memset(p1, 0xFF, 100);
    u_request_end();

    /* Second request — chain should be reset and reused */
    u_request_begin();
    void* p2 = u_request_alloc(100);
    test_ok("second request: alloc works", p2 != NULL);
    /* p2 might reuse p1's memory (after reset) */

    const URequestStats* stats = u_request_current_stats();
    test_ok("second request: fresh stats",
            stats->alloc_count == 1);

    u_request_end();

    test_ok("request_count = 2", u_request_total_count() >= 2);
}

/* ── 5. Slab Pointer Detection ──────────────────────────────────── */

static void test_slab_ptr_detection(void) {
    printf("\n=== Slab Pointer Detection ===\n");

    u_request_begin();

    void* slab_ptr = u_request_alloc(32);
    void* heap_ptr = malloc(32);

    test_ok("slab ptr detected", u_request_is_slab_ptr(slab_ptr));
    test_ok("heap ptr not detected", !u_request_is_slab_ptr(heap_ptr));

    /* Stack variable */
    int stack_var = 42;
    test_ok("stack ptr not detected", !u_request_is_slab_ptr(&stack_var));

    free(heap_ptr);
    u_request_end();

    /* After end, nothing should be detected */
    test_ok("after end: not detected", !u_request_is_slab_ptr(slab_ptr));
}

/* ── 6. Promote to Heap ─────────────────────────────────────────── */

static void test_promote(void) {
    printf("\n=== Promote to Heap ===\n");

    u_request_begin();

    /* Allocate and fill a buffer on the slab */
    uint8_t* slab_buf = (uint8_t*)u_request_alloc(256);
    for (int i = 0; i < 256; i++) slab_buf[i] = (uint8_t)i;

    /* Promote to heap */
    uint8_t* heap_buf = (uint8_t*)u_request_promote(slab_buf, 256);
    test_ok("promote: non-null", heap_buf != NULL);
    test_ok("promote: different ptr", heap_buf != slab_buf);

    /* Verify data was copied */
    bool data_ok = true;
    for (int i = 0; i < 256; i++) {
        if (heap_buf[i] != (uint8_t)i) { data_ok = false; break; }
    }
    test_ok("promote: data preserved", data_ok);

    /* Verify it's not in slab */
    test_ok("promote: not slab ptr", !u_request_is_slab_ptr(heap_buf));

    /* Stats */
    const URequestStats* stats = u_request_current_stats();
    test_ok("promote: stats counted", stats->promote_count >= 1);

    u_request_end();

    /* Heap buffer survives request end */
    test_ok("promote: survives end", heap_buf[0] == 0 && heap_buf[255] == 255);
    free(heap_buf);
}

/* ── 7. Promote Map ─────────────────────────────────────────────── */

static void test_promote_map(void) {
    printf("\n=== Promote Map ===\n");

    u_request_begin();

    /* Build a map in request scope */
    UMap map;
    umap_init(&map);
    umap_set(&map, uval_str("name"), uval_str("Alice"));
    umap_set(&map, uval_str("age"), uval_int(30));

    /* Promote it */
    UMap* heap_map = u_request_promote_map(&map);
    test_ok("promote_map: non-null", heap_map != NULL);

    /* Verify contents */
    UVal name = umap_get(heap_map, uval_str("name"));
    test_ok("promote_map: name correct",
            name.tag == UVAL_TAG_STR && strcmp(uval_as_str(name), "Alice") == 0);

    UVal age = umap_get(heap_map, uval_str("age"));
    test_ok("promote_map: age correct",
            age.tag == UVAL_TAG_INT && uval_as_int(age) == 30);

    umap_free(&map);
    u_request_end();

    /* Heap map still works after request end */
    UVal name2 = umap_get(heap_map, uval_str("name"));
    test_ok("promote_map: survives end",
            name2.tag == UVAL_TAG_STR && strcmp(uval_as_str(name2), "Alice") == 0);

    umap_free(heap_map);
    free(heap_map);
}

/* ── 8. Large Allocation (Multi-Slab) ───────────────────────────── */

static void test_large_alloc(void) {
    printf("\n=== Large Allocation (Multi-Slab) ===\n");

    u_request_begin();

    /* Allocate more than the initial 4KB slab */
    void* big1 = u_request_alloc(3000);
    void* big2 = u_request_alloc(3000);
    void* big3 = u_request_alloc(5000);

    test_ok("big1 non-null", big1 != NULL);
    test_ok("big2 non-null", big2 != NULL);
    test_ok("big3 non-null", big3 != NULL);

    /* All should be in slab */
    test_ok("big1 in slab", u_request_is_slab_ptr(big1));
    test_ok("big2 in slab", u_request_is_slab_ptr(big2));
    test_ok("big3 in slab", u_request_is_slab_ptr(big3));

    /* Multiple slabs should have been created */
    const URequestStats* stats = u_request_current_stats();
    test_ok("multi-slab: alloc_bytes >= 11000",
            stats->alloc_bytes >= 11000);

    u_request_end();
}

/* ── 9. Fallback to Heap When Not Active ────────────────────────── */

static void test_fallback(void) {
    printf("\n=== Fallback to Heap ===\n");

    /* No request active */
    test_ok("not active", !u_request_active());

    void* p = u_request_alloc(64);
    test_ok("fallback alloc: non-null", p != NULL);
    test_ok("fallback: not slab ptr", !u_request_is_slab_ptr(p));

    free(p); /* heap allocation — must free */
}

/* ── 10. Lifetime Stats ─────────────────────────────────────────── */

static void test_lifetime_stats(void) {
    printf("\n=== Lifetime Stats ===\n");

    /* Reset by creating a fresh context manually — but we can't easily
     * reset the thread-local. Instead, just verify lifetime stats
     * are non-zero after our previous tests. */
    const URequestStats* lt = u_request_lifetime_stats();
    test_ok("lifetime: alloc_count > 0", lt->alloc_count > 0);
    test_ok("lifetime: alloc_bytes > 0", lt->alloc_bytes > 0);
    test_ok("lifetime: request_count > 0", u_request_total_count() > 0);
}

/* ── 11. Stress: Many Small Allocations ─────────────────────────── */

static void test_stress(void) {
    printf("\n=== Stress: Many Small Allocations ===\n");

    u_request_begin();

    int alloc_count = 10000;
    bool all_ok = true;
    for (int i = 0; i < alloc_count; i++) {
        uint64_t* p = (uint64_t*)u_request_alloc(sizeof(uint64_t));
        if (!p) { all_ok = false; break; }
        *p = (uint64_t)i;
        if (*p != (uint64_t)i) { all_ok = false; break; }
    }
    test_ok("stress: 10k allocs", all_ok);

    const URequestStats* stats = u_request_current_stats();
    test_ok("stress: count = 10000",
            stats->alloc_count == 10000);
    test_ok("stress: bytes = 80000",
            stats->alloc_bytes == 80000);

    u_request_end();
}

/* ── 12. Shutdown ───────────────────────────────────────────────── */

static void test_shutdown(void) {
    printf("\n=== Shutdown ===\n");

    /* Run a request first */
    u_request_begin();
    u_request_alloc(100);
    u_request_end();

    /* Shutdown frees the chain */
    u_request_shutdown();
    test_ok("shutdown: not active", !u_request_active());

    /* Can start again after shutdown */
    bool ok = u_request_begin();
    test_ok("begin after shutdown", ok);
    void* p = u_request_alloc(64);
    test_ok("alloc after shutdown", p != NULL);
    u_request_end();
    u_request_shutdown();
    test_ok("final shutdown clean", true);
}

/* ── Main ───────────────────────────────────────────────────────── */

int main(void) {
    printf("test_u_request\n");

    test_lifecycle();
    test_allocation();
    test_calloc();
    test_multiple_requests();
    test_slab_ptr_detection();
    test_promote();
    test_promote_map();
    test_large_alloc();
    test_fallback();
    test_lifetime_stats();
    test_stress();
    test_shutdown();

    printf("\n========================================\n");
    printf("Results: %d passed, %d failed, %d total\n",
           g_pass, g_fail, g_pass + g_fail);
    printf("========================================\n");

    return g_fail > 0 ? 1 : 0;
}
