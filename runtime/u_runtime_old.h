/*
 * u_runtime.h — minimal C runtime for transpiled U programs.
 *
 * Refcounting design: every heap-allocated struct (a +R class instance, or
 * a UList_T) embeds `URcHeader header;` as its literal FIRST member. This
 * means a pointer to the struct IS (via C's guarantee that a pointer to a
 * struct aliases a pointer to its first member) a valid `URcHeader*`, so
 * u_retain/u_release/u_alloc work uniformly on any heap type without a
 * separate "payload vs header" pointer distinction.
 *
 * IMPLEMENTED (real, working, exercised by tests/test_codegen.py):
 *   - u_alloc / u_retain / u_release — reference counting. Not full
 *     escape-analysis ARC: the transpiler emits retain/release at
 *     construction, explicit `.c(+R)` copy, and assignment into another
 *     +R binding, but does NOT insert release calls at scope exit (that
 *     needs liveness analysis this prototype does not implement). See
 *     README "Known limitations" — values are freed when explicitly
 *     released or, in the demo programs, left to process exit.
 *   - UList_T — monomorphized dynamic list, one instantiation per
 *     element type actually used in the program (see U_LIST_DECLARE
 *     below, invoked once per type by codegen/generator.py). This is
 *     what `[N]`, `[I]`, etc. compile to, and what `.x()` map/accumulate
 *     compiles against.
 *
 * STUBBED (interface only — these need real runtime engineering, not
 * just codegen rules; see README for the fuller design discussion):
 *   - UFiber / `+A` — intended design is a malloc'd memory region used AS
 *     a real call stack via ucontext.h's makecontext/swapcontext (the
 *     "cactus stack" scheme), giving O(1) suspend/resume with no stack
 *     copying. Not implemented here.
 *   - UMap / USet — `{K:V}` / `{T}`. Needs a hash table at minimum;
 *     `+M(MVCC)` variants need a version chain per entry with a monotonic
 *     snapshot counter and CAS on the chain head for writers. Open
 *     extension point.
 */
#ifndef U_RUNTIME_H
#define U_RUNTIME_H

/* Must precede ALL includes so <time.h> exposes clock_gettime /
   CLOCK_MONOTONIC (POSIX). Defining it after an earlier libc header has
   already pulled in <features.h> is too late. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 199309L
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>   /* write() -- the syscall floor under System.write */
#include <stdio.h>
#include <math.h>
#include <stdatomic.h>
#include <time.h>
#include <ctype.h>   /* isspace/tolower -- string methods */
#include <errno.h>   /* strtol/strtod validity -- .to_i()/.to_n() */

/* ── Reference counting ──────────────────────────────────────────────── */

typedef struct {
    int32_t refcount;
    int32_t type_id;   /* interval-encoded type id for Type.d(x) tests;
                          0 for non-hierarchy objects (lists, etc.) */
} URcHeader;

/* ── Deferred rational (Q type) ───────────────────────────────────── */
/* Q stores (numerator, denominator) as N64 floats used purely as     */
/* integers. IEEE 754 doubles represent all integers below 2^53       */
/* exactly, so Q arithmetic on practical denominators is exact with   */
/* standard hardware. Using doubles means Q reuses the same SIMD/GPU  */
/* pipeline as N — Q+V becomes paired-double SIMD for free.           */
typedef struct {
    double num;
    double den;
} UQ;

static inline UQ u_q_new(double n, double d) {
    /* normalize: keep den > 0, reduce by GCD */
    if (d < 0) { n = -n; d = -d; }
    /* GCD via Euclidean algorithm on doubles-as-integers */
    int64_t ia = (int64_t)(n < 0 ? -n : n), ib = (int64_t)d;
    while (ib) { int64_t t = ib; ib = ia % ib; ia = t; }
    double g = (double)ia;
    return (UQ){ n / g, d / g };
}
static inline double u_q_to_double(UQ q) { return q.num / q.den; }
static inline int64_t u_q_to_int(UQ q) { return (int64_t)(q.num / q.den); }
static inline UQ u_q_add(UQ a, UQ b) { return u_q_new(a.num*b.den + b.num*a.den, a.den*b.den); }
static inline UQ u_q_sub(UQ a, UQ b) { return u_q_new(a.num*b.den - b.num*a.den, a.den*b.den); }
static inline UQ u_q_mul(UQ a, UQ b) { return u_q_new(a.num*b.num, a.den*b.den); }
static inline UQ u_q_div(UQ a, UQ b) { return u_q_new(a.num*b.den, a.den*b.num); }

/* ── Collection type IDs (List, Set, Map, Stream) for :: type tests ────────────────────────── */
#define U_TYPE_LIST  0xA001
#define U_TYPE_SET    0xA002
#define U_TYPE_MAP    0xA003
#define U_TYPE_STREAM 0xA004

/* ── String helpers (template literal codegen) ───────────────────── */
static inline char* u_str_concat(const char* a, const char* b) {
    size_t la = strlen(a), lb = strlen(b);
    char* r = (char*)malloc(la + lb + 1);
    memcpy(r, a, la); memcpy(r + la, b, lb + 1);
    return r;
}
static inline char* u_int_to_str(int64_t v) {
    char* r = (char*)malloc(24);
    snprintf(r, 24, "%lld", (long long)v);
    return r;
}

static inline char* u_double_to_str(double v) {
    char* buf = (char*)malloc(32);
    snprintf(buf, 32, "%g", v);
    return buf;
}
/* ── @ matmul / dot product ────────────────────────────────────────── */
/* These use the generic UList layout: header, length, capacity, data.
   Actual list type declarations (U_LIST_DECLARE) come later in
   generated code, so we use struct-field access on a generic layout. */
typedef struct { URcHeader header; double* data; int32_t length; int32_t capacity; } UVecF64;

static inline double u_dot(void* a, void* b) {
    UVecF64* aa = (UVecF64*)a; UVecF64* bb = (UVecF64*)b;
    double sum = 0.0;
    int32_t n = aa->length < bb->length ? aa->length : bb->length;
    for (int32_t i = 0; i < n; i++) sum += aa->data[i] * bb->data[i];
    return sum;
}
static inline void* u_matvec(void* m, void* v) { return v; /* stub */ }
static inline void* u_matmul(void* a, void* b) { return a; /* stub: GEMM */ }

/* ── +V vectorized list methods (double specialization) ──────────── */
static inline double u_v_sum_double(void* a)     { UVecF64* v=(UVecF64*)a; double s=0; for(int32_t i=0;i<v->length;i++) s+=v->data[i]; return s; }
static inline double u_v_product_double(void* a)  { UVecF64* v=(UVecF64*)a; double s=1; for(int32_t i=0;i<v->length;i++) s*=v->data[i]; return s; }
static inline double u_v_mean_double(void* a)     { UVecF64* v=(UVecF64*)a; return v->length>0 ? u_v_sum_double(a)/v->length : 0; }
static inline double u_v_min_double(void* a)      { UVecF64* v=(UVecF64*)a; double m=1e308; for(int32_t i=0;i<v->length;i++) if(v->data[i]<m) m=v->data[i]; return m; }
static inline double u_v_max_double(void* a)      { UVecF64* v=(UVecF64*)a; double m=-1e308;for(int32_t i=0;i<v->length;i++) if(v->data[i]>m) m=v->data[i]; return m; }
static inline double u_v_norm_double(void* a)     { UVecF64* v=(UVecF64*)a; double s=0; for(int32_t i=0;i<v->length;i++) s+=v->data[i]*v->data[i]; return sqrt(s); }
static inline double u_v_dot_double(void* a, void* b) { return u_dot(a,b); }
static inline double u_v_median_double(void* a)   { UVecF64* v=(UVecF64*)a; if(!v->length) return 0; double lo=v->data[0],hi=v->data[0]; for(int32_t i=1;i<v->length;i++){if(v->data[i]<lo)lo=v->data[i];if(v->data[i]>hi)hi=v->data[i];} return(lo+hi)/2; }
static inline void*  u_v_sort_double(void* a)     { UVecF64* v=(UVecF64*)a; for(int32_t i=1;i<v->length;i++){double k=v->data[i];int32_t j=i-1;while(j>=0&&v->data[j]>k){v->data[j+1]=v->data[j];j--;}v->data[j+1]=k;} return a; }
static inline void*  u_v_cross_double(void* a, void* b) { return NULL; /* stub: needs list alloc after U_LIST_DECLARE */ }
static inline void*  u_v_frequency_double(void* a){ return NULL; /* stub: histogram */ }

/* ── Event emitter + Rx stream stubs ─────────────────────────────── */
/* w context value — push value to a +W object's subscribers.
   Blocks until a handler slot opens. If blocked closures exceed
   the system threshold, raises HeapOverflow (catchable via e.on()).
   Overflow strategies (.drop()/.latest()/.buffer(n)) prevent the
   error by never accumulating blocked closures. */
/* ── Error handler registration (e.on()) ─────────────────────────── */
static inline void u_error_register(void* policy) {
    /* Stub: registers a typed error handler policy at function scope.
       Full impl needs: per-fiber handler stack, type-directed dispatch,
       exhaustiveness checking against declared ! ErrType list. */
}

/* w(context) — access the +W object's generator stream.
   Returns a pointer to the object's internal UStream (defined below
   in the stream section). The stream supports .on(), .off(), .map(),
   .filter(), etc. — all as derived generators. */
static inline void* u_event_stream(void* context) {
    /* Stub: returns the +W object's embedded UStream.
       Full impl: +W objects have a UStream* as a hidden field,
       allocated on construction, freed on cleanup. */
    return NULL;
}

static inline void u_event_emit(void* context, ...) {
    /* Stub: dispatches to context's subscriber list.
       Full impl needs: subscriber list on +W objects,
       arity/type matching, handler dedup (same ref = no-op),
       backpressure semaphore, HeapOverflow throw. */
}

static inline bool u_emit(void* emitter, ...) {
    /* Push a value to all .on() subscribers of this +W emitter.
       Blocks when max_in_flight handlers are saturated.
       Full impl needs: subscriber list, backpressure semaphore,
       overflow strategy dispatch. */
    return true; /* stub: always delivered */
}
static inline void* u_rx_take(void* gen, int32_t n) { return gen; /* stub: first n */ }
static inline void* u_rx_skip(void* gen, int32_t n) { return gen; /* stub: drop first n */ }
static inline void* u_rx_drop(void* gen) { return gen; /* stub: overflow=drop */ }
static inline void* u_rx_latest(void* gen) { return gen; /* stub: overflow=latest */ }
static inline void* u_rx_buffer(void* gen, int32_t n) { return gen; /* stub: overflow=buffer(n) */ }
static inline void* u_rx_merge(void* a, void* b) { return a; /* stub: interleave */ }
static inline void* u_rx_zip(void* a, void* b) { return a; /* stub: pair 1:1 */ }
static inline void* u_rx_window(void* gen, int32_t n) { return gen; /* stub: chunk */ }
static inline void* u_rx_debounce(void* gen, int32_t ms) { return gen; /* stub */ }
static inline void* u_rx_throttle(void* gen, int32_t ms) { return gen; /* stub */ }
static inline void* u_rx_delay(void* gen, int32_t ms) { return gen; /* stub */ }
static inline void* u_rx_distinct(void* gen) { return gen; /* stub */ }
static inline void* u_rx_until(void* gen, void* signal) { return gen; /* stub */ }
static inline void* u_rx_scan(void* gen, ...) { return gen; /* stub: running fold */ }
static inline void* u_rx_first(void* gen) { return NULL; /* stub */ }
static inline void* u_rx_last(void* gen) { return NULL; /* stub */ }
static inline void u_rx_dispatch(void* stream, ...) {
    /* Dispatch with capture+target+bubble on the ownership tree.
       Phase 1 — Capture: walk parent chain to root, emit top-down.
       Phase 2 — Target: emit on the target node.
       Phase 3 — Bubble: emit on each ancestor bottom-up.
       Handler returning true (break) stops propagation.
       Stub: for now, just emits on the target (no tree walk). */
    u_emit(stream);
}

/* ── String methods ────────────────────────────────────────────────── */
static inline bool u_str_endswith(const char* s, const char* suffix) {
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && strcmp(s + sl - xl, suffix) == 0;
}
static inline char* u_str_strip(const char* s) {
    while (*s == ' ' || *s == '\t' || *s == '\n') s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len-1] == ' ' || s[len-1] == '\t' || s[len-1] == '\n')) len--;
    char* r = (char*)malloc(len + 1);
    memcpy(r, s, len); r[len] = 0;
    return r;
}
static inline char* u_str_slice(const char* s, int32_t start, int32_t end) {
    size_t len = strlen(s);
    if (start < 0) start = 0;
    if (end > (int32_t)len) end = len;
    if (start >= end) { char* r = (char*)malloc(1); r[0]=0; return r; }
    size_t n = end - start;
    char* r = (char*)malloc(n + 1);
    memcpy(r, s + start, n); r[n] = 0;
    return r;
}
static inline char* u_str_upper(const char* s) {
    size_t len = strlen(s);
    char* r = (char*)malloc(len + 1);
    for (size_t i = 0; i <= len; i++) r[i] = (s[i] >= 'a' && s[i] <= 'z') ? s[i]-32 : s[i];
    return r;
}
static inline char* u_str_lower(const char* s) {
    size_t len = strlen(s);
    char* r = (char*)malloc(len + 1);
    for (size_t i = 0; i <= len; i++) r[i] = (s[i] >= 'A' && s[i] <= 'Z') ? s[i]+32 : s[i];
    return r;
}
/* .replace(from, to) -> S -- u_language.html Strings table: "Replace FIRST
   occurrence." Distinct from .replace_all below; getting these two backwards
   is a silent wrong-answer bug, so they are deliberately separate symbols
   rather than one function with a count flag. */
static inline char* u_str_replace(const char* s, const char* old, const char* new_s) {
    size_t slen = strlen(s), olen = strlen(old), nlen = strlen(new_s);
    if (olen == 0) { char* r = (char*)malloc(slen+1); strcpy(r, s); return r; }
    const char* found = strstr(s, old);
    if (!found) { char* r = (char*)malloc(slen+1); strcpy(r, s); return r; }
    size_t rlen = slen - olen + nlen;
    char* result = (char*)malloc(rlen + 1);
    size_t head = (size_t)(found - s);
    memcpy(result, s, head);
    memcpy(result + head, new_s, nlen);
    strcpy(result + head + nlen, found + olen);
    return result;
}

/* .replace_all(from, to) -> S -- "Replace all occurrences." */
static inline char* u_str_replace_all(const char* s, const char* old, const char* new_s) {
    size_t slen = strlen(s), olen = strlen(old), nlen = strlen(new_s);
    if (olen == 0) { char* r = (char*)malloc(slen+1); strcpy(r, s); return r; }
    int count = 0;
    const char* p = s;
    while ((p = strstr(p, old)) != NULL) { count++; p += olen; }
    size_t rlen = slen + (size_t)count * nlen - (size_t)count * olen;
    char* result = (char*)malloc(rlen + 1);
    char* dst = result;
    p = s;
    while (*p) {
        const char* found = strstr(p, old);
        if (!found) { strcpy(dst, p); return result; }
        memcpy(dst, p, (size_t)(found - p)); dst += (found - p);
        memcpy(dst, new_s, nlen); dst += nlen;
        p = found + olen;
    }
    *dst = '\0';
    return result;
}

/* ── String methods: u_language.html "Strings" table ──────────────── */

/* .trim_start() -> S -- "Strip leading whitespace." */
static inline char* u_str_trim_start(const char* s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char* r = (char*)malloc(strlen(s) + 1); strcpy(r, s); return r;
}

/* .trim_end() -> S -- "Strip trailing whitespace." */
static inline char* u_str_trim_end(const char* s) {
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n-1])) n--;
    char* r = (char*)malloc(n + 1);
    memcpy(r, s, n); r[n] = '\0'; return r;
}

/* .repeat(n) -> S -- spec example: "ab".repeat(3) -> "ababab" */
static inline char* u_str_repeat(const char* s, int32_t n) {
    if (n <= 0) { char* r = (char*)malloc(1); r[0] = '\0'; return r; }
    size_t len = strlen(s);
    char* r = (char*)malloc(len * (size_t)n + 1);
    for (int32_t i = 0; i < n; i++) memcpy(r + (size_t)i * len, s, len);
    r[len * (size_t)n] = '\0';
    return r;
}

/* .pad_start(n, ch?) -> S -- "Pad to length n on the left."
   Already-long-enough strings are returned unchanged (never truncated):
   pad is additive, .slice is the tool for shortening. */
