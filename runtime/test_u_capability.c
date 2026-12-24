/* test_u_capability.c — Tests for u_capability.h
 *
 * Compile:
 *   cc -std=c11 -O2 -Wall -Wextra -I/mnt/user-data/outputs \
 *      -o test_u_capability test_u_capability.c -lm
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "u_capability.h"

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

    {
        UCapSet set;
        ucap_set_init(&set);
        test_ok("init: count is 0", set.count == 0);
        test_ok("init: name is NULL", set.name == NULL);
        test_ok("init: empty", ucap_set_empty(&set));
        test_ok("init: size 0", ucap_set_size(&set) == 0);
    }

    {
        UCapSet set;
        ucap_set_init_named(&set, "ReadCap");
        test_ok("init_named: count is 0", set.count == 0);
        test_ok("init_named: name set", strcmp(set.name, "ReadCap") == 0);
    }
}

/* ── 2. Add and Contains ────────────────────────────────────────── */

static void test_add_contains(void) {
    printf("\n=== Add and Contains ===\n");

    {
        UCapSet set;
        ucap_set_init(&set);

        bool ok = ucap_set_add_method(&set, "read");
        test_ok("add method: returns true", ok);
        test_ok("add method: count 1", set.count == 1);
        test_ok("has method read", ucap_set_has_method(&set, "read"));
        test_ok("!has method write", !ucap_set_has_method(&set, "write"));
    }

    {
        UCapSet set;
        ucap_set_init(&set);

        ucap_set_add_event(&set, "RemoveEvent");
        test_ok("has event RemoveEvent",
                ucap_set_has_event(&set, "RemoveEvent"));
        test_ok("!has event AddEvent",
                !ucap_set_has_event(&set, "AddEvent"));
        test_ok("!has method RemoveEvent (wrong kind)",
                !ucap_set_has_method(&set, "RemoveEvent"));
    }

    {
        /* Deduplication */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_method(&set, "read");
        ucap_set_add_method(&set, "read");
        ucap_set_add_method(&set, "read");
        test_ok("dedup: count still 1", set.count == 1);
    }

    {
        /* Sorted order */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_method(&set, "write");
        ucap_set_add_method(&set, "delete");
        ucap_set_add_method(&set, "read");
        ucap_set_add_method(&set, "stat");
        test_ok("sorted: count 4", set.count == 4);
        /* Methods sort by name: delete < read < stat < write */
        test_ok("sorted[0] = delete",
                strcmp(set.entries[0].name, "delete") == 0);
        test_ok("sorted[1] = read",
                strcmp(set.entries[1].name, "read") == 0);
        test_ok("sorted[2] = stat",
                strcmp(set.entries[2].name, "stat") == 0);
        test_ok("sorted[3] = write",
                strcmp(set.entries[3].name, "write") == 0);
    }

    {
        /* Methods before events (kind=0 < kind=1) */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_event(&set, "AddEvent");
        ucap_set_add_method(&set, "read");
        test_ok("kind order: method first",
                set.entries[0].kind == UCAP_METHOD);
        test_ok("kind order: event second",
                set.entries[1].kind == UCAP_EVENT);
    }
}

/* ── 3. Method and Event Counts ─────────────────────────────────── */

static void test_counts(void) {
    printf("\n=== Method/Event Counts ===\n");

    UCapSet set;
    ucap_set_init(&set);
    ucap_set_add_method(&set, "read");
    ucap_set_add_method(&set, "write");
    ucap_set_add_method(&set, "stat");
    ucap_set_add_event(&set, "RemoveEvent");
    ucap_set_add_event(&set, "AddEvent");

    test_ok("method_count = 3", ucap_set_method_count(&set) == 3);
    test_ok("event_count = 2", ucap_set_event_count(&set) == 2);
    test_ok("total size = 5", ucap_set_size(&set) == 5);
}

/* ── 4. Merge / Flatten ─────────────────────────────────────────── */

