/*
 * u_http.h — HTTP/1.1 engine for the U runtime
 *
 * Header-only (static inline). #include from u_runtime.h after
 * u_platform.h, u_slab.h, u_request.h and the system headers they pull in.
 *
 * Wave 1: Core HTTP/1.1 (parser, response, static files, compression)
 * Wave 2: Routing (query parsing, pattern matching, virtual hosts)
 */

#ifndef U_HTTP_H
#define U_HTTP_H

/* These two are not always pulled in by the system headers u_runtime.h
   includes, so we include them unconditionally here. */
#include <strings.h>    /* strcasecmp */
#include <sys/time.h>   /* struct timeval */

/* ------------------------------------------------------------------ */
/*  Platform glue                                                      */
/* ------------------------------------------------------------------ */

#ifdef __linux__
#  include <sys/epoll.h>
#  include <sys/sendfile.h>
#  include <netinet/tcp.h>
#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0x4000
#  endif
#elif defined(__APPLE__)
#  include <sys/event.h>
#  include <sys/uio.h>   /* sendfile on macOS */
#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0
#  endif
#  ifndef TCP_CORK
#    define TCP_CORK TCP_NOPUSH
#  endif
#else
#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0
#  endif
#endif

/* ------------------------------------------------------------------ */
/*  Constants                                                          */
/* ------------------------------------------------------------------ */

#define U_HTTP_MAX_HEADERS        64
#define U_HTTP_MAX_HEADER_SIZE    8192
#define U_HTTP_MAX_BODY_DEFAULT   (2 * 1024 * 1024)  /* 2 MiB */
#define U_HTTP_MAX_CHUNKED_BODY   (8 * 1024 * 1024)  /* 8 MiB cap for chunked */
#define U_HTTP_MAX_URI_LEN        2048
#define U_HTTP_KEEPALIVE_MAX      100
#define U_HTTP_IDLE_TIMEOUT_S     30
#define U_HTTP_MAX_QUERY_PARAMS   64
#define U_HTTP_MAX_ROUTES         256
#define U_HTTP_MAX_ROUTE_PARAMS   16
#define U_HTTP_MAX_BLOCKED        32
#define U_HTTP_COMPRESS_MIN       256
#define U_HTTP_SENDFILE_CHUNK     (256 * 1024)

/* ================================================================== */
/*  WAVE 1 — Core HTTP/1.1                                             */
/* ================================================================== */

/* ---------- Header map -------------------------------------------- */

typedef struct {
    const char *name;
    const char *value;
} UHttpHeaderEntry;

typedef struct {
    UHttpHeaderEntry entries[U_HTTP_MAX_HEADERS];
    int              count;
} UHttpHeaders;

static inline void u_http_headers_init(UHttpHeaders *h) {
    h->count = 0;
}

static inline int u_http_headers_add(UHttpHeaders *h,
                                     const char *name,
                                     const char *value) {
    if (h->count >= U_HTTP_MAX_HEADERS) return -1;
    h->entries[h->count].name  = name;
    h->entries[h->count].value = value;
    h->count++;
    return 0;
}

/* Case-insensitive lookup; returns NULL when absent. */
static inline const char *u_http_headers_get(const UHttpHeaders *h,
                                             const char *name) {
    for (int i = 0; i < h->count; i++) {
        if (strcasecmp(h->entries[i].name, name) == 0)
            return h->entries[i].value;
    }
    return NULL;
}

/* ---------- Parsed request ---------------------------------------- */

typedef struct {
    /* Request line */
    char         method[16];
    char         path[2048];
    char         query[2048];
    int          version_major;
    int          version_minor;

    /* Headers */
    UHttpHeaders headers;

    /* Derived */
    const char  *host;
    int          keep_alive;

    /* Body (may point into slab memory) */
    char        *body;
    size_t       body_len;
    size_t       content_length;
} UHttpRequest;

/* ---------- URL decode -------------------------------------------- */

static inline int u_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + c - 'a';
    if (c >= 'A' && c <= 'F') return 10 + c - 'A';
    return -1;
}

/*
 * Decode in place.  Returns decoded length.
 * Turns '+' into space (query-string convention).
 */
static inline size_t u_url_decode(char *s, size_t len) {
    size_t ri = 0, wi = 0;
    while (ri < len) {
        if (s[ri] == '%' && ri + 2 < len) {
            int hi = u_hex_digit(s[ri + 1]);
            int lo = u_hex_digit(s[ri + 2]);
            if (hi >= 0 && lo >= 0) {
                char decoded = (char)((hi << 4) | lo);
                /* Reject encoded null bytes — they truncate C strings and
                   enable path-truncation attacks (e.g. /safe%00/../etc/passwd). */
                if (decoded == '\0') { s[wi] = '\0'; return wi; }
                s[wi++] = decoded;
                ri += 3;
                continue;
            }
        }
        if (s[ri] == '+') {
            s[wi++] = ' ';
            ri++;
        } else {
            s[wi++] = s[ri++];
        }
    }
    s[wi] = '\0';
    return wi;
}

/* ---------- Status text ------------------------------------------- */

static inline const char *u_http_status_text(int code) {
    switch (code) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 416: return "Range Not Satisfiable";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return "Unknown";
    }
}

/* ---------- MIME types --------------------------------------------- */

typedef struct {
    const char *ext;
    const char *mime;
} UMimeEntry;

