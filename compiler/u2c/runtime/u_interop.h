/* u_interop.h — UTree value type + PHP/JS bridge declarations.
 *
 * This is the interop layer between U's value system (UTree) and
 * foreign runtimes (Zend/zval, V8/N-API).
 */
#ifndef U_INTEROP_H
#define U_INTEROP_H

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ── UTree: U's universal tagged value ──────────────────────────── */

typedef enum {
    U_TREE_NONE = 0, U_TREE_BOOL, U_TREE_INT, U_TREE_NUM,
    U_TREE_STR,  U_TREE_BYTES, U_TREE_LIST, U_TREE_NODE, U_TREE_TYPED
} UTreeKind;

typedef struct UTree UTree;
struct UTree {
    UTreeKind kind;
    int16_t schema_id;
    union {
        bool     b;
        int64_t  i;
        double   n;
        char*    s;
        struct { uint8_t* data; int32_t len; } bytes;
        struct { UTree** items; int32_t len; int32_t cap; } list;
        struct { char** keys; UTree** vals; int32_t len; int32_t cap; } node;
        struct { void* obj; int16_t obj_schema; } typed;
    } as;
};

/* ── UTree constructors ─────────────────────────────────────────── */

static inline UTree* u_tree_none(void) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_NONE;
    return t;
}
static inline UTree* u_tree_bool(bool v) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_BOOL; t->as.b = v;
    return t;
}
static inline UTree* u_tree_int(int64_t v) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_INT; t->as.i = v;
    return t;
}
static inline UTree* u_tree_num(double v) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_NUM; t->as.n = v;
    return t;
}
static inline UTree* u_tree_str(const char* v) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_STR; t->as.s = strdup(v);
    return t;
}
static inline UTree* u_tree_bytes(const uint8_t* data, int32_t len) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_BYTES;
    t->as.bytes.data = (uint8_t*)malloc(len);
    memcpy(t->as.bytes.data, data, len);
    t->as.bytes.len = len;
    return t;
}
static inline UTree* u_tree_list(int32_t cap) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_LIST;
    t->as.list.items = (UTree**)calloc(cap, sizeof(UTree*));
    t->as.list.cap = cap;
    return t;
}
static inline void u_tree_list_push(UTree* list, UTree* item) {
    if (list->as.list.len >= list->as.list.cap) {
        list->as.list.cap = list->as.list.cap * 2 + 4;
        list->as.list.items = (UTree**)realloc(list->as.list.items,
            list->as.list.cap * sizeof(UTree*));
    }
    list->as.list.items[list->as.list.len++] = item;
}
static inline UTree* u_tree_node(int32_t cap) {
    UTree* t = (UTree*)calloc(1, sizeof(UTree));
    t->kind = U_TREE_NODE;
    t->as.node.keys = (char**)calloc(cap, sizeof(char*));
    t->as.node.vals = (UTree**)calloc(cap, sizeof(UTree*));
    t->as.node.cap = cap;
    return t;
}
static inline void u_tree_node_set(UTree* node, const char* key, UTree* val) {
    /* Check if key exists */
    for (int i = 0; i < node->as.node.len; i++) {
        if (strcmp(node->as.node.keys[i], key) == 0) {
            node->as.node.vals[i] = val;
            return;
        }
    }
    if (node->as.node.len >= node->as.node.cap) {
        node->as.node.cap = node->as.node.cap * 2 + 4;
        node->as.node.keys = (char**)realloc(node->as.node.keys,
            node->as.node.cap * sizeof(char*));
        node->as.node.vals = (UTree**)realloc(node->as.node.vals,
            node->as.node.cap * sizeof(UTree*));
    }
    node->as.node.keys[node->as.node.len] = strdup(key);
    node->as.node.vals[node->as.node.len] = val;
    node->as.node.len++;
}

/* ── UTree → string (for debugging) ─────────────────────────────── */