static void test_merge(void) {
    printf("\n=== Merge / Flatten ===\n");

    /* ReadCap = [.read, .stat] */
    UCapSet read_cap;
    ucap_set_init_named(&read_cap, "ReadCap");
    ucap_set_add_method(&read_cap, "read");
    ucap_set_add_method(&read_cap, "stat");

    /* WriteCap = [.write, .delete] */
    UCapSet write_cap;
    ucap_set_init_named(&write_cap, "WriteCap");
    ucap_set_add_method(&write_cap, "write");
    ucap_set_add_method(&write_cap, "delete");

    /* FullIO = [ReadCap, WriteCap, .chmod] */
    UCapSet full_io;
    ucap_set_init_named(&full_io, "FullIO");
    ucap_set_merge(&full_io, &read_cap);
    ucap_set_merge(&full_io, &write_cap);
    ucap_set_add_method(&full_io, "chmod");

    test_ok("merge: count 5", full_io.count == 5);
    test_ok("merge: has read", ucap_set_has_method(&full_io, "read"));
    test_ok("merge: has stat", ucap_set_has_method(&full_io, "stat"));
    test_ok("merge: has write", ucap_set_has_method(&full_io, "write"));
    test_ok("merge: has delete", ucap_set_has_method(&full_io, "delete"));
    test_ok("merge: has chmod", ucap_set_has_method(&full_io, "chmod"));

    /* Merge with overlap — deduplication */
    UCapSet combo;
    ucap_set_init(&combo);
    ucap_set_merge(&combo, &read_cap);
    ucap_set_merge(&combo, &read_cap); /* duplicate merge */
    test_ok("merge dedup: still 2", combo.count == 2);
}

/* ── 5. Subset (Narrowing) ──────────────────────────────────────── */

static void test_subset(void) {
    printf("\n=== Subset (Narrowing) ===\n");

    UCapSet read_cap;
    ucap_set_init(&read_cap);
    ucap_set_add_method(&read_cap, "read");
    ucap_set_add_method(&read_cap, "stat");

    UCapSet full_io;
    ucap_set_init(&full_io);
    ucap_set_add_method(&full_io, "read");
    ucap_set_add_method(&full_io, "stat");
    ucap_set_add_method(&full_io, "write");
    ucap_set_add_method(&full_io, "delete");
    ucap_set_add_method(&full_io, "chmod");

    test_ok("ReadCap ⊆ FullIO", ucap_set_is_subset(&read_cap, &full_io));
    test_ok("FullIO ⊄ ReadCap", !ucap_set_is_subset(&full_io, &read_cap));

    /* Empty set is subset of everything */
    UCapSet empty;
    ucap_set_init(&empty);
    test_ok("∅ ⊆ FullIO", ucap_set_is_subset(&empty, &full_io));
    test_ok("∅ ⊆ ∅", ucap_set_is_subset(&empty, &empty));

    /* Self subset */
    test_ok("FullIO ⊆ FullIO", ucap_set_is_subset(&full_io, &full_io));

    /* Mixed kinds */
    UCapSet mixed_sub;
    ucap_set_init(&mixed_sub);
    ucap_set_add_method(&mixed_sub, "read");
    ucap_set_add_event(&mixed_sub, "AddEvent");

    UCapSet mixed_super;
    ucap_set_init(&mixed_super);
    ucap_set_add_method(&mixed_super, "read");
    ucap_set_add_method(&mixed_super, "write");
    ucap_set_add_event(&mixed_super, "AddEvent");
    ucap_set_add_event(&mixed_super, "RemoveEvent");

    test_ok("mixed subset OK",
            ucap_set_is_subset(&mixed_sub, &mixed_super));

    /* Add extra event not in super */
    UCapSet wider;
    ucap_set_init(&wider);
    ucap_set_merge(&wider, &mixed_sub);
    ucap_set_add_event(&wider, "XEvent");
    test_ok("wider ⊄ mixed_super",
            !ucap_set_is_subset(&wider, &mixed_super));
}

/* ── 6. Equal ───────────────────────────────────────────────────── */

static void test_equal(void) {
    printf("\n=== Equal ===\n");

    UCapSet a, b;
    ucap_set_init(&a);
    ucap_set_init(&b);
    ucap_set_add_method(&a, "read");
    ucap_set_add_method(&a, "write");
    ucap_set_add_method(&b, "write");
    ucap_set_add_method(&b, "read");

    test_ok("same caps in different order: equal",
            ucap_set_equal(&a, &b));

    ucap_set_add_event(&a, "Ev");
    test_ok("different count: not equal", !ucap_set_equal(&a, &b));
}

/* ── 7. Remove ──────────────────────────────────────────────────── */