static const UMimeEntry u_mime_table[] = {
    /* Text / code */
    { "html", "text/html; charset=utf-8" },
    { "htm",  "text/html; charset=utf-8" },
    { "css",  "text/css; charset=utf-8" },
    { "js",   "application/javascript; charset=utf-8" },
    { "mjs",  "application/javascript; charset=utf-8" },
    { "json", "application/json; charset=utf-8" },
    { "xml",  "application/xml; charset=utf-8" },
    { "txt",  "text/plain; charset=utf-8" },
    { "md",   "text/markdown; charset=utf-8" },
    { "csv",  "text/csv; charset=utf-8" },
    { "yaml", "text/yaml; charset=utf-8" },
    { "yml",  "text/yaml; charset=utf-8" },
    { "log",  "text/plain; charset=utf-8" },
    { "map",  "application/json" },

    /* Images */
    { "png",  "image/png" },
    { "jpg",  "image/jpeg" },
    { "jpeg", "image/jpeg" },
    { "gif",  "image/gif" },
    { "webp", "image/webp" },
    { "svg",  "image/svg+xml" },
    { "bmp",  "image/bmp" },
    { "ico",  "image/x-icon" },
    { "avif", "image/avif" },

    /* Fonts */
    { "woff",  "font/woff" },
    { "woff2", "font/woff2" },
    { "ttf",   "font/ttf" },
    { "otf",   "font/otf" },

    /* Audio */
    { "mp3", "audio/mpeg" },
    { "wav", "audio/wav" },
    { "ogg", "audio/ogg" },

    /* Video */
    { "mp4",  "video/mp4" },
    { "webm", "video/webm" },

    /* Other */
    { "pdf",  "application/pdf" },
    { "zip",  "application/zip" },
    { "wasm", "application/wasm" },
};

static inline const char *u_mime_from_ext(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot || dot == path) return "application/octet-stream";
    const char *ext = dot + 1;
    size_t n = sizeof(u_mime_table) / sizeof(u_mime_table[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcasecmp(ext, u_mime_table[i].ext) == 0)
            return u_mime_table[i].mime;
    }
    return "application/octet-stream";
}

/* Returns nonzero if the MIME type is compressible. */
static inline int u_mime_compressible(const char *mime) {
    if (!mime) return 0;
    if (strncmp(mime, "text/", 5) == 0) return 1;
    if (strstr(mime, "javascript")) return 1;
    if (strstr(mime, "json")) return 1;
    if (strstr(mime, "xml")) return 1;
    if (strstr(mime, "svg")) return 1;
    if (strstr(mime, "wasm")) return 1;
    return 0;
}

/* ---------- HTTP parser ------------------------------------------- */

/*
 * Receive into buf until we see \r\n\r\n or the buffer is full.
 * Returns total bytes in buf, or -1 on error/timeout, 0 on clean close.
 */
static inline ssize_t u_http_read_headers(int fd, char *buf, size_t cap) {
    size_t total = 0;
    while (total < cap) {
        ssize_t n = recv(fd, buf + total, cap - total, 0);
        if (n <= 0) return (n == 0) ? 0 : -1;
        total += (size_t)n;
        /* Scan only the newly arrived bytes (minus 3, to catch boundary). */
        size_t scan_start = (total > (size_t)n + 3) ? total - (size_t)n - 3 : 0;
        for (size_t i = scan_start; i + 3 < total; i++) {
            if (buf[i]   == '\r' && buf[i+1] == '\n' &&
                buf[i+2] == '\r' && buf[i+3] == '\n') {
                return (ssize_t)total;
            }
        }
    }
    return -1; /* header too large */
}

/*
 * Parse request line + headers out of a raw buffer.
 * `buf` is modified in place (NUL-terminated tokens).
 * `buf_len` is total bytes available (may include body start).
 * Returns pointer to the first body byte inside buf, or NULL on error.
 * Sets *header_end_offset to the offset just past the blank line.
 */
static inline char *u_http_parse(char *buf, size_t buf_len,
                                 UHttpRequest *req,
                                 size_t *header_end_offset) {
    memset(req, 0, sizeof(*req));
    req->version_major = 1;
    req->version_minor = 1;
    req->keep_alive    = 1;  /* HTTP/1.1 default */
    u_http_headers_init(&req->headers);

    /* Find end of headers. */
    char *hdr_end = NULL;
    for (size_t i = 0; i + 3 < buf_len; i++) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') {
            hdr_end = buf + i;
            break;
        }
    }
    if (!hdr_end) return NULL;

    size_t hoff = (size_t)(hdr_end - buf) + 4;
    if (header_end_offset) *header_end_offset = hoff;

    /* --- Request line ------------------------------------------------ */
    char *line = buf;
    char *line_end = strstr(line, "\r\n");
    if (!line_end) return NULL;
    *line_end = '\0';

    /* Method */
    char *sp = strchr(line, ' ');
    if (!sp) return NULL;
    size_t mlen = (size_t)(sp - line);
    if (mlen >= sizeof(req->method)) return NULL;
    memcpy(req->method, line, mlen);
    req->method[mlen] = '\0';

    /* URI */
    char *uri = sp + 1;
    sp = strchr(uri, ' ');
    if (!sp) return NULL;
    *sp = '\0';

    /* Split path?query */
    char *qmark = strchr(uri, '?');
    if (qmark) {
        *qmark = '\0';
        size_t qlen = strlen(qmark + 1);
        if (qlen >= sizeof(req->query)) qlen = sizeof(req->query) - 1;
        memcpy(req->query, qmark + 1, qlen);
        req->query[qlen] = '\0';
    }
    size_t plen = strlen(uri);
    if (plen >= sizeof(req->path)) plen = sizeof(req->path) - 1;
    memcpy(req->path, uri, plen);
    req->path[plen] = '\0';
    u_url_decode(req->path, plen);

    /* Version */
    char *ver = sp + 1;
    if (strncmp(ver, "HTTP/", 5) == 0) {
        sscanf(ver + 5, "%d.%d", &req->version_major, &req->version_minor);
    }
    if (req->version_minor == 0) req->keep_alive = 0;

    /* --- Headers ----------------------------------------------------- */
    char *p = line_end + 2;
    while (p < hdr_end) {
        char *eol = strstr(p, "\r\n");
        if (!eol) break;
        *eol = '\0';
        char *colon = strchr(p, ':');
        if (colon) {
            *colon = '\0';
            char *val = colon + 1;
            while (*val == ' ' || *val == '\t') val++;
            /* Trim trailing whitespace from value. */
            char *vtail = eol - 1;
            while (vtail > val && (*vtail == ' ' || *vtail == '\t')) {
                *vtail = '\0';
                vtail--;
            }
            u_http_headers_add(&req->headers, p, val);
        }
        p = eol + 2;
    }

    /* Derived fields. */
    req->host = u_http_headers_get(&req->headers, "Host");

    const char *conn = u_http_headers_get(&req->headers, "Connection");
    if (conn) {
        if (strcasecmp(conn, "close") == 0)      req->keep_alive = 0;
        if (strcasecmp(conn, "keep-alive") == 0)  req->keep_alive = 1;
    }

    const char *cl = u_http_headers_get(&req->headers, "Content-Length");
    if (cl) {
        char *end = NULL;
        unsigned long long raw = strtoull(cl, &end, 10);
        /* Reject non-numeric, negative, or absurdly large Content-Length.
           Prevents integer overflow and allocation-bomb DoS. */
        if (!end || end == cl || *end != '\0' || raw > (unsigned long long)SIZE_MAX)
            return NULL;
        req->content_length = (size_t)raw;
    } else {
        req->content_length = 0;
    }

    /* Return pointer to body data already in the buffer. */
    return buf + hoff;
}

