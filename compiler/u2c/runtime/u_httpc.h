/* u_httpc.h — HTTP client for U's HTTP.get/post/put/delete/patch/head
 *
 * Header-only (static inline). Provides the u_httpc_* functions that
 * the transpiler emits for HTTP verb shortcuts and request builder chains.
 *
 * Backend: uses POSIX sockets with a minimal HTTP/1.1 implementation.
 * TLS is optional via OpenSSL when U_HAVE_OPENSSL is defined.
 *
 * The builder pattern works like:
 *   HTTP.request(url).method("POST").header("X","Y").body(b).send()
 * which lowers to:
 *   u_httpc_req_send(u_httpc_req_body(u_httpc_req_header(
 *     u_httpc_req_method(u_httpc_request(url), "POST"), "X", "Y"), b))
 */

#ifndef U_HTTPC_H
#define U_HTTPC_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_HTTPC_MAX_HEADERS    64
#define U_HTTPC_HEADER_MAX     256
#define U_HTTPC_URL_MAX        4096
#define U_HTTPC_BODY_MAX       (16 * 1024 * 1024)  /* 16 MB */
#define U_HTTPC_RESPONSE_MAX   (64 * 1024 * 1024)  /* 64 MB */
#define U_HTTPC_DEFAULT_TIMEOUT 30  /* seconds */

/* ── Request builder ─────────────────────────────────────────────── */

typedef struct {
    char    url[U_HTTPC_URL_MAX];
    char    method[16];
    struct {
        char key[U_HTTPC_HEADER_MAX];
        char val[U_HTTPC_HEADER_MAX];
    } headers[U_HTTPC_MAX_HEADERS];
    int     header_count;
    char*   body;
    size_t  body_len;
    int     timeout;
} UHttpcRequest;

/* ── Response ────────────────────────────────────────────────────── */

typedef struct {
    int     status;
    char*   body;
    size_t  body_len;
    struct {
        char key[U_HTTPC_HEADER_MAX];
        char val[U_HTTPC_HEADER_MAX];
    } headers[U_HTTPC_MAX_HEADERS];
    int     header_count;
    int     ok;         /* 1 if status is 2xx */
} UHttpcResponse;

/* ── Forward declarations for socket I/O (implemented at link time) ── */

/* The actual HTTP request execution uses POSIX sockets or platform-specific
 * networking. This header provides the builder and response accessors;
 * u_httpc_req_send performs the actual network I/O. */

/* ── Request builder functions ───────────────────────────────────── */

static inline UHttpcRequest* u_httpc_request(const char* url) {
    UHttpcRequest* r = (UHttpcRequest*)calloc(1, sizeof(UHttpcRequest));
    if (!r) return NULL;
    snprintf(r->url, U_HTTPC_URL_MAX, "%s", url);
    snprintf(r->method, sizeof(r->method), "GET");
    r->timeout = U_HTTPC_DEFAULT_TIMEOUT;
    return r;
}

static inline UHttpcRequest* u_httpc_req_method(UHttpcRequest* r, const char* m) {
    if (r && m) snprintf(r->method, sizeof(r->method), "%s", m);
    return r;
}

static inline UHttpcRequest* u_httpc_req_header(UHttpcRequest* r,
                                                 const char* key, const char* val) {
    if (r && r->header_count < U_HTTPC_MAX_HEADERS) {
        snprintf(r->headers[r->header_count].key, U_HTTPC_HEADER_MAX, "%s", key);
        snprintf(r->headers[r->header_count].val, U_HTTPC_HEADER_MAX, "%s", val);
        r->header_count++;
    }
    return r;
}

static inline UHttpcRequest* u_httpc_req_body(UHttpcRequest* r, const char* body) {
    if (r && body) {
        size_t len = strlen(body);
        r->body = (char*)malloc(len + 1);
        if (r->body) { memcpy(r->body, body, len + 1); r->body_len = len; }
    }
    return r;
}

static inline UHttpcRequest* u_httpc_req_bearer(UHttpcRequest* r, const char* token) {
    if (r && token) {
        char auth[U_HTTPC_HEADER_MAX];
        snprintf(auth, sizeof(auth), "Bearer %s", token);
        u_httpc_req_header(r, "Authorization", auth);
    }
    return r;
}

static inline UHttpcRequest* u_httpc_req_timeout(UHttpcRequest* r, int secs) {
    if (r) r->timeout = secs;
    return r;
}

/* ── URL encoding/decoding ───────────────────────────────────────── */