static void test_remove(void) {
    printf("\n=== Remove ===\n");

    UCapSet set;
    ucap_set_init(&set);
    ucap_set_add_method(&set, "read");
    ucap_set_add_method(&set, "write");
    ucap_set_add_method(&set, "stat");

    bool removed = ucap_set_remove(&set, UCAP_METHOD, "write");
    test_ok("remove existing: true", removed);
    test_ok("remove: count 2", set.count == 2);
    test_ok("remove: write gone", !ucap_set_has_method(&set, "write"));
    test_ok("remove: read still there", ucap_set_has_method(&set, "read"));
    test_ok("remove: stat still there", ucap_set_has_method(&set, "stat"));

    bool not_found = ucap_set_remove(&set, UCAP_METHOD, "nonexistent");
    test_ok("remove nonexistent: false", !not_found);
}

/* ── 8. Intersection ────────────────────────────────────────────── */

static void test_intersection(void) {
    printf("\n=== Intersection ===\n");

    UCapSet a, b, result;
    ucap_set_init(&a);
    ucap_set_init(&b);

    ucap_set_add_method(&a, "read");
    ucap_set_add_method(&a, "write");
    ucap_set_add_method(&a, "stat");

    ucap_set_add_method(&b, "read");
    ucap_set_add_method(&b, "delete");
    ucap_set_add_method(&b, "stat");

    ucap_set_intersect(&a, &b, &result);
    test_ok("intersect: count 2", result.count == 2);
    test_ok("intersect: has read", ucap_set_has_method(&result, "read"));
    test_ok("intersect: has stat", ucap_set_has_method(&result, "stat"));
    test_ok("intersect: !write", !ucap_set_has_method(&result, "write"));
    test_ok("intersect: !delete", !ucap_set_has_method(&result, "delete"));

    /* Empty intersection */
    UCapSet c;
    ucap_set_init(&c);
    ucap_set_add_method(&c, "chmod");
    UCapSet empty_result;
    ucap_set_intersect(&a, &c, &empty_result);
    test_ok("intersect disjoint: empty", ucap_set_empty(&empty_result));
}

/* ── 9. Difference ──────────────────────────────────────────────── */

static void test_difference(void) {
    printf("\n=== Difference ===\n");

    UCapSet a, b, result;
    ucap_set_init(&a);
    ucap_set_init(&b);

    ucap_set_add_method(&a, "read");
    ucap_set_add_method(&a, "write");
    ucap_set_add_method(&a, "stat");

    ucap_set_add_method(&b, "read");
    ucap_set_add_method(&b, "stat");

    ucap_set_diff(&a, &b, &result);
    test_ok("diff: count 1", result.count == 1);
    test_ok("diff: has write", ucap_set_has_method(&result, "write"));
    test_ok("diff: !read", !ucap_set_has_method(&result, "read"));

    /* A \ ∅ = A */
    UCapSet empty;
    ucap_set_init(&empty);
    UCapSet diff_empty;
    ucap_set_diff(&a, &empty, &diff_empty);
    test_ok("A \\ ∅ = A", ucap_set_equal(&diff_empty, &a));
}

/* ── 10. Method Call Validation ──────────────────────────────────── */

static void test_check_method_call(void) {
    printf("\n=== Method Call Validation ===\n");

    UCapSet caps;
    ucap_set_init(&caps);
    ucap_set_add_method(&caps, "read");
    ucap_set_add_method(&caps, "stat");

    UCapCheckResult r1 = ucap_check_method_call(&caps, "read");
    test_ok("method call read: valid", r1.valid);
    test_ok("method call read: no error", r1.error_msg == NULL);

    UCapCheckResult r2 = ucap_check_method_call(&caps, "write");
    test_ok("method call write: invalid", !r2.valid);
    test_ok("method call write: error msg set", r2.error_msg != NULL);
    test_ok("method call write: error_kind METHOD",
            r2.error_kind == UCAP_METHOD);
    test_ok("method call write: error_name = write",
            strcmp(r2.error_name, "write") == 0);
}

/* ── 11. Event Emission Validation ──────────────────────────────── */

static void test_check_event_emit(void) {
    printf("\n=== Event Emission Validation ===\n");

    UCapSet caps;
    ucap_set_init(&caps);
    ucap_set_add_event(&caps, "RemoveEvent");

    UCapCheckResult r1 = ucap_check_event_emit(&caps, "RemoveEvent");
    test_ok("event emit RemoveEvent: valid", r1.valid);

    UCapCheckResult r2 = ucap_check_event_emit(&caps, "AddEvent");
    test_ok("event emit AddEvent: invalid", !r2.valid);
    test_ok("event emit AddEvent: error_kind EVENT",
            r2.error_kind == UCAP_EVENT);
    test_ok("event emit AddEvent: error_name",
            strcmp(r2.error_name, "AddEvent") == 0);
}