/*
 * Read a fixed-length body (Content-Length known).
 * `already` points to body bytes already received during header read;
 * `already_len` is how many such bytes we have.
 * The full body is assembled into `out` (caller-allocated, content_length bytes).
 * Returns 0 on success, -1 on error.
 */
static inline int u_http_read_body(int fd, char *out, size_t content_length,
                                   const char *already, size_t already_len) {
    if (already_len > content_length) already_len = content_length;
    if (already_len > 0) memcpy(out, already, already_len);
    size_t got = already_len;
    while (got < content_length) {
        ssize_t n = recv(fd, out + got, content_length - got, 0);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

/*
 * Read a chunked transfer-encoded body.
 * Allocates the output buffer with malloc(); caller must free().
 * Sets *out_len on success.  Returns the buffer, or NULL on error.
 */
static inline char *u_http_read_chunked(int fd, size_t *out_len,
                                        const char *already,
                                        size_t already_len) {
    /* We maintain a linear read buffer and parse chunks from it. */
    size_t cap   = (already_len > 4096) ? already_len * 2 : 8192;
    char  *rbuf  = (char *)malloc(cap);
    if (!rbuf) return NULL;
    size_t rlen  = 0;

    if (already_len > 0) {
        memcpy(rbuf, already, already_len);
        rlen = already_len;
    }

    size_t body_cap = 4096;
    char  *body     = (char *)malloc(body_cap);
    if (!body) { free(rbuf); return NULL; }
    size_t body_len = 0;

    size_t pos = 0; /* parse cursor in rbuf */

    for (;;) {
        /* Ensure we have data to parse a chunk-size line. */
        for (;;) {
            /* Look for CRLF in the unparsed portion. */
            int found_crlf = 0;
            for (size_t i = pos; i + 1 < rlen; i++) {
                if (rbuf[i] == '\r' && rbuf[i + 1] == '\n') {
                    found_crlf = 1;
                    break;
                }
            }
            if (found_crlf) break;

            /* Need more data. */
            if (rlen + 4096 > cap) {
                cap *= 2;
                char *tmp = (char *)realloc(rbuf, cap);
                if (!tmp) goto fail;
                rbuf = tmp;
            }
            ssize_t n = recv(fd, rbuf + rlen, cap - rlen, 0);
            if (n <= 0) goto fail;
            rlen += (size_t)n;
        }

        /* Find the CRLF. */
        char *crlf = NULL;
        for (size_t i = pos; i + 1 < rlen; i++) {
            if (rbuf[i] == '\r' && rbuf[i + 1] == '\n') {
                crlf = rbuf + i;
                break;
            }
        }

        /* Parse hex chunk size. */
        size_t chunk_sz = 0;
        for (size_t i = pos; rbuf + i < crlf; i++) {
            int d = u_hex_digit(rbuf[i]);
            if (d < 0) break; /* ignore chunk extensions */
            chunk_sz = chunk_sz * 16 + (size_t)d;
        }
        pos = (size_t)(crlf - rbuf) + 2;

        if (chunk_sz == 0) break; /* last chunk */

        /* Read chunk_sz bytes of data + trailing CRLF. */
        size_t need = chunk_sz + 2;
        while (rlen - pos < need) {
            if (rlen + 4096 > cap) {
                cap *= 2;
                char *tmp = (char *)realloc(rbuf, cap);
                if (!tmp) goto fail;
                rbuf = tmp;
            }
            ssize_t n = recv(fd, rbuf + rlen, cap - rlen, 0);
            if (n <= 0) goto fail;
            rlen += (size_t)n;
        }

        /* Enforce total chunked body limit to prevent OOM DoS. */
        if (body_len + chunk_sz > U_HTTP_MAX_CHUNKED_BODY) goto fail;

        /* Append to body. */
        if (body_len + chunk_sz > body_cap) {
            while (body_len + chunk_sz > body_cap) body_cap *= 2;
            if (body_cap > U_HTTP_MAX_CHUNKED_BODY) body_cap = U_HTTP_MAX_CHUNKED_BODY;
            char *tmp = (char *)realloc(body, body_cap);
            if (!tmp) goto fail;
            body = tmp;
        }
        memcpy(body + body_len, rbuf + pos, chunk_sz);
        body_len += chunk_sz;
        pos += chunk_sz + 2; /* skip trailing CRLF */
    }

    free(rbuf);
    *out_len = body_len;
    return body;

fail:
    free(rbuf);
    free(body);
    return NULL;
}

/* ---------- Response builder -------------------------------------- */

typedef struct {
    int          status;
    UHttpHeaders headers;
    char        *body;
    size_t       body_len;
    int          chunked;
    int          keep_alive;
    int          headers_sent; /* nonzero once status line + headers are flushed */
} UHttpResponse;

static inline void u_http_response_init(UHttpResponse *resp) {
    memset(resp, 0, sizeof(*resp));
    resp->status     = 200;
    resp->keep_alive = 1;
    u_http_headers_init(&resp->headers);
}

/* Write all of `data` to fd, handling short writes. */
static inline int u_http_send_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/*
 * Serialize and send the response.
 *
 * First call (headers_sent == 0): sends status line, headers, and body.
 * Subsequent calls with chunked: sends body as a chunk.
 * Call with body==NULL and chunked to flush the terminating chunk.
 */
static inline int u_http_response_send(int fd, UHttpResponse *resp) {
    /* --- Chunked continuation ---------------------------------------- */
    if (resp->headers_sent && resp->chunked) {
        if (resp->body && resp->body_len > 0) {
            char hdr[32];
            int hlen = snprintf(hdr, sizeof(hdr), "%zx\r\n", resp->body_len);
            if (u_http_send_all(fd, hdr, (size_t)hlen) < 0) return -1;
            if (u_http_send_all(fd, resp->body, resp->body_len) < 0) return -1;
            if (u_http_send_all(fd, "\r\n", 2) < 0) return -1;
        } else {
            /* Terminating chunk. */
            if (u_http_send_all(fd, "0\r\n\r\n", 5) < 0) return -1;
        }
        return 0;
    }

    /* --- Full response ----------------------------------------------- */

    /* TCP_CORK: batch header + body into fewer packets. */
#if defined(TCP_CORK) || defined(TCP_NOPUSH)
    int cork = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_CORK, &cork, sizeof(cork));
#endif

    /* Status line. */
    char line[128];
    int llen = snprintf(line, sizeof(line), "HTTP/1.1 %d %s\r\n",
                        resp->status, u_http_status_text(resp->status));
    if (u_http_send_all(fd, line, (size_t)llen) < 0) goto fail_uncork;

    /* Connection header. */
    if (resp->keep_alive)
        u_http_send_all(fd, "Connection: keep-alive\r\n", 23);
    else
        u_http_send_all(fd, "Connection: close\r\n", 19);

    /* Content-Length or Transfer-Encoding. */
    if (resp->chunked) {
        u_http_send_all(fd, "Transfer-Encoding: chunked\r\n", 28);
    } else if (resp->body) {
        char cl[64];
        int clen = snprintf(cl, sizeof(cl),
                            "Content-Length: %zu\r\n", resp->body_len);
        u_http_send_all(fd, cl, (size_t)clen);
    } else {
        u_http_send_all(fd, "Content-Length: 0\r\n", 18);
    }

    /* User-supplied headers. */
    for (int i = 0; i < resp->headers.count; i++) {
        const char *n = resp->headers.entries[i].name;
        const char *v = resp->headers.entries[i].value;
        size_t nlen = strlen(n), vlen = strlen(v);
        u_http_send_all(fd, n, nlen);
        u_http_send_all(fd, ": ", 2);
        u_http_send_all(fd, v, vlen);
        u_http_send_all(fd, "\r\n", 2);
    }

    /* Blank line ends headers. */
    u_http_send_all(fd, "\r\n", 2);
    resp->headers_sent = 1;

    /* Body. */
    if (resp->chunked && resp->body && resp->body_len > 0) {
        char hdr[32];
        int hlen = snprintf(hdr, sizeof(hdr), "%zx\r\n", resp->body_len);
        u_http_send_all(fd, hdr, (size_t)hlen);
        u_http_send_all(fd, resp->body, resp->body_len);
        u_http_send_all(fd, "\r\n", 2);
    } else if (resp->body && resp->body_len > 0) {
        u_http_send_all(fd, resp->body, resp->body_len);
    }

    /* Uncork to flush. */
#if defined(TCP_CORK) || defined(TCP_NOPUSH)
    cork = 0;
    setsockopt(fd, IPPROTO_TCP, TCP_CORK, &cork, sizeof(cork));
#endif
    return 0;

fail_uncork:
#if defined(TCP_CORK) || defined(TCP_NOPUSH)
    cork = 0;
    setsockopt(fd, IPPROTO_TCP, TCP_CORK, &cork, sizeof(cork));
#endif
    return -1;
}

/* ---------- Compression (gzip) ------------------------------------ */

#ifdef U_HAVE_ZLIB

/*
 * Gzip-compress `in` into a malloc'd buffer.  Returns the buffer and
 * sets *out_len.  Returns NULL on failure.
 */
static inline char *u_http_gzip(const char *in, size_t in_len,
                                size_t *out_len) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    /* windowBits = 15 + 16 produces a gzip wrapper. */
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                     15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return NULL;

    size_t bound = deflateBound(&zs, (uLong)in_len);
    char *out = (char *)malloc(bound);
    if (!out) { deflateEnd(&zs); return NULL; }

    zs.next_in   = (Bytef *)in;
    zs.avail_in  = (uInt)in_len;
    zs.next_out  = (Bytef *)out;
    zs.avail_out = (uInt)bound;

    if (deflate(&zs, Z_FINISH) != Z_STREAM_END) {
        free(out);
        deflateEnd(&zs);
        return NULL;
    }
    *out_len = zs.total_out;
    deflateEnd(&zs);
    return out;
}