static inline const char* u_tree_kind_name(UTreeKind k) {
    switch(k) {
        case U_TREE_NONE:  return "none";
        case U_TREE_BOOL:  return "bool";
        case U_TREE_INT:   return "int";
        case U_TREE_NUM:   return "num";
        case U_TREE_STR:   return "str";
        case U_TREE_BYTES: return "bytes";
        case U_TREE_LIST:  return "list";
        case U_TREE_NODE:  return "node";
        case U_TREE_TYPED: return "typed";
        default:           return "?";
    }
}

/* ── Fiber / Promise infrastructure ──────────────────────────────── */

typedef enum { FIBER_READY, FIBER_SUSPENDED, FIBER_DONE } UFiberState;

typedef struct UFiberFrame {
    UFiberState state;
    UTree*      result;          /* set when DONE */
    void*       on_complete;     /* callback data */
    int         id;
    struct UFiberFrame* next;    /* ready queue linked list */
} UFiberFrame;

/* Simple fiber scheduler (single-threaded, cooperative) */
typedef struct {
    UFiberFrame* ready_head;
    UFiberFrame* ready_tail;
    int next_id;
    int completed;
} UFiberScheduler;

static UFiberScheduler g_sched = {0};

static inline UFiberFrame* u_fiber_alloc(void) {
    UFiberFrame* f = (UFiberFrame*)calloc(1, sizeof(UFiberFrame));
    f->state = FIBER_READY;
    f->id = g_sched.next_id++;
    return f;
}

static inline void u_fiber_enqueue(UFiberFrame* f) {
    f->next = NULL;
    if (!g_sched.ready_tail) {
        g_sched.ready_head = g_sched.ready_tail = f;
    } else {
        g_sched.ready_tail->next = f;
        g_sched.ready_tail = f;
    }
}

static inline UFiberFrame* u_fiber_dequeue(void) {
    UFiberFrame* f = g_sched.ready_head;
    if (f) {
        g_sched.ready_head = f->next;
        if (!g_sched.ready_head) g_sched.ready_tail = NULL;
    }
    return f;
}

static inline void u_fiber_suspend(UFiberFrame* f) {
    f->state = FIBER_SUSPENDED;
}

static inline void u_fiber_resume(UFiberFrame* f) {
    f->state = FIBER_READY;
    u_fiber_enqueue(f);
}

static inline void u_fiber_complete(UFiberFrame* f, UTree* result) {
    f->state = FIBER_DONE;
    f->result = result;
    g_sched.completed++;
}

/* ── Mock zval (for testing without libphp) ──────────────────────── */

#ifndef HAS_ZEND
typedef enum {
    IS_NULL = 0, IS_FALSE = 1, IS_TRUE = 2, IS_LONG = 3,
    IS_DOUBLE = 4, IS_STRING = 5, IS_ARRAY = 6, IS_OBJECT = 7
} zval_type;

typedef struct {
    char* val; int len;
} zend_string;

typedef struct zval {
    zval_type type;
    union {
        int64_t lval;
        double dval;
        zend_string* str;
        struct { struct zval** items; char** keys; int len; int is_packed; } arr;
    } value;
} zval;

static inline zval* zval_new_null(void) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = IS_NULL; return z;
}
static inline zval* zval_new_long(int64_t v) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = IS_LONG; z->value.lval = v; return z;
}
static inline zval* zval_new_double(double v) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = IS_DOUBLE; z->value.dval = v; return z;
}
static inline zval* zval_new_bool(bool v) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = v ? IS_TRUE : IS_FALSE; return z;
}
static inline zval* zval_new_string(const char* s) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = IS_STRING;
    z->value.str = (zend_string*)malloc(sizeof(zend_string));
    z->value.str->val = strdup(s); z->value.str->len = strlen(s);
    return z;
}
static inline zval* zval_new_array(int packed) {
    zval* z = (zval*)calloc(1, sizeof(zval)); z->type = IS_ARRAY;
    z->value.arr.items = (zval**)calloc(16, sizeof(zval*));
    z->value.arr.keys = packed ? NULL : (char**)calloc(16, sizeof(char*));
    z->value.arr.is_packed = packed;
    return z;
}
static inline void zval_array_push(zval* arr, zval* item) {
    arr->value.arr.items[arr->value.arr.len] = item;
    arr->value.arr.len++;
}
static inline void zval_array_set(zval* arr, const char* key, zval* item) {
    arr->value.arr.keys[arr->value.arr.len] = strdup(key);
    arr->value.arr.items[arr->value.arr.len] = item;
    arr->value.arr.len++;
}
#endif /* HAS_ZEND */

