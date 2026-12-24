/*
 * u_accel_ops.h — Accelerated operations for transpiled code.
 * Include AFTER u_runtime.h and U_LIST_DECLARE().
 *
 * Provides: sort, map counting, regex count, string join
 * on packed arrays — no per-element object allocation.
 */
#ifndef U_ACCEL_OPS_H
#define U_ACCEL_OPS_H

#include <stdlib.h>
#include <string.h>
#include <regex.h>

/* ── Stable sort (bottom-up merge sort) on packed arrays ──── */
/*
 * Merge sort is stable (preserves relative order of equal elements),
 * O(n log n) worst case, and cache-friendly on contiguous arrays.
 * This matches Python's timsort stability guarantee so transpiled
 * code that relies on stable sort doesn't break.
 */

static void _u_merge_double(double* arr, double* tmp, int32_t lo, int32_t mid, int32_t hi) {
    int32_t i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        if (arr[i] <= arr[j]) tmp[k++] = arr[i++];   /* <= for stability */
        else                  tmp[k++] = arr[j++];
    }
    while (i < mid) tmp[k++] = arr[i++];
    while (j < hi)  tmp[k++] = arr[j++];
    memcpy(arr + lo, tmp + lo, (hi - lo) * sizeof(double));
}

static inline void u_accel_sort_double(UList_double* list) {
    if (!list || list->length <= 1) return;
    int32_t n = list->length;
    double* tmp = (double*)malloc(n * sizeof(double));
    for (int32_t width = 1; width < n; width *= 2) {
        for (int32_t lo = 0; lo < n; lo += 2 * width) {
            int32_t mid = lo + width < n ? lo + width : n;
            int32_t hi  = lo + 2*width < n ? lo + 2*width : n;
            _u_merge_double(list->data, tmp, lo, mid, hi);
        }
    }
    free(tmp);
}

static inline void u_accel_sort_double_desc(UList_double* list) {
    u_accel_sort_double(list);
    if (!list || list->length <= 1) return;
    /* Reverse in place */
    for (int32_t i = 0, j = list->length - 1; i < j; i++, j--) {
        double t = list->data[i]; list->data[i] = list->data[j]; list->data[j] = t;
    }
}

static void _u_merge_i32(int32_t* arr, int32_t* tmp, int32_t lo, int32_t mid, int32_t hi) {
    int32_t i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        if (arr[i] <= arr[j]) tmp[k++] = arr[i++];
        else                  tmp[k++] = arr[j++];
    }
    while (i < mid) tmp[k++] = arr[i++];
    while (j < hi)  tmp[k++] = arr[j++];
    memcpy(arr + lo, tmp + lo, (hi - lo) * sizeof(int32_t));
}

static inline void u_accel_sort_i32(UList_int32_t* list) {
    if (!list || list->length <= 1) return;
    int32_t n = list->length;
    int32_t* tmp = (int32_t*)malloc(n * sizeof(int32_t));
    for (int32_t width = 1; width < n; width *= 2) {
        for (int32_t lo = 0; lo < n; lo += 2 * width) {
            int32_t mid = lo + width < n ? lo + width : n;
            int32_t hi  = lo + 2*width < n ? lo + 2*width : n;
            _u_merge_i32(list->data, tmp, lo, mid, hi);
        }
    }
    free(tmp);
}

/* Generic stable sort with comparator (for key-function sorts) */
static inline void u_accel_sort_generic(void* base, size_t nmemb, size_t size,
                                         int (*cmp)(const void*, const void*)) {
    /* Use merge sort for stability */
    if (nmemb <= 1) return;
    char* arr = (char*)base;
    char* tmp = (char*)malloc(nmemb * size);
    for (size_t width = 1; width < nmemb; width *= 2) {
        for (size_t lo = 0; lo < nmemb; lo += 2 * width) {
            size_t mid = lo + width < nmemb ? lo + width : nmemb;
            size_t hi  = lo + 2*width < nmemb ? lo + 2*width : nmemb;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (cmp(arr + i*size, arr + j*size) <= 0)
                    { memcpy(tmp + k*size, arr + i*size, size); i++; }
                else
                    { memcpy(tmp + k*size, arr + j*size, size); j++; }
                k++;
            }
            while (i < mid) { memcpy(tmp + k*size, arr + i*size, size); i++; k++; }
            while (j < hi)  { memcpy(tmp + k*size, arr + j*size, size); j++; k++; }
            memcpy(arr + lo*size, tmp + lo*size, (hi - lo) * size);
        }
    }
    free(tmp);
}

static inline UList_double* u_accel_copy_double(UList_double* src) {
    if (!src) return u_list_new_double(1);
    UList_double* dst = u_list_new_double(src->length);
    memcpy(dst->data, src->data, src->length * sizeof(double));
    dst->length = src->length;
    return dst;
}

/* ── Map counting: string → int32 frequency map ───────────── */
typedef struct UFreqEntry {
    char* key;
    int32_t count;
    uint32_t hash;
    struct UFreqEntry* next;
} UFreqEntry;

typedef struct UFreqMap {
    UFreqEntry** buckets;
    int32_t bucket_count;
    int32_t size;
    /* Insertion-order tracking — matches Python dict, PHP array, JS Map */
    UFreqEntry** order;
    int32_t order_capacity;
} UFreqMap;