/*
 * Compress the response body in place (replaces resp->body) if the
 * client accepts gzip and the content type is compressible.
 * The original body must have been malloc'd; it is freed on success.
 */
static inline void u_http_maybe_compress(UHttpResponse *resp,
                                         const UHttpRequest *req) {
    if (!resp->body || resp->body_len < U_HTTP_COMPRESS_MIN) return;

    const char *ae = u_http_headers_get(&req->headers, "Accept-Encoding");
    if (!ae || !strstr(ae, "gzip")) return;

    const char *ct = u_http_headers_get(&resp->headers, "Content-Type");
    if (!u_mime_compressible(ct)) return;

    size_t gz_len = 0;
    char *gz = u_http_gzip(resp->body, resp->body_len, &gz_len);
    if (!gz) return;
    if (gz_len >= resp->body_len) { free(gz); return; } /* not smaller */

    free(resp->body);
    resp->body     = gz;
    resp->body_len = gz_len;
    u_http_headers_add(&resp->headers, "Content-Encoding", "gzip");
    u_http_headers_add(&resp->headers, "Vary", "Accept-Encoding");
}

#endif /* U_HAVE_ZLIB */

/* ---------- ETag / caching helpers -------------------------------- */

static inline void u_http_make_etag(char *buf, size_t cap,
                                    time_t mtime, off_t size) {
    snprintf(buf, cap, "\"%lx-%lx\"",
             (unsigned long)mtime, (unsigned long)size);
}

/* ---------- sendfile abstraction ---------------------------------- */

