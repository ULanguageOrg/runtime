/* u_php_sapi.h — Thread-local PHP SAPI context for the C webserver.
 *
 * PHP's request-global state (headers, status code, output buffering, cookies,
 * ini settings) lives in per-thread storage when running under the C webserver.
 * Each worker thread gets one UPhpSapi that is initialized at request start and
 * torn down at request end.
 *
 * The U webserver passes PhpSAPI as an explicit capability parameter instead,
 * but the C webserver needs this thread-local bridge so that functions like
 * header(), setcookie(), http_response_code() can work through stdlib_bind
 * without threading a context object through every call.
 *
 * Design:
 *   - Thread-local singleton via u_php_sapi_get()
 *   - Fixed-capacity arrays (no malloc per header) for predictable perf
 *   - Cookie builder produces Set-Cookie header strings directly
 *   - Output buffer is a growable byte buffer, flushed at request end
 *   - INI settings are a small key-value table for php.ini emulation
 */
#ifndef U_PHP_SAPI_H
#define U_PHP_SAPI_H

#include "u_platform.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ── Case-insensitive string comparison (POSIX vs Windows) ───────────── */
#ifdef _WIN32
#define u_strcasecmp  _stricmp
#define u_strncasecmp _strnicmp
#else
#include <strings.h>   /* strcasecmp, strncasecmp */
#define u_strcasecmp  strcasecmp
#define u_strncasecmp strncasecmp
#endif

/* ── Thread-local storage ─────────────────────────────────────────────── */
#ifndef U_SAPI_TLS
#ifdef _Thread_local
#define U_SAPI_TLS _Thread_local
#elif defined(__GNUC__)
#define U_SAPI_TLS __thread
#else
#define U_SAPI_TLS
#endif
#endif

/* ── Capacity limits ──────────────────────────────────────────────────── */
#define U_SAPI_MAX_HEADERS   128
#define U_SAPI_MAX_COOKIES    64
#define U_SAPI_MAX_INI        64
#define U_SAPI_HEADER_SIZE   4096
#define U_SAPI_OB_INIT_SIZE  65536

/* ── Header entry ─────────────────────────────────────────────────────── */
typedef struct {
    char name[256];
    char value[U_SAPI_HEADER_SIZE];
} UPhpHeader;

/* ── Cookie entry (maps to PHP setcookie parameters) ──────────────────── */
typedef struct {
    char name[256];
    char value[U_SAPI_HEADER_SIZE];
    int  expires;       /* Unix timestamp, 0 = session cookie */
    char path[512];
    char domain[256];
    int  secure;
    int  httponly;
    char samesite[16];  /* "Strict", "Lax", "None", or "" */
} UPhpCookie;

/* ── INI entry ────────────────────────────────────────────────────────── */
typedef struct {
    char key[256];
    char value[1024];
} UPhpIni;

/* ── Output buffer ────────────────────────────────────────────────────── */
typedef struct {
    unsigned char* data;
    size_t         len;
    size_t         cap;
    int            level;     /* nesting level for ob_start / ob_end */
    int            active;    /* output buffering enabled */
} UPhpOB;

/* ── Callback slot (C function pointer + opaque context) ──────────────── */
typedef void (*UPhpCallbackFn)(void* ctx);
typedef struct {
    UPhpCallbackFn fn;
    void*          ctx;
} UPhpCallback;

#define U_SAPI_MAX_SHUTDOWN   64
#define U_SAPI_MAX_TICK       16
#define U_SAPI_MAX_HANDLER_STACK 16

/* ── Per-request SAPI context ─────────────────────────────────────────── */
typedef struct {
    /* Response headers */
    UPhpHeader  headers[U_SAPI_MAX_HEADERS];
    int         header_count;
    int         headers_sent;      /* 1 once headers have been flushed to the wire */

    /* HTTP status */
    int         status_code;       /* default 200 */

    /* Cookies (produce Set-Cookie headers at flush time) */
    UPhpCookie  cookies[U_SAPI_MAX_COOKIES];
    int         cookie_count;

    /* Output buffering */
    UPhpOB      ob;

    /* INI settings (memory_limit, max_execution_time, etc.) */
    UPhpIni     ini[U_SAPI_MAX_INI];
    int         ini_count;

    /* Error handling — callback stacks (like PHP set_error_handler / restore) */
    int         error_reporting;   /* E_ALL by default */
    UPhpCallback error_handlers[U_SAPI_MAX_HANDLER_STACK];
    int         error_handler_count;
    UPhpCallback exception_handlers[U_SAPI_MAX_HANDLER_STACK];
    int         exception_handler_count;

    /* Shutdown & tick functions */
    UPhpCallback shutdown_functions[U_SAPI_MAX_SHUTDOWN];
    int         shutdown_count;
    UPhpCallback tick_functions[U_SAPI_MAX_TICK];
    int         tick_count;

    /* Request metadata */
    double      request_time;      /* microtime(true) at request start */
    int         time_limit;        /* max_execution_time in seconds */
} UPhpSapi;