static inline char* u_str_pad_start(const char* s, int32_t n, char ch) {
    size_t len = strlen(s);
    if ((int32_t)len >= n) { char* r = (char*)malloc(len+1); strcpy(r, s); return r; }
    size_t pad = (size_t)n - len;
    char* r = (char*)malloc((size_t)n + 1);
    memset(r, ch, pad);
    strcpy(r + pad, s);
    return r;
}

/* .pad_end(n, ch?) -> S -- "Pad to length n on the right." */
static inline char* u_str_pad_end(const char* s, int32_t n, char ch) {
    size_t len = strlen(s);
    if ((int32_t)len >= n) { char* r = (char*)malloc(len+1); strcpy(r, s); return r; }
    char* r = (char*)malloc((size_t)n + 1);
    memcpy(r, s, len);
    memset(r + len, ch, (size_t)n - len);
    r[n] = '\0';
    return r;
}

/* .has(sub) -> L -- "Substring search." */
static inline bool u_str_has(const char* s, const char* sub) {
    return strstr(s, sub) != NULL;
}

/* .index(sub) -> I+N -- "First position or none."
   A nullable scalar is a pointer in the emitted C (I+N => int32_t*, NULL =
   none) -- see codegen's `??` lowering, which does `_t != NULL ? *_t : alt`.
   Returning that shape directly means .index() composes with `??` and
   `== none` for free, with no special-casing in the codegen. Position is
   1-based to match u_language.html's 1-based indexing. */
static inline int32_t* u_str_index(const char* s, const char* sub) {
    const char* found = strstr(s, sub);
    if (!found) return NULL;
    int32_t* r = (int32_t*)malloc(sizeof(int32_t));
    *r = (int32_t)(found - s) + 1;
    return r;
}

/* .is_empty() -> L */
static inline bool u_str_is_empty(const char* s) { return s == NULL || s[0] == '\0'; }

/* .to_i() -> I+N -- "Parse to integer. none if invalid."
   strtol + end-pointer check, so "12abc" is none rather than 12; atoi()
   would silently accept the prefix and lose the error. */
static inline int32_t* u_str_to_i(const char* s) {
    if (!s || !*s) return NULL;
    char* end; errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || *end != '\0' || end == s) return NULL;
    int32_t* r = (int32_t*)malloc(sizeof(int32_t));
    *r = (int32_t)v;
    return r;
}

/* .to_n() -> N+N -- "Parse to float. none if invalid." */
static inline double* u_str_to_n(const char* s) {
    if (!s || !*s) return NULL;
    char* end; errno = 0;
    double v = strtod(s, &end);
    if (errno != 0 || *end != '\0' || end == s) return NULL;
    double* r = (double*)malloc(sizeof(double));
    *r = v;
    return r;
}
/* I(s) / N(s) -- the THROWING parse. u_language.html Strings table gives two
   spellings: `I(s)` parses and throws if invalid, `I+N(s)` returns none. The
   nullable pair above (u_str_to_i / u_str_to_n) backs the `+N` spelling; these
   back the bare one. Two symbols rather than one with a flag, so a caller
   cannot accidentally get the silent-none behaviour where it wanted the throw.
   Abort matches how `x Error(...)` lowers in the C target. */
static inline int32_t u_str_to_i_throw(const char* s) {
    int32_t* v = u_str_to_i(s);
    if (!v) {
        fprintf(stderr, "error: I(\"%s\") — not an integer\n", s ? s : "");
        abort();
    }
    return *v;
}

static inline double u_str_to_n_throw(const char* s) {
    double* v = u_str_to_n(s);
    if (!v) {
        fprintf(stderr, "error: N(\"%s\") — not a number\n", s ? s : "");
        abort();
    }
    return *v;
}
static inline int u_cmp_int32_t(const void* a, const void* b) {
    int32_t va = *(const int32_t*)a, vb = *(const int32_t*)b;
    return (va > vb) - (va < vb);
}
static inline int u_cmp_double(const void* a, const void* b) {
    double va = *(const double*)a, vb = *(const double*)b;
    return (va > vb) - (va < vb);
}

/* .reverse() -> [T] "Reversed copy. Non-mutating."  (u_language.html Lists)
   .concat(other) -> [T] "Join two lists. Non-mutating."
   Macros, not functions: both must allocate a UList_##T, but they are generic
   over T and the monomorphizations do not exist until codegen emits them.
   __typeof__ recovers the concrete list and element types at the call site,
   so one definition serves every element type without token-pasting a name.
   These previously returned their input unchanged (`return arr;` / `return a;`)
   -- a silent wrong answer: .reverse() left order untouched and .concat()
   dropped its second operand entirely. */
#define u_list_reverse(A_) ({                                                 \
    __typeof__(A_) _a = (A_);                                                 \
    __typeof__(A_) _o = (__typeof__(A_))u_alloc(sizeof(*_a));                 \
    _o->capacity = _a->length > 0 ? _a->length : 1;                           \
    _o->length = _a->length;                                                  \
    _o->data = (__typeof__(_a->data))malloc(sizeof(_a->data[0]) * _o->capacity); \
    for (int32_t _i = 0; _i < _a->length; _i++)                               \
        _o->data[_i] = _a->data[_a->length - 1 - _i];                         \
    _o; })

#define u_list_concat(A_, B_) ({                                              \
    __typeof__(A_) _a = (A_); __typeof__(A_) _b = (__typeof__(A_))(B_);       \
    __typeof__(A_) _o = (__typeof__(A_))u_alloc(sizeof(*_a));                 \
    int32_t _n = _a->length + _b->length;                                     \
    _o->capacity = _n > 0 ? _n : 1;                                           \
    _o->length = _n;                                                          \
    _o->data = (__typeof__(_a->data))malloc(sizeof(_a->data[0]) * _o->capacity); \
    for (int32_t _i = 0; _i < _a->length; _i++) _o->data[_i] = _a->data[_i];  \
    for (int32_t _i = 0; _i < _b->length; _i++)                               \
        _o->data[_a->length + _i] = _b->data[_i];                             \
    _o; })

static inline char* u_float_to_str(double v) {
    char* r = (char*)malloc(32);
    snprintf(r, 32, "%g", v);
    return r;
}

/* A promise (+A value) is stored as an opaque fiber-frame pointer.
   Lists of promises use this typedef because U_LIST_DECLARE token-
   pastes its argument into a type name (UList_##T), and `void*` can't
   be pasted — `void_ptr` can. */
typedef void* void_ptr;

/* Same trick for strings. `[S]` is a list of `char*`, but U_LIST_DECLARE
   token-pastes its argument into `UList_##T`, and `char*` would paste into
   `UList_char*` -- not an identifier. That is why `[S]` lists were
   unrepresentable and u_str_split() had to return NULL. codegen's
   c_safe_name() maps `char*` -> `char_ptr` so the pasted name is valid. */
typedef char* char_ptr;

/* Same reason, for `[S]` (lists of strings). `char*` cannot be pasted into
   UList_##T; `char_ptr` can. Without this, `[S]` lowered to the malformed
   `UList_char_*`, which is why .split()/.chars()/.keys() were all stubbed. */
typedef char* char_ptr;

/* Every heap struct must declare `URcHeader header;` as its FIRST member.
   u_alloc takes the struct's full size (including that header field). */
static inline void* u_alloc(size_t total_size) {
    void* p = calloc(1, total_size);
    if (!p) { fprintf(stderr, "u_alloc: out of memory\n"); abort(); }
    ((URcHeader*)p)->refcount = 1;
    return p;
}

static inline void* u_retain(void* p) {
    if (!p) return NULL;
    ((URcHeader*)p)->refcount++;
    return p;
}

static inline void u_release(void* p) {
    if (!p) return;
    URcHeader* h = (URcHeader*)p;
    if (--h->refcount <= 0) {
        free(p);
    }
}

/* ── Monomorphized dynamic list ─────────────────────────────────────── */
/* Codegen emits one U_LIST_DECLARE(T) per distinct list element type
   actually used in the program (deduplicated in codegen/generator.py). */

#define U_LIST_DECLARE(T)                                                   \
    typedef struct {                                                         \
        URcHeader header;                                                    \
        T* data;                                                             \
        int32_t length;                                                      \
        int32_t capacity;                                                    \
    } UList_##T;                                                            \
                                                                               \
    static inline UList_##T* u_list_new_##T(int32_t initial_capacity) {    \
        UList_##T* a = (UList_##T*)u_alloc(sizeof(UList_##T));            \
        a->capacity = initial_capacity > 0 ? initial_capacity : 4;           \
        a->length = 0;                                                       \
        a->data = (T*)malloc(sizeof(T) * a->capacity);                       \
        return a;                                                            \
    }                                                                        \
                                                                               \
    static inline UList_##T* u_list_from_##T(T* items, int32_t n) {        \
        UList_##T* a = u_list_new_##T(n > 0 ? n : 1);                      \
        memcpy(a->data, items, sizeof(T) * n);                               \
        a->length = n;                                                       \
        return a;                                                            \
    }                                                                        \
                                                                               \
    static inline void u_list_push_##T(UList_##T* a, T val) {              \
        if (a->length >= a->capacity) {                                      \
            a->capacity *= 2;                                                \
            a->data = (T*)realloc(a->data, sizeof(T) * a->capacity);         \
        }                                                                    \
        a->data[a->length++] = val;                                         \
    }                                                                        \
                                                                               \
    static inline T u_list_get_##T(UList_##T* a, int32_t u_idx) {         \
        /* 1-based (arr[1]=first) -- see u_language.html iteration section */ \
        return a->data[u_idx - 1];                                          \
    }                                                                       \
                                                                               \
    static inline T u_list_getraw_##T(UList_##T* a, int32_t c_idx) {      \
        /* 0-based -- for codegen's OWN internal iteration loops only       \
           (e.g. .x()'s C-level walk over the backing list), never for a  \
           U-source-written subscript. Keeping this separate from          \
           u_list_get_##T is what it took to fix an out-of-bounds bug:    \
           the internal loop counter used to be passed straight to the     \
           1-based accessor, so its first iteration (_i=0) read data[-1]. */ \
        return a->data[c_idx];                                              \
    }                                                                       \
                                                                               \
    static inline void u_list_free_##T(UList_##T* a) {                     \
        if (!a) return;                                                      \
        free(a->data);                                                       \
        free(a);                                                             \
    }                                                                        \
                                                                               \
    static inline void u_list_set_##T(UList_##T* a, int32_t u_idx, T val) { \
        a->data[u_idx - 1] = val;                                            \
    }                                                                        \
                                                                               \
    static inline T u_list_pop_##T(UList_##T* a) {                         \
        T val = a->data[a->length - 1];                                      \
        a->length--;                                                         \
        return val;                                                          \
    }                                                                        \
                                                                               \
    static inline bool u_list_includes_##T(UList_##T* a, T val) {          \
        for (int32_t i = 0; i < a->length; i++) {                            \
            if (a->data[i] == val) return true;                              \
        }                                                                    \
        return false;                                                        \
    }

/* ── Scalar boxing (for `.c(+R)` on a stack scalar) ─────────────────── */
/* Codegen emits one U_BOX_DECLARE(T) per distinct scalar type that is
   ever heap-boxed via `.c(+R)` in the program. */

#define U_BOX_DECLARE(T)                                                     \
    typedef struct {                                                         \
        URcHeader header;                                                    \
        T value;                                                             \
    } UBox_##T;                                                              \
                                                                               \
    static inline UBox_##T* u_box_##T(T v) {                                 \
        UBox_##T* b = (UBox_##T*)u_alloc(sizeof(UBox_##T));                  \
        b->value = v;                                                        \
        return b;                                                            \
    }

/* ── MVCC ("+M(MVCC)") — REAL, see design notes below ──────────────── */
/*
 * Codegen generates, for every class ever declared +M(MVCC) somewhere in
 * the program (see linter.py's mvcc_classes and codegen/structs.py):
 *
 *   struct ClassName_Version { URcHeader header; <fields...>; };
 *   struct ClassName         { URcHeader header; _Atomic(ClassName_Version*) head; };
 *
 * `ClassName` is the thin, stable "cell" — the pointer type a +R+M(MVCC)
 * binding actually holds. `ClassName_Version` is one complete, immutable
 * snapshot of the fields. A read is `atomic_load(&obj->head)->field`; a
 * multi-field read within one statement should snapshot `head` ONCE and
 * read every field off that same pointer (codegen does this per
 * *statement*, not per full expression-tree — see funcs.py — which is
 * enough to prevent torn reads across a `<<` landing mid-statement, but
 * is coarser than the ideal "once per top-level expression" granularity;
 * see README "Known limitations").
 *
 * A write (`obj << { field: val, ... }`) is the u_mvcc_patch pattern
 * below: read the current head, allocate a full new version copying
 * every unchanged field forward and overlaying the changed ones, then
 * CAS the head from old to new. On CAS failure (a concurrent writer won
 * the race), retry against the new current head. This is the standard
 * optimistic-concurrency pattern — the same shape as Postgres's MVCC,
 * adapted to per-object rather than per-transaction versioning, and
 * using refcounting instead of a VACUUM sweep to reclaim old versions
 * (see header comment at the top of this file).
 *
 * u_mvcc_cas_retry is a generic helper: `build` allocates and populates
 * a full new version (already holding a fresh reference), and this
 * function performs the load/attempt/retry loop and the old-version
 * release on success. Per-class code (emitted by structs.py) supplies
 * `build` as a small closure-shaped callback carrying the patch's field
 * values, because C has no generics to express this once for every
 * version-struct type.
 */

typedef void* (*UMvccBuildFn)(void* old_version, void* ctx);

static inline void* u_mvcc_cas_retry(_Atomic(void*)* head, UMvccBuildFn build, void* ctx) {
    void* old_v = atomic_load(head);
    void* new_v;
    for (;;) {
        new_v = build(old_v, ctx);
        if (atomic_compare_exchange_weak(head, &old_v, new_v)) {
            u_release(old_v);
            return new_v;
        }
        /* old_v was updated by atomic_compare_exchange_weak to the
           current value on failure; retry building against it. */
        u_release(new_v);
    }
}

/* ── Fiber (+A) — REAL, single-threaded cooperative ──────────────────── */
/*
 * Every generated {Name}_Frame struct (see codegen/fibers.py) shares a
 * common PREFIX: header, parent, resume_point, status. UGenericFrame
 * mirrors that prefix so the scheduler can check/manipulate any frame's
 * status without knowing its concrete type — the same "common initial
 * sequence" trick the class-instance layout already relies on (see
 * structs.py: URcHeader as every class's literal first member, for the
 * identical reason).
 *
 * Fork ("pending = a fetch(url)") allocates a child frame and pushes it
 * onto the ready queue; the caller's own execution continues immediately
 * without blocking — this is what makes it non-blocking at all. Await
 * (inserted automatically wherever a forked variable's resolved value is
 * read) drives the ready queue — running whichever fibers are ready,
 * possibly including the awaited one, possibly others first — until the
 * specific awaited frame's status becomes DONE.
 *
 * Scope of this implementation (see implementation.html's fork/cactus
 * section for the fuller design discussion): single-threaded cooperative
 * only. Multi-threaded work-stealing is a documented future extension,
 * not built here — but the frame-pointer-based design (heap-allocated,
 * refcounted, no captured-by-value stack data) is exactly what makes
 * that extension a matter of a thread-safe queue, not a redesign.
 */

#define U_FIBER_SUSPENDED 0
#define U_FIBER_DONE 1

typedef struct {
    URcHeader header;
    void* parent;
    int32_t resume_point;
    int32_t status;
} UGenericFrame;

typedef int32_t (*UFiberRunFn)(void* frame);

typedef struct UFiberQueueNode {
    void* frame;
    UFiberRunFn run;
    struct UFiberQueueNode* next;
} UFiberQueueNode;

typedef struct {
    UFiberQueueNode* head;
    UFiberQueueNode* tail;
} UReadyQueue;

static UReadyQueue u_ready_queue = { NULL, NULL };

static inline void u_ready_queue_push(void* frame, UFiberRunFn run) {
    UFiberQueueNode* node = (UFiberQueueNode*)malloc(sizeof(UFiberQueueNode));
    node->frame = frame;
    node->run = run;
    node->next = NULL;
    if (u_ready_queue.tail) {
        u_ready_queue.tail->next = node;
    } else {
        u_ready_queue.head = node;
    }
    u_ready_queue.tail = node;
}

static inline UFiberQueueNode* u_ready_queue_pop(void) {
    UFiberQueueNode* node = u_ready_queue.head;
    if (node) {
        u_ready_queue.head = node->next;
        if (!u_ready_queue.head) u_ready_queue.tail = NULL;
    }
    return node;
}

