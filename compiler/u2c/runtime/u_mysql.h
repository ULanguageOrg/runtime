/* u_mysql.h — a MySQL/MariaDB client speaking the wire protocol directly.
 *
 * Companion to u_pgsql.h: same shape, different wire. Built on u_net.h sockets
 * and the runtime's own SHA-1 — no libmysqlclient.
 *
 * Implements: the v10 handshake, mysql_native_password authentication, the
 * text query protocol, column definitions, row parsing with NULL handling, and
 * typed server errors.
 *
 * MySQL frames everything as: 3-byte little-endian length, 1-byte sequence,
 * payload. Getting the sequence number wrong is the classic first bug, so it is
 * threaded through explicitly rather than assumed.
 */
#ifndef U_MYSQL_H
#define U_MYSQL_H
#include "u_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef U_RUNTIME_H
#include "u_runtime.h"
#endif

#ifndef U_MY_MAX_COLS
#define U_MY_MAX_COLS 64
#endif
#ifndef U_MY_MAX_ROWS
#define U_MY_MAX_ROWS 4096
#endif

typedef struct {
    int  fd;
    int  seq;
    char err[512];
    int  connected;
} UMy;

typedef struct {
    int   ncols, nrows;
    char* col[U_MY_MAX_COLS];
    char* cell[U_MY_MAX_ROWS][U_MY_MAX_COLS];
    long  affected;
} UMyResult;

static inline void u_my_result_free(UMyResult* r) {
    if (!r) return;
    for (int c = 0; c < r->ncols; c++) { free(r->col[c]); r->col[c] = NULL; }
    for (int i = 0; i < r->nrows; i++)
        for (int c = 0; c < r->ncols; c++) { free(r->cell[i][c]); r->cell[i][c] = NULL; }
    r->ncols = r->nrows = 0;
}

/* ── framing ─────────────────────────────────────────────────────── */
static inline int _my_read_exact(UMy* my, unsigned char* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t k = recv(my->fd, buf + got, n - got, 0);
        if (k > 0) { got += (size_t)k; continue; }
        if (k == 0) { snprintf(my->err, sizeof(my->err), "server closed the connection"); return -1; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int fds[1] = { my->fd }; int evs[1] = { U_SEL_READ }; int rdy[1] = {0};
            if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
                snprintf(my->err, sizeof(my->err), "timed out waiting for server"); return -1;
            }
            continue;
        }
        snprintf(my->err, sizeof(my->err), "read failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}
/* Read one packet; body is malloc'd. Tracks the sequence number the server used. */
static inline int _my_read_packet(UMy* my, unsigned char** body, uint32_t* blen) {
    unsigned char hdr[4];
    if (_my_read_exact(my, hdr, 4) != 0) return -1;
    uint32_t len = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) | ((uint32_t)hdr[2] << 16);
    my->seq = hdr[3];
    *blen = len;
    *body = (unsigned char*)malloc(len ? len : 1);
    if (!*body) return -1;
    if (len && _my_read_exact(my, *body, len) != 0) { free(*body); return -1; }
    return 0;
}
static inline int _my_write_packet(UMy* my, const unsigned char* payload, uint32_t len) {
    unsigned char* pkt = (unsigned char*)malloc(4 + len);
    pkt[0] = (unsigned char)(len & 0xFF);
    pkt[1] = (unsigned char)((len >> 8) & 0xFF);
    pkt[2] = (unsigned char)((len >> 16) & 0xFF);
    pkt[3] = (unsigned char)(++my->seq & 0xFF);
    memcpy(pkt + 4, payload, len);
    int rc = (u_net_write_all(my->fd, (const char*)pkt, 4 + len) < 0) ? -1 : 0;
    free(pkt);
    if (rc != 0) snprintf(my->err, sizeof(my->err), "write failed");
    return rc;
}
/* Length-encoded integer (the format MySQL uses for lengths everywhere). */
static inline uint64_t _my_lenenc(const unsigned char* p, uint32_t* used) {
    if (p[0] < 0xFB) { *used = 1; return p[0]; }
    if (p[0] == 0xFC) { *used = 3; return (uint64_t)p[1] | ((uint64_t)p[2] << 8); }
    if (p[0] == 0xFD) { *used = 4; return (uint64_t)p[1] | ((uint64_t)p[2] << 8) | ((uint64_t)p[3] << 16); }
    if (p[0] == 0xFE) {
        *used = 9;
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) v |= ((uint64_t)p[1 + i]) << (8 * i);
        return v;
    }
    *used = 1; return 0;                  /* 0xFB is NULL, handled by callers */
}
static inline void _my_capture_err(UMy* my, const unsigned char* b, uint32_t n) {
    /* ERR packet: 0xFF, error code (2), '#', sqlstate (5), message */
    if (n < 9) { snprintf(my->err, sizeof(my->err), "server error"); return; }
    uint32_t off = 3;
    if (b[3] == '#') off = 9;
    uint32_t mlen = n - off;
    if (mlen >= sizeof(my->err)) mlen = sizeof(my->err) - 1;
    memcpy(my->err, b + off, mlen);
    my->err[mlen] = 0;
}