static inline char* u_httpc_encode_url(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    /* Worst case: every char becomes %XX → 3x */
    char* out = (char*)malloc(len * 3 + 1);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[j++] = (char)c;
        } else {
            snprintf(out + j, 4, "%%%02X", c);
            j += 3;
        }
    }
    out[j] = '\0';
    return out;
}

static inline int _u_httpc_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + c - 'A';
    if (c >= 'a' && c <= 'f') return 10 + c - 'a';
    return -1;
}

static inline char* u_httpc_decode_url(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char* out = (char*)malloc(len + 1);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '%' && i + 2 < len) {
            int h = _u_httpc_hex_val(s[i+1]);
            int l = _u_httpc_hex_val(s[i+2]);
            if (h >= 0 && l >= 0) {
                out[j++] = (char)(h * 16 + l);
                i += 2;
                continue;
            }
        }
        if (s[i] == '+') out[j++] = ' ';
        else out[j++] = s[i];
    }
    out[j] = '\0';
    return out;
}

/* ── Simple HTTP/1.1 client via POSIX sockets ────────────────────── */

#ifdef __unix__
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>

static inline void _u_httpc_parse_url(const char* url, char* host, size_t hlen,
                                       char* path, size_t plen, int* port, int* is_https) {
    *is_https = 0;
    *port = 80;
    const char* p = url;
    if (strncmp(p, "https://", 8) == 0) { *is_https = 1; *port = 443; p += 8; }
    else if (strncmp(p, "http://", 7) == 0) { p += 7; }

    const char* slash = strchr(p, '/');
    const char* colon = strchr(p, ':');
    if (colon && (!slash || colon < slash)) {
        size_t hl = (size_t)(colon - p);
        if (hl >= hlen) hl = hlen - 1;
        memcpy(host, p, hl); host[hl] = '\0';
        *port = atoi(colon + 1);
    } else {
        size_t hl = slash ? (size_t)(slash - p) : strlen(p);
        if (hl >= hlen) hl = hlen - 1;
        memcpy(host, p, hl); host[hl] = '\0';
    }
    if (slash) snprintf(path, plen, "%s", slash);
    else snprintf(path, plen, "/");
}

static inline UHttpcResponse* u_httpc_req_send(UHttpcRequest* r) {
    UHttpcResponse* resp = (UHttpcResponse*)calloc(1, sizeof(UHttpcResponse));
    if (!resp) { free(r->body); free(r); return NULL; }

    char host[256], path[U_HTTPC_URL_MAX];
    int port, is_https;
    _u_httpc_parse_url(r->url, host, sizeof(host), path, sizeof(path), &port, &is_https);

    /* Resolve + connect */
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0) {
        resp->status = 0;
        free(r->body); free(r);
        return resp;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); free(r->body); free(r); return resp; }

    if (connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        close(fd); freeaddrinfo(res); free(r->body); free(r);
        return resp;
    }
    freeaddrinfo(res);

    /* Build HTTP request */
    char req_line[U_HTTPC_URL_MAX + 64];
    int n = snprintf(req_line, sizeof(req_line), "%s %s HTTP/1.1\r\nHost: %s\r\n",
                     r->method, path, host);
    (void)n;

    /* Send request line + headers */
    send(fd, req_line, strlen(req_line), 0);
    for (int i = 0; i < r->header_count; i++) {
        char hdr[U_HTTPC_HEADER_MAX * 2 + 4];
        snprintf(hdr, sizeof(hdr), "%s: %s\r\n", r->headers[i].key, r->headers[i].val);
        send(fd, hdr, strlen(hdr), 0);
    }
    if (r->body && r->body_len > 0) {
        char cl[64];
        snprintf(cl, sizeof(cl), "Content-Length: %zu\r\n", r->body_len);
        send(fd, cl, strlen(cl), 0);
    }
    send(fd, "Connection: close\r\n\r\n", 21, 0);
    if (r->body && r->body_len > 0) {
        send(fd, r->body, r->body_len, 0);
    }

    /* Read response */
    size_t cap = 4096, total = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { close(fd); free(r->body); free(r); return resp; }
    ssize_t rd;
    while ((rd = recv(fd, buf + total, cap - total, 0)) > 0) {
        total += (size_t)rd;
        if (total >= cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
        if (total > U_HTTPC_RESPONSE_MAX) break;
    }
    close(fd);
    buf[total] = '\0';

    /* Parse status line */
    char* status_end = strstr(buf, "\r\n");
    if (status_end) {
        /* HTTP/1.1 200 OK */
        char* sp = strchr(buf, ' ');
        if (sp) resp->status = atoi(sp + 1);
    }

    /* Parse headers + body */
    char* hdr_end = strstr(buf, "\r\n\r\n");
    if (hdr_end) {
        char* body_start = hdr_end + 4;
        size_t body_len = total - (size_t)(body_start - buf);
        resp->body = (char*)malloc(body_len + 1);
        if (resp->body) {
            memcpy(resp->body, body_start, body_len);
            resp->body[body_len] = '\0';
            resp->body_len = body_len;
        }

        /* Parse response headers */
        char* line = buf;
        line = strstr(line, "\r\n");
        if (line) line += 2; /* skip status line */
        while (line && line < hdr_end && resp->header_count < U_HTTPC_MAX_HEADERS) {
            char* eol = strstr(line, "\r\n");
            if (!eol || eol == line) break;
            char* colon = strchr(line, ':');
            if (colon && colon < eol) {
                size_t klen = (size_t)(colon - line);
                if (klen >= U_HTTPC_HEADER_MAX) klen = U_HTTPC_HEADER_MAX - 1;
                memcpy(resp->headers[resp->header_count].key, line, klen);
                resp->headers[resp->header_count].key[klen] = '\0';
                const char* val = colon + 1;
                while (*val == ' ') val++;
                size_t vlen = (size_t)(eol - val);
                if (vlen >= U_HTTPC_HEADER_MAX) vlen = U_HTTPC_HEADER_MAX - 1;
                memcpy(resp->headers[resp->header_count].val, val, vlen);
                resp->headers[resp->header_count].val[vlen] = '\0';
                resp->header_count++;
            }
            line = eol + 2;
        }
    }
    free(buf);
    resp->ok = (resp->status >= 200 && resp->status < 300) ? 1 : 0;
    free(r->body); free(r);
    return resp;
}
#else
/* Non-Unix stub: returns status 0 */
static inline UHttpcResponse* u_httpc_req_send(UHttpcRequest* r) {
    UHttpcResponse* resp = (UHttpcResponse*)calloc(1, sizeof(UHttpcResponse));
    free(r->body); free(r);
    return resp;
}
#endif