/* ── 12. Assignment Narrowing Validation ────────────────────────── */

static void test_check_assignment(void) {
    printf("\n=== Assignment Narrowing Validation ===\n");

    /* FullIO */
    UCapSet full;
    ucap_set_init(&full);
    ucap_set_add_method(&full, "read");
    ucap_set_add_method(&full, "write");
    ucap_set_add_method(&full, "stat");
    ucap_set_add_method(&full, "delete");
    ucap_set_add_method(&full, "chmod");

    /* ReadCap subset */
    UCapSet read_only;
    ucap_set_init(&read_only);
    ucap_set_add_method(&read_only, "read");
    ucap_set_add_method(&read_only, "stat");

    /* OK: narrowing from full to read_only */
    UCapCheckResult r1 = ucap_check_assignment(&read_only, &full);
    test_ok("narrow full→read_only: valid", r1.valid);

    /* ERROR: widening from read_only adding .listen */
    UCapSet wider;
    ucap_set_init(&wider);
    ucap_set_add_method(&wider, "read");
    ucap_set_add_method(&wider, "stat");
    ucap_set_add_method(&wider, "listen");

    UCapCheckResult r2 = ucap_check_assignment(&wider, &read_only);
    test_ok("widen read_only→wider: invalid", !r2.valid);
    test_ok("widen: error_name = listen",
            r2.error_name != NULL && strcmp(r2.error_name, "listen") == 0);

    /* Same set: OK */
    UCapCheckResult r3 = ucap_check_assignment(&full, &full);
    test_ok("same→same: valid", r3.valid);
}

/* ── 13. Class Declaration Check ────────────────────────────────── */

static void test_check_class_caps(void) {
    printf("\n=== Class Declaration Check ===\n");

    /* Class declares: !RemoveEvent, !AddEvent */
    UCapSet class_caps;
    ucap_set_init(&class_caps);
    ucap_set_add_event(&class_caps, "RemoveEvent");
    ucap_set_add_event(&class_caps, "AddEvent");

    /* Ref has +E(RemoveEvent) — subset of class decls */
    UCapSet ref1;
    ucap_set_init(&ref1);
    ucap_set_add_event(&ref1, "RemoveEvent");

    UCapCheckResult r1 = ucap_check_class_caps(&ref1, &class_caps);
    test_ok("ref RemoveEvent ⊆ class: valid", r1.valid);

    /* Ref has +E(XEvent) — not declared on class */
    UCapSet ref2;
    ucap_set_init(&ref2);
    ucap_set_add_event(&ref2, "XEvent");

    UCapCheckResult r2 = ucap_check_class_caps(&ref2, &class_caps);
    test_ok("ref XEvent ⊄ class: invalid", !r2.valid);
    test_ok("class check: error_name = XEvent",
            strcmp(r2.error_name, "XEvent") == 0);

    /* Ref with methods only — always valid (class has all its methods) */
    UCapSet ref3;
    ucap_set_init(&ref3);
    ucap_set_add_method(&ref3, "read");
    ucap_set_add_method(&ref3, "write");

    UCapCheckResult r3 = ucap_check_class_caps(&ref3, &class_caps);
    test_ok("ref methods only: valid", r3.valid);

    /* Ref with both methods and valid events */
    UCapSet ref4;
    ucap_set_init(&ref4);
    ucap_set_add_method(&ref4, "read");
    ucap_set_add_event(&ref4, "AddEvent");

    UCapCheckResult r4 = ucap_check_class_caps(&ref4, &class_caps);
    test_ok("ref mixed valid: valid", r4.valid);
}

/* ── 14. Backref Mutable Check ──────────────────────────────────── */

static void test_backref_mutable(void) {
    printf("\n=== Backref Mutable Check ===\n");

    test_ok("+R(parent) +M is error",
            !ucap_check_backref_mutable(true, true));
    test_ok("+R(parent) (immutable) is OK",
            ucap_check_backref_mutable(true, false));
    test_ok("not backref +M is OK",
            ucap_check_backref_mutable(false, true));
    test_ok("not backref immutable is OK",
            ucap_check_backref_mutable(false, false));
}

/* ── 15. Stress Tests ───────────────────────────────────────────── */

