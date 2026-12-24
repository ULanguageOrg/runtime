/* u_event_loop.h — Bidirectional U fiber ↔ libuv/N-API event loop.
 *
 * The problem: U has cooperative fibers (+A). Node has libuv (epoll/kqueue).
 * JS Promises resolve via microtasks. U fibers resume via the fiber scheduler.
 * We need them to talk to each other:
 *
 *   JS event fires → U fiber wakes
 *   U fiber completes → JS Promise resolves
 *   JS setTimeout → U Timer.after
 *   U IO.read → libuv fs operation
 *
 * Architecture:
 *   - U fibers run in the main thread, interleaved with libuv ticks
 *   - A uv_idle callback runs U fibers between libuv events
 *   - napi_threadsafe_function bridges worker threads → main thread
 *   - JS callbacks are wrapped as fiber wake-up triggers
 */

#ifndef U_EVENT_LOOP_H
#define U_EVENT_LOOP_H

#include <node_api.h>
#include <uv.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>

/* ── Forward declarations from u_interop.h ──────────────────────── */
/* (These would come from the real u_interop.h in production) */

typedef enum {
    U_TREE_NONE=0, U_TREE_BOOL, U_TREE_INT, U_TREE_NUM,
    U_TREE_STR, U_TREE_BYTES, U_TREE_LIST, U_TREE_NODE, U_TREE_TYPED
} UTreeKind;

typedef struct UTree UTree;
struct UTree {
    UTreeKind kind; int16_t schema_id;
    union {
        bool b; int64_t i; double n; char* s;
        struct { uint8_t* data; int32_t len; } bytes;
        struct { UTree** items; int32_t len; int32_t cap; } list;
        struct { char** keys; UTree** vals; int32_t len; int32_t cap; } node;
    } as;
};

static inline UTree* u_tree_none(void) { UTree* t=calloc(1,sizeof(UTree)); return t; }
static inline UTree* u_tree_bool(bool v) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_BOOL; t->as.b=v; return t; }
static inline UTree* u_tree_int(int64_t v) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_INT; t->as.i=v; return t; }
static inline UTree* u_tree_num(double v) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_NUM; t->as.n=v; return t; }
static inline UTree* u_tree_str(const char* v) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_STR; t->as.s=strdup(v); return t; }
static inline UTree* u_tree_list(int32_t c) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_LIST; t->as.list.items=calloc(c,sizeof(UTree*)); t->as.list.cap=c; return t; }
static inline void u_tree_list_push(UTree* l, UTree* it) {
    if(l->as.list.len>=l->as.list.cap){l->as.list.cap=l->as.list.cap*2+4;l->as.list.items=realloc(l->as.list.items,l->as.list.cap*sizeof(UTree*));}
    l->as.list.items[l->as.list.len++]=it;
}
static inline UTree* u_tree_node(int32_t c) { UTree* t=calloc(1,sizeof(UTree)); t->kind=U_TREE_NODE; t->as.node.keys=calloc(c,sizeof(char*)); t->as.node.vals=calloc(c,sizeof(UTree*)); t->as.node.cap=c; return t; }
static inline void u_tree_node_set(UTree* n, const char* k, UTree* v) {
    for(int i=0;i<n->as.node.len;i++) if(strcmp(n->as.node.keys[i],k)==0){n->as.node.vals[i]=v;return;}
    if(n->as.node.len>=n->as.node.cap){n->as.node.cap=n->as.node.cap*2+4;n->as.node.keys=realloc(n->as.node.keys,n->as.node.cap*sizeof(char*));n->as.node.vals=realloc(n->as.node.vals,n->as.node.cap*sizeof(UTree*));}
    n->as.node.keys[n->as.node.len]=strdup(k);n->as.node.vals[n->as.node.len]=v;n->as.node.len++;
}

/* ── napi_value ↔ UTree (subset — full version in u_napi_bridge.c) ── */
static UTree* u_napi_to_tree(napi_env env, napi_value val);
static napi_value u_tree_to_napi(napi_env env, UTree* t);

/* ── Fiber infrastructure ───────────────────────────────────────── */

typedef enum { FIBER_READY, FIBER_SUSPENDED, FIBER_DONE } UFiberState;
typedef void (*UFiberFunc)(void* ctx);
typedef void (*UFiberCallback)(UTree* result, void* ctx);