/* ── Thread-local singleton ───────────────────────────────────────────── */

static U_SAPI_TLS UPhpSapi u_sapi_instance;
static U_SAPI_TLS int u_sapi_initialized = 0;

static inline UPhpSapi* u_php_sapi_get(void) {
    return &u_sapi_instance;
}

/* Call at request start — resets all state. */
static inline void u_php_sapi_init(void) {
    UPhpSapi* s = &u_sapi_instance;
    memset(s, 0, sizeof(*s));
    s->status_code = 200;
    s->error_reporting = 0x7FFFFFFF;  /* E_ALL */
    /* Allocate initial output buffer */
    s->ob.cap = U_SAPI_OB_INIT_SIZE;
    s->ob.data = (unsigned char*)malloc(s->ob.cap);
    s->ob.len = 0;
    s->ob.level = 0;
    s->ob.active = 0;
    /* Set request time (cross-platform via u_platform.h) */
    int64_t _sec; long _nsec;
    u_clock_gettime(&_sec, &_nsec);
    s->request_time = (double)_sec + (double)_nsec / 1e9;
    s->time_limit = 30;  /* PHP default */
    u_sapi_initialized = 1;
}

/* Call at request end — frees allocated memory. */
static inline void u_php_sapi_shutdown(void) {
    UPhpSapi* s = &u_sapi_instance;
    if (s->ob.data) { free(s->ob.data); s->ob.data = NULL; }
    u_sapi_initialized = 0;
}

/* ── Headers ──────────────────────────────────────────────────────────── */

/* PHP header() — replace: 1 = replace existing header with same name, 0 = append.
 * http_response_code: if > 0, also sets the status code. */
static inline void u_php_sapi_header(const char* header_line, int replace, int http_response_code) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->headers_sent) return;

    if (http_response_code > 0) s->status_code = http_response_code;

    /* Parse "Name: Value" */
    const char* colon = strchr(header_line, ':');
    if (!colon) {
        /* Bare status line like "HTTP/1.1 404 Not Found" */
        /* Extract status code */
        const char* p = header_line;
        while (*p && *p != ' ') p++;
        if (*p == ' ') {
            int code = atoi(p + 1);
            if (code >= 100 && code < 600) s->status_code = code;
        }
        return;
    }

    size_t name_len = (size_t)(colon - header_line);
    const char* val = colon + 1;
    while (*val == ' ') val++;

    if (replace) {
        /* Find and replace existing header with same name */
        for (int i = 0; i < s->header_count; i++) {
            if (u_strncasecmp(s->headers[i].name, header_line, name_len) == 0 &&
                s->headers[i].name[name_len] == '\0') {
                snprintf(s->headers[i].value, U_SAPI_HEADER_SIZE, "%s", val);
                return;
            }
        }
    }

    /* Append new header */
    if (s->header_count >= U_SAPI_MAX_HEADERS) return;
    UPhpHeader* h = &s->headers[s->header_count++];
    snprintf(h->name, sizeof(h->name), "%.*s", (int)name_len, header_line);
    snprintf(h->value, U_SAPI_HEADER_SIZE, "%s", val);

    /* Special: "Location:" implies 302 if status is still 200 */
    if (u_strncasecmp(h->name, "Location", 8) == 0 && s->status_code == 200) {
        s->status_code = 302;
    }
}

/* PHP header_remove() — remove header(s) by name. NULL = remove all. */
static inline void u_php_sapi_header_remove(const char* name) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->headers_sent) return;
    if (!name) {
        s->header_count = 0;
        return;
    }
    for (int i = 0; i < s->header_count; i++) {
        if (u_strcasecmp(s->headers[i].name, name) == 0) {
            memmove(&s->headers[i], &s->headers[i+1],
                    (size_t)(s->header_count - i - 1) * sizeof(UPhpHeader));
            s->header_count--;
            i--;  /* re-check this index */
        }
    }
}

/* PHP headers_sent() */
static inline int u_php_sapi_headers_sent(void) {
    return u_php_sapi_get()->headers_sent;
}

/* PHP headers_list() — returns array of "Name: Value" strings.
 * Caller must free each string and the array. */
