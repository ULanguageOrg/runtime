/* u_capability.h — Compile-time capability checking for U
 *
 * +E(...)  on a parameter is a compile-time view. At runtime it's the
 * same pointer. The +E(...) annotation tells the compiler which effects
 * this reference allows. Assignment can only narrow, never widen.
 *
 * Method capabilities (lowercase): grant direct method calls.
 *   +E(.read)               — can call obj.read(...)
 *   +E([.read, .write])     — can call either
 *
 * Event capabilities (uppercase): grant emission.
 *   +E(RemoveEvent)         — can emit RemoveEvent
 *   +E([RemoveEvent, Add])  — can emit either
 *
 * Capability sets are arrays that flatten:
 *   ReadCap  = [.read, .stat]
 *   WriteCap = [.write, .delete]
 *   FullIO   = [ReadCap, WriteCap, .chmod]
 *
 * Narrowing on assignment:
 *   full: Server +E(FullIO) = server
 *   read_only: Server +E(ReadCap) = full           // OK: subset
 *   wider: Server +E([ReadCap, .listen]) = read_only  // ERROR
 *
 * This header implements the capability set data structure and
 * validation logic used by the compiler/linter.
 */

#ifndef U_CAPABILITY_H
#define U_CAPABILITY_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* ── Capability kind ─────────────────────────────────────────────── */

typedef enum {
    UCAP_METHOD = 0,   /* lowercase: .read, .write, .stat */
    UCAP_EVENT  = 1,   /* uppercase: RemoveEvent, AddEvent */
} UCapKind;

/* ── Single capability entry ─────────────────────────────────────── */

typedef struct {
    UCapKind     kind;
    const char*  name;   /* method name (without dot) or event type name */
} UCapEntry;

/* ── Capability set ──────────────────────────────────────────────── */

/* A set of capabilities. Stored as a sorted array for fast subset checking.
 * Methods and events are interleaved but sorted by (kind, name). */

#ifndef UCAP_SET_MAX
#define UCAP_SET_MAX 64
#endif

typedef struct {
    UCapEntry  entries[UCAP_SET_MAX];
    int32_t    count;
    const char* name;    /* optional: named set (e.g., "ReadCap") */
} UCapSet;

/* ── Initialize ──────────────────────────────────────────────────── */

static inline void ucap_set_init(UCapSet* set) {
    set->count = 0;
    set->name = NULL;
}

static inline void ucap_set_init_named(UCapSet* set, const char* name) {
    set->count = 0;
    set->name = name;
}

/* ── Compare entries (for sorting and searching) ─────────────────── */

static inline int ucap_entry_cmp(const UCapEntry* a, const UCapEntry* b) {
    if (a->kind != b->kind) return (int)a->kind - (int)b->kind;
    return strcmp(a->name, b->name);
}

/* ── Insert (maintains sorted order, deduplicates) ───────────────── */

static inline bool ucap_set_add(UCapSet* set, UCapKind kind,
                                  const char* name) {
    if (set->count >= UCAP_SET_MAX) return false;

    UCapEntry entry = { .kind = kind, .name = name };

    /* Find insertion point (binary search) */
    int32_t lo = 0, hi = set->count;
    while (lo < hi) {
        int32_t mid = (lo + hi) / 2;
        int cmp = ucap_entry_cmp(&entry, &set->entries[mid]);
        if (cmp == 0) return true; /* already present */
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }

    /* Shift right */
    for (int32_t i = set->count; i > lo; i--) {
        set->entries[i] = set->entries[i - 1];
    }
    set->entries[lo] = entry;
    set->count++;
    return true;
}

/* Convenience: add method capability */
static inline bool ucap_set_add_method(UCapSet* set, const char* name) {
    return ucap_set_add(set, UCAP_METHOD, name);
}

/* Convenience: add event capability */
static inline bool ucap_set_add_event(UCapSet* set, const char* name) {
    return ucap_set_add(set, UCAP_EVENT, name);
}

/* ── Flatten: merge another set into this one ────────────────────── */

/* Implements capability set composition:
 *   FullIO = [ReadCap, WriteCap, .chmod]
 * Flattening ReadCap and WriteCap into FullIO. */
static inline bool ucap_set_merge(UCapSet* dst, const UCapSet* src) {
    for (int32_t i = 0; i < src->count; i++) {
        if (!ucap_set_add(dst, src->entries[i].kind,
                          src->entries[i].name)) {
            return false;
        }
    }
    return true;
}