/* ── mysql_native_password ───────────────────────────────────────── */
/* token = SHA1(password) XOR SHA1(salt + SHA1(SHA1(password)))
   Built from the runtime's own SHA-1. */
static inline void _my_native_password(const char* password,
                                       const unsigned char* salt,  /* 20 bytes */
                                       unsigned char out[20]) {
    uint8_t h1[20], h2[20], concat[40], h3[20];
    u_sha1((const uint8_t*)password, strlen(password), h1);
    u_sha1(h1, 20, h2);
    memcpy(concat, salt, 20);
    memcpy(concat + 20, h2, 20);
    u_sha1(concat, 40, h3);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h1[i] ^ h3[i]);
}

/* ── connect ─────────────────────────────────────────────────────── */
#define U_MY_CLIENT_PROTOCOL_41   0x00000200
#define U_MY_CLIENT_SECURE_CONN   0x00008000
#define U_MY_CLIENT_CONNECT_DB    0x00000008
#define U_MY_CLIENT_PLUGIN_AUTH   0x00080000

static inline int u_my_connect(UMy* my, const char* host, uint16_t port,
                               const char* user, const char* password,
                               const char* database) {
    memset(my, 0, sizeof(*my));
    my->seq = -1;
    my->fd = u_tcp_connect(host, port);
    if (my->fd < 0) { snprintf(my->err, sizeof(my->err), "connect failed"); return -1; }
    { int fds[1] = { my->fd }; int evs[1] = { U_SEL_WRITE }; int rdy[1] = {0};
      if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
          snprintf(my->err, sizeof(my->err), "connect timed out"); return -1; } }

    unsigned char* b; uint32_t n;
    if (_my_read_packet(my, &b, &n) != 0) return -1;
    if (n && b[0] == 0xFF) { _my_capture_err(my, b, n); free(b); return -1; }
    if (n < 2 || b[0] != 10) {
        snprintf(my->err, sizeof(my->err), "unsupported handshake protocol %d", n ? b[0] : -1);
        free(b); return -1;
    }
    /* v10: 1 proto, server-version NUL string, 4 thread id, 8 salt part1,
       1 filler, 2 cap-low, 1 charset, 2 status, 2 cap-high, 1 auth-len,
       10 reserved, salt part2 */
    uint32_t p = 1;
    while (p < n && b[p]) p++;
    p++;                                   /* server version */
    p += 4;                                /* thread id */
    unsigned char salt[21];
    memcpy(salt, b + p, 8); p += 8;
    p += 1;                                /* filler */
    p += 2 + 1 + 2 + 2;                    /* caps-low, charset, status, caps-high */
    unsigned int auth_len = (p < n) ? b[p] : 0; p += 1;
    p += 10;                               /* reserved */
    unsigned int part2 = (auth_len > 8) ? auth_len - 8 : 12;
    if (part2 > 13) part2 = 13;
    if (p + 12 <= n) memcpy(salt + 8, b + p, 12);
    free(b);

    unsigned char token[20];
    _my_native_password(password ? password : "", salt, token);

    uint32_t caps = U_MY_CLIENT_PROTOCOL_41 | U_MY_CLIENT_SECURE_CONN
                  | U_MY_CLIENT_PLUGIN_AUTH;
    if (database && *database) caps |= U_MY_CLIENT_CONNECT_DB;

    unsigned char resp[512]; uint32_t o = 0;
    resp[o++] = (unsigned char)(caps & 0xFF);
    resp[o++] = (unsigned char)((caps >> 8) & 0xFF);
    resp[o++] = (unsigned char)((caps >> 16) & 0xFF);
    resp[o++] = (unsigned char)((caps >> 24) & 0xFF);
    for (int i = 0; i < 4; i++) resp[o++] = (i == 2) ? 1 : 0;   /* max packet 16MB */
    resp[o++] = 45;                                             /* utf8mb4 */
    memset(resp + o, 0, 23); o += 23;
    o += (uint32_t)snprintf((char*)resp + o, sizeof(resp) - o, "%s", user) + 1;
    resp[o++] = 20;                                             /* auth len */
    memcpy(resp + o, token, 20); o += 20;
    if (database && *database)
        o += (uint32_t)snprintf((char*)resp + o, sizeof(resp) - o, "%s", database) + 1;
    o += (uint32_t)snprintf((char*)resp + o, sizeof(resp) - o, "mysql_native_password") + 1;
    if (_my_write_packet(my, resp, o) != 0) return -1;

    if (_my_read_packet(my, &b, &n) != 0) return -1;
    if (n && b[0] == 0xFF) { _my_capture_err(my, b, n); free(b); return -1; }
    if (n && b[0] == 0xFE) {
        snprintf(my->err, sizeof(my->err),
                 "server asked to switch auth plugin (only mysql_native_password "
                 "is implemented)");
        free(b); return -1;
    }
    free(b);
    my->connected = 1;
    return 0;
}
static inline void u_my_close(UMy* my) {
    if (!my || my->fd < 0) return;
    unsigned char quit[1] = { 0x01 };
    my->seq = -1;
    _my_write_packet(my, quit, 1);
    u_tcp_close(my->fd);
    my->fd = -1;
}