static inline char** u_php_sapi_headers_list(int* count) {
    UPhpSapi* s = u_php_sapi_get();
    *count = s->header_count;
    char** list = (char**)calloc((size_t)(s->header_count + 1), sizeof(char*));
    for (int i = 0; i < s->header_count; i++) {
        size_t need = strlen(s->headers[i].name) + strlen(s->headers[i].value) + 3;
        list[i] = (char*)malloc(need);
        snprintf(list[i], need, "%s: %s", s->headers[i].name, s->headers[i].value);
    }
    return list;
}

/* PHP http_response_code() — get or set. Pass 0 to just read. */
static inline int u_php_sapi_response_code(int code) {
    UPhpSapi* s = u_php_sapi_get();
    int prev = s->status_code;
    if (code > 0) s->status_code = code;
    return prev;
}

/* ── Cookies ──────────────────────────────────────────────────────────── */

/* PHP setcookie(). raw: 0 = URL-encode value (setcookie), 1 = raw (setrawcookie). */
static inline int u_php_sapi_setcookie(const char* name, const char* value,
                                       int expires, const char* path,
                                       const char* domain, int secure,
                                       int httponly, const char* samesite, int raw) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->headers_sent) return 0;
    if (s->cookie_count >= U_SAPI_MAX_COOKIES) return 0;

    UPhpCookie* c = &s->cookies[s->cookie_count++];
    snprintf(c->name, sizeof(c->name), "%s", name);
    snprintf(c->value, sizeof(c->value), "%s", value ? value : "");
    c->expires = expires;
    snprintf(c->path, sizeof(c->path), "%s", path ? path : "/");
    snprintf(c->domain, sizeof(c->domain), "%s", domain ? domain : "");
    c->secure = secure;
    c->httponly = httponly;
    snprintf(c->samesite, sizeof(c->samesite), "%s", samesite ? samesite : "");

    (void)raw;  /* encoding handled at flush time */
    return 1;
}

/* Build "Set-Cookie: ..." header string for one cookie. Caller frees. */
static inline char* u_php_sapi_cookie_header(const UPhpCookie* c) {
    char buf[8192];
    int pos = snprintf(buf, sizeof(buf), "Set-Cookie: %s=%s", c->name, c->value);

    if (c->expires > 0) {
        char timebuf[64];
        time_t t = (time_t)c->expires;
        struct tm tm;
        u_gmtime_r(&t, &tm);
        strftime(timebuf, sizeof(timebuf), "%a, %d-%b-%Y %H:%M:%S GMT", &tm);
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; Expires=%s", timebuf);
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                        "; Max-Age=%d", (int)(c->expires - (int)time(NULL)));
    }
    if (c->path[0])
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; Path=%s", c->path);
    if (c->domain[0])
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; Domain=%s", c->domain);
    if (c->secure)
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; Secure");
    if (c->httponly)
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; HttpOnly");
    if (c->samesite[0])
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "; SameSite=%s", c->samesite);

    return strdup(buf);
}

/* ── Output buffering ─────────────────────────────────────────────────── */

/* PHP ob_start() */
static inline void u_php_sapi_ob_start(void) {
    UPhpSapi* s = u_php_sapi_get();
    s->ob.active = 1;
    s->ob.level++;
}

/* Write to the output buffer (or directly if buffering is off). */
static inline void u_php_sapi_ob_write(const unsigned char* data, size_t len) {
    UPhpSapi* s = u_php_sapi_get();
    if (!s->ob.active || !s->ob.data) return;
    /* Grow if needed */
    while (s->ob.len + len > s->ob.cap) {
        s->ob.cap *= 2;
        s->ob.data = (unsigned char*)realloc(s->ob.data, s->ob.cap);
    }
    memcpy(s->ob.data + s->ob.len, data, len);
    s->ob.len += len;
}

/* PHP ob_get_contents() — returns buffer content without clearing. Caller frees. */
static inline char* u_php_sapi_ob_get_contents(size_t* len) {
    UPhpSapi* s = u_php_sapi_get();
    *len = s->ob.len;
    if (s->ob.len == 0) return strdup("");
    char* out = (char*)malloc(s->ob.len + 1);
    memcpy(out, s->ob.data, s->ob.len);
    out[s->ob.len] = '\0';
    return out;
}

/* PHP ob_get_length() */
static inline long u_php_sapi_ob_get_length(void) {
    return (long)u_php_sapi_get()->ob.len;
}

/* PHP ob_get_level() */
static inline int u_php_sapi_ob_get_level(void) {
    return u_php_sapi_get()->ob.level;
}

/* PHP ob_clean() — clear buffer without ending it. */
static inline void u_php_sapi_ob_clean(void) {
    u_php_sapi_get()->ob.len = 0;
}

