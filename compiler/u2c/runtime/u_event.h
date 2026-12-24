/* u_event.h — Type-dispatched event system for U
 *
 * Each capable object has a UEmitter. Handlers register by event type
 * (uint32_t ID). Emission walks the handler list, invoking matching
 * handlers, skipping dead (+R(parent) resolved to none) entries.
 *
 * Design:
 *   UEvent     = { type_id, data (UMap*) }
 *   UHandler   = { type_id, callback, user_data, alive }
 *   UEmitter   = { handlers (UList), live_count, dead_count }
 *
 * e(obj)           → returns obj's emitter (no allocation)
 * e(obj).on(T, fn) → register handler for event type T
 * e(obj).emit(ev)  → walk handlers, invoke matching, skip dead
 *
 * Handler lifetime: handler closures are owned by the registrant.
 * The emitter holds +R(parent) refs. When the registrant dies, the
 * handler's alive flag is set to false. Emission skips dead handlers.
 * When dead_count > live_count / 2, compact.
 */

#ifndef U_EVENT_H
#define U_EVENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "u_val.h"
#include "u_map.h"

/* ── Event type ID registry ──────────────────────────────────────── */

/* Event types are identified by uint32_t IDs. In the full compiler,
 * these map to class declarations with ! syntax. For the runtime,
 * we provide a simple string→ID registry. */

#ifndef UEVENT_MAX_TYPES
#define UEVENT_MAX_TYPES 256
#endif

typedef struct {
    const char* names[UEVENT_MAX_TYPES];
    uint32_t    count;
} UEventTypeRegistry;

static UEventTypeRegistry _uevent_registry = { .count = 0 };

/* Register or lookup an event type by name. Returns the type ID.
 * Thread safety: not thread-safe; intended for init-time registration. */
static inline uint32_t uevent_type_register(const char* name) {
    /* Check if already registered */
    for (uint32_t i = 0; i < _uevent_registry.count; i++) {
        if (strcmp(_uevent_registry.names[i], name) == 0) {
            return i + 1; /* IDs start at 1; 0 = invalid */
        }
    }
    /* Register new */
    if (_uevent_registry.count >= UEVENT_MAX_TYPES) return 0;
    _uevent_registry.names[_uevent_registry.count] = name;
    _uevent_registry.count++;
    return _uevent_registry.count; /* 1-based */
}

static inline uint32_t uevent_type_lookup(const char* name) {
    for (uint32_t i = 0; i < _uevent_registry.count; i++) {
        if (strcmp(_uevent_registry.names[i], name) == 0) {
            return i + 1;
        }
    }
    return 0; /* not found */
}

static inline const char* uevent_type_name(uint32_t type_id) {
    if (type_id == 0 || type_id > _uevent_registry.count) return NULL;
    return _uevent_registry.names[type_id - 1];
}

/* ── Event ───────────────────────────────────────────────────────── */

/* An event carries a type ID and data (a map of key-value pairs).
 * The data map is optional — simple events may carry no data. */

typedef struct {
    uint32_t   type_id;    /* event type (from registry) */
    UMap*  data;       /* event payload (nullable, not owned) */
} UEvent;

static inline UEvent uevent_create(uint32_t type_id, UMap* data) {
    UEvent ev;
    ev.type_id = type_id;
    ev.data = data;
    return ev;
}

static inline UEvent uevent_simple(uint32_t type_id) {
    UEvent ev;
    ev.type_id = type_id;
    ev.data = NULL;
    return ev;
}

/* ── Handler callback type ───────────────────────────────────────── */

/* The handler receives the event and user_data (closure context).
 * Return value: true to continue propagation, false to stop. */
typedef bool (*UEventHandlerFn)(const UEvent* event, void* user_data);

/* ── Handler entry ───────────────────────────────────────────────── */