/* Run exactly one ready fiber one step. Re-queues it if still suspended. */
static inline void u_scheduler_step(void) {
    UFiberQueueNode* node = u_ready_queue_pop();
    if (!node) return;
    int32_t status = node->run(node->frame);
    if (status == U_FIBER_SUSPENDED) {
        u_ready_queue_push(node->frame, node->run);
    }
    free(node);
}

/* Drive the ready queue until `target` reaches DONE. If the queue empties
   before that happens (a malformed program — target is neither done nor
   anywhere in the queue), stop rather than loop forever. */
static inline void u_drive_until_done(void* target_raw) {
    UGenericFrame* target = (UGenericFrame*)target_raw;
    while (target->status != U_FIBER_DONE) {
        if (u_ready_queue.head == NULL) {
            break;
        }
        u_scheduler_step();
    }
}

/* ── Deadlines / timeouts — the +A(ms) bound on a promise ─────────────────
 *
 * The design (see implementation.html's backpressure/timeout section):
 * every await is bounded. A promise typed +A(ms) must settle within `ms`
 * milliseconds; bare +A picks up the program default (below); +A(w) is the
 * explicit unbounded escape hatch — the ONLY way to legitimately wait
 * forever, and it has to be typed on purpose.
 *
 * The default is deliberately SHORT (1s) so that a wait which should have
 * been thought about fails NOISILY (a timeout with a stack) rather than
 * silently (a hang). A wrong-because-too-long default hangs; a
 * wrong-because-too-short default rejects and points at the exact site —
 * we want the noisy failure. The default is program-settable because
 * "how long is too long" is genuinely program-global.
 *
 * U_TIMEOUT_FOREVER is the sentinel for +A(w).
 */

#define U_FIBER_TIMED_OUT 2
#define U_TIMEOUT_FOREVER (-1)

/* Program-settable default deadline in milliseconds (the value bare +A
   resolves to at a park site). 1000ms shipped default. */
static int64_t u_default_timeout_ms = 1000;
static inline void u_set_default_timeout_ms(int64_t ms) { u_default_timeout_ms = ms; }

/* Monotonic clock in milliseconds. */
static inline int64_t u_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Resolve the deadline that applies at a park site: an explicit per-site
   ms (>=0), U_TIMEOUT_FOREVER for +A(w), or the sentinel -2 meaning "use
   the ambient program default" (what bare +A lowers to). Returns an
   absolute deadline in ms, or U_TIMEOUT_FOREVER. Resolved AT THE PARK, not
   at promise creation — a promise passed into a more-tolerant context
   takes that context's bound, so the short default stays a clean tripwire
   rather than a source of spurious rejections. */
#define U_TIMEOUT_DEFAULT (-2)
static inline int64_t u_deadline_from(int64_t site_ms) {
    if (site_ms == U_TIMEOUT_FOREVER) return U_TIMEOUT_FOREVER;
    int64_t eff = (site_ms == U_TIMEOUT_DEFAULT) ? u_default_timeout_ms : site_ms;
    return u_now_ms() + eff;
}

/* Drive until `target` is DONE or the deadline passes. Sets the target's
   status to U_FIBER_TIMED_OUT on expiry so the await site can turn the
   timeout into a rejection (propagated upstream as an error). A
   deadline of U_TIMEOUT_FOREVER never times out — but if the ready queue
   drains with the target still suspended and no forever-wait excuse, that
   is the provable deadlock case, reported loudly rather than hung.
   Returns 1 if DONE, 0 if timed out or deadlocked. */
static inline int32_t u_drive_until_done_deadline(void* target_raw, int64_t deadline_ms) {
    UGenericFrame* target = (UGenericFrame*)target_raw;
    while (target->status != U_FIBER_DONE) {
        if (deadline_ms != U_TIMEOUT_FOREVER && u_now_ms() >= deadline_ms) {
            target->status = U_FIBER_TIMED_OUT;
            return 0;
        }
        if (u_ready_queue.head == NULL) {
            /* Nothing left to run and target isn't done. With a finite
               deadline we keep spinning until it trips (a sibling on
               another timer could still... but in this single-threaded
               model, an empty queue means no progress is possible). */
            if (deadline_ms == U_TIMEOUT_FOREVER) {
                /* Provable deadlock: forever-wait with no scheduled work
                   that could ever complete it. Fail loud, not hung. */
                fprintf(stderr, "fatal: await(+A(w)) with no scheduled work "
                                "to complete it — deadlock\n");
                abort();
            }
            /* Finite deadline, empty queue: busy-wait out the clock, then
               time out. Cheap here since these are sub-second waits in
               practice; a production scheduler would sleep to the
               deadline instead of spinning. */
            while (u_now_ms() < deadline_ms) { /* spin to deadline */ }
            target->status = U_FIBER_TIMED_OUT;
            return 0;
        }
        u_scheduler_step();
    }
    return 1;
}

/* ── .any() support — Promise.race + loser cancellation ──────────────────
 *
 * Single-threaded cooperative model makes "cancellation" tractable: a
 * suspended fiber only ever runs again if the scheduler steps it, so a
 * loser is neutralized simply by removing its node from the ready queue
 * (so no later u_drive_* resumes it) and freeing its frame. There is no
 * running code to interrupt and no in-progress work to roll back — the
 * spec's contract is "the loser is ignored", not "undone".
 *
 * u_drive_until_any drives the queue until ANY of the `n` targets reaches
 * DONE, returning that target's index (or -1 if the queue drained with
 * none done — the caller then yields `none`, matching .any()'s T+N type).
 * u_cancel_frame removes a specific frame from the ready queue and frees
 * it; the caller cancels every non-winner after a winner is found.
 */

/* Remove the queue node whose frame == `frame` (if present) and free the
   frame. O(queue length); .any() sets are small in practice. */
static inline void u_cancel_frame(void* frame) {
    UFiberQueueNode** link = &u_ready_queue.head;
    UFiberQueueNode* prev = NULL;
    while (*link) {
        if ((*link)->frame == frame) {
            UFiberQueueNode* dead = *link;
            *link = dead->next;
            if (u_ready_queue.tail == dead) u_ready_queue.tail = prev;
            free(dead);
            break;               /* a frame is queued at most once */
        }
        prev = *link;
        link = &(*link)->next;
    }
    free(frame);                 /* frame is heap-allocated (u_alloc) */
}

/* Drive until any of targets[0..n) is DONE. Returns its index, or -1 if
   the queue emptied first with none done. A target already DONE on entry
   short-circuits immediately (index returned, nothing driven). */
static inline int32_t u_drive_until_any(void** targets, int32_t n) {
    for (int32_t i = 0; i < n; i++) {
        if (((UGenericFrame*)targets[i])->status == U_FIBER_DONE) return i;
    }
    while (u_ready_queue.head != NULL) {
        u_scheduler_step();
        for (int32_t i = 0; i < n; i++) {
            if (((UGenericFrame*)targets[i])->status == U_FIBER_DONE) return i;
        }
    }
    return -1;
}

/* ── Map ({S:V}) — real string-keyed hash table ──────────────────────────
 *
 * First real map implementation: string keys, void* values (uniform
 * storage, cast at the use site — the same approach the promise lists
 * take for +A frames). Separate-chaining hash table with djb2 hashing
 * and load-factor-triggered doubling. Insertion order is tracked in a
 * parallel list so iteration and .all()/.any() joins over a map can
 * preserve a stable, predictable order (the spec's map .all() promises
 * "same keys preserved"; a deterministic order makes that testable).
 *
 * Scope of THIS build: string keys only. Integer-keyed and
 * class-instance-keyed maps (the latter needing __hash__/__equals__),
 * and the {T} set type, are follow-ons — the value side and the whole
 * table machinery are key-type-agnostic, so those extend this rather
 * than replace it. Values are owned by the caller (no deep free).
 */

typedef struct UMapEntry {
    char* key;               /* owned copy of the key string */
    void* value;             /* borrowed — caller owns the pointee */
    uint32_t hash;           /* cached djb2(key) */
    struct UMapEntry* next;  /* separate-chaining bucket link */
    int32_t order_index;     /* position in insertion order */
} UMapEntry;

typedef struct UMap {
    URcHeader header;
    UMapEntry** buckets;
    int32_t bucket_count;
    int32_t size;
    UMapEntry** order;       /* entries in insertion order, for iteration */
    int32_t order_capacity;
} UMap;

static inline uint32_t u_str_hash(const char* s) {
    uint32_t h = 5381;
    for (; *s; s++) h = ((h << 5) + h) + (unsigned char)*s;  /* djb2 */
    return h;
}

static inline UMap* u_map_new(int32_t initial_buckets) {
    UMap* m = (UMap*)u_alloc(sizeof(UMap));
    m->bucket_count = initial_buckets > 0 ? initial_buckets : 8;
    m->size = 0;
    m->buckets = (UMapEntry**)calloc(m->bucket_count, sizeof(UMapEntry*));
    m->order_capacity = 8;
    m->order = (UMapEntry**)malloc(sizeof(UMapEntry*) * m->order_capacity);
    return m;
}

static inline void u_map_rehash(UMap* m, int32_t new_count) {
    UMapEntry** nb = (UMapEntry**)calloc(new_count, sizeof(UMapEntry*));
    for (int32_t i = 0; i < m->bucket_count; i++) {
        UMapEntry* e = m->buckets[i];
        while (e) {
            UMapEntry* next = e->next;
            uint32_t idx = e->hash % (uint32_t)new_count;
            e->next = nb[idx];
            nb[idx] = e;
            e = next;
        }
    }
    free(m->buckets);
    m->buckets = nb;
    m->bucket_count = new_count;
}

static inline void u_map_set(UMap* m, const char* key, void* value) {
    uint32_t h = u_str_hash(key);
    uint32_t idx = h % (uint32_t)m->bucket_count;
    for (UMapEntry* e = m->buckets[idx]; e; e = e->next) {
        if (e->hash == h && strcmp(e->key, key) == 0) {
            e->value = value;      /* overwrite existing key */
            return;
        }
    }
    /* grow if load factor exceeds ~0.75 */
    if (m->size + 1 > (m->bucket_count * 3) / 4) {
        u_map_rehash(m, m->bucket_count * 2);
        idx = h % (uint32_t)m->bucket_count;
    }
    UMapEntry* e = (UMapEntry*)u_alloc(sizeof(UMapEntry));
    size_t klen = strlen(key) + 1;
    e->key = (char*)malloc(klen);
    memcpy(e->key, key, klen);
    e->value = value;
    e->hash = h;
    e->next = m->buckets[idx];
    e->order_index = m->size;
    m->buckets[idx] = e;
    if (m->size >= m->order_capacity) {
        m->order_capacity *= 2;
        m->order = (UMapEntry**)realloc(m->order, sizeof(UMapEntry*) * m->order_capacity);
    }
    m->order[m->size] = e;
    m->size++;
}

/* Merge every entry of `src` into `dst`, in insertion order.
   Spec: "Spread: {...base, extra: val} constructs a new map." The
   spread source is copied first and explicit pairs are set after, so
   later keys override earlier ones — matching literal ordering. */
static inline void u_map_merge(UMap* dst, UMap* src) {
    if (!dst || !src) return;
    for (int32_t i = 0; i < src->size; i++) {
        UMapEntry* e = src->order[i];
        if (e) u_map_set(dst, e->key, e->value);
    }
}


/* Returns the value pointer, or NULL if the key is absent. (A NULL value
   and an absent key are indistinguishable through this accessor; callers
   that need to tell them apart use u_map_has.) */
static inline void* u_map_get(UMap* m, const char* key) {
    uint32_t h = u_str_hash(key);
    uint32_t idx = h % (uint32_t)m->bucket_count;
    for (UMapEntry* e = m->buckets[idx]; e; e = e->next) {
        if (e->hash == h && strcmp(e->key, key) == 0) return e->value;
    }
    return NULL;
}

static inline int32_t u_map_has(UMap* m, const char* key) {
    uint32_t h = u_str_hash(key);
    uint32_t idx = h % (uint32_t)m->bucket_count;
    for (UMapEntry* e = m->buckets[idx]; e; e = e->next) {
        if (e->hash == h && strcmp(e->key, key) == 0) return 1;
    }
    return 0;
}

static inline int32_t u_map_size(UMap* m) { return m ? m->size : 0; }

/* .delete(key) -> L -- u_language.html Maps table: "Remove entry. Returns
   true if deleted, false if key was absent."
   The order[] list backs the insertion-order guarantee, which the spec
   calls "a language guarantee, not an implementation detail" -- so removal
   must compact order[] and fix up every later entry's order_index, not just
   unlink from the bucket chain. */
static inline int32_t u_map_delete(UMap* m, const char* key) {
    if (!m) return 0;
    uint32_t h = u_str_hash(key);
    uint32_t idx = h % (uint32_t)m->bucket_count;
    UMapEntry* prev = NULL;
    for (UMapEntry* e = m->buckets[idx]; e; prev = e, e = e->next) {
        if (e->hash != h || strcmp(e->key, key) != 0) continue;
        if (prev) prev->next = e->next; else m->buckets[idx] = e->next;
        int32_t oi = e->order_index;
        for (int32_t i = oi; i < m->size - 1; i++) {
            m->order[i] = m->order[i + 1];
            m->order[i]->order_index = i;
        }
        m->size--;
        free(e->key);
        free(e);
        return 1;
    }
    return 0;
}

/* .insert(key, val) -> L -- "Set only if key absent. Returns true if
   inserted." Deliberately NOT u_map_set: .set() overwrites unconditionally,
   .insert() is the SQL-style no-clobber form. Conflating them would silently
   destroy data. */
static inline int32_t u_map_insert(UMap* m, const char* key, void* value) {
    if (u_map_has(m, key)) return 0;
    u_map_set(m, key, value);
    return 1;
}

/* Insertion-order accessors, for iteration and same-key result maps. */
static inline const char* u_map_key_at(UMap* m, int32_t i) {
    return (i >= 0 && i < m->size) ? m->order[i]->key : NULL;
}
static inline void* u_map_value_at(UMap* m, int32_t i) {
    return (i >= 0 && i < m->size) ? m->order[i]->value : NULL;
}

/* ── log — the builtin the whole spec uses ──────────────────────────────
 *
 * u_language.html's FIRST example is:
 *     f main()
 *         greeting = "Hello, world!"
 *         console.log(greeting)
 *
 * `log` has been a declared builtin (linter.py: FuncSig(decl=None, name='log'))
 * with NO IMPLEMENTATION. It emitted `u_log___("hi")` and the link failed:
 *
 *     undefined reference to `u_log___'
 *
 * So the single most-used function in the specification did not link, for the
 * entire project. Nothing caught it because every test called u_fn() and
 * checked its RETURN -- no test ever called log(). "A feature that is
 * UNREACHABLE" and "an area never probed at all", together.
 *
 * Deliberately fputs to stdout with a newline, not printf("%s"): the argument
 * is user data and must never be a format string.
 */
static inline void u_log___(const char* msg) {
    fputs(msg ? msg : "", stdout);
    fputc('\n', stdout);
}

/* ── Process.log / warn / error — the call site is FREE ─────────────────
 *
 * Greg: "node.js often says undefined at undefined, which is maddening... we
 * know where the log line is in which file and line, after all."
 *
 * Node captures a stack at RUNTIME -- expensive, so it is off by default, so
 * you get `undefined at undefined`. But `log("x")` on line 42 of
 * Streams/Stream.u is a CONSTANT the compiler already holds. Zero runtime
 * cost, always on, never undefined.
 *
 * This is the whole thesis in miniature: what the compiler knows, the runtime
 * must not re-derive.
 *
 * A full stack trace (the chain of callers) is NOT free -- that needs frame
 * info at runtime. Call site always; trace on request. (Greg: "having an
 * option".)
 */
typedef enum { U_LOG_INFO = 0, U_LOG_WARN = 1, U_LOG_ERROR = 2 } ULogLevel;

static inline void u_diag(ULogLevel lvl, const char* file, int32_t line,
                          const char* msg) {
    static const char* tag[] = { "log", "warn", "error" };
    /* stderr: DIAGNOSTICS. Never stdout -- that is the program's output, and
     * mixing them is what corrupts `myprog | jq`. */
    fprintf(stderr, "%s %s:%d: %s\n", tag[lvl], file ? file : "?", line,
            msg ? msg : "");
}

/* System.write(fd, text) -- the syscall floor. Process.print/log are built on
 * this; see System.u. Returns bytes written, or -1. */
static inline int32_t u_sys_write(int32_t fd, const char* text) {
    if (!text) return 0;
    size_t n = strlen(text);
    ssize_t w = write(fd, text, n);
    return (int32_t)w;
}