/* PHP ob_end_clean() — discard buffer and end buffering at this level. */
static inline int u_php_sapi_ob_end_clean(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->ob.level <= 0) return 0;
    s->ob.len = 0;
    s->ob.level--;
    if (s->ob.level == 0) s->ob.active = 0;
    return 1;
}

/* PHP ob_get_clean() — get contents, end buffering. Caller frees. */
static inline char* u_php_sapi_ob_get_clean(size_t* len) {
    char* out = u_php_sapi_ob_get_contents(len);
    u_php_sapi_ob_end_clean();
    return out;
}

/* PHP ob_end_flush() — flush buffer to the wire and end buffering. */
static inline int u_php_sapi_ob_end_flush(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->ob.level <= 0) return 0;
    /* The actual "flush to wire" happens in the server code that reads ob.data.
     * Here we just mark the buffer as ready to send and decrement the level. */
    s->ob.level--;
    if (s->ob.level == 0) s->ob.active = 0;
    return 1;
}

/* PHP ob_flush() — send buffer contents but keep buffering active. */
static inline void u_php_sapi_ob_flush(void) {
    /* Actual send happens in the webserver loop; this marks "ready". */
    UPhpSapi* s = u_php_sapi_get();
    s->headers_sent = 1;  /* once we flush, headers are considered sent */
}

/* ── INI settings ─────────────────────────────────────────────────────── */

/* PHP ini_get() — returns value or "" if not set. */
static inline const char* u_php_sapi_ini_get(const char* key) {
    UPhpSapi* s = u_php_sapi_get();
    for (int i = 0; i < s->ini_count; i++) {
        if (strcmp(s->ini[i].key, key) == 0) return s->ini[i].value;
    }
    /* Default values for common PHP settings */
    if (strcmp(key, "memory_limit") == 0) return "128M";
    if (strcmp(key, "max_execution_time") == 0) return "30";
    if (strcmp(key, "display_errors") == 0) return "0";
    if (strcmp(key, "error_reporting") == 0) return "32767";
    if (strcmp(key, "date.timezone") == 0) return "UTC";
    if (strcmp(key, "default_charset") == 0) return "UTF-8";
    if (strcmp(key, "upload_max_filesize") == 0) return "2M";
    if (strcmp(key, "post_max_size") == 0) return "8M";
    if (strcmp(key, "session.gc_maxlifetime") == 0) return "1440";
    return "";
}

/* PHP ini_set() — returns old value (empty string if not previously set). */
static inline const char* u_php_sapi_ini_set(const char* key, const char* value) {
    UPhpSapi* s = u_php_sapi_get();
    /* Find existing */
    for (int i = 0; i < s->ini_count; i++) {
        if (strcmp(s->ini[i].key, key) == 0) {
            const char* old = strdup(s->ini[i].value);
            snprintf(s->ini[i].value, sizeof(s->ini[i].value), "%s", value);
            return old;
        }
    }
    /* Insert new */
    if (s->ini_count >= U_SAPI_MAX_INI) return "";
    UPhpIni* e = &s->ini[s->ini_count++];
    snprintf(e->key, sizeof(e->key), "%s", key);
    snprintf(e->value, sizeof(e->value), "%s", value);
    return "";
}

/* ── Error handling ───────────────────────────────────────────────────── */

static inline int u_php_sapi_error_reporting(int level) {
    UPhpSapi* s = u_php_sapi_get();
    int prev = s->error_reporting;
    if (level >= 0) s->error_reporting = level;
    return prev;
}

/* ── Callback registration (C-level) ─────────────────────────────────── */

/* register_shutdown_function — queued and run at request end */
static inline int u_php_sapi_register_shutdown(UPhpCallbackFn fn, void* ctx) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->shutdown_count >= U_SAPI_MAX_SHUTDOWN) return 0;
    s->shutdown_functions[s->shutdown_count].fn  = fn;
    s->shutdown_functions[s->shutdown_count].ctx = ctx;
    s->shutdown_count++;
    return 1;
}

/* set_error_handler — push onto stack, returns 1 on success */
static inline int u_php_sapi_set_error_handler(UPhpCallbackFn fn, void* ctx) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->error_handler_count >= U_SAPI_MAX_HANDLER_STACK) return 0;
    s->error_handlers[s->error_handler_count].fn  = fn;
    s->error_handlers[s->error_handler_count].ctx = ctx;
    s->error_handler_count++;
    return 1;
}

/* restore_error_handler — pop the last pushed handler */
static inline int u_php_sapi_restore_error_handler(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->error_handler_count <= 0) return 0;
    s->error_handler_count--;
    return 1;
}