typedef struct {
    uint32_t         type_id;    /* which event type (0 = dead/tombstone) */
    UEventHandlerFn  callback;   /* function to call */
    void*            user_data;  /* closure data (owned by registrant) */
    uint32_t         handler_id; /* unique ID for removal */
} UEventHandler;

/* ── Emitter ─────────────────────────────────────────────────────── */

/* One emitter per capable object. Stores handlers in a flat list.
 * For typical objects with few event types and few handlers, linear
 * scan is optimal (cache-friendly, no overhead). */

#ifndef UEMITTER_INIT_HANDLERS
#define UEMITTER_INIT_HANDLERS 4
#endif

typedef struct {
    UEventHandler*  handlers;      /* dynamic array of handlers */
    int32_t         count;         /* total slots used (including dead) */
    int32_t         capacity;      /* allocated slots */
    int32_t         live_count;    /* live handlers */
    int32_t         dead_count;    /* dead/removed handlers */
    uint32_t        next_id;       /* next handler ID to assign */
} UEmitter;

/* ── Initialize / Free ───────────────────────────────────────────── */

static inline bool uemitter_init(UEmitter* em) {
    em->handlers = (UEventHandler*)calloc(UEMITTER_INIT_HANDLERS,
                                           sizeof(UEventHandler));
    if (!em->handlers) return false;
    em->count = 0;
    em->capacity = UEMITTER_INIT_HANDLERS;
    em->live_count = 0;
    em->dead_count = 0;
    em->next_id = 1;
    return true;
}

static inline void uemitter_free(UEmitter* em) {
    free(em->handlers);
    em->handlers = NULL;
    em->count = 0;
    em->capacity = 0;
    em->live_count = 0;
    em->dead_count = 0;
}

/* ── Register handler (.on) ──────────────────────────────────────── */

/* Register a handler for an event type. Returns a handler_id for
 * later removal, or 0 on failure. */
static inline uint32_t uemitter_on(UEmitter* em, uint32_t type_id,
                                     UEventHandlerFn callback,
                                     void* user_data) {
    if (type_id == 0) return 0; /* invalid type */

    /* Grow if needed */
    if (em->count >= em->capacity) {
        int32_t new_cap = em->capacity * 2;
        UEventHandler* new_handlers = (UEventHandler*)realloc(
            em->handlers, sizeof(UEventHandler) * new_cap);
        if (!new_handlers) return 0;
        em->handlers = new_handlers;
        em->capacity = new_cap;
    }

    uint32_t id = em->next_id++;
    em->handlers[em->count].type_id = type_id;
    em->handlers[em->count].callback = callback;
    em->handlers[em->count].user_data = user_data;
    em->handlers[em->count].handler_id = id;
    em->count++;
    em->live_count++;
    return id;
}

/* ── Remove handler (.off) ───────────────────────────────────────── */

/* Remove a handler by its ID. Tombstones the entry (type_id = 0). */
static inline bool uemitter_off(UEmitter* em, uint32_t handler_id) {
    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].handler_id == handler_id &&
            em->handlers[i].type_id != 0) {
            em->handlers[i].type_id = 0; /* tombstone */
            em->live_count--;
            em->dead_count++;
            return true;
        }
    }
    return false;
}

/* Remove all handlers for a specific event type. */
static inline int32_t uemitter_off_type(UEmitter* em, uint32_t type_id) {
    int32_t removed = 0;
    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].type_id == type_id) {
            em->handlers[i].type_id = 0;
            em->live_count--;
            em->dead_count++;
            removed++;
        }
    }
    return removed;
}

/* Remove all handlers associated with specific user_data (registrant died). */
static inline int32_t uemitter_kill_owner(UEmitter* em, void* user_data) {
    int32_t removed = 0;
    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].user_data == user_data &&
            em->handlers[i].type_id != 0) {
            em->handlers[i].type_id = 0;
            em->live_count--;
            em->dead_count++;
            removed++;
        }
    }
    return removed;
}

/* ── Compact ─────────────────────────────────────────────────────── */