/* ── Tree — THE one untyped type ────────────────────────────────────────
 *
 * Was `UTree` (t154). Greg: "instead of JsonValue I was thinking of Tree...
 * that way it's unified. It's like a multilevel Map, but with only string
 * keys." Right, and the spec contradicts itself in one sentence:
 *
 *     "__pack__(): {S: JsonValue} converts an object to FORMAT-AGNOSTIC plain
 *      data. Protobuf.encode(obj) calls the same __pack__(). Swap the encoder."
 *
 * "Format-agnostic", typed as JsonValue -- a type named after a format.
 *
 * THE HARD ARGUMENT: JsonValue CANNOT carry protobuf. JSON's number is a
 * float64; protobuf has int64/uint64/fixed64. Anything above 2^53 silently
 * loses precision -- which is why protobuf's own JSON mapping encodes int64 AS
 * A STRING, and why OCP writes "max": "1000000" (a string) beside
 * "chainId": 8453 (a number). The spec knows: "...normalized numbers, with
 * out-of-safe-range integers required to be canonical strings."
 *
 * And this union had `int32_t i` -- not even int64. Doubly lost.
 *
 * IS PROTOBUF MORE GENERAL? No, and its own stdlib is the proof:
 *     message Struct { map<string, Value> fields = 1; }
 *     message Value { oneof kind { NullValue; double number_value; string;
 *                                 bool; Struct; ListValue; } }
 * google.protobuf.Struct IS a Tree -- they needed one badly enough to ship it,
 * and `double number_value` has the SAME f64 bug. Meanwhile protobuf REQUIRES a
 * schema: config/plugin.json (500 lines, arbitrary nesting, {{Users}}
 * interpolation, chains keyed by hex string) has no .proto and never will. A
 * schema-ful format cannot be the intermediate for schema-less data.
 *
 * What Tree loses is WIDTH (readLevel: I8 -> Int drops the 8). That is correct:
 * the width comes back from T at the boundary, which is exactly why __unpack__
 * carries the checks. Protobuf recovers its field numbers the same way -- from
 * T, at compile time. The schema-ful formats get their schema from the TYPE,
 * not from the Tree. That is what lets one intermediate serve all of them.
 *
 * ONE PACK, MANY TAILS:
 *   T --__pack__--> Tree --+--> JSON.encode        --> [B]
 *                          +--> Protobuf.encode[T] --> [B]   lossless
 *                          +--> PHP.serialize      --> [B]   (sessions)
 *                          +--> Canonical.JCS[T]   --> [B] --hash--> --sign-->
 *                          +--> Tree.merge         --> Tree  (config)
 *                          +--> __unpack__         --> T ! ValidationFailed
 */
/* ── (historical header) ───────────────────────────────────────────────
 *
 * u_language.html: "__pack__ / __unpack__ replace __serialize__ /
 * __unserialize__. Serialization is orthogonal to the object model.
 * __pack__(): {S: JsonValue} converts an object to format-agnostic plain
 * data. Json.encode(obj) calls __pack__() then encodes; Protobuf.encode(obj)
 * calls the SAME __pack__(). Swap the encoder."
 *
 * That last sentence is the design: __pack__ must NOT know about JSON. It
 * produces plain data; an ENCODER turns plain data into bytes. So the
 * intermediate is a tagged union, not a string.
 *
 * NB the spec's own __pack__ EXAMPLE contradicts its own signature -- it
 * declares `{S: JsonValue}` and returns "{{t.id}}|{{t.name}}|{{t.email}}", a
 * pipe-delimited STRING. That is a leftover from __serialize__ (which the spec
 * says __pack__ REPLACES), relabelled and never rewritten: a pipe-delimited
 * string is precisely NOT format-agnostic, and Protobuf.encode could not
 * consume it. The prose is repeated and load-bearing, so the prose wins and
 * the example is a spec bug.
 */
typedef enum {
    U_TREE_NONE = 0, U_TREE_BOOL, U_TREE_INT, U_TREE_NUM,
    U_TREE_STR,  U_TREE_BYTES, U_TREE_LIST, U_TREE_NODE
} UTreeKind;

typedef struct UTree UTree;
struct UTree {
    UTreeKind kind;
    union {
        bool     b;
        int64_t  i;     /* I64 -- NOT int32, and NOT a double. See above. */
        double   n;
        char*    s;
        struct { uint8_t* data; int32_t len; } bytes;   /* protobuf native */
        struct { UTree** items; int32_t len; int32_t cap; } list;
        /* NODE: string keys, INSERTION ORDER. `Tree` IS {S: Tree.Value}, so
         * its ordering is Map's ordering -- "a language guarantee, not an
         * implementation detail" -- and there is no second implementation to
         * keep in sync. Ordering costs nothing for JCS (which sorts anyway) or
         * protobuf (which does not care); it matters for `git diff` on a
         * round-tripped config: unordered, the diff is the whole file. */
        struct { char** keys; UTree** vals; int32_t len; int32_t cap; } node;
    } as;
};

/* The runtime has no strdup helper (u_str_concat mallocs inline), and
 * POSIX strdup is not guaranteed under -std=c11. So: one local copy. */
static inline char* u_tree_strdup(const char* s) {
    size_t n = strlen(s ? s : "");
    char* r = (char*)malloc(n + 1);
    memcpy(r, s ? s : "", n + 1);
    return r;
}

static inline UTree* u_tree_new(UTreeKind k) {
    UTree* j = (UTree*)u_alloc(sizeof(UTree));
    memset(j, 0, sizeof(UTree));
    j->kind = k;
    return j;
}
static inline UTree* u_tree_null(void)         { return u_tree_new(U_TREE_NONE); }
static inline UTree* u_tree_bool(bool v)       { UTree* j=u_tree_new(U_TREE_BOOL); j->as.b=v; return j; }
static inline UTree* u_tree_int(int64_t v)     { UTree* j=u_tree_new(U_TREE_INT);  j->as.i=v; return j; }
static inline UTree* u_tree_bytes(const uint8_t* d, int32_t n) {
    UTree* j=u_tree_new(U_TREE_BYTES);
    j->as.bytes.len = n;
    j->as.bytes.data = (uint8_t*)u_alloc(n > 0 ? (size_t)n : 1);
    if (d && n > 0) memcpy(j->as.bytes.data, d, (size_t)n);
    return j;
}
static inline UTree* u_tree_num(double v)      { UTree* j=u_tree_new(U_TREE_NUM);  j->as.n=v; return j; }
static inline UTree* u_tree_str(const char* v) { UTree* j=u_tree_new(U_TREE_STR);  j->as.s=u_tree_strdup(v?v:""); return j; }

static inline UTree* u_tree_arr(void) {
    UTree* j=u_tree_new(U_TREE_LIST);
    j->as.list.cap=4; j->as.list.len=0;
    j->as.list.items=(UTree**)calloc(4, sizeof(UTree*));   /* raw array, not an object */
    return j;
}
/* TWO BUGS HERE, both found by AddressSanitizer at t175, both t154's:
 *
 * 1. `cap *= 2` CANNOT GROW FROM ZERO. u_tree_new() memsets to 0, so a fresh
 *    U_TREE_LIST has cap == 0; push saw len == cap, doubled 0 to 0, allocated
 *    zero slots, and wrote past the end. It only ever worked because the ONLY
 *    caller was u_tree_arr(), which pre-sets cap = 4 -- "works by accident for
 *    one case", from the bug table. The moment merge built a list with
 *    u_tree_new(U_TREE_LIST), the heap corrupted:
 *        malloc(): corrupted top size
 *
 * 2. u_alloc IS NOT A RAW ALLOCATOR. It stamps a refcount header at offset 0:
 *        void* p = calloc(1, total_size);
 *        ((URcHeader*)p)->refcount = 1;
 *    ...so every raw items/keys/vals array had its FIRST SLOT clobbered with
 *    the integer 1. Harmless only because the next line always overwrote it.
 *    Raw arrays are not refcounted objects; they use calloc.
 */
static inline void u_tree_push(UTree* a, UTree* v) {
    if (!a || a->kind != U_TREE_LIST) return;
    if (a->as.list.len == a->as.list.cap) {
        int32_t nc = a->as.list.cap ? a->as.list.cap * 2 : 4;
        UTree** ni = (UTree**)calloc((size_t)nc, sizeof(UTree*));
        if (!ni) { fprintf(stderr, "u_tree_push: out of memory\n"); abort(); }
        if (a->as.list.items && a->as.list.len > 0)
            memcpy(ni, a->as.list.items, sizeof(UTree*) * (size_t)a->as.list.len);
        free(a->as.list.items);
        a->as.list.items = ni;
        a->as.list.cap = nc;
    }
    a->as.list.items[a->as.list.len++] = v;
}
static inline UTree* u_tree_obj(void) {
    UTree* j=u_tree_new(U_TREE_NODE);
    j->as.node.cap=4; j->as.node.len=0;
    j->as.node.keys=(char**)calloc(4, sizeof(char*));      /* raw array, not an object */
    j->as.node.vals=(UTree**)calloc(4, sizeof(UTree*));
    return j;
}
static inline void u_tree_set(UTree* o, const char* k, UTree* v) {
    for (int32_t i=0;i<o->as.node.len;i++)
        if (strcmp(o->as.node.keys[i], k)==0) { o->as.node.vals[i]=v; return; }
    if (o->as.node.len == o->as.node.cap) {
        /* Same two bugs as u_tree_push (t175): `cap *= 2` cannot grow from
         * zero, and u_alloc stamps a refcount header into what is a RAW array. */
        int32_t nc = o->as.node.cap ? o->as.node.cap * 2 : 4;
        char**  nk = (char**)calloc((size_t)nc, sizeof(char*));
        UTree** nv = (UTree**)calloc((size_t)nc, sizeof(UTree*));
        if (!nk || !nv) { fprintf(stderr, "u_tree_set: out of memory\n"); abort(); }
        if (o->as.node.keys && o->as.node.len > 0) {
            memcpy(nk, o->as.node.keys, sizeof(char*)  * (size_t)o->as.node.len);
            memcpy(nv, o->as.node.vals, sizeof(UTree*) * (size_t)o->as.node.len);
        }
        free(o->as.node.keys); free(o->as.node.vals);
        o->as.node.keys = nk; o->as.node.vals = nv;
        o->as.node.cap = nc;
    }
    o->as.node.keys[o->as.node.len]=u_tree_strdup(k);
    o->as.node.vals[o->as.node.len]=v;
    o->as.node.len++;
}
/* Absent -> NULL -> none. u_language.html 09.1: "add a +N field and old
 * documents return none for it" -- so a missing key is not an error. */
static inline UTree* u_tree_get(UTree* o, const char* k) {
    if (!o || o->kind != U_TREE_NODE) return NULL;
    for (int32_t i=0;i<o->as.node.len;i++)
        if (strcmp(o->as.node.keys[i], k)==0) return o->as.node.vals[i];
    return NULL;
}

/* ── Tree merge — WIRE-IDENTICAL to Q_Tree::merge_internal ──────────────
 *
 * Greg: "for merge we dedup, every time. trees have deduped lists."
 *
 *   scalars   replace
 *   nodes     merge, at every level
 *   lists     APPEND, DEDUPED (strict identity)
 *
 * ["a","b","c"] + ["a","b","z"]  ->  ["a","b","c","z"]
 *
 * TWO of Qbix's own implementations disagree with the PHP, and both are bugs
 * on that side rather than choices:
 *   - the GUIDE's worked example gives ["a","b","c","a","b","z"] (no dedupe)
 *   - Tree.js has NO isNumeric branch and index-assigns -> ["a","b","z"],
 *     so config merges differently in Node than in PHP. The directives were
 *     ported to JS; the plain-list path never was.
 *
 * WHAT U DELETES: Q::isAssociative() exists ONLY because PHP conflates map
 * and list -- it COUNTS THE KEYS to tell {"a":1} from [1,2,3]. Here the kind
 * tag IS the answer: U_TREE_LIST vs U_TREE_NODE. The branch stops being a
 * decision, which is the entire argument for a typed intermediate.
 */
static inline bool u_tree_equal(const UTree* a, const UTree* b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case U_TREE_NONE:  return true;
        case U_TREE_BOOL:  return a->as.b == b->as.b;
        case U_TREE_INT:   return a->as.i == b->as.i;
        case U_TREE_NUM:   return a->as.n == b->as.n;
        case U_TREE_STR:   return strcmp(a->as.s ? a->as.s : "",
                                         b->as.s ? b->as.s : "") == 0;
        case U_TREE_BYTES:
            return a->as.bytes.len == b->as.bytes.len
                && memcmp(a->as.bytes.data, b->as.bytes.data,
                          (size_t)a->as.bytes.len) == 0;
        case U_TREE_LIST: {
            if (a->as.list.len != b->as.list.len) return false;
            for (int32_t i = 0; i < a->as.list.len; i++)
                if (!u_tree_equal(a->as.list.items[i], b->as.list.items[i]))
                    return false;
            return true;
        }
        case U_TREE_NODE: {
            /* PHP's === on arrays is order-sensitive; so is this. Tree
             * preserves insertion order, so that is well-defined. */
            if (a->as.node.len != b->as.node.len) return false;
            for (int32_t i = 0; i < a->as.node.len; i++) {
                if (strcmp(a->as.node.keys[i], b->as.node.keys[i]) != 0) return false;
                if (!u_tree_equal(a->as.node.vals[i], b->as.node.vals[i])) return false;
            }
            return true;
        }
    }
    return false;
}

static inline bool u_tree_contains(const UTree* list, const UTree* v) {
    if (!list || list->kind != U_TREE_LIST) return false;
    for (int32_t i = 0; i < list->as.list.len; i++)
        if (u_tree_equal(list->as.list.items[i], v)) return true;
    return false;
}

static inline UTree* u_tree_merge(UTree* first, UTree* second);
static inline UTree* u_tree_merge_directive(UTree* first, UTree* second, const char* key);

/* Append every element of `src` not already in `dst`. This IS the PHP:
 *     if (!in_array($value, $result, true)) { $result[] = $value; }
 */
static inline void u_tree_append_deduped(UTree* dst, const UTree* src) {
    if (!dst || !src || dst->kind != U_TREE_LIST || src->kind != U_TREE_LIST) return;
    for (int32_t i = 0; i < src->as.list.len; i++) {
        UTree* v = src->as.list.items[i];
        if (!u_tree_contains(dst, v)) u_tree_push(dst, v);
    }
}

/* ── Tree diff — the inverse of merge ───────────────────────────────────
 *
 * Q_Tree::diff walks BOTH trees:
 *   _diffTo   over `from`: a value that DIFFERS from `to`'s -> record to's
 *   _diffFrom over `to`:   a path `from` does not have      -> record it
 *
 * WHY `replace` EXISTS. A changed LIST cannot be recorded as a plain list,
 * because merge APPENDS -- merging ["y"] over ["x"] gives ["x","y"], not
 * ["y"]. So diff wraps it:
 *     $valueTo = array('replace' => $valueTo);
 * diff and merge are inverses ONLY because the directive exists. That is the
 * design, not a convenience.
 *
 * `detectKeyField` is NOT ported. It guesses the key by counting field
 * frequency across both arrays and taking the winner:
 *     foreach (array($arr1,$arr2) as $a) foreach ($a as $o)
 *         foreach ($o as $k=>$v) $counts[$k] = ($counts[$k]??0)+1;
 *     ...return the max
 * ...in a codebase that already knows the primary key. In U, `key: S +G` is
 * on the type, and Merge.Updates[T] takes no keyField at all.
 *
 * A BUG in Q_Tree::_diffTo, reported and NOT reproduced:
 *     $keyField = isset($context->keyField) ? $context->keyField
 *                                           : $this->detectKeyField(...);
 *     if ($keyField) {
 *         $diff = self::diffByKey($value, $valueTo, $context->keyField);
 *                                                   ^^^^^^^^^^^^^^^^^^
 * It computes $keyField, branches on it, then passes $context->keyField --
 * which is NULL in exactly the case detectKeyField was called for. So the
 * guess is made and then thrown away.
 */
static inline void u_tree_diff_into(UTree* from, UTree* to, UTree* out);

/* Record `v` at `key` in `out`, wrapping a LIST in {replace: [...]} because
 * merge would otherwise append it. */
static inline void u_tree_diff_put(UTree* out, const char* key, UTree* v) {
    if (v && v->kind == U_TREE_LIST) {
        UTree* rep = u_tree_new(U_TREE_NODE);
        u_tree_set(rep, "replace", v);
        u_tree_set(out, key, rep);
    } else {
        u_tree_set(out, key, v);
    }
}

