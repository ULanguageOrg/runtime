/* u_pgsql.h — a PostgreSQL client speaking the v3 wire protocol.
 *
 * This is the first WIRE-protocol client in U's stdlib, and it is the proof
 * that the transport layer underneath it is real: it is written against
 * u_net.h sockets and the runtime's own crypto, with no libpq.
 *
 * Implements: startup, SCRAM-SHA-256 authentication (what a modern Postgres
 * actually demands), trust and cleartext for older configurations, the simple
 * query protocol, row description and row parsing, and typed server errors.
 *
 * SCRAM is built from primitives U already had -- SHA-256, HMAC and PBKDF2 --
 * which is why a real authenticating client is possible here at all.
 */
#ifndef U_PGSQL_H
#define U_PGSQL_H
#include "u_net.h"
#include "u_random.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the runtime supplies u_sha256 / u_hmac / u_pbkdf2 / u_hash_sha256 */
#ifndef U_RUNTIME_H
#include "u_runtime.h"
#endif

#ifndef U_PG_MAX_COLS
#define U_PG_MAX_COLS 64
#endif
#ifndef U_PG_MAX_ROWS
#define U_PG_MAX_ROWS 4096
#endif

typedef struct {
    int   fd;
    char  err[512];
    int   ready;
} UPg;

typedef struct {
    int   ncols, nrows;
    char* col[U_PG_MAX_COLS];
    char* cell[U_PG_MAX_ROWS][U_PG_MAX_COLS];
    char  cmd[64];          /* e.g. "SELECT 3", "INSERT 0 1" */
} UPgResult;

static inline void u_pg_result_free(UPgResult* r) {
    if (!r) return;
    for (int c = 0; c < r->ncols; c++) { free(r->col[c]); r->col[c] = NULL; }
    for (int i = 0; i < r->nrows; i++)
        for (int c = 0; c < r->ncols; c++) { free(r->cell[i][c]); r->cell[i][c] = NULL; }
    r->ncols = r->nrows = 0;
}