/* ── zval ↔ UTree conversion ────────────────────────────────────── */

static UTree* u_zval_to_tree(zval* z) {
    if (!z) return u_tree_none();
    switch (z->type) {
        case IS_NULL:   return u_tree_none();
        case IS_TRUE:   return u_tree_bool(true);
        case IS_FALSE:  return u_tree_bool(false);
        case IS_LONG:   return u_tree_int(z->value.lval);
        case IS_DOUBLE: return u_tree_num(z->value.dval);
        case IS_STRING: return u_tree_str(z->value.str->val);
        case IS_ARRAY: {
            if (z->value.arr.is_packed) {
                UTree* list = u_tree_list(z->value.arr.len);
                for (int i = 0; i < z->value.arr.len; i++)
                    u_tree_list_push(list, u_zval_to_tree(z->value.arr.items[i]));
                return list;
            } else {
                UTree* node = u_tree_node(z->value.arr.len);
                for (int i = 0; i < z->value.arr.len; i++)
                    u_tree_node_set(node, z->value.arr.keys[i],
                                    u_zval_to_tree(z->value.arr.items[i]));
                return node;
            }
        }
        default: return u_tree_none();
    }
}

static void u_tree_to_zval(UTree* t, zval* z) {
    if (!t) { z->type = IS_NULL; return; }
    switch (t->kind) {
        case U_TREE_NONE:  z->type = IS_NULL; break;
        case U_TREE_BOOL:  z->type = t->as.b ? IS_TRUE : IS_FALSE; break;
        case U_TREE_INT:   z->type = IS_LONG; z->value.lval = t->as.i; break;
        case U_TREE_NUM:   z->type = IS_DOUBLE; z->value.dval = t->as.n; break;
        case U_TREE_STR:   z->type = IS_STRING;
            z->value.str = (zend_string*)malloc(sizeof(zend_string));
            z->value.str->val = strdup(t->as.s);
            z->value.str->len = strlen(t->as.s); break;
        case U_TREE_LIST: {
            z->type = IS_ARRAY;
            z->value.arr.items = (zval**)calloc(t->as.list.len, sizeof(zval*));
            z->value.arr.is_packed = 1; z->value.arr.len = t->as.list.len;
            for (int i = 0; i < t->as.list.len; i++) {
                z->value.arr.items[i] = (zval*)calloc(1, sizeof(zval));
                u_tree_to_zval(t->as.list.items[i], z->value.arr.items[i]);
            }
            break;
        }
        case U_TREE_NODE: {
            z->type = IS_ARRAY;
            z->value.arr.items = (zval**)calloc(t->as.node.len, sizeof(zval*));
            z->value.arr.keys = (char**)calloc(t->as.node.len, sizeof(char*));
            z->value.arr.is_packed = 0; z->value.arr.len = t->as.node.len;
            for (int i = 0; i < t->as.node.len; i++) {
                z->value.arr.keys[i] = strdup(t->as.node.keys[i]);
                z->value.arr.items[i] = (zval*)calloc(1, sizeof(zval));
                u_tree_to_zval(t->as.node.vals[i], z->value.arr.items[i]);
            }
            break;
        }
        default: z->type = IS_NULL;
    }
}

#endif /* U_INTEROP_H */