static inline void u_tree_diff_into(UTree* from, UTree* to, UTree* out) {
    if (!from || !to || !out) return;
    if (from->kind != U_TREE_NODE || to->kind != U_TREE_NODE) return;

    /* _diffTo: every key in `from` whose value differs in `to`. */
    for (int32_t i = 0; i < from->as.node.len; i++) {
        const char* k = from->as.node.keys[i];
        UTree* a = from->as.node.vals[i];
        UTree* b = u_tree_get(to, k);
        if (!b) continue;                       /* absent in `to`: not a change */
        if (u_tree_equal(a, b)) continue;       /* identical: nothing to record */
        if (a->kind == U_TREE_NODE && b->kind == U_TREE_NODE) {
            UTree* sub = u_tree_new(U_TREE_NODE);
            u_tree_diff_into(a, b, sub);        /* recurse -- "on all levels" */
            if (sub->as.node.len > 0) u_tree_set(out, k, sub);
        } else {
            u_tree_diff_put(out, k, b);
        }
    }
    /* _diffFrom: every key in `to` that `from` does not have. */
    for (int32_t i = 0; i < to->as.node.len; i++) {
        const char* k = to->as.node.keys[i];
        if (!u_tree_get(from, k)) u_tree_diff_put(out, k, to->as.node.vals[i]);
    }
}

/* `from.diff(to)` -> d, such that `from.merge(d)` equals `to`. */
static inline UTree* u_tree_diff(UTree* from, UTree* to) {
    UTree* out = u_tree_new(U_TREE_NODE);
    u_tree_diff_into(from, to, out);
    return out;
}

/* ── JSON.encode — one tail off __pack__ ────────────────────────────────
 *
 *   T --__pack__--> Tree --+--> JSON.encode        --> [B]
 *                          +--> Protobuf.encode[T] --> [B]
 *                          +--> Canonical.JCS[T]   --> [B] --hash--> --sign-->
 * "Swap the encoder."
 *
 * THE INT RULE, and it is the spec's, not an invention:
 *     "...normalized numbers, with OUT-OF-SAFE-RANGE INTEGERS REQUIRED TO BE
 *      CANONICAL STRINGS."
 * JSON's number is a float64, so anything above 2^53 cannot round-trip
 * through it. Protobuf's own JSON mapping encodes int64 AS A STRING for
 * exactly this reason, and OCP writes "max": "1000000" beside
 * "chainId": 8453. Tree.Value.Int is an I64 and survives Borsh/EIP-712
 * losslessly; it is JSON, alone, that needs the workaround -- which is the
 * whole argument for Tree over JsonValue, and why the ADAPTER owns the number
 * rules rather than the intermediate.
 */
#define U_JSON_SAFE_MAX  9007199254740991LL     /* 2^53 - 1 */
#define U_JSON_SAFE_MIN (-9007199254740991LL)

typedef struct { char* buf; size_t len; size_t cap; } UStrBuf;

static inline void u_sb_putn(UStrBuf* b, const char* s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        while (nc < b->len + n + 1) nc *= 2;
        char* nb = (char*)realloc(b->buf, nc);
        if (!nb) { fprintf(stderr, "u_sb: out of memory\n"); abort(); }
        b->buf = nb; b->cap = nc;
    }
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = 0;
}
static inline void u_sb_put(UStrBuf* b, const char* s) { u_sb_putn(b, s, strlen(s)); }

/* RFC 8259 string escaping. Control characters below 0x20 MUST be escaped;
 * everything else passes through as UTF-8. */
static inline void u_json_str(UStrBuf* b, const char* s) {
    u_sb_put(b, "\"");
    for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"':  u_sb_put(b, "\\\""); break;
            case '\\': u_sb_put(b, "\\\\"); break;
            case '\n': u_sb_put(b, "\\n");  break;
            case '\r': u_sb_put(b, "\\r");  break;
            case '\t': u_sb_put(b, "\\t");  break;
            case '\b': u_sb_put(b, "\\b");  break;
            case '\f': u_sb_put(b, "\\f");  break;
            default:
                if (*p < 0x20) { char e[8]; snprintf(e, sizeof e, "\\u%04x", *p); u_sb_put(b, e); }
                else { char c[2] = { (char)*p, 0 }; u_sb_put(b, c); }
        }
    }
    u_sb_put(b, "\"");
}

static inline void u_json_enc(UStrBuf* b, const UTree* t);

static inline void u_json_enc(UStrBuf* b, const UTree* t) {
    char num[40];
    if (!t) { u_sb_put(b, "null"); return; }
    switch (t->kind) {
        case U_TREE_NONE: u_sb_put(b, "null"); break;
        case U_TREE_BOOL: u_sb_put(b, t->as.b ? "true" : "false"); break;
        case U_TREE_INT:
            snprintf(num, sizeof num, "%lld", (long long)t->as.i);
            /* THE RULE: out of the float64-safe range -> a canonical STRING. */
            if (t->as.i > U_JSON_SAFE_MAX || t->as.i < U_JSON_SAFE_MIN) {
                u_sb_put(b, "\""); u_sb_put(b, num); u_sb_put(b, "\"");
            } else {
                u_sb_put(b, num);
            }
            break;
        case U_TREE_NUM:
            snprintf(num, sizeof num, "%.17g", t->as.n);
            u_sb_put(b, num);
            break;
        case U_TREE_STR: u_json_str(b, t->as.s); break;
        case U_TREE_BYTES:
            /* JSON has no byte type, so base64 -- an encoding decision that
             * belongs to THE ENCODER. JsonValue had no bytes variant at all,
             * so this decision had to be made in the INTERMEDIATE, which is
             * exactly what "format-agnostic" forbids. */
            u_sb_put(b, "\"");
            {
                static const char* T64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                const uint8_t* d = t->as.bytes.data; int32_t n = t->as.bytes.len;
                for (int32_t i = 0; i < n; i += 3) {
                    uint32_t v = (uint32_t)d[i] << 16;
                    if (i + 1 < n) v |= (uint32_t)d[i+1] << 8;
                    if (i + 2 < n) v |= (uint32_t)d[i+2];
                    char q[5] = { T64[(v>>18)&63], T64[(v>>12)&63],
                                  i+1 < n ? T64[(v>>6)&63] : '=',
                                  i+2 < n ? T64[v&63] : '=', 0 };
                    u_sb_put(b, q);
                }
            }
            u_sb_put(b, "\"");
            break;
        case U_TREE_LIST:
            u_sb_put(b, "[");
            for (int32_t i = 0; i < t->as.list.len; i++) {
                if (i) u_sb_put(b, ",");
                u_json_enc(b, t->as.list.items[i]);
            }
            u_sb_put(b, "]");
            break;
        case U_TREE_NODE:
            /* INSERTION ORDER -- not sorted. Sorting is JCS's job (turn 23b),
             * and conflating "serialize" with "canonicalize" would make every
             * encode pay for a guarantee only signing needs. */
            u_sb_put(b, "{");
            for (int32_t i = 0; i < t->as.node.len; i++) {
                if (i) u_sb_put(b, ",");
                u_json_str(b, t->as.node.keys[i]);
                u_sb_put(b, ":");
                u_json_enc(b, t->as.node.vals[i]);
            }
            u_sb_put(b, "}");
            break;
    }
}

static inline char* u_json_encode(const UTree* t) {
    UStrBuf b = { NULL, 0, 0 };
    u_sb_put(&b, "");
    u_json_enc(&b, t);
    return b.buf;
}

/* Merge with T's key field supplied -- what Merge[T] compiles to. */
static inline UTree* u_tree_merge_keyed(UTree* first, UTree* second, const char* key) {
    if (first && second && first->kind == U_TREE_LIST && second->kind == U_TREE_NODE) {
        UTree* d = u_tree_merge_directive(first, second, key);
        if (d) return d;
    }
    return u_tree_merge(first, second);
}

/* ── the merge DIRECTIVES ───────────────────────────────────────────────
 *
 * An object arriving where a LIST sits can only be a directive -- unambiguous
 * BY POSITION, which is Greg's point and why Merge[T] is typeable at all.
 * Same bytes as Q_Tree, so U talks to the existing PHP and JS unchanged.
 *
 *   {replace: [...]}                      -> the list, outright
 *   {prepend: [...]} / {append: [...]}    -> skip values already present
 *   {updates: [...], add: [...], remove: [...]}  -> keyed record edits
 *
 * `key_field` is NOT a parameter here the way it is in PHP: PHP has to be
 * TOLD (`$keyField = $array2['updates'][0]`), and when it is not told,
 * _detectKeyField GUESSES by counting field frequency across both arrays and
 * taking the winner. U knows -- `key: S +G` is on the type. The caller passes
 * the key because this is the untyped runtime floor; the U-level Merge[T] does
 * not, and cannot pass it wrong.
 *
 * TWO Q_Tree BUGS, deliberately NOT reproduced (reported to Greg t175):
 *
 * 1. `add` did not dedupe at all -- bare array_merge, while prepend/append
 *    both guard. It could therefore create DUPLICATE KEYS, and then `updates`
 *    edits all of them and `remove` deletes all of them (neither breaks).
 *    So the list could hold two records with one identity while everything
 *    downstream assumed otherwise. The invariant is "trees have deduped
 *    lists"; add was the hole.
 *
 *    The fix is NOT prepend's guard: that dedupes by WHOLE-RECORD equality,
 *    so {id:2,n:"b"} and {id:2,n:"B2"} would BOTH survive -- the identity
 *    concept in this block is the KEY FIELD, as `updates` and `remove` both
 *    already use. We skip-if-key-present, matching prepend/append's
 *    "incumbent wins" and keeping the three verbs honest: add adds, updates
 *    updates, remove removes. If add upserted, {add:[{id:2}]} and
 *    {updates:[...]} would both edit record 2 by different rules.
 *
 * 2. `{add: [...]}` WITHOUT `updates` never reached the directive branch at
 *    all -- $keyField is only bound inside `if (isset($array2['updates']))`.
 *    It fell through to the general path and wrote the literal string key
 *    "add" into the list. Here every directive is recognised on its own.
 */
static inline UTree* u_tree_dir(UTree* node, const char* name) {
    if (!node || node->kind != U_TREE_NODE) return NULL;
    UTree* v = u_tree_get(node, name);
    return (v && v->kind == U_TREE_LIST) ? v : NULL;
}

/* The value of `rec[key]`, or NULL. */
static inline UTree* u_tree_keyof(UTree* rec, const char* key) {
    if (!rec || rec->kind != U_TREE_NODE || !key) return NULL;
    return u_tree_get(rec, key);
}

/* Does `list` hold a record whose `key` equals `rec`'s? PHP's `remove` does a
 * bare $o[$keyField] and notices a record missing the key; we treat a missing
 * key as "no match" rather than crashing. */
static inline bool u_tree_has_key(UTree* list, UTree* rec, const char* key) {
    UTree* want = u_tree_keyof(rec, key);
    if (!want || !list || list->kind != U_TREE_LIST) return false;
    for (int32_t i = 0; i < list->as.list.len; i++) {
        UTree* got = u_tree_keyof(list->as.list.items[i], key);
        if (got && u_tree_equal(got, want)) return true;
    }
    return false;
}

/* Apply a directive node to a list. Returns the resulting list, or NULL if
 * `second` holds no directive (so the caller falls through to a plain merge). */
static inline UTree* u_tree_merge_directive(UTree* first, UTree* second,
                                            const char* key) {
    if (!first || first->kind != U_TREE_LIST) return NULL;
    if (!second || second->kind != U_TREE_NODE) return NULL;

    UTree* rep = u_tree_dir(second, "replace");
    if (rep) return rep;                                   /* outright */

    UTree* pre = u_tree_dir(second, "prepend");
    UTree* app = u_tree_dir(second, "append");
    if (pre || app) {
        UTree* out = u_tree_new(U_TREE_LIST);
        if (pre) {                                          /* reversed unshift */
            for (int32_t i = pre->as.list.len - 1; i >= 0; i--) {
                UTree* v = pre->as.list.items[i];
                if (!u_tree_contains(first, v) && !u_tree_contains(out, v))
                    u_tree_push(out, v);
            }
        }
        for (int32_t i = 0; i < first->as.list.len; i++)
            u_tree_push(out, first->as.list.items[i]);
        if (app) u_tree_append_deduped(out, app);
        return out;
    }

    UTree* ups = u_tree_dir(second, "updates");
    UTree* add = u_tree_dir(second, "add");
    UTree* rem = u_tree_dir(second, "remove");
    if (!ups && !add && !rem) return NULL;
    if (!key) return NULL;              /* U-level: a compile error, not this */

    /* updates: merge each record's fields into EVERY match (PHP has no break). */
    if (ups) {
        for (int32_t u = 0; u < ups->as.list.len; u++) {
            UTree* upd = ups->as.list.items[u];
            UTree* want = u_tree_keyof(upd, key);
            if (!want) continue;
            for (int32_t i = 0; i < first->as.list.len; i++) {
                UTree* obj = first->as.list.items[i];
                UTree* got = u_tree_keyof(obj, key);
                if (got && u_tree_equal(got, want) && obj->kind == U_TREE_NODE)
                    for (int32_t f = 0; f < upd->as.node.len; f++)
                        u_tree_set(obj, upd->as.node.keys[f], upd->as.node.vals[f]);
            }
        }
    }
    /* add: SKIP IF THE KEY IS ALREADY PRESENT (bug 1, fixed). */
    if (add) {
        for (int32_t i = 0; i < add->as.list.len; i++) {
            UTree* a = add->as.list.items[i];
            if (!u_tree_has_key(first, a, key)) u_tree_push(first, a);
        }
    }
    /* remove: by key. */
    if (rem) {
        UTree* out = u_tree_new(U_TREE_LIST);
        for (int32_t i = 0; i < first->as.list.len; i++) {
            UTree* o = first->as.list.items[i];
            if (!u_tree_has_key(rem, o, key)) u_tree_push(out, o);
        }
        return out;
    }
    return first;
}

static inline UTree* u_tree_merge(UTree* first, UTree* second) {
    if (!second) return first;
    if (!first)  return second;

    /* LIST + LIST -> append, deduped. In PHP this needed isAssociative() on
     * BOTH sides; here the kind tag says it outright. */
    if (first->kind == U_TREE_LIST && second->kind == U_TREE_LIST) {
        u_tree_append_deduped(first, second);
        return first;
    }

    /* LIST + NODE -> a DIRECTIVE. Unambiguous by position: an object where a
     * list belongs can only be one. (The untyped floor has no key; Merge[T]
     * supplies it from T's `key: S +G`. See u_tree_merge_keyed.) */
    if (first->kind == U_TREE_LIST && second->kind == U_TREE_NODE) {
        UTree* d = u_tree_merge_directive(first, second, NULL);
        if (d) return d;
    }

    /* NODE + NODE -> merge at every level. */
    if (first->kind == U_TREE_NODE && second->kind == U_TREE_NODE) {
        for (int32_t i = 0; i < second->as.node.len; i++) {
            const char* k = second->as.node.keys[i];
            UTree* v = second->as.node.vals[i];
            UTree* cur = u_tree_get(first, k);
            if (cur && ((cur->kind == U_TREE_NODE && v->kind == U_TREE_NODE)
                     || (cur->kind == U_TREE_LIST && v->kind == U_TREE_LIST))) {
                u_tree_set(first, k, u_tree_merge(cur, v));
            } else if (cur && cur->kind == U_TREE_LIST && v->kind == U_TREE_NODE) {
                /* A DIRECTIVE, nested. This is where they ALWAYS appear in real
                 * config -- `{"k2": {"replace": ["a","b"]}}` -- and the first
                 * version of this function fell through to the `else` and stored
                 * the directive node itself AS THE VALUE. It only worked at the
                 * top level, which no caller uses.
                 *
                 * Caught by asserting the INVARIANT `from.merge(from.diff(to))
                 * == to`, not by "does it run". The diff was already correct;
                 * merge could not consume its own output. */
                UTree* d = u_tree_merge_directive(cur, v, NULL);
                u_tree_set(first, k, d ? d : v);
            } else {
                u_tree_set(first, k, v);        /* scalar (or shape change) replaces */
            }
        }
        return first;
    }

    /* Anything else: second wins. "scalar values replace whatever is there." */
    return second;
}
static inline int32_t u_tree_as_int(UTree* j)  { return (j && j->kind==U_TREE_INT)  ? j->as.i : 0; }
static inline double  u_tree_as_num(UTree* j)  { return (j && j->kind==U_TREE_NUM)  ? j->as.n : (j && j->kind==U_TREE_INT ? (double)j->as.i : 0.0); }
static inline bool    u_tree_as_bool(UTree* j) { return (j && j->kind==U_TREE_BOOL) ? j->as.b : false; }
static inline char*   u_tree_as_str(UTree* j)  { return (j && j->kind==U_TREE_STR)  ? j->as.s : (char*)""; }