/* ── Contains: check if a single capability is in the set ────────── */

static inline bool ucap_set_contains(const UCapSet* set, UCapKind kind,
                                       const char* name) {
    UCapEntry entry = { .kind = kind, .name = name };
    int32_t lo = 0, hi = set->count;
    while (lo < hi) {
        int32_t mid = (lo + hi) / 2;
        int cmp = ucap_entry_cmp(&entry, &set->entries[mid]);
        if (cmp == 0) return true;
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return false;
}

static inline bool ucap_set_has_method(const UCapSet* set, const char* name) {
    return ucap_set_contains(set, UCAP_METHOD, name);
}

static inline bool ucap_set_has_event(const UCapSet* set, const char* name) {
    return ucap_set_contains(set, UCAP_EVENT, name);
}

/* ── Subset: check if A ⊆ B ─────────────────────────────────────── */

/* Returns true if every capability in `sub` is also in `super`.
 * This is the narrowing check: assignment can only narrow. */
static inline bool ucap_set_is_subset(const UCapSet* sub,
                                        const UCapSet* super) {
    /* Merge-style comparison on sorted arrays: O(n + m) */
    int32_t i = 0, j = 0;
    while (i < sub->count) {
        if (j >= super->count) return false; /* sub has more */
        int cmp = ucap_entry_cmp(&sub->entries[i], &super->entries[j]);
        if (cmp == 0) {
            i++; j++;
        } else if (cmp > 0) {
            j++; /* skip super entries */
        } else {
            return false; /* sub entry not in super */
        }
    }
    return true;
}

/* ── Equal ───────────────────────────────────────────────────────── */

static inline bool ucap_set_equal(const UCapSet* a, const UCapSet* b) {
    if (a->count != b->count) return false;
    for (int32_t i = 0; i < a->count; i++) {
        if (ucap_entry_cmp(&a->entries[i], &b->entries[i]) != 0) {
            return false;
        }
    }
    return true;
}

/* ── Remove ──────────────────────────────────────────────────────── */

static inline bool ucap_set_remove(UCapSet* set, UCapKind kind,
                                     const char* name) {
    UCapEntry entry = { .kind = kind, .name = name };
    int32_t lo = 0, hi = set->count;
    while (lo < hi) {
        int32_t mid = (lo + hi) / 2;
        int cmp = ucap_entry_cmp(&entry, &set->entries[mid]);
        if (cmp == 0) {
            /* Shift left */
            for (int32_t i = mid; i < set->count - 1; i++) {
                set->entries[i] = set->entries[i + 1];
            }
            set->count--;
            return true;
        }
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return false;
}

/* ── Intersection ────────────────────────────────────────────────── */

/* Compute A ∩ B into result. */
static inline void ucap_set_intersect(const UCapSet* a, const UCapSet* b,
                                        UCapSet* result) {
    ucap_set_init(result);
    int32_t i = 0, j = 0;
    while (i < a->count && j < b->count) {
        int cmp = ucap_entry_cmp(&a->entries[i], &b->entries[j]);
        if (cmp == 0) {
            ucap_set_add(result, a->entries[i].kind, a->entries[i].name);
            i++; j++;
        } else if (cmp < 0) {
            i++;
        } else {
            j++;
        }
    }
}

/* ── Difference ──────────────────────────────────────────────────── */

/* Compute A \ B (entries in A not in B) into result. */
static inline void ucap_set_diff(const UCapSet* a, const UCapSet* b,
                                   UCapSet* result) {
    ucap_set_init(result);
    int32_t i = 0, j = 0;
    while (i < a->count) {
        if (j >= b->count) {
            ucap_set_add(result, a->entries[i].kind, a->entries[i].name);
            i++;
        } else {
            int cmp = ucap_entry_cmp(&a->entries[i], &b->entries[j]);
            if (cmp == 0) {
                i++; j++; /* skip matching */
            } else if (cmp < 0) {
                ucap_set_add(result, a->entries[i].kind,
                             a->entries[i].name);
                i++;
            } else {
                j++;
            }
        }
    }
}

/* ── Query ───────────────────────────────────────────────────────── */

static inline int32_t ucap_set_size(const UCapSet* set) {
    return set->count;
}

static inline bool ucap_set_empty(const UCapSet* set) {
    return set->count == 0;
}

/* Count methods vs events */
static inline int32_t ucap_set_method_count(const UCapSet* set) {
    int32_t count = 0;
    for (int32_t i = 0; i < set->count; i++) {
        if (set->entries[i].kind == UCAP_METHOD) count++;
    }
    return count;
}

static inline int32_t ucap_set_event_count(const UCapSet* set) {
    int32_t count = 0;
    for (int32_t i = 0; i < set->count; i++) {
        if (set->entries[i].kind == UCAP_EVENT) count++;
    }
    return count;
}

/* ── Capability validation (linter checks) ───────────────────────── */

/* Check result structure for detailed error reporting */
typedef struct {
    bool        valid;
    const char* error_msg;     /* static string describing the error */
    UCapKind    error_kind;    /* kind of the offending capability */
    const char* error_name;    /* name of the offending capability */
} UCapCheckResult;

/* Validate: method call through a +E reference.
 * Checks that the method name is in the capability set. */
static inline UCapCheckResult ucap_check_method_call(
    const UCapSet* caps, const char* method_name) {
    UCapCheckResult r;
    if (ucap_set_has_method(caps, method_name)) {
        r.valid = true;
        r.error_msg = NULL;
        r.error_kind = UCAP_METHOD;
        r.error_name = NULL;
    } else {
        r.valid = false;
        r.error_msg = "method not in capability set";
        r.error_kind = UCAP_METHOD;
        r.error_name = method_name;
    }
    return r;
}

/* Validate: event emission through a +E reference.
 * Checks that the event type is in the capability set. */
static inline UCapCheckResult ucap_check_event_emit(
    const UCapSet* caps, const char* event_name) {
    UCapCheckResult r;
    if (ucap_set_has_event(caps, event_name)) {
        r.valid = true;
        r.error_msg = NULL;
        r.error_kind = UCAP_EVENT;
        r.error_name = NULL;
    } else {
        r.valid = false;
        r.error_msg = "event type not in capability set";
        r.error_kind = UCAP_EVENT;
        r.error_name = event_name;
    }
    return r;
}

/* Validate: assignment narrowing.
 * target = source — target's caps must be subset of source's. */
static inline UCapCheckResult ucap_check_assignment(
    const UCapSet* target, const UCapSet* source) {
    UCapCheckResult r;
    if (ucap_set_is_subset(target, source)) {
        r.valid = true;
        r.error_msg = NULL;
        r.error_kind = UCAP_METHOD;
        r.error_name = NULL;
    } else {
        /* Find the first capability in target not in source */
        r.valid = false;
        r.error_msg = "capability not in source (narrowing violation)";
        r.error_kind = UCAP_METHOD;
        r.error_name = NULL;
        for (int32_t i = 0; i < target->count; i++) {
            if (!ucap_set_contains(source, target->entries[i].kind,
                                    target->entries[i].name)) {
                r.error_kind = target->entries[i].kind;
                r.error_name = target->entries[i].name;
                break;
            }
        }
    }
    return r;
}

/* Validate: class declaration check.
 * A +E annotation on a reference must be subset of class's ! declarations. */
static inline UCapCheckResult ucap_check_class_caps(
    const UCapSet* ref_caps, const UCapSet* class_caps) {
    /* Only check event capabilities against class declarations.
     * Method capabilities are always valid (class has all its methods). */
    for (int32_t i = 0; i < ref_caps->count; i++) {
        if (ref_caps->entries[i].kind == UCAP_EVENT) {
            if (!ucap_set_has_event(class_caps,
                                     ref_caps->entries[i].name)) {
                UCapCheckResult r;
                r.valid = false;
                r.error_msg = "event type not declared on class";
                r.error_kind = UCAP_EVENT;
                r.error_name = ref_caps->entries[i].name;
                return r;
            }
        }
    }
    UCapCheckResult r;
    r.valid = true;
    r.error_msg = NULL;
    r.error_kind = UCAP_METHOD;
    r.error_name = NULL;
    return r;
}

/* Validate: +R(parent) +M is always a compile error. */
static inline bool ucap_check_backref_mutable(bool is_backref,
                                                bool is_mutable) {
    return !(is_backref && is_mutable); /* false = error */
}

#endif /* U_CAPABILITY_H */