/* set_exception_handler — push onto stack */
static inline int u_php_sapi_set_exception_handler(UPhpCallbackFn fn, void* ctx) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->exception_handler_count >= U_SAPI_MAX_HANDLER_STACK) return 0;
    s->exception_handlers[s->exception_handler_count].fn  = fn;
    s->exception_handlers[s->exception_handler_count].ctx = ctx;
    s->exception_handler_count++;
    return 1;
}

/* restore_exception_handler */
static inline int u_php_sapi_restore_exception_handler(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->exception_handler_count <= 0) return 0;
    s->exception_handler_count--;
    return 1;
}

/* register_tick_function */
static inline int u_php_sapi_register_tick(UPhpCallbackFn fn, void* ctx) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->tick_count >= U_SAPI_MAX_TICK) return 0;
    s->tick_functions[s->tick_count].fn  = fn;
    s->tick_functions[s->tick_count].ctx = ctx;
    s->tick_count++;
    return 1;
}

/* unregister_tick_function — remove by function pointer */
static inline int u_php_sapi_unregister_tick(UPhpCallbackFn fn) {
    UPhpSapi* s = u_php_sapi_get();
    for (int i = 0; i < s->tick_count; i++) {
        if (s->tick_functions[i].fn == fn) {
            memmove(&s->tick_functions[i], &s->tick_functions[i+1],
                    (size_t)(s->tick_count - i - 1) * sizeof(UPhpCallback));
            s->tick_count--;
            return 1;
        }
    }
    return 0;
}

/* ── Callback invocation ─────────────────────────────────────────────── */

/* Run all registered shutdown functions (FIFO order, like PHP). */
static inline void u_php_sapi_run_shutdown_functions(void) {
    UPhpSapi* s = u_php_sapi_get();
    for (int i = 0; i < s->shutdown_count; i++) {
        if (s->shutdown_functions[i].fn) {
            s->shutdown_functions[i].fn(s->shutdown_functions[i].ctx);
        }
    }
    s->shutdown_count = 0;
}

/* Get the current (top-of-stack) error handler, or NULL. */
static inline UPhpCallback* u_php_sapi_get_error_handler(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->error_handler_count <= 0) return NULL;
    return &s->error_handlers[s->error_handler_count - 1];
}

/* Get the current exception handler, or NULL. */
static inline UPhpCallback* u_php_sapi_get_exception_handler(void) {
    UPhpSapi* s = u_php_sapi_get();
    if (s->exception_handler_count <= 0) return NULL;
    return &s->exception_handlers[s->exception_handler_count - 1];
}

/* ── Info / metadata ──────────────────────────────────────────────────── */

static inline double u_php_sapi_request_time(int as_float) {
    UPhpSapi* s = u_php_sapi_get();
    return as_float ? s->request_time : (double)(int)s->request_time;
}

static inline int u_php_sapi_time_limit(int seconds) {
    UPhpSapi* s = u_php_sapi_get();
    int prev = s->time_limit;
    if (seconds >= 0) s->time_limit = seconds;
    return prev;
}

/* ── Full response builder (used by the C webserver at flush time) ────── */

/* Render all response headers (including Set-Cookie) as a single block.
 * Returns "Status: NNN\r\nHeader: val\r\n...\r\n". Caller frees. */
static inline char* u_php_sapi_render_headers(void) {
    UPhpSapi* s = u_php_sapi_get();
    size_t cap = 4096;
    char* buf = (char*)malloc(cap);
    int pos = 0;

    /* Status line */
    pos += snprintf(buf + pos, cap - (size_t)pos,
                    "HTTP/1.1 %d OK\r\n", s->status_code);

    /* User headers */
    for (int i = 0; i < s->header_count; i++) {
        size_t need = strlen(s->headers[i].name) + strlen(s->headers[i].value) + 8;
        while ((size_t)pos + need > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "%s: %s\r\n", s->headers[i].name, s->headers[i].value);
    }

    /* Set-Cookie headers from cookies */
    for (int i = 0; i < s->cookie_count; i++) {
        char* ck = u_php_sapi_cookie_header(&s->cookies[i]);
        size_t cklen = strlen(ck);
        while ((size_t)pos + cklen + 4 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
        pos += snprintf(buf + pos, cap - (size_t)pos, "%s\r\n", ck);
        free(ck);
    }

    /* End of headers */
    while ((size_t)pos + 4 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
    memcpy(buf + pos, "\r\n", 2);
    pos += 2;
    buf[pos] = '\0';

    s->headers_sent = 1;
    return buf;
}

#endif /* U_PHP_SAPI_H */
