/*
 * u_curl.h — libcurl bindings for the U runtime
 *
 * Linked when the stdlib's Network/Curl.u module is imported.
 * Provides the C implementations that stdlib_bind.py's Curl.*
 * entries expand to. Requires -lcurl at link time.
 *
 * Design: every function here is a thin wrapper that maps U types
 * (UStr*, UList*, int32_t) to libcurl's C API and back. The write
 * callback accumulates the response body into a per-handle buffer
 * when CURLOPT_RETURNTRANSFER is set (a PHP-ism we support natively).
 */

#ifndef U_CURL_H
#define U_CURL_H

#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

/* ── Per-handle response buffer ────────────────────────────────── */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} u_curl_buf;

static size_t u_curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    u_curl_buf *buf = (u_curl_buf *)userdata;
    size_t total = size * nmemb;
    if (buf->len + total >= buf->cap) {
        size_t newcap = (buf->cap + total) * 2 + 256;
        char *p = (char *)realloc(buf->data, newcap);
        if (!p) return 0;
        buf->data = p;
        buf->cap  = newcap;
    }
    memcpy(buf->data + buf->len, ptr, total);
    buf->len += total;
    buf->data[buf->len] = '\0';
    return total;
}

/* ── Handle wrapper with buffer ────────────────────────────────── */

typedef struct {
    CURL       *easy;
    u_curl_buf  body;
    int         return_transfer;  /* 1 if write callback is installed */
    struct curl_slist *headers;   /* current header list, freed on cleanup */
} u_curl_handle;

#define U_CURL_MAX_HANDLES 256
static u_curl_handle *u_curl_handles[U_CURL_MAX_HANDLES];
static int u_curl_inited = 0;

static int u_curl_slot_alloc(void) {
    for (int i = 1; i < U_CURL_MAX_HANDLES; i++) {
        if (!u_curl_handles[i]) return i;
    }
    return 0;
}

/* ── Easy interface ────────────────────────────────────────────── */

static int32_t u_curl_easy_init(void) {
    if (!u_curl_inited) {
        curl_global_init(CURL_GLOBAL_ALL);
        u_curl_inited = 1;
    }
    CURL *c = curl_easy_init();
    if (!c) return 0;
    int slot = u_curl_slot_alloc();
    if (!slot) { curl_easy_cleanup(c); return 0; }
    u_curl_handle *h = (u_curl_handle *)calloc(1, sizeof(u_curl_handle));
    h->easy = c;
    u_curl_handles[slot] = h;
    return (int32_t)slot;
}

static int32_t u_curl_easy_cleanup(int32_t handle) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES) return -1;
    u_curl_handle *h = u_curl_handles[handle];
    if (!h) return -1;
    if (h->headers) curl_slist_free_all(h->headers);
    curl_easy_cleanup(h->easy);
    free(h->body.data);
    free(h);
    u_curl_handles[handle] = NULL;
    return 0;
}

static int32_t u_curl_easy_setopt_long(int32_t handle, int32_t option, int32_t value) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return -1;
    CURL *c = u_curl_handles[handle]->easy;
    return (int32_t)curl_easy_setopt(c, (CURLoption)option, (long)value);
}

static int32_t u_curl_easy_setopt_str(int32_t handle, int32_t option, const char *value) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return -1;
    CURL *c = u_curl_handles[handle]->easy;
    return (int32_t)curl_easy_setopt(c, (CURLoption)option, value);
}

/* Set a list-of-strings option (e.g. CURLOPT_HTTPHEADER).
 * values is a UList of UStr*; count is the number of elements.
 * The caller passes the C array of char* pointers extracted from the UList. */
static int32_t u_curl_easy_setopt_slist(int32_t handle, int32_t option,
                                         const char **values, int32_t count) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return -1;
    u_curl_handle *h = u_curl_handles[handle];
    /* Free previous header list for this option */
    if (option == CURLOPT_HTTPHEADER && h->headers) {
        curl_slist_free_all(h->headers);
        h->headers = NULL;
    }
    struct curl_slist *list = NULL;
    for (int32_t i = 0; i < count; i++) {
        list = curl_slist_append(list, values[i]);
    }
    CURLcode rc = curl_easy_setopt(h->easy, (CURLoption)option, list);
    if (option == CURLOPT_HTTPHEADER) h->headers = list;
    return (int32_t)rc;
}

/* Enable the write callback for response body collection. Called when
 * CURLOPT_RETURNTRANSFER is set in the U layer. */
static void u_curl_enable_write_cb(int32_t handle) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return;
    u_curl_handle *h = u_curl_handles[handle];
    if (!h->return_transfer) {
        h->return_transfer = 1;
        curl_easy_setopt(h->easy, CURLOPT_WRITEFUNCTION, u_curl_write_cb);
        curl_easy_setopt(h->easy, CURLOPT_WRITEDATA, &h->body);
    }
}