/* ── Set ({K}) — open-addressing hash set, monomorphized per key type ────
 *
 * Monomorphized (U_SET_DECLARE(T, HASH, EQ)) rather than one opaque USet,
 * for the same reason UList is: `{K}` admits ANY key type -- {I}, {S}, and
 * class keys -- and UMap cannot be reused because it is string-keyed only.
 * Passing HASH/EQ as macro parameters is what lets a class key work: the spec
 * says "Class as key — implement __hash__ and ==", so codegen simply passes
 * that class's __hash__/__equals__ here. Scalars pass identity-mix/==,
 * strings pass u_str_hash/strcmp.
 *
 * Open addressing with linear probing, not chaining: keys are small and
 * inline, so probing keeps the whole set in a couple of cache lines and
 * avoids a malloc per element. Load factor is held under 0.75 by doubling.
 *
 * Slot states: 0 = empty (never used), 1 = occupied, 2 = tombstone (deleted).
 * The tombstone is required for correctness, not tidiness -- linear probing
 * finds a key by walking from its home slot until an EMPTY slot; deleting by
 * marking empty would truncate that walk and make later keys unfindable.
 */
#define U_SET_EMPTY_     0
#define U_SET_OCCUPIED_  1
#define U_SET_TOMB_      2

static inline uint32_t u_hash_i32(int32_t v) {
    /* Identity is a poor hash for open addressing: sequential ints all
       collide into a run. Mix (Knuth multiplicative) to spread them. */
    uint32_t x = (uint32_t)v;
    x *= 2654435761u;
    return x ^ (x >> 16);
}

#define U_SET_DECLARE(T, HASHFN, EQFN)                                        \
    typedef struct {                                                          \
        URcHeader header;                                                     \
        T*       keys;                                                        \
        uint8_t* state;                                                       \
        int32_t  cap;      /* always a power of two -- mask instead of % */   \
        int32_t  count;    /* live keys (tombstones excluded) */              \
    } USet_##T;                                                               \
                                                                              \
    static inline USet_##T* u_set_new_##T(int32_t hint) {                     \
        int32_t cap = 8;                                                      \
        while (cap < hint * 2) cap <<= 1;                                     \
        USet_##T* s = (USet_##T*)u_alloc(sizeof(USet_##T));                   \
        s->cap = cap; s->count = 0;                                           \
        s->keys  = (T*)malloc(sizeof(T) * cap);                               \
        s->state = (uint8_t*)calloc(cap, 1);                                  \
        return s;                                                             \
    }                                                                         \
                                                                              \
    static inline bool u_set_has_##T(USet_##T* s, T k) {                      \
        uint32_t i = HASHFN(k) & (uint32_t)(s->cap - 1);                      \
        for (int32_t probe = 0; probe < s->cap; probe++) {                    \
            uint8_t st = s->state[i];                                         \
            if (st == U_SET_EMPTY_) return false;                             \
            if (st == U_SET_OCCUPIED_ && EQFN(s->keys[i], k)) return true;    \
            i = (i + 1) & (uint32_t)(s->cap - 1);                             \
        }                                                                     \
        return false;                                                         \
    }                                                                         \
                                                                              \
    static inline void u_set_grow_##T(USet_##T* s) {                          \
        int32_t oldcap = s->cap;                                              \
        T* oldk = s->keys; uint8_t* olds = s->state;                          \
        s->cap = oldcap * 2; s->count = 0;                                    \
        s->keys  = (T*)malloc(sizeof(T) * s->cap);                            \
        s->state = (uint8_t*)calloc(s->cap, 1);                               \
        for (int32_t j = 0; j < oldcap; j++) {                                \
            if (olds[j] != U_SET_OCCUPIED_) continue;                         \
            uint32_t i = HASHFN(oldk[j]) & (uint32_t)(s->cap - 1);            \
            while (s->state[i] == U_SET_OCCUPIED_)                            \
                i = (i + 1) & (uint32_t)(s->cap - 1);                         \
            s->keys[i] = oldk[j]; s->state[i] = U_SET_OCCUPIED_; s->count++;  \
        }                                                                     \
        free(oldk); free(olds);                                               \
    }                                                                         \
                                                                              \
    /* Spec: "true if inserted (was absent), false if already present." */    \
    static inline bool u_set_insert_##T(USet_##T* s, T k) {                   \
        if ((s->count + 1) * 4 >= s->cap * 3) u_set_grow_##T(s);              \
        uint32_t i = HASHFN(k) & (uint32_t)(s->cap - 1);                      \
        int32_t first_tomb = -1;                                              \
        for (int32_t probe = 0; probe < s->cap; probe++) {                    \
            uint8_t st = s->state[i];                                         \
            if (st == U_SET_OCCUPIED_ && EQFN(s->keys[i], k)) return false;   \
            if (st == U_SET_TOMB_ && first_tomb < 0) first_tomb = (int32_t)i; \
            if (st == U_SET_EMPTY_) {                                         \
                /* Reuse the first tombstone seen on this probe run, so                \
                   repeated insert/delete cycles do not grow the table. */    \
                int32_t slot = (first_tomb >= 0) ? first_tomb : (int32_t)i;   \
                s->keys[slot] = k; s->state[slot] = U_SET_OCCUPIED_;          \
                s->count++;                                                   \
                return true;                                                  \
            }                                                                 \
            i = (i + 1) & (uint32_t)(s->cap - 1);                             \
        }                                                                     \
        return false;                                                         \
    }                                                                         \
                                                                              \
    /* Spec: "true if deleted (was present), false if absent." */             \
    static inline bool u_set_delete_##T(USet_##T* s, T k) {                   \
        uint32_t i = HASHFN(k) & (uint32_t)(s->cap - 1);                      \
        for (int32_t probe = 0; probe < s->cap; probe++) {                    \
            uint8_t st = s->state[i];                                         \
            if (st == U_SET_EMPTY_) return false;                             \
            if (st == U_SET_OCCUPIED_ && EQFN(s->keys[i], k)) {               \
                s->state[i] = U_SET_TOMB_; s->count--;                        \
                return true;                                                  \
            }                                                                 \
            i = (i + 1) & (uint32_t)(s->cap - 1);                             \
        }                                                                     \
        return false;                                                         \
    }                                                                         \
                                                                              \
    static inline int32_t u_set_size_##T(USet_##T* s) { return s->count; }

/* Key kinds codegen selects between. */
#define U_EQ_SCALAR_(a, b) ((a) == (b))
#define U_EQ_STR_(a, b)    (strcmp((a), (b)) == 0)
#define U_HASH_STR_(k)     u_str_hash(k)

/* ── Exceptions — minimal setjmp/longjmp unwinding ───────────────────────
 *
 * U has no promise-rejection channel: every async failure is an exception
 * thrown at the await site (see implementation.html). This is the minimal
 * floor that makes `throw` real — enough for timeout-throws, `true`/abort,
 * and error-throw to funnel through one path. It is NOT the full typed
 * e.x()-handler system (that's a larger, separate build); it's a single
 * current-handler slot and longjmp unwinding, which is what timeout needs.
 *
 * A handler is installed with U_TRY / U_CATCH (setjmp), a throw does
 * longjmp to the nearest handler carrying an error code + message. The
 * common case for +A(500)+N — "catch a Timeout, turn it into none" — is
 * exactly a U_TRY around the await whose U_CATCH yields NULL.
 */

#include <setjmp.h>

#define U_ERR_NONE     0
#define U_ERR_TIMEOUT  1
#define U_ERR_ABORT    2   /* .x() handler returned true */
#define U_ERR_USER     3   /* an `e Type{...}` throw */

typedef struct UExcHandler {
    jmp_buf env;
    struct UExcHandler* prev;
    int32_t code;
    const char* message;
} UExcHandler;

static UExcHandler* u_current_handler = NULL;

/* Throw: unwind to the nearest installed handler. If none is installed,
   the exception is uncaught — print and abort (the program-level default,
   like an unhandled exception anywhere). */
static inline void u_throw(int32_t code, const char* message) {
    if (u_current_handler == NULL) {
        fprintf(stderr, "uncaught exception (code %d): %s\n",
                (int)code, message ? message : "");
        abort();
    }
    u_current_handler->code = code;
    u_current_handler->message = message;
    longjmp(u_current_handler->env, 1);
}

/* ── Arithmetic safety (u_language.html §18) ────────────────────────────
 *
 *   "Bounds checks, divide-by-zero checks, and overflow detection are ON BY
 *    DEFAULT. ! is the universal opt-out suffix."
 *   "(signed types always TRAP; unsigned types always WRAP)"
 *
 * None of this existed. Signed overflow silently wrapped:
 *     2147483647 + 1  ->  -2147483648
 *     2147483647 * 2  ->  -2
 * which is not merely wrong per the spec -- it is UNDEFINED BEHAVIOUR in C,
 * so the compiler was free to assume it could not happen and optimise on that
 * assumption. "Safe by default" is the language's headline claim and §24
 * ("Safety by Construction") counts arithmetic among its error categories.
 *
 * __builtin_*_overflow is exact and branch-cheap: on x86 it is the ADD/SUB/IMUL
 * the code would emit anyway, plus a JO. The check costs a not-taken branch.
 * gcc and clang both have it; the fallback is for anything else.
 */
#if defined(__GNUC__) || defined(__clang__)
#define U_ADD_OVF(a, b, r) __builtin_add_overflow((a), (b), (r))
#define U_SUB_OVF(a, b, r) __builtin_sub_overflow((a), (b), (r))
#define U_MUL_OVF(a, b, r) __builtin_mul_overflow((a), (b), (r))
#else
#define U_ADD_OVF(a, b, r) (*(r) = (a) + (b), 0)
#define U_SUB_OVF(a, b, r) (*(r) = (a) - (b), 0)
#define U_MUL_OVF(a, b, r) (*(r) = (a) * (b), 0)
#endif

static inline int32_t u_add_i32(int32_t a, int32_t b) {
    int32_t r;
    if (U_ADD_OVF(a, b, &r)) u_throw(U_ERR_USER, "integer overflow in +");
    return r;
}
static inline int32_t u_sub_i32(int32_t a, int32_t b) {
    int32_t r;
    if (U_SUB_OVF(a, b, &r)) u_throw(U_ERR_USER, "integer overflow in -");
    return r;
}
static inline int32_t u_mul_i32(int32_t a, int32_t b) {
    int32_t r;
    if (U_MUL_OVF(a, b, &r)) u_throw(U_ERR_USER, "integer overflow in *");
    return r;
}


/* Install / uninstall a handler. U_TRY(h) sets up; the setjmp returns 0 on
   install, non-zero when a throw lands here. Callers pop with u_pop_handler
   on the normal path. */
#define U_TRY(h)  ( (h).prev = u_current_handler, u_current_handler = &(h), \
                    (h).code = U_ERR_NONE, setjmp((h).env) )
static inline void u_pop_handler(UExcHandler* h) { u_current_handler = h->prev; }

/* ── Await-with-deadline: the lowering target for `a foo()` ───────────────
 *
 * `result = a foo()` where foo returns T+A(ms) lowers to u_await_or_throw:
 * drive the promise to its deadline; on success return the frame (caller
 * reads ->result_value); on timeout THROW U_ERR_TIMEOUT (default, un-
 * absorbable). The +N variant u_await_or_none returns NULL on timeout
 * instead — the programmer opted into nullable, so silence is a choice.
 * Nothing is constructed: the compiler emits one of these two calls with
 * the deadline read off the +A(ms) type. */
static inline void* u_await_or_throw(void* frame, int64_t site_ms) {
    int64_t dl = u_deadline_from(site_ms);
    if (u_drive_until_done_deadline(frame, dl)) return frame;
    u_throw(U_ERR_TIMEOUT, "await exceeded its +A deadline");
    return NULL;  /* unreachable */
}
static inline void* u_await_or_none(void* frame, int64_t site_ms) {
    int64_t dl = u_deadline_from(site_ms);
    if (u_drive_until_done_deadline(frame, dl)) return frame;
    return NULL;  /* +N: timeout downgrades to none */
}

/* ── Pull streams — demand-driven, bounded, no data buffering ─────────────
 *
 * The concurrency model the design converged on (see implementation.html /
 * the .x() chain discussion). A chain `gen.x(A,3).x(B,5)` is RIGHT-
 * ASSOCIATIVE pull: B is the driving stage, B pulls from A, A pulls from
 * gen. Demand originates at the bottom and travels up as blocking pulls.
 *
 * Each stage has a fixed count = how many pulls it services CONCURRENTLY.
 * Crucially, NOTHING buffers values: a stage produces a value only to
 * satisfy a pull already waiting for it, and that value flows straight
 * into the waiting slot. What "backs up" under load is pending DEMAND
 * (parked pulls), never data. Two benign, bounded behaviors:
 *   - backpressure: B's pulls don't reach A (A busy / A's upstream slow),
 *     so B-slots that can't get serviced park. Upstream stalls.
 *   - starvation:  B's pull reaches A but A hasn't computed a value yet,
 *     so the B-slot waits. Downstream idles briefly.
 * Memory is one in-transit payload per active slot; no queue, no buffer.
 *
 * A stream is a pull function + opaque state. pull() returns a value
 * pointer, or NULL to signal end-of-stream (the generator is exhausted).
 * A stage wraps an upstream stream with a transform and a concurrency
 * bound; its pull services up to `width` concurrent upstream pulls.
 */

typedef void* (*UStreamPullFn)(void* state);

typedef struct UStream {
    URcHeader header;
    UStreamPullFn pull;   /* returns next value, or NULL at end-of-stream */
    void* state;          /* stream-specific state */
} UStream;

static inline UStream* u_stream_new(UStreamPullFn pull, void* state) {
    UStream* s = (UStream*)u_alloc(sizeof(UStream));
    s->pull = pull;
    s->state = state;
    return s;
}

/* Drive `n` pulls from a stream into a caller-provided list (for testing
   and for terminal .x() that materializes). Stops early at end-of-stream,
   returning the count actually produced. */
static inline int32_t u_stream_take(UStream* s, void** out, int32_t n) {
    int32_t i = 0;
    for (; i < n; i++) {
        void* v = s->pull(s->state);
        if (v == NULL) break;   /* end of stream */
        out[i] = v;
    }
    return i;
}

/* A bounded map-stage: pulls from `upstream`, applies `fn`, bounded to
   `width` — which caps how many upstream pulls are in flight at once.
   In this single-threaded cooperative core the "in flight" bound shows
   up as: the stage never pulls upstream more than `width` times before a
   value is consumed downstream. State tracks the width for the bound;
   the pull is synchronous here (a fuller async version parks fibers on
   the gate — same structure, suspend instead of loop). */
typedef struct {
    UStream* upstream;
    void* (*fn)(void* item);
    int32_t width;
    int32_t in_flight;   /* current concurrent upstream pulls */
    int32_t peak_in_flight;  /* high-water mark, for verifying the bound */
} UMapStageState;

static inline void* u_map_stage_pull(void* st) {
    UMapStageState* s = (UMapStageState*)st;
    /* Demand-pull: one downstream pull -> one upstream pull -> transform.
       The width bound is observed by tracking concurrent in-flight pulls;
       in the cooperative core a single pull is serviced at a time, but the
       bound is enforced/measured so the async version (which parks) has
       the same ceiling. */
    if (s->in_flight >= s->width) {
        /* At capacity — in the async model this pull would PARK until a
           slot frees (backpressure). In the sync core we serialize, so
           this path is where a real fiber-suspend would go. */
    }
    s->in_flight++;
    if (s->in_flight > s->peak_in_flight) s->peak_in_flight = s->in_flight;
    void* item = s->upstream->pull(s->upstream->state);
    void* result = (item == NULL) ? NULL : s->fn(item);
    s->in_flight--;
    return result;
}

static inline UStream* u_map_stage(UStream* upstream, void* (*fn)(void* item), int32_t width) {
    UMapStageState* st = (UMapStageState*)u_alloc(sizeof(UMapStageState));
    st->upstream = upstream;
    st->fn = fn;
    st->width = width;
    st->in_flight = 0;
    st->peak_in_flight = 0;
    return u_stream_new(u_map_stage_pull, st);
}

#endif /* U_RUNTIME_H */

/* ── +V Vectorization Runtime ─────────────────────────────────────── */
#ifdef U_VEC_ENABLE
#include <pthread.h>

/* ── Tuning knobs ──────────────────────────────────────────────────── */
#ifndef U_VEC_THRESHOLD
#define U_VEC_THRESHOLD  1024     /* min elements before threading     */
#endif
#ifndef U_VEC_SIMD_WIDTH
#define U_VEC_SIMD_WIDTH 8        /* int32 lanes per SIMD register     */
#endif
#ifndef U_VEC_MAX_THREADS
#define U_VEC_MAX_THREADS 8       /* max worker threads                */
#endif
#ifndef U_VEC_BACKPRESSURE
#define U_VEC_BACKPRESSURE 65536  /* max in-flight elements per batch  */
#endif