static inline UFreqMap* u_freq_new(int32_t cap) {
    UFreqMap* m = (UFreqMap*)calloc(1, sizeof(UFreqMap));
    m->bucket_count = cap > 0 ? cap : 64;
    m->buckets = (UFreqEntry**)calloc(m->bucket_count, sizeof(UFreqEntry*));
    m->order_capacity = 32;
    m->order = (UFreqEntry**)malloc(sizeof(UFreqEntry*) * m->order_capacity);
    return m;
}

static inline void u_freq_inc(UFreqMap* m, const char* key) {
    uint32_t h = u_str_hash(key);
    uint32_t idx = h % (uint32_t)m->bucket_count;
    for (UFreqEntry* e = m->buckets[idx]; e; e = e->next) {
        if (e->hash == h && strcmp(e->key, key) == 0) { e->count++; return; }
    }
    if (m->size + 1 > (m->bucket_count * 3) / 4) {
        int32_t nc = m->bucket_count * 2;
        UFreqEntry** nb = (UFreqEntry**)calloc(nc, sizeof(UFreqEntry*));
        for (int32_t i = 0; i < m->bucket_count; i++) {
            UFreqEntry* e = m->buckets[i];
            while (e) { UFreqEntry* n = e->next; uint32_t ni = e->hash % nc; e->next = nb[ni]; nb[ni] = e; e = n; }
        }
        free(m->buckets); m->buckets = nb; m->bucket_count = nc;
        idx = h % nc;
    }
    UFreqEntry* e = (UFreqEntry*)malloc(sizeof(UFreqEntry));
    size_t kl = strlen(key) + 1;
    e->key = (char*)malloc(kl); memcpy(e->key, key, kl);
    e->count = 1; e->hash = h; e->next = m->buckets[idx]; m->buckets[idx] = e;
    if (m->size >= m->order_capacity) {
        m->order_capacity *= 2;
        m->order = (UFreqEntry**)realloc(m->order, sizeof(UFreqEntry*) * m->order_capacity);
    }
    m->order[m->size] = e;
    m->size++;
}

static inline int32_t u_freq_get(UFreqMap* m, const char* key) {
    uint32_t h = u_str_hash(key);
    for (UFreqEntry* e = m->buckets[h % m->bucket_count]; e; e = e->next)
        if (e->hash == h && strcmp(e->key, key) == 0) return e->count;
    return 0;
}

static inline void u_freq_free(UFreqMap* m) {
    if (!m) return;
    for (int32_t i = 0; i < m->bucket_count; i++) {
        UFreqEntry* e = m->buckets[i];
        while (e) { UFreqEntry* n = e->next; free(e->key); free(e); e = n; }
    }
    free(m->buckets); free(m->order); free(m);
}

/* Iterate UFreqMap in insertion order */
static inline const char* u_freq_key_at(UFreqMap* m, int32_t i) {
    return (i >= 0 && i < m->size) ? m->order[i]->key : NULL;
}
static inline int32_t u_freq_val_at(UFreqMap* m, int32_t i) {
    return (i >= 0 && i < m->size) ? m->order[i]->count : 0;
}

/* ── Regex: count matches (PCRE2 with JIT) ─────────────────── */
#ifdef PCRE2_CODE_UNIT_WIDTH
static inline int32_t u_accel_regex_count(const char* pattern, const char* text) {
    int errcode; PCRE2_SIZE erroff;
    pcre2_code* re = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
                                    0, &errcode, &erroff, NULL);
    if (!re) return 0;
    pcre2_jit_compile(re, PCRE2_JIT_COMPLETE);
    pcre2_match_data* md = pcre2_match_data_create_from_pattern(re, NULL);
    PCRE2_SIZE len = strlen(text);
    int32_t count = 0;
    PCRE2_SIZE off = 0;
    while (off < len) {
        int rc = pcre2_match(re, (PCRE2_SPTR)text, len, off, 0, md, NULL);
        if (rc < 0) break;
        count++;
        PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
        off = ov[1];
        if (ov[0] == ov[1]) off++;
    }
    pcre2_match_data_free(md);
    pcre2_code_free(re);
    return count;
}
#else
#include <regex.h>
static inline int32_t u_accel_regex_count(const char* pattern, const char* text) {
    regex_t re;
    if (regcomp(&re, pattern, REG_EXTENDED) != 0) return 0;
    int32_t count = 0; regmatch_t match;
    const char* p = text;
    while (regexec(&re, p, 1, &match, 0) == 0) {
        count++; p += match.rm_eo;
        if (match.rm_eo == 0) p++;
        if (!*p) break;
    }
    regfree(&re); return count;
}
#endif

/* ── String join ───────────────────────────────────────────── */
static inline char* u_accel_str_join(UList_char_ptr* list, const char* delim) {
    if (!list || list->length == 0) return strdup("");
    size_t dl = strlen(delim), total = 0;
    for (int32_t i = 0; i < list->length; i++) total += strlen(list->data[i]);
    total += dl * (list->length - 1) + 1;
    char* out = (char*)malloc(total);
    char* p = out;
    for (int32_t i = 0; i < list->length; i++) {
        if (i > 0) { memcpy(p, delim, dl); p += dl; }
        size_t sl = strlen(list->data[i]);
        memcpy(p, list->data[i], sl); p += sl;
    }
    *p = '\0';
    return out;
}

#endif /* U_ACCEL_OPS_H */