typedef struct UFiberFrame {
    int id;
    UFiberState state;
    UTree* result;
    
    /* What to do when this fiber runs */
    UFiberFunc run_fn;
    void* run_ctx;
    
    /* What to do when this fiber completes */
    UFiberCallback on_complete;
    void* complete_ctx;
    
    /* For JS promise integration */
    napi_deferred js_deferred;    /* resolve this when fiber completes */
    napi_env js_env;
    
    /* Linked list for ready queue */
    struct UFiberFrame* next;
} UFiberFrame;

/* ── Event loop state ───────────────────────────────────────────── */

typedef struct {
    /* Fiber scheduler */
    UFiberFrame* ready_head;
    UFiberFrame* ready_tail;
    int next_id;
    int active_fibers;
    int completed_fibers;
    
    /* libuv integration */
    uv_loop_t* uv_loop;
    uv_idle_t idle_handle;
    uv_timer_t tick_timer;
    bool idle_active;
    
    /* N-API env */
    napi_env env;
    
    /* Event log for testing */
    char event_log[4096];
    int log_len;
} UEventLoop;

static UEventLoop g_loop = {0};

static void elog(const char* msg) {
    int mlen = strlen(msg);
    if (g_loop.log_len + mlen + 2 < (int)sizeof(g_loop.event_log)) {
        if (g_loop.log_len > 0) g_loop.event_log[g_loop.log_len++] = '|';
        memcpy(g_loop.event_log + g_loop.log_len, msg, mlen);
        g_loop.log_len += mlen;
        g_loop.event_log[g_loop.log_len] = 0;
    }
}

/* ── Fiber operations ───────────────────────────────────────────── */

static UFiberFrame* u_fiber_new(void) {
    UFiberFrame* f = calloc(1, sizeof(UFiberFrame));
    f->id = g_loop.next_id++;
    f->state = FIBER_READY;
    g_loop.active_fibers++;
    return f;
}

static void u_fiber_enqueue(UFiberFrame* f) {
    f->next = NULL;
    if (!g_loop.ready_tail) {
        g_loop.ready_head = g_loop.ready_tail = f;
    } else {
        g_loop.ready_tail->next = f;
        g_loop.ready_tail = f;
    }
}

static UFiberFrame* u_fiber_dequeue(void) {
    UFiberFrame* f = g_loop.ready_head;
    if (f) {
        g_loop.ready_head = f->next;
        if (!g_loop.ready_head) g_loop.ready_tail = NULL;
    }
    return f;
}

static void u_fiber_suspend(UFiberFrame* f) {
    f->state = FIBER_SUSPENDED;
}

static void u_fiber_resume(UFiberFrame* f, UTree* partial_result) {
    f->state = FIBER_READY;
    if (partial_result) f->result = partial_result;
    u_fiber_enqueue(f);
}

static void u_fiber_complete(UFiberFrame* f, UTree* result) {
    f->state = FIBER_DONE;
    f->result = result;
    g_loop.active_fibers--;
    g_loop.completed_fibers++;
    
    /* If this fiber has a JS promise, resolve it */
    if (f->js_deferred && f->js_env) {
        napi_handle_scope scope;
        napi_open_handle_scope(f->js_env, &scope);
        napi_value nresult = u_tree_to_napi(f->js_env, result);
        napi_resolve_deferred(f->js_env, f->js_deferred, nresult);
        napi_close_handle_scope(f->js_env, scope);
        f->js_deferred = NULL;  /* prevent double resolve */
    }
    
    /* If there's a completion callback, fire it */
    if (f->on_complete) {
        f->on_complete(result, f->complete_ctx);
    }
}

/* ── Run one fiber step ─────────────────────────────────────────── */

static int u_fiber_tick(void) {
    UFiberFrame* f = u_fiber_dequeue();
    if (!f) return 0;
    
    if (f->run_fn) {
        f->run_fn(f->run_ctx);
    }
    return 1;
}

/* ── libuv idle callback: runs U fibers between IO events ──────── */