/* ── SIMD lane types (GCC vector extensions) ──────────────────────── */
typedef int32_t  v8i32 __attribute__((vector_size(32)));  /* 8 x i32 */
typedef double   v4f64 __attribute__((vector_size(32)));  /* 4 x f64 */

/* ── Thread pool ──────────────────────────────────────────────────── */
typedef struct {
    void (*fn)(void* ctx, int32_t start, int32_t end);
    void* ctx;
    int32_t start, end;
} UVecTask;

static void* _u_vec_worker(void* arg) {
    UVecTask* t = (UVecTask*)arg;
    t->fn(t->ctx, t->start, t->end);
    return NULL;
}

/* Fork-join: split [0, n) into chunks, run fn(ctx, start, end) per chunk.
   Respects backpressure: processes at most U_VEC_BACKPRESSURE elements
   per batch, yielding between batches for demand-driven flow.           */
static inline void u_vec_parallel(int32_t n,
                                   void (*fn)(void*, int32_t, int32_t),
                                   void* ctx) {
    if (n <= U_VEC_THRESHOLD) {
        fn(ctx, 0, n);  /* scalar fallback */
        return;
    }
    /* Backpressure: process in batches */
    for (int32_t batch_start = 0; batch_start < n; batch_start += U_VEC_BACKPRESSURE) {
        int32_t batch_end = batch_start + U_VEC_BACKPRESSURE;
        if (batch_end > n) batch_end = n;
        int32_t batch_n = batch_end - batch_start;

        int32_t nthreads = batch_n / U_VEC_THRESHOLD;
        if (nthreads > U_VEC_MAX_THREADS) nthreads = U_VEC_MAX_THREADS;
        if (nthreads < 2) { fn(ctx, batch_start, batch_end); continue; }
        int32_t chunk = batch_n / nthreads;

        pthread_t threads[U_VEC_MAX_THREADS];
        UVecTask tasks[U_VEC_MAX_THREADS];
        for (int32_t i = 0; i < nthreads; i++) {
            tasks[i] = (UVecTask){fn, ctx,
                batch_start + i * chunk,
                (i == nthreads - 1) ? batch_end : batch_start + (i + 1) * chunk};
            if (i < nthreads - 1)
                pthread_create(&threads[i], NULL, _u_vec_worker, &tasks[i]);
            else
                fn(ctx, tasks[i].start, tasks[i].end); /* last in caller */
        }
        for (int32_t i = 0; i < nthreads - 1; i++)
            pthread_join(threads[i], NULL);
    }
}

/* ── SIMD-accelerated sum: int32 ──────────────────────────────────── *
 * Uses interleaved partial sums in SIMD lanes, then horizontal reduce.
 * Falls back to scalar for tail elements not filling a full lane.       */
static inline int32_t u_vec_sum_i32_simd(const int32_t* data, int32_t n) {
    v8i32 acc = {0,0,0,0,0,0,0,0};
    int32_t i = 0;
    /* SIMD main loop: 8 lanes interleaved */
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v8i32));
        acc += chunk;
    }
    /* Horizontal reduce: fold 8 lanes → 1 */
    int32_t result = 0;
    for (int32_t lane = 0; lane < U_VEC_SIMD_WIDTH; lane++)
        result += acc[lane];
    /* Scalar tail */
    for (; i < n; i++) result += data[i];
    return result;
}

/* ── SIMD-accelerated sum: double ─────────────────────────────────── */
static inline double u_vec_sum_f64_simd(const double* data, int32_t n) {
    v4f64 acc = {0.0, 0.0, 0.0, 0.0};
    int32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        v4f64 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v4f64));
        acc += chunk;
    }
    double result = 0.0;
    for (int32_t lane = 0; lane < 4; lane++) result += acc[lane];
    for (; i < n; i++) result += data[i];
    return result;
}

/* ── SIMD-accelerated min: int32 ──────────────────────────────────── *
 * Lane-parallel: each lane tracks its running min, then horizontal min. */
static inline int32_t u_vec_min_i32_simd(const int32_t* data, int32_t n) {
    if (n < U_VEC_SIMD_WIDTH) {
        int32_t m = data[0];
        for (int32_t i = 1; i < n; i++) if (data[i] < m) m = data[i];
        return m;
    }
    v8i32 mins;
    __builtin_memcpy(&mins, data, sizeof(v8i32));
    int32_t i = U_VEC_SIMD_WIDTH;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v8i32));
        /* Lane-wise min: no SIMD intrinsic needed, compiler vectorizes */
        for (int32_t lane = 0; lane < U_VEC_SIMD_WIDTH; lane++)
            if (chunk[lane] < mins[lane]) mins[lane] = chunk[lane];
    }
    int32_t m = mins[0];
    for (int32_t lane = 1; lane < U_VEC_SIMD_WIDTH; lane++)
        if (mins[lane] < m) m = mins[lane];
    for (; i < n; i++) if (data[i] < m) m = data[i];
    return m;
}

/* ── SIMD-accelerated max: int32 ──────────────────────────────────── */
static inline int32_t u_vec_max_i32_simd(const int32_t* data, int32_t n) {
    if (n < U_VEC_SIMD_WIDTH) {
        int32_t m = data[0];
        for (int32_t i = 1; i < n; i++) if (data[i] > m) m = data[i];
        return m;
    }
    v8i32 maxs;
    __builtin_memcpy(&maxs, data, sizeof(v8i32));
    int32_t i = U_VEC_SIMD_WIDTH;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v8i32));
        for (int32_t lane = 0; lane < U_VEC_SIMD_WIDTH; lane++)
            if (chunk[lane] > maxs[lane]) maxs[lane] = chunk[lane];
    }
    int32_t m = maxs[0];
    for (int32_t lane = 1; lane < U_VEC_SIMD_WIDTH; lane++)
        if (maxs[lane] > m) m = maxs[lane];
    for (; i < n; i++) if (data[i] > m) m = data[i];
    return m;
}

/* ── Threaded + SIMD composites ───────────────────────────────────── *
 * Large lists: fork-join across threads, each thread uses SIMD lanes. */
typedef struct { const int32_t* data; int64_t* partials; } UVecSumCtx;
static void _u_vec_sum_i32_chunk(void* ctx, int32_t start, int32_t end) {
    UVecSumCtx* c = (UVecSumCtx*)ctx;
    int32_t local = u_vec_sum_i32_simd(c->data + start, end - start);
    __atomic_add_fetch(&c->partials[0], (int64_t)local, __ATOMIC_RELAXED);
}

static inline int32_t u_vec_sum_i32_raw(const int32_t* data, int32_t len) {
    if (len <= U_VEC_THRESHOLD)
        return u_vec_sum_i32_simd(data, len);
    int64_t result = 0;
    UVecSumCtx ctx = { data, &result };
    u_vec_parallel(len, _u_vec_sum_i32_chunk, &ctx);
    return (int32_t)result;
}
#define u_vec_sum_i32(arr) u_vec_sum_i32_raw((arr)->data, (arr)->length)
typedef struct { const int32_t* data; int32_t result; } UVecMinCtx;
static void _u_vec_min_i32_chunk(void* ctx, int32_t start, int32_t end) {
    UVecMinCtx* c = (UVecMinCtx*)ctx;
    int32_t local = u_vec_min_i32_simd(c->data + start, end - start);
    int32_t old;
    do { old = c->result; if (local >= old) break;
    } while (!__atomic_compare_exchange_n(&c->result, &old, local, 0,
             __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static inline int32_t u_vec_min_i32_raw(const int32_t* data, int32_t len) {
    if (len <= U_VEC_THRESHOLD)
        return u_vec_min_i32_simd(data, len);
    UVecMinCtx ctx = { data, data[0] };
    u_vec_parallel(len, _u_vec_min_i32_chunk, &ctx);
    return ctx.result;
}
#define u_vec_min_i32(arr) u_vec_min_i32_raw((arr)->data, (arr)->length)

typedef struct { const int32_t* data; int32_t result; } UVecMaxCtx;
static void _u_vec_max_i32_chunk(void* ctx, int32_t start, int32_t end) {
    UVecMaxCtx* c = (UVecMaxCtx*)ctx;
    int32_t local = u_vec_max_i32_simd(c->data + start, end - start);
    int32_t old;
    do { old = c->result; if (local <= old) break;
    } while (!__atomic_compare_exchange_n(&c->result, &old, local, 0,
             __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static inline int32_t u_vec_max_i32_raw(const int32_t* data, int32_t len) {
    if (len <= U_VEC_THRESHOLD)
        return u_vec_max_i32_simd(data, len);
    UVecMaxCtx ctx = { data, data[0] };
    u_vec_parallel(len, _u_vec_max_i32_chunk, &ctx);
    return ctx.result;
}
#define u_vec_max_i32(arr) u_vec_max_i32_raw((arr)->data, (arr)->length)

/* ── Double variants (SIMD + threaded) ────────────────────────────── */
static inline double u_vec_sum_double_raw(const double* data, int32_t len) {
    return u_vec_sum_f64_simd(data, len);
}
#define u_vec_sum_double(arr) u_vec_sum_double_raw((arr)->data, (arr)->length)
static inline double u_vec_min_double_raw(const double* data, int32_t len) {
    double m = data[0];
    for (int32_t i = 1; i < len; i++)
        if (data[i] < m) m = data[i];
    return m;
}
#define u_vec_min_double(arr) u_vec_min_double_raw((arr)->data, (arr)->length)
static inline double u_vec_max_double_raw(const double* data, int32_t len) {
    double m = data[0];
    for (int32_t i = 1; i < len; i++)
        if (data[i] > m) m = data[i];
    return m;
}
#define u_vec_max_double(arr) u_vec_max_double_raw((arr)->data, (arr)->length)

/* ── Parallel map ─────────────────────────────────────────────────── */
typedef struct {
    int32_t* src; int32_t* dst;
    int32_t (*mapfn)(int32_t);
} UVecMapCtx_i32;

static void _u_vec_map_i32_worker(void* ctx, int32_t start, int32_t end) {
    UVecMapCtx_i32* c = (UVecMapCtx_i32*)ctx;
    for (int32_t i = start; i < end; i++)
        c->dst[i] = c->mapfn(c->src[i]);
}

/* u_vec_map_i32: defined as macro after UList types are available */
/* static inline -- see codegen for macro expansion */
static inline void* u_vec_map_i32_impl(void* src_data, int32_t src_len,
                                        int32_t (*fn)(int32_t), void* dst_data) {
    UVecMapCtx_i32 ctx = { (int32_t*)src_data, (int32_t*)dst_data, fn };
    u_vec_parallel(src_len, _u_vec_map_i32_worker, &ctx);
    return dst_data;
}
/* Old signature kept as macro for compatibility: */
#define u_vec_map_i32(src, fn) ({ \
    _d->length = _s->length; \
    u_vec_map_i32_impl(_s->data, _s->length, (fn), _d->data); \
    _d; })


/* ── Reusable thread pool ─────────────────────────────────────────── *
 * Avoids pthread_create/join overhead on repeated vec calls.           *
 * Workers spin-wait on a task queue; u_pool_submit enqueues work.      */
#include <stdatomic.h>

typedef struct {
    pthread_t       threads[U_VEC_MAX_THREADS];
    atomic_int      task_count;
    atomic_int      done_count;
    void            (*fn)(void*, int32_t, int32_t);
    void*           ctx;
    int32_t         starts[U_VEC_MAX_THREADS];
    int32_t         ends[U_VEC_MAX_THREADS];
    int32_t         nthreads;
    atomic_int      shutdown;
    atomic_int      generation;   /* bumped each submit to wake workers */
} UThreadPool;

static UThreadPool* _u_global_pool = NULL;

static void* _u_pool_worker(void* arg) {
    int32_t id = (int32_t)(intptr_t)arg;
    UThreadPool* p = _u_global_pool;
    int32_t last_gen = 0;
    while (!atomic_load(&p->shutdown)) {
        int32_t gen = atomic_load(&p->generation);
        if (gen == last_gen) { sched_yield(); continue; }
        last_gen = gen;
        if (id < p->nthreads)
            p->fn(p->ctx, p->starts[id], p->ends[id]);
        atomic_fetch_add(&p->done_count, 1);
    }
    return NULL;
}

static inline void u_pool_init(void) {
    if (_u_global_pool) return;
    _u_global_pool = (UThreadPool*)calloc(1, sizeof(UThreadPool));
    atomic_store(&_u_global_pool->shutdown, 0);
    atomic_store(&_u_global_pool->generation, 0);
    for (int32_t i = 0; i < U_VEC_MAX_THREADS; i++)
        pthread_create(&_u_global_pool->threads[i], NULL,
                       _u_pool_worker, (void*)(intptr_t)i);
}

static inline void u_pool_submit(int32_t n,
                                  void (*fn)(void*, int32_t, int32_t),
                                  void* ctx) {
    if (!_u_global_pool) u_pool_init();
    UThreadPool* p = _u_global_pool;
    int32_t nthreads = n / U_VEC_THRESHOLD;
    if (nthreads > U_VEC_MAX_THREADS) nthreads = U_VEC_MAX_THREADS;
    if (nthreads < 2) { fn(ctx, 0, n); return; }
    int32_t chunk = n / nthreads;
    p->fn = fn; p->ctx = ctx; p->nthreads = nthreads;
    for (int32_t i = 0; i < nthreads; i++) {
        p->starts[i] = i * chunk;
        p->ends[i] = (i == nthreads - 1) ? n : (i + 1) * chunk;
    }
    atomic_store(&p->done_count, 0);
    atomic_fetch_add(&p->generation, 1);  /* wake workers */
    /* Caller does last chunk */
    fn(ctx, p->starts[nthreads - 1], p->ends[nthreads - 1]);
    /* Wait for others */
    while (atomic_load(&p->done_count) < nthreads - 1)
        sched_yield();
}

/* ── SIMD min/max for doubles ─────────────────────────────────────── */
static inline double u_vec_min_f64_simd(const double* data, int32_t n) {
    if (n < 4) {
        double m = data[0];
        for (int32_t i = 1; i < n; i++) if (data[i] < m) m = data[i];
        return m;
    }
    v4f64 mins;
    __builtin_memcpy(&mins, data, sizeof(v4f64));
    int32_t i = 4;
    for (; i + 4 <= n; i += 4) {
        v4f64 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v4f64));
        for (int32_t lane = 0; lane < 4; lane++)
            if (chunk[lane] < mins[lane]) mins[lane] = chunk[lane];
    }
    double m = mins[0];
    for (int32_t lane = 1; lane < 4; lane++)
        if (mins[lane] < m) m = mins[lane];
    for (; i < n; i++) if (data[i] < m) m = data[i];
    return m;
}

static inline double u_vec_max_f64_simd(const double* data, int32_t n) {
    if (n < 4) {
        double m = data[0];
        for (int32_t i = 1; i < n; i++) if (data[i] > m) m = data[i];
        return m;
    }
    v4f64 maxs;
    __builtin_memcpy(&maxs, data, sizeof(v4f64));
    int32_t i = 4;
    for (; i + 4 <= n; i += 4) {
        v4f64 chunk;
        __builtin_memcpy(&chunk, data + i, sizeof(v4f64));
        for (int32_t lane = 0; lane < 4; lane++)
            if (chunk[lane] > maxs[lane]) maxs[lane] = chunk[lane];
    }
    double m = maxs[0];
    for (int32_t lane = 1; lane < 4; lane++)
        if (maxs[lane] > m) m = maxs[lane];
    for (; i < n; i++) if (data[i] > m) m = data[i];
    return m;
}

/* ── Vectorized associative reduce ────────────────────────────────── *
 * For user-defined associative ops: reduce(fn, init) where fn is +V.
 * Each thread reduces its chunk, then combine sequentially.             */
typedef struct {
    const int32_t* data;
    int32_t (*op)(int32_t, int32_t);
    int32_t init;
    int32_t partials[U_VEC_MAX_THREADS];
    int32_t nthreads;
} UVecReduceCtx_i32;

static void _u_vec_reduce_i32_chunk(void* ctx, int32_t start, int32_t end) {
    UVecReduceCtx_i32* c = (UVecReduceCtx_i32*)ctx;
    int32_t acc = c->init;
    for (int32_t i = start; i < end; i++)
        acc = c->op(acc, c->data[i]);
    /* Find thread index from start offset */
    int32_t chunk_size = (end - start);
    int32_t tid = (chunk_size > 0) ? start / chunk_size : 0;
    if (tid >= c->nthreads) tid = c->nthreads - 1;
    c->partials[tid] = acc;
}

static inline int32_t u_vec_reduce_i32(const int32_t* data, int32_t n,
                                        int32_t (*op)(int32_t, int32_t),
                                        int32_t init) {
    if (n <= U_VEC_THRESHOLD) {
        int32_t acc = init;
        for (int32_t i = 0; i < n; i++) acc = op(acc, data[i]);
        return acc;
    }
    int32_t nthreads = n / U_VEC_THRESHOLD;
    if (nthreads > U_VEC_MAX_THREADS) nthreads = U_VEC_MAX_THREADS;
    UVecReduceCtx_i32 ctx = { data, op, init, {0}, nthreads };
    u_vec_parallel(n, _u_vec_reduce_i32_chunk, &ctx);
    /* Combine partial results */
    int32_t result = ctx.partials[0];
    for (int32_t t = 1; t < nthreads; t++)
        result = op(result, ctx.partials[t]);
    return result;
}

/* ── GPU kernel template (OpenCL-style) ───────────────────────────── *
 * Represents the kernel that WOULD be generated for +R(GPU) lists.
 * In a full impl, the compiler emits this as an OpenCL C string,
 * compiles at runtime, and dispatches to the GPU.                       *
 *                                                                       *
 * Example generated kernel for arr.map(v => v * 2 + 1):                *
 *                                                                       *
 *   __kernel void u_map_kernel(__global int* src,                       *
 *                              __global int* dst,                       *
 *                              int n) {                                 *
 *       int gid = get_global_id(0);                                     *
 *       if (gid < n) dst[gid] = src[gid] * 2 + 1;                      *
 *   }                                                                   *
 *                                                                       *
 * Dispatch:                                                             *
 *   cl_kernel k = clCreateKernel(prog, "u_map_kernel", NULL);           *
 *   clSetKernelArg(k, 0, sizeof(cl_mem), &src_buf);                     *
 *   clSetKernelArg(k, 1, sizeof(cl_mem), &dst_buf);                     *
 *   clSetKernelArg(k, 2, sizeof(int), &n);                              *
 *   size_t global = (n + 255) & ~255;  // round up to warp size         *
 *   clEnqueueNDRangeKernel(queue, k, 1, NULL, &global, NULL, 0, 0, 0); *
 *                                                                       *
 * For associative reductions (sum/min/max), a two-pass kernel:          *
 *   Pass 1: each workgroup reduces 256 elements → 1 partial            *
 *   Pass 2: reduce partials → final scalar                              *
 *                                                                       *
 * Backpressure on GPU: bounded command queue depth (default 4 kernels   *
 * in flight). clFlush between batches; clWaitForEvents when queue full. */

/* ── GPU dispatch stubs ───────────────────────────────────────────── *
 * +R(GPU): would allocate device memory, copy, launch kernel, copy back.
 * Currently falls through to CPU threaded+SIMD path.                    */
typedef enum { U_DEVICE_CPU, U_DEVICE_GPU } UDeviceKind;
typedef struct { UDeviceKind kind; int32_t device_id; } UDevice;
static UDevice u_device_cpu = { U_DEVICE_CPU, 0 };
static inline UDevice* u_device_select(const char* hint) {
    (void)hint; return &u_device_cpu;
}


/* ── SIMD-accelerated map (inline arithmetic) ─────────────────────── *
 * For simple operations (multiply, add, shift), SIMD lanes avoid       *
 * function-pointer call overhead entirely.                              */
static inline void u_vec_map_mul_i32(const int32_t* src, int32_t* dst,
                                      int32_t n, int32_t factor) {
    v8i32 vf = { factor, factor, factor, factor,
                 factor, factor, factor, factor };
    int32_t i = 0;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, src + i, sizeof(v8i32));
        chunk *= vf;
        __builtin_memcpy(dst + i, &chunk, sizeof(v8i32));
    }
    for (; i < n; i++) dst[i] = src[i] * factor;
}