static void test_stress(void) {
    printf("\n=== Stress Tests ===\n");

    {
        /* Fill a set to UCAP_SET_MAX */
        UCapSet set;
        ucap_set_init(&set);
        char names[UCAP_SET_MAX][16];
        for (int i = 0; i < UCAP_SET_MAX; i++) {
            snprintf(names[i], sizeof(names[i]), "m%03d", i);
            ucap_set_add_method(&set, names[i]);
        }
        test_ok("stress: fill to max", set.count == UCAP_SET_MAX);

        /* One more should fail */
        bool overflow = ucap_set_add_method(&set, "overflow");
        test_ok("stress: overflow returns false", !overflow);

        /* All are findable */
        bool all_found = true;
        for (int i = 0; i < UCAP_SET_MAX; i++) {
            if (!ucap_set_has_method(&set, names[i])) {
                all_found = false;
                break;
            }
        }
        test_ok("stress: all 64 findable", all_found);
    }

    {
        /* Large subset check */
        UCapSet super;
        ucap_set_init(&super);
        char names[32][16];
        for (int i = 0; i < 32; i++) {
            snprintf(names[i], sizeof(names[i]), "cap%03d", i);
            ucap_set_add_method(&super, names[i]);
        }

        /* Sub = first 16 */
        UCapSet sub;
        ucap_set_init(&sub);
        for (int i = 0; i < 16; i++) {
            ucap_set_add_method(&sub, names[i]);
        }

        test_ok("stress: 16 ⊆ 32", ucap_set_is_subset(&sub, &super));

        /* Add one not in super */
        ucap_set_add_method(&sub, "extra");
        test_ok("stress: 17 ⊄ 32 (extra)",
                !ucap_set_is_subset(&sub, &super));
    }

    {
        /* Merge multiple named sets */
        UCapSet sets[4];
        char all_names[4][8][16];
        for (int s = 0; s < 4; s++) {
            ucap_set_init(&sets[s]);
            for (int i = 0; i < 8; i++) {
                snprintf(all_names[s][i], sizeof(all_names[s][i]),
                         "s%d_m%d", s, i);
                ucap_set_add_method(&sets[s], all_names[s][i]);
            }
        }
        UCapSet merged;
        ucap_set_init(&merged);
        for (int s = 0; s < 4; s++) {
            ucap_set_merge(&merged, &sets[s]);
        }
        test_ok("stress: merged 4×8 = 32", merged.count == 32);

        /* Each sub-set is a subset of merged */
        bool all_subsets = true;
        for (int s = 0; s < 4; s++) {
            if (!ucap_set_is_subset(&sets[s], &merged)) {
                all_subsets = false;
                break;
            }
        }
        test_ok("stress: each part ⊆ merged", all_subsets);
    }
}

/* ── 16. Edge Cases ─────────────────────────────────────────────── */

static void test_edge_cases(void) {
    printf("\n=== Edge Cases ===\n");

    {
        /* Same name, different kinds */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_method(&set, "read");
        ucap_set_add_event(&set, "read");
        test_ok("same name diff kind: count 2", set.count == 2);
        test_ok("has method read", ucap_set_has_method(&set, "read"));
        test_ok("has event read", ucap_set_has_event(&set, "read"));
    }

    {
        /* Remove from empty set */
        UCapSet set;
        ucap_set_init(&set);
        bool r = ucap_set_remove(&set, UCAP_METHOD, "nothing");
        test_ok("remove from empty: false", !r);
    }

    {
        /* Intersection with self */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_method(&set, "a");
        ucap_set_add_method(&set, "b");
        ucap_set_add_method(&set, "c");

        UCapSet result;
        ucap_set_intersect(&set, &set, &result);
        test_ok("self intersect: equal", ucap_set_equal(&result, &set));
    }

    {
        /* Difference with self = empty */
        UCapSet set;
        ucap_set_init(&set);
        ucap_set_add_method(&set, "a");
        ucap_set_add_method(&set, "b");

        UCapSet result;
        ucap_set_diff(&set, &set, &result);
        test_ok("self diff: empty", ucap_set_empty(&result));
    }
}

/* ── Main ───────────────────────────────────────────────────────── */

int main(void) {
    printf("test_u_capability\n");

    test_init();
    test_add_contains();
    test_counts();
    test_merge();
    test_subset();
    test_equal();
    test_remove();
    test_intersection();
    test_difference();
    test_check_method_call();
    test_check_event_emit();
    test_check_assignment();
    test_check_class_caps();
    test_backref_mutable();
    test_stress();
    test_edge_cases();

    printf("\n========================================\n");
    printf("Results: %d passed, %d failed, %d total\n",
           g_pass, g_fail, g_pass + g_fail);
    printf("========================================\n");

    return g_fail > 0 ? 1 : 0;
}