/* Remove dead entries when dead_count > live_count / 2. */
static inline bool uemitter_needs_compact(const UEmitter* em) {
    return em->dead_count > 0 && em->dead_count > em->live_count / 2;
}

static inline void uemitter_compact(UEmitter* em) {
    int32_t write = 0;
    for (int32_t read = 0; read < em->count; read++) {
        if (em->handlers[read].type_id != 0) {
            if (write != read) {
                em->handlers[write] = em->handlers[read];
            }
            write++;
        }
    }
    em->count = write;
    em->dead_count = 0;
}

/* ── Emit ────────────────────────────────────────────────────────── */

/* Emit an event. Walks the handler list in registration order,
 * invokes matching handlers, skips dead entries.
 * Returns the number of handlers that fired. */
static inline int32_t uemitter_emit(UEmitter* em, const UEvent* event) {
    int32_t fired = 0;

    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].type_id == event->type_id) {
            bool cont = em->handlers[i].callback(event,
                                                   em->handlers[i].user_data);
            fired++;
            if (!cont) break; /* handler requested stop */
        }
    }

    /* Auto-compact if needed */
    if (uemitter_needs_compact(em)) {
        uemitter_compact(em);
    }

    return fired;
}

/* Emit a simple event (no data). */
static inline int32_t uemitter_emit_simple(UEmitter* em, uint32_t type_id) {
    UEvent ev = uevent_simple(type_id);
    return uemitter_emit(em, &ev);
}

/* ── Query ───────────────────────────────────────────────────────── */

/* Count live handlers for a specific event type. */
static inline int32_t uemitter_handler_count(const UEmitter* em,
                                               uint32_t type_id) {
    int32_t count = 0;
    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].type_id == type_id) count++;
    }
    return count;
}

/* Total live handlers across all types. */
static inline int32_t uemitter_total_handlers(const UEmitter* em) {
    return em->live_count;
}

/* Check if any handler is registered for a type. */
static inline bool uemitter_has_handler(const UEmitter* em,
                                          uint32_t type_id) {
    for (int32_t i = 0; i < em->count; i++) {
        if (em->handlers[i].type_id == type_id) return true;
    }
    return false;
}

/* ── Capable object interface ────────────────────────────────────── */

/* A capable object embeds a UEmitter. The e(obj) accessor in the
 * compiler translates to accessing this field. For the runtime,
 * we provide a generic interface through a function pointer table. */

/* UCapable: any object that can emit events.
 * Objects embed this as their first field (or at a known offset). */
typedef struct {
    UEmitter emitter;
    /* ... object-specific fields follow ... */
} UCapable;

/* e(obj) — access the emitter for a capable object.
 * In the compiler, this is a field access with no allocation. */
static inline UEmitter* ucapable_emitter(UCapable* obj) {
    return &obj->emitter;
}

static inline bool ucapable_init(UCapable* obj) {
    return uemitter_init(&obj->emitter);
}

static inline void ucapable_free(UCapable* obj) {
    uemitter_free(&obj->emitter);
}

/* ── Convenience: emit with map data ─────────────────────────────── */

/* Create an event with inline map data. The caller builds the map,
 * passes it in, and the event references it (no ownership transfer). */
static inline int32_t uemitter_emit_with_data(UEmitter* em,
                                                uint32_t type_id,
                                                UMap* data) {
    UEvent ev = uevent_create(type_id, data);
    return uemitter_emit(em, &ev);
}

/* ── Multi-emitter: emit to multiple objects ─────────────────────── */

/* Broadcast an event to an array of emitters. Returns total handlers fired. */
static inline int32_t uemitter_broadcast(UEmitter** emitters, int32_t count,
                                           const UEvent* event) {
    int32_t total = 0;
    for (int32_t i = 0; i < count; i++) {
        total += uemitter_emit(emitters[i], event);
    }
    return total;
}

#endif /* U_EVENT_H */