/* ── text query ──────────────────────────────────────────────────── */
static inline int u_my_query(UMy* my, const char* sql, UMyResult* out) {
    memset(out, 0, sizeof(*out));
    size_t sl = strlen(sql);
    unsigned char* q = (unsigned char*)malloc(1 + sl);
    q[0] = 0x03;                            /* COM_QUERY */
    memcpy(q + 1, sql, sl);
    my->seq = -1;                           /* each command restarts the sequence */
    int rc = _my_write_packet(my, q, (uint32_t)(1 + sl));
    free(q);
    if (rc != 0) return -1;

    unsigned char* b; uint32_t n;
    if (_my_read_packet(my, &b, &n) != 0) return -1;
    if (n && b[0] == 0xFF) { _my_capture_err(my, b, n); free(b); return -1; }
    if (n && b[0] == 0x00) {                /* OK: no result set */
        uint32_t used = 0;
        out->affected = (long)_my_lenenc(b + 1, &used);
        free(b); return 0;
    }
    uint32_t used = 0;
    uint64_t ncols = _my_lenenc(b, &used);
    free(b);
    if (ncols > U_MY_MAX_COLS) ncols = U_MY_MAX_COLS;
    out->ncols = (int)ncols;

    /* column definitions */
    for (int c = 0; c < out->ncols; c++) {
        if (_my_read_packet(my, &b, &n) != 0) return -1;
        /* catalog, schema, table, org_table, name, ... each length-encoded */
        uint32_t p = 0;
        for (int skip = 0; skip < 4 && p < n; skip++) {
            uint32_t u = 0; uint64_t l = _my_lenenc(b + p, &u); p += u + (uint32_t)l;
        }
        if (p < n) {
            uint32_t u = 0; uint64_t l = _my_lenenc(b + p, &u); p += u;
            char* nm = (char*)malloc((size_t)l + 1);
            memcpy(nm, b + p, (size_t)l); nm[l] = 0;
            out->col[c] = nm;
        }
        free(b);
    }
    /* EOF or (in newer servers) nothing before rows */
    if (_my_read_packet(my, &b, &n) != 0) return -1;
    int is_eof = (n && b[0] == 0xFE && n < 9);
    if (!is_eof) {
        /* it was already a row: fall through by rewinding logically */
    }
    int consumed_row = !is_eof;
    for (;;) {
        if (!consumed_row) {
            free(b);
            if (_my_read_packet(my, &b, &n) != 0) return -1;
        }
        consumed_row = 0;
        if (n && b[0] == 0xFE && n < 9) { free(b); break; }     /* EOF: done */
        if (n && b[0] == 0xFF) { _my_capture_err(my, b, n); free(b); return -1; }
        if (out->nrows < U_MY_MAX_ROWS) {
            uint32_t p = 0;
            for (int c = 0; c < out->ncols && p <= n; c++) {
                if (p < n && b[p] == 0xFB) {                     /* SQL NULL */
                    out->cell[out->nrows][c] = NULL; p += 1; continue;
                }
                uint32_t u = 0; uint64_t l = _my_lenenc(b + p, &u); p += u;
                char* v = (char*)malloc((size_t)l + 1);
                memcpy(v, b + p, (size_t)l); v[l] = 0;
                out->cell[out->nrows][c] = v;
                p += (uint32_t)l;
            }
            out->nrows++;
        }
    }
    return 0;
}
static inline const char* u_my_value(UMyResult* r, int row, int col) {
    if (row < 0 || row >= r->nrows || col < 0 || col >= r->ncols) return NULL;
    return r->cell[row][col];
}
static inline int u_my_col_index(UMyResult* r, const char* name) {
    for (int c = 0; c < r->ncols; c++)
        if (r->col[c] && strcmp(r->col[c], name) == 0) return c;
    return -1;
}
#endif /* U_MYSQL_H */