/* ── wire helpers ────────────────────────────────────────────────── */
static inline void _pg_put32(unsigned char* p, uint32_t v) {
    p[0]=(unsigned char)(v>>24); p[1]=(unsigned char)(v>>16);
    p[2]=(unsigned char)(v>>8);  p[3]=(unsigned char)v;
}
static inline uint32_t _pg_get32(const unsigned char* p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
static inline uint16_t _pg_get16(const unsigned char* p) {
    return (uint16_t)(((uint16_t)p[0]<<8)|p[1]);
}

/* Blocking read of exactly n bytes. The socket is non-blocking, so this parks
   on the reactor rather than spinning -- the same select the fiber scheduler
   uses, so a fiberised version is a drop-in change. */
static inline int _pg_read_exact(UPg* pg, unsigned char* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t k = recv(pg->fd, buf + got, n - got, 0);
        if (k > 0) { got += (size_t)k; continue; }
        if (k == 0) { snprintf(pg->err, sizeof(pg->err), "server closed the connection"); return -1; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int fds[1] = { pg->fd }; int evs[1] = { U_SEL_READ }; int rdy[1] = {0};
            if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
                snprintf(pg->err, sizeof(pg->err), "timed out waiting for server");
                return -1;
            }
            continue;
        }
        snprintf(pg->err, sizeof(pg->err), "read failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}
static inline int _pg_write_all(UPg* pg, const unsigned char* buf, size_t n) {
    if (u_net_write_all(pg->fd, (const char*)buf, n) < 0) {
        snprintf(pg->err, sizeof(pg->err), "write failed");
        return -1;
    }
    return 0;
}
/* Read one message: type byte + int32 length. Body is malloc'd. */
static inline int _pg_read_msg(UPg* pg, char* type, unsigned char** body, uint32_t* blen) {
    unsigned char hdr[5];
    if (_pg_read_exact(pg, hdr, 5) != 0) return -1;
    *type = (char)hdr[0];
    uint32_t len = _pg_get32(hdr + 1);
    if (len < 4 || len > 64u*1024u*1024u) {
        snprintf(pg->err, sizeof(pg->err), "bad message length %u", len);
        return -1;
    }
    *blen = len - 4;
    *body = (unsigned char*)malloc(*blen ? *blen : 1);
    if (!*body) return -1;
    if (*blen && _pg_read_exact(pg, *body, *blen) != 0) { free(*body); return -1; }
    return 0;
}
/* An ErrorResponse is a set of typed fields; 'M' is the human message. */
static inline void _pg_capture_error(UPg* pg, const unsigned char* b, uint32_t n) {
    for (uint32_t i = 0; i < n; ) {
        char f = (char)b[i];
        if (!f) break;
        const char* v = (const char*)(b + i + 1);
        if (f == 'M') { snprintf(pg->err, sizeof(pg->err), "%s", v); return; }
        i += 1 + strlen(v) + 1;
    }
    snprintf(pg->err, sizeof(pg->err), "server error");
}

/* ── SCRAM-SHA-256 ───────────────────────────────────────────────── */
static inline void _pg_xor(const uint8_t* a, const uint8_t* b, uint8_t* out, size_t n) {
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(a[i] ^ b[i]);
}
/* Extract "key=value" from a comma-separated SCRAM message. */
static inline int _pg_scram_field(const char* msg, char key, char* out, size_t cap) {
    const char* p = msg;
    while (p && *p) {
        if (p[0] == key && p[1] == '=') {
            const char* e = strchr(p + 2, ',');
            size_t len = e ? (size_t)(e - (p + 2)) : strlen(p + 2);
            if (len + 1 > cap) return -1;
            memcpy(out, p + 2, len); out[len] = 0;
            return 0;
        }
        p = strchr(p, ',');
        if (p) p++;
    }
    return -1;
}

/* ── connect ─────────────────────────────────────────────────────── */
static inline int u_pg_connect(UPg* pg, const char* host, uint16_t port,
                               const char* user, const char* database,
                               const char* password) {
    memset(pg, 0, sizeof(*pg));
    pg->fd = u_tcp_connect(host, port);
    if (pg->fd < 0) { snprintf(pg->err, sizeof(pg->err), "connect failed"); return -1; }
    /* wait for the non-blocking connect to complete */
    {
        int fds[1] = { pg->fd }; int evs[1] = { U_SEL_WRITE }; int rdy[1] = {0};
        if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
            snprintf(pg->err, sizeof(pg->err), "connect timed out"); return -1;
        }
    }

    /* StartupMessage: len, 196608 (protocol 3.0), then key/value pairs */
    unsigned char sm[512]; uint32_t o = 8;
    o += (uint32_t)snprintf((char*)sm + o, sizeof(sm) - o, "user") + 1;
    o += (uint32_t)snprintf((char*)sm + o, sizeof(sm) - o, "%s", user) + 1;
    o += (uint32_t)snprintf((char*)sm + o, sizeof(sm) - o, "database") + 1;
    o += (uint32_t)snprintf((char*)sm + o, sizeof(sm) - o, "%s", database) + 1;
    sm[o++] = 0;
    _pg_put32(sm, o);
    _pg_put32(sm + 4, 196608);
    if (_pg_write_all(pg, sm, o) != 0) return -1;

    char client_nonce[32], client_first_bare[128] = {0};
    char server_first[512] = {0};

    for (;;) {
        char t; unsigned char* b; uint32_t n;
        if (_pg_read_msg(pg, &t, &b, &n) != 0) return -1;
        if (t == 'E') { _pg_capture_error(pg, b, n); free(b); return -1; }
        if (t == 'R') {
            uint32_t code = _pg_get32(b);
            if (code == 0) { free(b); continue; }            /* AuthenticationOk */
            if (code == 3) {                                  /* cleartext */
                size_t pl = strlen(password ? password : "");
                unsigned char* m = (unsigned char*)malloc(5 + pl + 1);
                m[0] = 'p'; _pg_put32(m + 1, (uint32_t)(4 + pl + 1));
                memcpy(m + 5, password ? password : "", pl + 1);
                int rc = _pg_write_all(pg, m, 5 + pl + 1);
                free(m); free(b);
                if (rc != 0) return -1;
                continue;
            }
            if (code == 10) {                                 /* SASL: SCRAM-SHA-256 */
                unsigned char rnd[18];
                if (u_rand_secure(rnd, sizeof(rnd)) != 0) {
                    snprintf(pg->err, sizeof(pg->err), "no secure randomness for SCRAM");
                    free(b); return -1;
                }
                { char* _n = u_base64_encode(rnd, sizeof(rnd));
                  snprintf(client_nonce, sizeof(client_nonce), "%s", _n ? _n : "");
                  free(_n); }
                snprintf(client_first_bare, sizeof(client_first_bare), "n=,r=%s", client_nonce);
                char initial[192];
                int ilen = snprintf(initial, sizeof(initial), "n,,%s", client_first_bare);
                const char* mech = "SCRAM-SHA-256";
                uint32_t plen = (uint32_t)(4 + strlen(mech) + 1 + 4 + ilen);
                unsigned char* m = (unsigned char*)malloc(1 + plen);
                m[0] = 'p'; _pg_put32(m + 1, plen);
                uint32_t q = 5;
                memcpy(m + q, mech, strlen(mech) + 1); q += (uint32_t)strlen(mech) + 1;
                _pg_put32(m + q, (uint32_t)ilen); q += 4;
                memcpy(m + q, initial, (size_t)ilen); q += (uint32_t)ilen;
                int rc = _pg_write_all(pg, m, q);
                free(m); free(b);
                if (rc != 0) return -1;
                continue;
            }
            if (code == 11) {                                 /* SASLContinue */
                uint32_t dl = n - 4;
                if (dl >= sizeof(server_first)) dl = sizeof(server_first) - 1;
                memcpy(server_first, b + 4, dl); server_first[dl] = 0;
                free(b);

                char salt_b64[128], iter_s[16], nonce[256];
                if (_pg_scram_field(server_first, 's', salt_b64, sizeof(salt_b64)) ||
                    _pg_scram_field(server_first, 'i', iter_s, sizeof(iter_s)) ||
                    _pg_scram_field(server_first, 'r', nonce, sizeof(nonce))) {
                    snprintf(pg->err, sizeof(pg->err), "malformed SCRAM challenge");
                    return -1;
                }
                unsigned char salt[128];
                size_t _sl = sizeof(salt);
                long slen = (u_base64_decode(salt_b64, salt, &_sl) == 0) ? (long)_sl : -1;
                if (slen <= 0) { snprintf(pg->err, sizeof(pg->err), "bad SCRAM salt"); return -1; }
                int iters = atoi(iter_s);

                uint8_t salted[32], client_key[32], stored_key[32], client_sig[32], proof[32];
                u_pbkdf2(u_hash_sha256(), (const uint8_t*)(password ? password : ""),
                         strlen(password ? password : ""), salt, (size_t)slen,
                         iters, salted, sizeof(salted));
                u_hmac(u_hash_sha256(), salted, sizeof(salted),
                       (const uint8_t*)"Client Key", 10, client_key);
                u_sha256(client_key, sizeof(client_key), stored_key);

                char final_noproof[320];
                snprintf(final_noproof, sizeof(final_noproof), "c=biws,r=%s", nonce);
                char auth_msg[1024];
                int al = snprintf(auth_msg, sizeof(auth_msg), "%s,%s,%s",
                                  client_first_bare, server_first, final_noproof);
                u_hmac(u_hash_sha256(), stored_key, sizeof(stored_key),
                       (const uint8_t*)auth_msg, (size_t)al, client_sig);
                _pg_xor(client_key, client_sig, proof, sizeof(proof));

                char proof_b64[96];
                { char* _p = u_base64_encode(proof, sizeof(proof));
                  snprintf(proof_b64, sizeof(proof_b64), "%s", _p ? _p : "");
                  free(_p); }
                char final_msg[448];
                int fl = snprintf(final_msg, sizeof(final_msg), "%s,p=%s",
                                  final_noproof, proof_b64);
                unsigned char* m = (unsigned char*)malloc(5 + (size_t)fl);
                m[0] = 'p'; _pg_put32(m + 1, (uint32_t)(4 + fl));
                memcpy(m + 5, final_msg, (size_t)fl);
                int rc = _pg_write_all(pg, m, 5 + (size_t)fl);
                free(m);
                if (rc != 0) return -1;
                continue;
            }
            if (code == 12) { free(b); continue; }             /* SASLFinal */
            snprintf(pg->err, sizeof(pg->err), "unsupported auth method %u", code);
            free(b); return -1;
        }
        if (t == 'Z') { free(b); pg->ready = 1; return 0; }     /* ReadyForQuery */
        free(b);                                               /* S, K, N: ignore */
    }
}

static inline void u_pg_close(UPg* pg) {
    if (!pg || pg->fd < 0) return;
    unsigned char m[5]; m[0] = 'X'; _pg_put32(m + 1, 4);
    u_net_write_all(pg->fd, (const char*)m, 5);
    u_tcp_close(pg->fd);
    pg->fd = -1;
}

/* ── simple query ────────────────────────────────────────────────── */
static inline int u_pg_query(UPg* pg, const char* sql, UPgResult* out) {
    memset(out, 0, sizeof(*out));
    size_t sl = strlen(sql);
    unsigned char* m = (unsigned char*)malloc(6 + sl);
    m[0] = 'Q'; _pg_put32(m + 1, (uint32_t)(4 + sl + 1));
    memcpy(m + 5, sql, sl + 1);
    int rc = _pg_write_all(pg, m, 6 + sl);
    free(m);
    if (rc != 0) return -1;

    int failed = 0;
    for (;;) {
        char t; unsigned char* b; uint32_t n;
        if (_pg_read_msg(pg, &t, &b, &n) != 0) return -1;
        if (t == 'T') {                                   /* RowDescription */
            uint16_t nc = _pg_get16(b);
            if (nc > U_PG_MAX_COLS) nc = U_PG_MAX_COLS;
            out->ncols = nc;
            uint32_t p = 2;
            for (int c = 0; c < nc; c++) {
                const char* name = (const char*)(b + p);
                out->col[c] = strdup(name);
                p += (uint32_t)strlen(name) + 1 + 18;      /* 6 fixed fields */
            }
        } else if (t == 'D') {                            /* DataRow */
            uint16_t nc = _pg_get16(b);
            if (nc > U_PG_MAX_COLS) nc = U_PG_MAX_COLS;
            if (out->nrows < U_PG_MAX_ROWS) {
                uint32_t p = 2;
                for (int c = 0; c < nc; c++) {
                    int32_t len = (int32_t)_pg_get32(b + p); p += 4;
                    if (len < 0) {                        /* SQL NULL */
                        out->cell[out->nrows][c] = NULL;
                    } else {
                        char* v = (char*)malloc((size_t)len + 1);
                        memcpy(v, b + p, (size_t)len); v[len] = 0;
                        out->cell[out->nrows][c] = v;
                        p += (uint32_t)len;
                    }
                }
                out->nrows++;
            }
        } else if (t == 'C') {                            /* CommandComplete */
            snprintf(out->cmd, sizeof(out->cmd), "%s", (const char*)b);
        } else if (t == 'E') {
            _pg_capture_error(pg, b, n); failed = 1;
        } else if (t == 'Z') {
            free(b); return failed ? -1 : 0;              /* ReadyForQuery */
        }
        free(b);
    }
}
/* ── Prepared statements (extended query protocol) ────────────────
 * The simple query protocol above sends SQL as text, so any value has to be
 * pasted into the string -- which is the injection vector the whole language
 * is built to remove. The extended protocol sends the STATEMENT and the VALUES
 * as separate wire messages, so a parameter can never be parsed as SQL no
 * matter what it contains. That is the real fix, not escaping.
 *
 * Flow: Parse -> Bind -> Describe -> Execute -> Sync.
 * Parameters may be sent as text (format 0) or binary (format 1); binary avoids
 * the round trip through decimal for integers.
 */
typedef struct {
    char name[32];
    int  nparams;
} UPgStmt;

/* Prepare a statement. Placeholders are $1, $2, ... (Postgres numbering). */
static inline int u_pg_prepare(UPg* pg, UPgStmt* st, const char* name,
                               const char* sql, int nparams) {
    memset(st, 0, sizeof(*st));
    snprintf(st->name, sizeof(st->name), "%s", name);
    st->nparams = nparams;

    size_t nl = strlen(name), sl = strlen(sql);
    uint32_t plen = (uint32_t)(4 + nl + 1 + sl + 1 + 2);
    unsigned char* m = (unsigned char*)malloc(1 + plen);
    uint32_t o = 0;
    m[o++] = 'P'; _pg_put32(m + o, plen); o += 4;
    memcpy(m + o, name, nl + 1); o += (uint32_t)nl + 1;
    memcpy(m + o, sql, sl + 1);  o += (uint32_t)sl + 1;
    m[o++] = 0; m[o++] = 0;               /* zero parameter type OIDs: infer */
    int rc = _pg_write_all(pg, m, o);
    free(m);
    if (rc != 0) return -1;

    unsigned char sync[5]; sync[0] = 'S'; _pg_put32(sync + 1, 4);
    if (_pg_write_all(pg, sync, 5) != 0) return -1;

    int failed = 0;
    for (;;) {
        char t; unsigned char* b; uint32_t n;
        if (_pg_read_msg(pg, &t, &b, &n) != 0) return -1;
        if (t == 'E') { _pg_capture_error(pg, b, n); failed = 1; }
        if (t == 'Z') { free(b); return failed ? -1 : 0; }
        free(b);
    }
}

/* Execute with text-format parameters. A NULL entry sends SQL NULL. */
static inline int u_pg_execute(UPg* pg, UPgStmt* st, const char* const* params,
                               UPgResult* out) {
    memset(out, 0, sizeof(*out));
    size_t nl = strlen(st->name);
    /* Bind: portal(1) stmt(nl+1) fmtcount(2) valcount(2) [len(4)+data]... rescount(2) */
    uint32_t vlen = 0;
    for (int i = 0; i < st->nparams; i++)
        vlen += 4 + (params[i] ? (uint32_t)strlen(params[i]) : 0);
    uint32_t plen = (uint32_t)(4 + 1 + nl + 1 + 2 + 2 + vlen + 2);
    unsigned char* m = (unsigned char*)malloc(1 + plen);
    uint32_t o = 0;
    m[o++] = 'B'; _pg_put32(m + o, plen); o += 4;
    m[o++] = 0;                                   /* unnamed portal */
    memcpy(m + o, st->name, nl + 1); o += (uint32_t)nl + 1;
    m[o++] = 0; m[o++] = 0;                       /* 0 format codes -> all text */
    m[o++] = (unsigned char)((st->nparams >> 8) & 0xFF);
    m[o++] = (unsigned char)(st->nparams & 0xFF);
    for (int i = 0; i < st->nparams; i++) {
        if (!params[i]) { _pg_put32(m + o, 0xFFFFFFFFu); o += 4; continue; }
        uint32_t L = (uint32_t)strlen(params[i]);
        _pg_put32(m + o, L); o += 4;
        memcpy(m + o, params[i], L); o += L;
    }
    m[o++] = 0; m[o++] = 0;                       /* result format: text */
    int rc = _pg_write_all(pg, m, o);
    free(m);
    if (rc != 0) return -1;

    /* Describe portal, Execute, Sync */
    unsigned char d[6]; d[0] = 'D'; _pg_put32(d + 1, 6); d[5] = 'P';
    unsigned char dd[7]; memcpy(dd, d, 6); dd[6] = 0;
    if (_pg_write_all(pg, dd, 7) != 0) return -1;
    unsigned char e[10]; e[0] = 'E'; _pg_put32(e + 1, 9); e[5] = 0;
    _pg_put32(e + 6, 0);                          /* unlimited rows */
    if (_pg_write_all(pg, e, 10) != 0) return -1;
    unsigned char sy[5]; sy[0] = 'S'; _pg_put32(sy + 1, 4);
    if (_pg_write_all(pg, sy, 5) != 0) return -1;

    int failed = 0;
    for (;;) {
        char t; unsigned char* b; uint32_t n;
        if (_pg_read_msg(pg, &t, &b, &n) != 0) return -1;
        if (t == 'T') {
            uint16_t nc = _pg_get16(b);
            if (nc > U_PG_MAX_COLS) nc = U_PG_MAX_COLS;
            out->ncols = nc;
            uint32_t p = 2;
            for (int c = 0; c < nc; c++) {
                const char* nm = (const char*)(b + p);
                out->col[c] = strdup(nm);
                p += (uint32_t)strlen(nm) + 1 + 18;
            }
        } else if (t == 'D') {
            uint16_t nc = _pg_get16(b);
            if (nc > U_PG_MAX_COLS) nc = U_PG_MAX_COLS;
            if (out->nrows < U_PG_MAX_ROWS) {
                uint32_t p = 2;
                for (int c = 0; c < nc; c++) {
                    int32_t L = (int32_t)_pg_get32(b + p); p += 4;
                    if (L < 0) { out->cell[out->nrows][c] = NULL; continue; }
                    char* v = (char*)malloc((size_t)L + 1);
                    memcpy(v, b + p, (size_t)L); v[L] = 0;
                    out->cell[out->nrows][c] = v; p += (uint32_t)L;
                }
                out->nrows++;
            }
        } else if (t == 'C') {
            snprintf(out->cmd, sizeof(out->cmd), "%s", (const char*)b);
        } else if (t == 'E') {
            _pg_capture_error(pg, b, n); failed = 1;
        } else if (t == 'Z') { free(b); return failed ? -1 : 0; }
        free(b);
    }
}

static inline const char* u_pg_value(UPgResult* r, int row, int col) {
    if (row < 0 || row >= r->nrows || col < 0 || col >= r->ncols) return NULL;
    return r->cell[row][col];
}
static inline int u_pg_col_index(UPgResult* r, const char* name) {
    for (int c = 0; c < r->ncols; c++)
        if (r->col[c] && strcmp(r->col[c], name) == 0) return c;
    return -1;
}
#endif /* U_PGSQL_H */