static inline ssize_t u_http_sendfile(int out_fd, int in_fd,
                                      off_t *offset, size_t count) {
#ifdef __linux__
    return sendfile(out_fd, in_fd, offset, count);
#elif defined(__APPLE__)
    off_t len = (off_t)count;
    int rc = sendfile(in_fd, out_fd, *offset, &len, NULL, 0);
    if (rc == -1 && errno != EAGAIN) return -1;
    *offset += len;
    return (ssize_t)len;
#else
    /* Fallback: pread + write loop. */
    char tmp[8192];
    size_t total = 0;
    while (total < count) {
        size_t want = count - total;
        if (want > sizeof(tmp)) want = sizeof(tmp);
        ssize_t r = pread(in_fd, tmp, want, *offset + (off_t)total);
        if (r <= 0) break;
        if (u_http_send_all(out_fd, tmp, (size_t)r) < 0) return -1;
        total += (size_t)r;
    }
    *offset += (off_t)total;
    return (ssize_t)total;
#endif
}

/* ---------- Path safety ------------------------------------------- */

/* Reject paths containing ".." components (directory traversal). */
static inline int u_http_path_is_safe(const char *path) {
    const char *p = path;
    while (*p) {
        if (p[0] == '.' && p[1] == '.') {
            char after = p[2];
            if (after == '/' || after == '\0' || after == '?')
                return 0;
        }
        const char *next = strchr(p, '/');
        if (!next) break;
        p = next + 1;
    }
    return 1;
}

/* ---------- Static file serving ----------------------------------- */

/*
 * Serve a file from disk.
 * `full_path` is the resolved filesystem path.
 * Handles ETag/If-None-Match, Range requests, and sendfile.
 * Returns 0 on success, -1 if the file cannot be served.
 */
static inline int u_http_serve_file(int fd, UHttpRequest *req,
                                    const char *full_path) {
    struct stat st;
    if (stat(full_path, &st) < 0) return -1;

    /* If it is a directory, try index.html inside it. */
    char idx_path[4096];
    if (S_ISDIR(st.st_mode)) {
        snprintf(idx_path, sizeof(idx_path), "%s/index.html", full_path);
        if (stat(idx_path, &st) < 0) return -1;
        full_path = idx_path;
    }

    if (!S_ISREG(st.st_mode)) return -1;

    /* ETag: "mtime_hex-size_hex" */
    char etag[64];
    u_http_make_etag(etag, sizeof(etag), st.st_mtime, st.st_size);

    const char *inm = u_http_headers_get(&req->headers, "If-None-Match");
    if (inm && strcmp(inm, etag) == 0) {
        /* 304 Not Modified */
        UHttpResponse resp;
        u_http_response_init(&resp);
        resp.status     = 304;
        resp.keep_alive = req->keep_alive;
        u_http_headers_add(&resp.headers, "ETag", etag);
        u_http_headers_add(&resp.headers, "Cache-Control", "public, max-age=0");
        return u_http_response_send(fd, &resp);
    }

    int file_fd = open(full_path, O_RDONLY);
    if (file_fd < 0) return -1;

    const char *mime = u_mime_from_ext(full_path);

    /* --- Range support ----------------------------------------------- */
    const char *range_hdr = u_http_headers_get(&req->headers, "Range");
    off_t range_start = 0;
    off_t range_end   = st.st_size - 1;
    int   is_range    = 0;

    if (range_hdr && strncmp(range_hdr, "bytes=", 6) == 0 &&
        st.st_size > 0) {
        const char *spec = range_hdr + 6;
        if (spec[0] == '-') {
            /* bytes=-SUFFIX */
            off_t suffix = (off_t)strtoull(spec + 1, NULL, 10);
            if (suffix > 0 && suffix <= st.st_size) {
                range_start = st.st_size - suffix;
                is_range = 1;
            }
        } else {
            char *dash = NULL;
            off_t s = (off_t)strtoull(spec, &dash, 10);
            if (dash && *dash == '-') {
                if (*(dash + 1) != '\0') {
                    off_t e = (off_t)strtoull(dash + 1, NULL, 10);
                    if (s <= e && e < st.st_size) {
                        range_start = s;
                        range_end   = e;
                        is_range    = 1;
                    }
                } else {
                    /* bytes=START- (open-ended) */
                    if (s < st.st_size) {
                        range_start = s;
                        is_range    = 1;
                    }
                }
            }
        }

        if (is_range && range_start > range_end) is_range = 0;
        if (is_range && range_start >= st.st_size) {
            /* 416 Range Not Satisfiable */
            close(file_fd);
            UHttpResponse resp;
            u_http_response_init(&resp);
            resp.status     = 416;
            resp.keep_alive = req->keep_alive;
            char cr[64];
            snprintf(cr, sizeof(cr), "bytes */%lld", (long long)st.st_size);
            u_http_headers_add(&resp.headers, "Content-Range", cr);
            return u_http_response_send(fd, &resp);
        }
    }

    off_t send_len = is_range ? (range_end - range_start + 1) : st.st_size;

    /* --- Build and send response head -------------------------------- */
#if defined(TCP_CORK) || defined(TCP_NOPUSH)
    int cork = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_CORK, &cork, sizeof(cork));
#endif

    char head[1024];
    int hlen = 0;

    if (is_range) {
        hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                         "HTTP/1.1 206 Partial Content\r\n");
        hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                         "Content-Range: bytes %lld-%lld/%lld\r\n",
                         (long long)range_start, (long long)range_end,
                         (long long)st.st_size);
    } else {
        hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                         "HTTP/1.1 200 OK\r\n");
        hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                         "Accept-Ranges: bytes\r\n");
    }

    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                     "Content-Type: %s\r\n", mime);
    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                     "Content-Length: %lld\r\n", (long long)send_len);
    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                     "ETag: %s\r\n", etag);
    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                     "Cache-Control: public, max-age=0\r\n");
    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen,
                     "Connection: %s\r\n",
                     req->keep_alive ? "keep-alive" : "close");
    hlen += snprintf(head + hlen, sizeof(head) - (size_t)hlen, "\r\n");

    if (u_http_send_all(fd, head, (size_t)hlen) < 0) {
        close(file_fd);
        goto done_uncork;
    }

    /* HEAD requests: no body. */
    if (strcmp(req->method, "HEAD") == 0) {
        close(file_fd);
        goto done_uncork;
    }

    /* --- Send body via sendfile (or fallback) ------------------------ */
    off_t offset = range_start;
    off_t remain = send_len;
    while (remain > 0) {
        size_t chunk = (remain > U_HTTP_SENDFILE_CHUNK)
                       ? U_HTTP_SENDFILE_CHUNK : (size_t)remain;
        ssize_t n = u_http_sendfile(fd, file_fd, &offset, chunk);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        remain -= n;
    }

    close(file_fd);