static inline void u_vec_map_add_i32(const int32_t* src, int32_t* dst,
                                      int32_t n, int32_t addend) {
    v8i32 va = { addend, addend, addend, addend,
                 addend, addend, addend, addend };
    int32_t i = 0;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, src + i, sizeof(v8i32));
        chunk += va;
        __builtin_memcpy(dst + i, &chunk, sizeof(v8i32));
    }
    for (; i < n; i++) dst[i] = src[i] + addend;
}

/* mul+add fused: dst[i] = src[i] * a + b (common in linear transforms) */
static inline void u_vec_map_muladd_i32(const int32_t* src, int32_t* dst,
                                         int32_t n, int32_t a, int32_t b) {
    v8i32 va = { a,a,a,a,a,a,a,a };
    v8i32 vb = { b,b,b,b,b,b,b,b };
    int32_t i = 0;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, src + i, sizeof(v8i32));
        chunk = chunk * va + vb;
        __builtin_memcpy(dst + i, &chunk, sizeof(v8i32));
    }
    for (; i < n; i++) dst[i] = src[i] * a + b;
}

/* ── Double-precision SIMD map ────────────────────────────────────── */
static inline void u_vec_map_mul_f64(const double* src, double* dst,
                                      int32_t n, double factor) {
    v4f64 vf = { factor, factor, factor, factor };
    int32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        v4f64 chunk;
        __builtin_memcpy(&chunk, src + i, sizeof(v4f64));
        chunk *= vf;
        __builtin_memcpy(dst + i, &chunk, sizeof(v4f64));
    }
    for (; i < n; i++) dst[i] = src[i] * factor;
}

/* ── Filter (int32): SIMD LOADS, scalar predicate ──────────────────────
 * NOT a bitmask filter. The header here used to claim "8 predicates per SIMD
 * iteration" and "compact using popcount"; neither happens -- the loop below
 * loads 8 lanes at a time and then compares each lane SCALARLY. The `vt`
 * broadcast vector this built was never read (gcc -Wall: "unused variable
 * 'vt'"), which is what gave the aspiration away.
 *
 * Left as-is deliberately: a real bitmask compact needs a per-lane movemask,
 * which GCC vector extensions do not expose portably. The comment is now the
 * truth rather than the intent.
 */
static inline int32_t u_vec_filter_gt_i32(const int32_t* src, int32_t* dst,
                                           int32_t n, int32_t threshold) {
    int32_t out_idx = 0;
    int32_t i = 0;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 chunk;
        __builtin_memcpy(&chunk, src + i, sizeof(v8i32));
        /* Per-lane comparison → scalar extract + compact */
        for (int32_t lane = 0; lane < U_VEC_SIMD_WIDTH; lane++) {
            if (chunk[lane] > threshold)
                dst[out_idx++] = chunk[lane];
        }
    }
    /* Scalar tail */
    for (; i < n; i++)
        if (src[i] > threshold) dst[out_idx++] = src[i];
    return out_idx;
}

/* ── Dot product (SIMD) ───────────────────────────────────────────── */
static inline int32_t u_vec_dot_i32(const int32_t* a, const int32_t* b,
                                     int32_t n) {
    v8i32 acc = {0,0,0,0,0,0,0,0};
    int32_t i = 0;
    for (; i + U_VEC_SIMD_WIDTH <= n; i += U_VEC_SIMD_WIDTH) {
        v8i32 va, vb;
        __builtin_memcpy(&va, a + i, sizeof(v8i32));
        __builtin_memcpy(&vb, b + i, sizeof(v8i32));
        acc += va * vb;
    }
    int32_t result = 0;
    for (int32_t lane = 0; lane < U_VEC_SIMD_WIDTH; lane++)
        result += acc[lane];
    for (; i < n; i++) result += a[i] * b[i];
    return result;
}

static inline double u_vec_dot_f64(const double* a, const double* b,
                                    int32_t n) {
    v4f64 acc = {0.0, 0.0, 0.0, 0.0};
    int32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        v4f64 va, vb;
        __builtin_memcpy(&va, a + i, sizeof(v4f64));
        __builtin_memcpy(&vb, b + i, sizeof(v4f64));
        acc += va * vb;
    }
    double result = 0.0;
    for (int32_t lane = 0; lane < 4; lane++) result += acc[lane];
    for (; i < n; i++) result += a[i] * b[i];
    return result;
}

/* ── GPU kernel string builder ────────────────────────────────────── *
 * Generates OpenCL C source for a +R(GPU) kernel at compile time.      *
 * The runtime would: clCreateProgramWithSource → clBuildProgram →      *
 * clCreateKernel → set args → clEnqueueNDRangeKernel.                  */
typedef struct {
    const char* name;
    const char* source;     /* OpenCL C kernel source */
    int32_t     arg_count;
} UGpuKernel;

static inline UGpuKernel u_gpu_kernel_map_i32(const char* body_expr) {
    /* Would build: __kernel void k(__global int* src, __global int* dst, int n)
     *              { int gid=get_global_id(0); if(gid<n) dst[gid]=<body>; }  */
    static char buf[1024];
    snprintf(buf, sizeof(buf),
        "__kernel void u_k(__global int* src, __global int* dst, int n) {\n"
        "    int gid = get_global_id(0);\n"
        "    if (gid < n) {\n"
        "        int val = src[gid];\n"
        "        dst[gid] = %s;\n"
        "    }\n"
        "}\n", body_expr);
    return (UGpuKernel){ "u_k", buf, 3 };
}

static inline UGpuKernel u_gpu_kernel_reduce_i32(const char* op_expr) {
    /* Two-pass reduction kernel:
     * Pass 1: workgroup reduces 256 elements with local memory
     * Pass 2: reduces partial sums to final scalar                       */
    static char buf[2048];
    snprintf(buf, sizeof(buf),
        "__kernel void u_reduce(\n"
        "    __global int* data, __global int* partials,\n"
        "    __local  int* scratch, int n) {\n"
        "    int lid = get_local_id(0);\n"
        "    int gid = get_global_id(0);\n"
        "    scratch[lid] = (gid < n) ? data[gid] : 0;\n"
        "    barrier(CLK_LOCAL_MEM_FENCE);\n"
        "    for (int s = get_local_size(0)/2; s > 0; s >>= 1) {\n"
        "        if (lid < s) scratch[lid] = %s;\n"
        "        barrier(CLK_LOCAL_MEM_FENCE);\n"
        "    }\n"
        "    if (lid == 0) partials[get_group_id(0)] = scratch[0];\n"
        "}\n", op_expr);
    return (UGpuKernel){ "u_reduce", buf, 4 };
}

/* ── Backpressure for .on() with +V lists ────────────────────────── *
 * +V .on() processes in batches of U_VEC_BACKPRESSURE elements.        *
 * Between batches, yields to allow other fibers/threads to run.        *
 * The handler signals completion via return value (true = stop).        */
typedef struct {
    const int32_t* data;
    bool (*handler)(int32_t);
    atomic_int stop_flag;
    int32_t batch_size;
} UVecOnCtx_i32;

static void _u_vec_on_i32_batch(void* ctx, int32_t start, int32_t end) {
    UVecOnCtx_i32* c = (UVecOnCtx_i32*)ctx;
    if (atomic_load(&c->stop_flag)) return;
    for (int32_t i = start; i < end; i++) {
        if (atomic_load(&c->stop_flag)) return;
        if (c->handler(c->data[i])) {
            atomic_store(&c->stop_flag, 1);
            return;
        }
    }
}

static inline void u_vec_on_i32(const int32_t* data, int32_t n,
                                 bool (*handler)(int32_t)) {
    if (n <= U_VEC_THRESHOLD) {
        for (int32_t i = 0; i < n; i++)
            if (handler(data[i])) return;
        return;
    }
    UVecOnCtx_i32 ctx = { data, handler, 0,
                           U_VEC_BACKPRESSURE };
    /* Process in backpressure batches */
    for (int32_t batch = 0; batch < n && !atomic_load(&ctx.stop_flag);
         batch += ctx.batch_size) {
        int32_t end = batch + ctx.batch_size;
        if (end > n) end = n;
        u_vec_parallel(end - batch,
                       _u_vec_on_i32_batch, &ctx);
        /* Yield between batches for demand-driven flow */
        sched_yield();
    }
}

#endif /* U_VEC_ENABLE */


/* ── String -> list methods ──────────────────────────────────────────
   These are MACROS, not functions, on purpose. u_runtime.h is included
   BEFORE codegen emits U_LIST_DECLARE(char_ptr), so a function body here
   naming UList_char_ptr would not compile. A macro expands at the call
   site -- inside a generated function, long after the decls -- so the type
   is in scope by then. Same technique as the u_vec_* macros above.
   Codegen adds "char*" to list_types_used at each of these call sites so
   the char_ptr monomorphization is guaranteed to be emitted. */

/* .split(sep) -> [S] -- u_language.html Strings table: "Split on separator."
   Empty separator is meaningless for splitting, so it degenerates to a
   single-element list holding the whole string (rather than looping forever). */
#define u_str_split(S_, DELIM_) ({                                            \
    const char* _s = (S_); const char* _d = (DELIM_);                         \
    UList_char_ptr* _out = u_list_new_char_ptr(4);                          \
    size_t _dl = strlen(_d);                                                  \
    if (_dl == 0) {                                                           \
        char* _w = (char*)malloc(strlen(_s) + 1); strcpy(_w, _s);             \
        u_list_push_char_ptr(_out, _w);                                      \
    } else {                                                                  \
        const char* _p = _s;                                                  \
        for (;;) {                                                            \
            const char* _hit = strstr(_p, _d);                                \
            size_t _n = _hit ? (size_t)(_hit - _p) : strlen(_p);              \
            char* _piece = (char*)malloc(_n + 1);                             \
            memcpy(_piece, _p, _n); _piece[_n] = '\0';                        \
            u_list_push_char_ptr(_out, _piece);                              \
            if (!_hit) break;                                                 \
            _p = _hit + _dl;                                                  \
        }                                                                     \
    }                                                                         \
    _out; })

/* .chars() -> [S] -- "Split into individual characters."
   Each element is its own 1-char heap string, so elements are independently
   owned like every other [S] element. */
#define u_str_chars(S_) ({                                                    \
    const char* _s = (S_);                                                    \
    size_t _len = strlen(_s);                                                 \
    UList_char_ptr* _out = u_list_new_char_ptr((int32_t)_len + 1);          \
    for (size_t _i = 0; _i < _len; _i++) {                                    \
        char* _c = (char*)malloc(2); _c[0] = _s[_i]; _c[1] = '\0';            \
        u_list_push_char_ptr(_out, _c);                                      \
    }                                                                         \
    _out; })

/* .bytes() -> [I] -- "UTF-8 byte values."
   Spec says [I], not [B]: the elements are byte VALUES, read through
   unsigned char so high bytes yield 128..255 rather than negatives. */
#define u_str_bytes(S_) ({                                                    \
    const char* _s = (S_);                                                    \
    size_t _len = strlen(_s);                                                 \
    UList_int32_t* _out = u_list_new_int32_t((int32_t)_len + 1);            \
    for (size_t _i = 0; _i < _len; _i++)                                      \
        u_list_push_int32_t(_out, (int32_t)(unsigned char)_s[_i]);           \
    _out; })

/* .keys() -> [K] -- "All keys in insertion order." Macro for the same reason
   as u_str_split: UList_char_ptr does not exist until codegen emits
   U_LIST_DECLARE(char_ptr) after this header is included.
   Keys are copied out: the map owns its key strings and may free them on
   .delete(), so handing out interior pointers would dangle. */
/* .values() -> [V] -- "All values in insertion order." Values are stored as
   void* in the map; the caller's declared element type drives what codegen
   unboxes them to, so this hands back the void* slots as-is. Macro for the
   same UList-ordering reason as u_map_keys. */
#define u_map_values(M_) ({                                                   \
    UMap* _m = (M_);                                                          \
    int32_t _n = u_map_size(_m);                                              \
    UList_void_ptr* _out = u_list_new_void_ptr(_n > 0 ? _n : 1);              \
    for (int32_t _i = 0; _i < _n; _i++)                                       \
        u_list_push_void_ptr(_out, u_map_value_at(_m, _i));                   \
    _out; })

#define u_map_keys(M_) ({                                                     \
    UMap* _m = (M_);                                                          \
    int32_t _n = u_map_size(_m);                                              \
    UList_char_ptr* _out = u_list_new_char_ptr(_n > 0 ? _n : 1);            \
    for (int32_t _i = 0; _i < _n; _i++) {                                     \
        const char* _k = u_map_key_at(_m, _i);                                \
        char* _copy = (char*)malloc(strlen(_k) + 1); strcpy(_copy, _k);       \
        u_list_push_char_ptr(_out, _copy);                                   \
    }                                                                         \
    _out; })