static int32_t u_curl_easy_perform(int32_t handle) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return -1;
    u_curl_handle *h = u_curl_handles[handle];
    /* Reset body buffer for fresh transfer */
    h->body.len = 0;
    if (h->body.data) h->body.data[0] = '\0';
    return (int32_t)curl_easy_perform(h->easy);
}

static const char *u_curl_easy_get_body(int32_t handle) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return "";
    u_curl_handle *h = u_curl_handles[handle];
    return h->body.data ? h->body.data : "";
}

static int32_t u_curl_easy_getinfo_long(int32_t handle, int32_t info) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return 0;
    long val = 0;
    curl_easy_getinfo(u_curl_handles[handle]->easy, (CURLINFO)info, &val);
    return (int32_t)val;
}

static double u_curl_easy_getinfo_double(int32_t handle, int32_t info) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return 0.0;
    double val = 0.0;
    curl_easy_getinfo(u_curl_handles[handle]->easy, (CURLINFO)info, &val);
    return val;
}

static const char *u_curl_easy_getinfo_str(int32_t handle, int32_t info) {
    if (handle < 1 || handle >= U_CURL_MAX_HANDLES || !u_curl_handles[handle]) return "";
    char *val = NULL;
    curl_easy_getinfo(u_curl_handles[handle]->easy, (CURLINFO)info, &val);
    return val ? val : "";
}

static const char *u_curl_easy_strerror(int32_t code) {
    return curl_easy_strerror((CURLcode)code);
}

/* ── Multi interface ───────────────────────────────────────────── */

typedef struct {
    CURLM *multi;
    int     still_running;
} u_curl_multi;

#define U_CURL_MAX_MULTI 32
static u_curl_multi *u_curl_multis[U_CURL_MAX_MULTI];

static int u_curl_multi_slot_alloc(void) {
    for (int i = 1; i < U_CURL_MAX_MULTI; i++) {
        if (!u_curl_multis[i]) return i;
    }
    return 0;
}

static int32_t u_curl_multi_init(void) {
    if (!u_curl_inited) {
        curl_global_init(CURL_GLOBAL_ALL);
        u_curl_inited = 1;
    }
    CURLM *m = curl_multi_init();
    if (!m) return 0;
    int slot = u_curl_multi_slot_alloc();
    if (!slot) { curl_multi_cleanup(m); return 0; }
    u_curl_multi *h = (u_curl_multi *)calloc(1, sizeof(u_curl_multi));
    h->multi = m;
    u_curl_multis[slot] = h;
    return (int32_t)slot;
}

static int32_t u_curl_multi_add_handle(int32_t mhandle, int32_t ehandle) {
    if (mhandle < 1 || mhandle >= U_CURL_MAX_MULTI || !u_curl_multis[mhandle]) return -1;
    if (ehandle < 1 || ehandle >= U_CURL_MAX_HANDLES || !u_curl_handles[ehandle]) return -1;
    return (int32_t)curl_multi_add_handle(u_curl_multis[mhandle]->multi,
                                          u_curl_handles[ehandle]->easy);
}

static int32_t u_curl_multi_perform(int32_t mhandle) {
    if (mhandle < 1 || mhandle >= U_CURL_MAX_MULTI || !u_curl_multis[mhandle]) return -1;
    u_curl_multi *h = u_curl_multis[mhandle];
    return (int32_t)curl_multi_perform(h->multi, &h->still_running);
}

static int32_t u_curl_multi_running(int32_t mhandle) {
    if (mhandle < 1 || mhandle >= U_CURL_MAX_MULTI || !u_curl_multis[mhandle]) return 0;
    return (int32_t)u_curl_multis[mhandle]->still_running;
}

static int32_t u_curl_multi_remove_handle(int32_t mhandle, int32_t ehandle) {
    if (mhandle < 1 || mhandle >= U_CURL_MAX_MULTI || !u_curl_multis[mhandle]) return -1;
    if (ehandle < 1 || ehandle >= U_CURL_MAX_HANDLES || !u_curl_handles[ehandle]) return -1;
    return (int32_t)curl_multi_remove_handle(u_curl_multis[mhandle]->multi,
                                              u_curl_handles[ehandle]->easy);
}

static int32_t u_curl_multi_cleanup(int32_t mhandle) {
    if (mhandle < 1 || mhandle >= U_CURL_MAX_MULTI || !u_curl_multis[mhandle]) return -1;
    u_curl_multi *h = u_curl_multis[mhandle];
    curl_multi_cleanup(h->multi);
    free(h);
    u_curl_multis[mhandle] = NULL;
    return 0;
}

static int32_t u_curl_global_init(void) {
    if (!u_curl_inited) {
        curl_global_init(CURL_GLOBAL_ALL);
        u_curl_inited = 1;
    }
    return 0;
}

static int32_t u_curl_global_cleanup(void) {
    if (u_curl_inited) {
        curl_global_cleanup();
        u_curl_inited = 0;
    }
    return 0;
}

#endif /* U_CURL_H */