done_uncork:
#if defined(TCP_CORK) || defined(TCP_NOPUSH)
    cork = 0;
    setsockopt(fd, IPPROTO_TCP, TCP_CORK, &cork, sizeof(cork));
#endif
    return (remain > 0) ? -1 : 0;
}

/* ---------- Error helper ------------------------------------------ */

static inline int u_http_send_error(int fd, int status,
                                    const char *body_text,
                                    int keep_alive) {
    UHttpResponse resp;
    u_http_response_init(&resp);
    resp.status     = status;
    resp.keep_alive = keep_alive;

    char buf[512];
    int blen;
    if (body_text) {
        blen = snprintf(buf, sizeof(buf), "%s", body_text);
    } else {
        blen = snprintf(buf, sizeof(buf),
                        "<html><body><h1>%d %s</h1></body></html>",
                        status, u_http_status_text(status));
    }
    resp.body     = buf;
    resp.body_len = (size_t)blen;
    u_http_headers_add(&resp.headers, "Content-Type",
                       body_text ? "text/plain; charset=utf-8"
                                 : "text/html; charset=utf-8");
    return u_http_response_send(fd, &resp);
}

/* ---------- Connection handler ------------------------------------ */

/*
 * Route handler signature.
 * The handler can either:
 *   - Set resp->body / resp->body_len and return (dispatch sends it), or
 *   - Call u_http_response_send() itself for streaming.
 */
typedef void (*u_http_handler_fn)(int fd, UHttpRequest *req,
                                  UHttpResponse *resp);

/*
 * Handle one connection: read requests in a keep-alive loop.
 * Closes fd when done.
 */
static inline void u_http_handle_connection(int fd,
                                            u_http_handler_fn handler) {
    /* Set recv timeout for idle connections. */
    struct timeval tv;
    tv.tv_sec  = U_HTTP_IDLE_TIMEOUT_S;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char hdr_buf[U_HTTP_MAX_HEADER_SIZE];
    int  req_count = 0;

    while (req_count < U_HTTP_KEEPALIVE_MAX) {
        /* Read headers. */
        ssize_t hdr_len = u_http_read_headers(fd, hdr_buf,
                                              sizeof(hdr_buf));
        if (hdr_len <= 0) break; /* clean close or error */

        /* Parse. */
        UHttpRequest req;
        size_t hdr_end_off = 0;
        char *body_start = u_http_parse(hdr_buf, (size_t)hdr_len,
                                        &req, &hdr_end_off);
        if (!body_start) {
            u_http_send_error(fd, 400, NULL, 0);
            break;
        }

        /* Reject excessively long URIs. */
        if (strlen(req.path) >= U_HTTP_MAX_URI_LEN) {
            u_http_send_error(fd, 414, NULL, 0);
            break;
        }

        /* HTTP/1.1 requires a Host header. */
        if (req.version_major >= 1 && req.version_minor >= 1 && !req.host) {
            u_http_send_error(fd, 400, "Missing Host header", req.keep_alive);
            if (!req.keep_alive) break;
            req_count++;
            continue;
        }

        /* Read body if present. */
        size_t already_len = (size_t)hdr_len - hdr_end_off;
        char *body_alloc = NULL;

        const char *te = u_http_headers_get(&req.headers,
                                            "Transfer-Encoding");
        if (te && strstr(te, "chunked")) {
            size_t blen = 0;
            body_alloc = u_http_read_chunked(fd, &blen,
                                             body_start, already_len);
            if (!body_alloc) {
                u_http_send_error(fd, 400, NULL, 0);
                break;
            }
            req.body     = body_alloc;
            req.body_len = blen;
        } else if (req.content_length > 0) {
            if (req.content_length > U_HTTP_MAX_BODY_DEFAULT) {
                u_http_send_error(fd, 413, NULL, req.keep_alive);
                if (!req.keep_alive) break;
                /* Drain the oversized body before reusing the connection. */
                size_t drain = req.content_length;
                if (already_len < drain) drain -= already_len;
                else drain = 0;
                char sink[4096];
                while (drain > 0) {
                    size_t want = drain > sizeof(sink) ? sizeof(sink) : drain;
                    ssize_t n = recv(fd, sink, want, 0);
                    if (n <= 0) goto done;
                    drain -= (size_t)n;
                }
                req_count++;
                continue;
            }
            body_alloc = (char *)malloc(req.content_length + 1);
            if (!body_alloc) {
                u_http_send_error(fd, 500, NULL, 0);
                break;
            }
            if (u_http_read_body(fd, body_alloc, req.content_length,
                                 body_start, already_len) < 0) {
                free(body_alloc);
                break;
            }
            body_alloc[req.content_length] = '\0';
            req.body     = body_alloc;
            req.body_len = req.content_length;
        } else {
            req.body     = NULL;
            req.body_len = 0;
        }

        /* Prepare response and call handler. */
        UHttpResponse resp;
        u_http_response_init(&resp);
        resp.keep_alive = req.keep_alive;

        handler(fd, &req, &resp);

        /* If handler did not send headers itself, send now. */
        if (!resp.headers_sent) {
            u_http_response_send(fd, &resp);
        } else if (resp.chunked) {
            /* Flush the terminating chunk if the handler used chunked
               streaming but did not send the terminator. */
            char *saved_body = resp.body;
            resp.body     = NULL;
            resp.body_len = 0;
            u_http_response_send(fd, &resp);
            resp.body = saved_body;
        }

        free(body_alloc);

        if (!req.keep_alive || !resp.keep_alive) break;
        req_count++;
    }

done:
    close(fd);
}

/* ---------- Accept loop ------------------------------------------- */

/*
 * Accept connections and dispatch them (blocking, single-threaded).
 * `listen_fd` is a bound, listening socket.
 * Wraps each connection in u_request_begin() / u_request_end()
 * so the slab allocator has per-request scope.
 */