static void u_idle_cb(uv_idle_t* handle) {
    for (int i = 0; i < 16; i++) {
        UFiberFrame* f = u_fiber_dequeue();
        if (!f) break;
        
        if (f->run_fn) {
            f->run_fn(f->run_ctx);
        } else if (f->state == FIBER_READY && f->result) {
            /* Fiber was resumed with a result — complete it */
            char msg[64];
            snprintf(msg, sizeof(msg), "fiber_completed:%d", f->id);
            elog(msg);
            u_fiber_complete(f, f->result);
        }
    }
    if (!g_loop.ready_head && g_loop.active_fibers == 0 && g_loop.idle_active) {
        uv_idle_stop(&g_loop.idle_handle);
        g_loop.idle_active = false;
    }
}

/* ── Timer: JS setTimeout ↔ U Timer.after ──────────────────────── */

typedef struct {
    UFiberFrame* fiber;
    uv_timer_t timer;
} UTimerCtx;

static void timer_cb(uv_timer_t* handle) {
    UTimerCtx* ctx = (UTimerCtx*)handle->data;
    char msg[64];
    snprintf(msg, sizeof(msg), "timer_fired:%d", ctx->fiber->id);
    elog(msg);
    u_fiber_resume(ctx->fiber, ctx->fiber->result);
    
    /* Re-enable idle to process the resumed fiber */
    if (!g_loop.idle_active) {
        uv_idle_start(&g_loop.idle_handle, u_idle_cb);
        g_loop.idle_active = true;
    }
    
    uv_close((uv_handle_t*)handle, NULL);
}

static void u_timer_after(int ms, UFiberFrame* fiber) {
    UTimerCtx* ctx = calloc(1, sizeof(UTimerCtx));
    ctx->fiber = fiber;
    uv_timer_init(g_loop.uv_loop, &ctx->timer);
    ctx->timer.data = ctx;
    uv_timer_start(&ctx->timer, timer_cb, ms, 0);
    u_fiber_suspend(fiber);
}

/* ── Threadsafe bridge: worker thread → main thread ────────────── */

typedef struct {
    UFiberFrame* fiber;
    UTree* result;
    napi_threadsafe_function tsfn;
} UWorkerCtx;

static void worker_resolve_cb(napi_env env, napi_value js_callback, void* context, void* data) {
    UWorkerCtx* ctx = (UWorkerCtx*)data;
    char msg[64];
    snprintf(msg, sizeof(msg), "worker_resolved:%d", ctx->fiber->id);
    elog(msg);
    napi_handle_scope scope;
    napi_open_handle_scope(env, &scope);
    u_fiber_resume(ctx->fiber, ctx->result);
    
    if (!g_loop.idle_active) {
        uv_idle_start(&g_loop.idle_handle, u_idle_cb);
        g_loop.idle_active = true;
    }
    
    napi_release_threadsafe_function(ctx->tsfn, napi_tsfn_release);
    napi_close_handle_scope(env, scope);
    free(ctx);
}

/* ── JS callback → U fiber wake ────────────────────────────────── */

typedef struct {
    UFiberFrame* fiber;
    napi_ref callback_ref;
    napi_env env;
} UJsCallbackBridge;

/* Called from JS: when a JS event fires, this wakes the U fiber */
static napi_value js_event_handler(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    void* data;
    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    
    UJsCallbackBridge* bridge = (UJsCallbackBridge*)data;
    UTree* event_data = (argc > 0) ? u_napi_to_tree(env, argv[0]) : u_tree_none();
    
    char msg[64];
    snprintf(msg, sizeof(msg), "js_event→fiber:%d", bridge->fiber->id);
    elog(msg);
    
    u_fiber_resume(bridge->fiber, event_data);
    
    if (!g_loop.idle_active) {
        uv_idle_start(&g_loop.idle_handle, u_idle_cb);
        g_loop.idle_active = true;
    }
    
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

/* ── Initialize the event loop bridge ───────────────────────────── */

static void u_event_loop_init(napi_env env) {
    g_loop.env = env;
    
    /* Get the libuv loop from Node */
    napi_get_uv_event_loop(env, &g_loop.uv_loop);
    
    /* Set up idle handle for running U fibers */
    uv_idle_init(g_loop.uv_loop, &g_loop.idle_handle);
    
    /* Reset counters */
    g_loop.next_id = 0;
    g_loop.active_fibers = 0;
    g_loop.completed_fibers = 0;
    g_loop.log_len = 0;
    g_loop.event_log[0] = 0;
    
    elog("loop_init");
}

#endif /* U_EVENT_LOOP_H */