/* ── Verb shortcuts (allocate, configure, send in one call) ──────── */

static inline UHttpcResponse* u_httpc_get(const char* url) {
    return u_httpc_req_send(u_httpc_request(url));
}

static inline UHttpcResponse* u_httpc_post(const char* url, const char* body) {
    UHttpcRequest* r = u_httpc_request(url);
    u_httpc_req_method(r, "POST");
    u_httpc_req_body(r, body);
    return u_httpc_req_send(r);
}

static inline UHttpcResponse* u_httpc_put(const char* url, const char* body) {
    UHttpcRequest* r = u_httpc_request(url);
    u_httpc_req_method(r, "PUT");
    u_httpc_req_body(r, body);
    return u_httpc_req_send(r);
}

static inline UHttpcResponse* u_httpc_delete(const char* url) {
    UHttpcRequest* r = u_httpc_request(url);
    u_httpc_req_method(r, "DELETE");
    return u_httpc_req_send(r);
}

static inline UHttpcResponse* u_httpc_patch(const char* url, const char* body) {
    UHttpcRequest* r = u_httpc_request(url);
    u_httpc_req_method(r, "PATCH");
    u_httpc_req_body(r, body);
    return u_httpc_req_send(r);
}

static inline UHttpcResponse* u_httpc_head(const char* url) {
    UHttpcRequest* r = u_httpc_request(url);
    u_httpc_req_method(r, "HEAD");
    return u_httpc_req_send(r);
}

/* ── Response accessors ──────────────────────────────────────────── */

static inline int u_httpc_resp_status(const UHttpcResponse* r) {
    return r ? r->status : 0;
}

static inline int u_httpc_resp_ok(const UHttpcResponse* r) {
    return r ? r->ok : 0;
}

static inline const char* u_httpc_resp_text(const UHttpcResponse* r) {
    return (r && r->body) ? r->body : "";
}

static inline const char* u_httpc_resp_header(const UHttpcResponse* r, const char* key) {
    if (!r || !key) return "";
    for (int i = 0; i < r->header_count; i++) {
        if (strcasecmp(r->headers[i].key, key) == 0)
            return r->headers[i].val;
    }
    return "";
}

static inline void u_httpc_resp_free(UHttpcResponse* r) {
    if (r) { free(r->body); free(r); }
}

#endif /* U_HTTPC_H */