static inline void u_http_serve(int listen_fd,
                                u_http_handler_fn handler) {
    for (;;) {
        struct sockaddr_in addr;
        socklen_t alen = sizeof(addr);
        int client = accept(listen_fd, (struct sockaddr *)&addr, &alen);
        if (client < 0) {
            if (errno == EINTR) continue;
            break;
        }

        /* Disable Nagle for low-latency first-byte responses. */
        int nodelay = 1;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY,
                   &nodelay, sizeof(nodelay));

        u_request_begin();
        u_http_handle_connection(client, handler);
        u_request_end();
    }
}


/* ================================================================== */
/*  WAVE 2 — Routing                                                   */
/* ================================================================== */

/* ---------- Query parameters -------------------------------------- */

typedef struct {
    const char *key;
    const char *val;
} UQueryParam;

typedef struct {
    UQueryParam params[U_HTTP_MAX_QUERY_PARAMS];
    int         count;
} UQueryParams;

/*
 * Parse a query string (e.g. "a=1&b=2") into key/value pairs.
 * Modifies `qs` in place (inserts NULs).  URL-decodes keys and values.
 */
static inline void u_http_parse_query(char *qs, UQueryParams *out) {
    out->count = 0;
    if (!qs || !*qs) return;

    char *p = qs;
    while (*p && out->count < U_HTTP_MAX_QUERY_PARAMS) {
        char *amp = strchr(p, '&');
        if (amp) *amp = '\0';

        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            out->params[out->count].key = p;
            out->params[out->count].val = eq + 1;
            u_url_decode((char *)out->params[out->count].key,
                         strlen(out->params[out->count].key));
            u_url_decode((char *)out->params[out->count].val,
                         strlen(out->params[out->count].val));
        } else {
            out->params[out->count].key = p;
            out->params[out->count].val = "";
            u_url_decode((char *)out->params[out->count].key,
                         strlen(out->params[out->count].key));
        }
        out->count++;

        if (!amp) break;
        p = amp + 1;
    }
}

static inline const char *u_query_get(const UQueryParams *qp,
                                      const char *key) {
    for (int i = 0; i < qp->count; i++) {
        if (strcmp(qp->params[i].key, key) == 0)
            return qp->params[i].val;
    }
    return NULL;
}

/*
 * Parse a URL-encoded POST body (application/x-www-form-urlencoded).
 * `body` must be a mutable, NUL-terminated copy.
 */
static inline void u_http_parse_form(char *body, UQueryParams *out) {
    u_http_parse_query(body, out);
}

/* ---------- Route definition -------------------------------------- */

typedef void (*u_route_handler_fn)(int fd, UHttpRequest *req,
                                   UHttpResponse *resp);

typedef struct {
    char                method[16];   /* empty = any method */
    char                pattern[256];
    u_route_handler_fn  handler;
    const char         *host;         /* NULL = any host */
} URoute;

/* Params extracted from :param segments during matching. */
typedef struct {
    const char *name;
    const char *value;
} URouteParam;

typedef struct {
    URouteParam params[U_HTTP_MAX_ROUTE_PARAMS];
    int         count;
} URouteParams;

/* ---------- Router ------------------------------------------------ */

typedef struct {
    URoute       routes[U_HTTP_MAX_ROUTES];
    int          route_count;

    char         doc_root[1024];
    int          doc_root_set;

    char         spa_fallback[1024]; /* path relative to doc_root */
    int          spa_fallback_set;

    const char  *blocked[U_HTTP_MAX_BLOCKED];
    int          blocked_count;
} URouter;

static inline void u_router_init(URouter *r) {
    memset(r, 0, sizeof(*r));
}

static inline int u_router_add(URouter *r, const char *method,
                               const char *pattern,
                               u_route_handler_fn handler) {
    if (r->route_count >= U_HTTP_MAX_ROUTES) return -1;
    URoute *rt = &r->routes[r->route_count++];
    memset(rt, 0, sizeof(*rt));
    if (method) {
        size_t mlen = strlen(method);
        if (mlen >= sizeof(rt->method)) mlen = sizeof(rt->method) - 1;
        memcpy(rt->method, method, mlen);
        rt->method[mlen] = '\0';
    }
    size_t plen = strlen(pattern);
    if (plen >= sizeof(rt->pattern)) plen = sizeof(rt->pattern) - 1;
    memcpy(rt->pattern, pattern, plen);
    rt->pattern[plen] = '\0';
    rt->handler = handler;
    rt->host    = NULL;
    return 0;
}

static inline int u_router_add_host(URouter *r, const char *method,
                                    const char *pattern,
                                    u_route_handler_fn handler,
                                    const char *host) {
    if (u_router_add(r, method, pattern, handler) < 0) return -1;
    r->routes[r->route_count - 1].host = host;
    return 0;
}

static inline void u_router_block(URouter *r, const char *prefix) {
    if (r->blocked_count < U_HTTP_MAX_BLOCKED)
        r->blocked[r->blocked_count++] = prefix;
}

static inline void u_router_set_docroot(URouter *r, const char *path) {
    size_t len = strlen(path);
    if (len >= sizeof(r->doc_root)) len = sizeof(r->doc_root) - 1;
    memcpy(r->doc_root, path, len);
    r->doc_root[len] = '\0';
    /* Strip trailing slash. */
    while (len > 1 && r->doc_root[len - 1] == '/') {
        r->doc_root[--len] = '\0';
    }
    r->doc_root_set = 1;
}

static inline void u_router_set_spa(URouter *r, const char *fallback) {
    size_t len = strlen(fallback);
    if (len >= sizeof(r->spa_fallback)) len = sizeof(r->spa_fallback) - 1;
    memcpy(r->spa_fallback, fallback, len);
    r->spa_fallback[len] = '\0';
    r->spa_fallback_set = 1;
}

/* ---------- Route matching ---------------------------------------- */

/*
 * Match `path` against `pattern`.
 *
 * Pattern syntax:
 *   /users/:id       — :param captures a single path segment
 *   /files/ + *       — wildcard captures the entire path remainder
 *   /exact            — literal match
 *
 * Returns 1 on match, 0 otherwise.  Fills `params` with captures.
 */
static inline int u_router_match(const char *pattern, const char *path,
                                 URouteParams *params) {
    params->count = 0;
    const char *pp = pattern;
    const char *rp = path;

    while (*pp && *rp) {
        if (*pp == ':') {
            /* Parameter capture: name runs from ':' to '/' or end. */
            pp++; /* skip ':' */
            const char *name_start = pp;
            while (*pp && *pp != '/') pp++;

            /* Value: the corresponding path segment. */
            const char *val_start = rp;
            while (*rp && *rp != '/') rp++;

            if (params->count < U_HTTP_MAX_ROUTE_PARAMS) {
                params->params[params->count].name  = name_start;
                params->params[params->count].value = val_start;
                params->count++;
            }
            continue;
        }

        if (*pp == '*') {
            /* Wildcard: captures the rest of the path. */
            if (params->count < U_HTTP_MAX_ROUTE_PARAMS) {
                params->params[params->count].name  = "*";
                params->params[params->count].value = rp;
                params->count++;
            }
            return 1;
        }

        if (*pp != *rp) return 0;
        pp++;
        rp++;
    }

    /* Both exhausted = match. */
    if (*pp == '\0' && *rp == '\0') return 1;
    /* Tolerate a single trailing slash difference. */
    if (*pp == '/' && *(pp + 1) == '\0' && *rp == '\0') return 1;
    if (*rp == '/' && *(rp + 1) == '\0' && *pp == '\0') return 1;
    /* Pattern ends with * and path is already consumed. */
    if (*pp == '*' && *rp == '\0') return 1;
    return 0;
}

/*
 * Look up a captured route parameter by name.
 * Param names in the pattern are not NUL-terminated (they end at '/'
 * or the pattern's end), so we compare character by character.
 */
static inline const char *u_route_param_get(const URouteParams *rp,
                                            const char *name) {
    size_t nlen = strlen(name);
    for (int i = 0; i < rp->count; i++) {
        const char *pn = rp->params[i].name;
        size_t j = 0;
        while (j < nlen && pn[j] && pn[j] != '/') {
            if (pn[j] != name[j]) break;
            j++;
        }
        if (j == nlen && (pn[j] == '\0' || pn[j] == '/'))
            return rp->params[i].value;
    }
    return NULL;
}

/*
 * Return the length of a route parameter value.  Values end at '/' or
 * NUL in the path string; the wildcard '*' value runs to NUL.
 */
static inline size_t u_route_param_value_len(const char *val) {
    size_t len = 0;
    while (val[len] && val[len] != '/') len++;
    return len;
}

/* ---------- Dispatch ---------------------------------------------- */

/*
 * The dispatch order:
 *   1. Blocked-prefix check   -> 403
 *   2. Path-safety check      -> 400
 *   3. Static file (doc_root) -> 200/206/304
 *   4. Route matching          -> handler
 *   5. SPA fallback            -> index.html
 *   6. Nothing matched         -> 404
 */
static inline void u_router_dispatch(URouter *r, int fd,
                                     UHttpRequest *req,
                                     UHttpResponse *resp) {
    /* 1. Blocked paths. */
    for (int i = 0; i < r->blocked_count; i++) {
        size_t blen = strlen(r->blocked[i]);
        if (strncmp(req->path, r->blocked[i], blen) == 0) {
            u_http_send_error(fd, 403, NULL, req->keep_alive);
            resp->headers_sent = 1;
            return;
        }
    }

    /* 2. Path safety. */
    if (!u_http_path_is_safe(req->path)) {
        u_http_send_error(fd, 400, "Bad path", req->keep_alive);
        resp->headers_sent = 1;
        return;
    }

    /* 3. Static files. */
    if (r->doc_root_set &&
        (strcmp(req->method, "GET") == 0 ||
         strcmp(req->method, "HEAD") == 0)) {

        char full_path[4096];
        snprintf(full_path, sizeof(full_path), "%s%s",
                 r->doc_root, req->path);

        if (u_http_serve_file(fd, req, full_path) == 0) {
            resp->headers_sent = 1;
            return;
        }
    }

    /* 4. Route matching. */
    URouteParams rparams;
    for (int i = 0; i < r->route_count; i++) {
        URoute *rt = &r->routes[i];

        /* Method filter (empty = any). */
        if (rt->method[0] &&
            strcasecmp(rt->method, req->method) != 0)
            continue;

        /* Virtual-host filter. */
        if (rt->host && req->host &&
            strcasecmp(rt->host, req->host) != 0)
            continue;

        if (u_router_match(rt->pattern, req->path, &rparams)) {
            rt->handler(fd, req, resp);
            return;
        }
    }

    /* 5. SPA fallback (only for extensionless paths — page navigations). */
    if (r->spa_fallback_set && r->doc_root_set &&
        (strcmp(req->method, "GET") == 0 ||
         strcmp(req->method, "HEAD") == 0)) {

        const char *dot   = strrchr(req->path, '.');
        const char *slash = strrchr(req->path, '/');
        int has_ext = (dot && (!slash || dot > slash));

        if (!has_ext) {
            char full_path[4096];
            snprintf(full_path, sizeof(full_path), "%s/%s",
                     r->doc_root, r->spa_fallback);
            if (u_http_serve_file(fd, req, full_path) == 0) {
                resp->headers_sent = 1;
                return;
            }
        }
    }

    /* 6. 404. */
    u_http_send_error(fd, 404, NULL, req->keep_alive);
    resp->headers_sent = 1;
}

/*
 * Convenience: wrap a URouter as a u_http_handler_fn so it can be
 * passed directly to u_http_serve().
 *
 * Usage:
 *   static URouter g_router;
 *   // ... configure routes ...
 *   u_http_serve(listen_fd, u_router_handler_for(&g_router));
 *
 * Uses a file-scope pointer because the handler signature carries no
 * user-data argument.
 */
static URouter *u__router_ctx = NULL;

static inline void u__router_dispatch_handler(int fd, UHttpRequest *req,
                                              UHttpResponse *resp) {
    if (u__router_ctx)
        u_router_dispatch(u__router_ctx, fd, req, resp);
    else
        u_http_send_error(fd, 500, NULL, req->keep_alive);
}

static inline u_http_handler_fn u_router_handler_for(URouter *r) {
    u__router_ctx = r;
    return u__router_dispatch_handler;
}

#endif /* U_HTTP_H */
