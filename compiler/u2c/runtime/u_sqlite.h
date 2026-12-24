/* u_sqlite.h — SQLite bindings for U's Database interface.
 *
 * SQLite is the right embedded DB for U: in-process (no socket), one library,
 * and it compiles to WASM (that is what sql.js is) — so unlike a network DB it
 * works on BOTH targets. Network databases (MySQL/Postgres) are served by the
 * socket layer (u_net.h) speaking their wire protocol; this is the embedded
 * path.
 *
 * Shapes deliberately match the runtime's existing Database.Query[T] / Row
 * types so the U-level surface is unchanged.
 *
 * SAFETY: every value goes through sqlite3_bind_* — parameters are NEVER string-
 * concatenated. This is the runtime half of the guarantee the linter already
 * enforces statically (structural-position interpolation is a compile error,
 * value-position is parameterized).
 */
#ifndef U_SQLITE_H
#define U_SQLITE_H
#include <sqlite3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { sqlite3* db; int rc; const char* err; } UDb;

static inline UDb u_db_open(const char* path) {
    UDb h; h.db = NULL; h.err = NULL;
    h.rc = sqlite3_open(path, &h.db);
    if (h.rc != SQLITE_OK) h.err = sqlite3_errmsg(h.db);
    return h;
}
static inline void u_db_close(UDb* h) {
    if (h && h->db) { sqlite3_close(h->db); h->db = NULL; }
}

/* Execute a statement with no result rows (CREATE/INSERT/UPDATE/DELETE). */
static inline int u_db_exec(UDb* h, const char* sql) {
    char* e = NULL;
    int rc = sqlite3_exec(h->db, sql, NULL, NULL, &e);
    if (rc != SQLITE_OK) { h->err = sqlite3_errmsg(h->db); if (e) sqlite3_free(e); }
    return rc;
}

/* ── Prepared statements: the parameterized path ────────────────── */
typedef struct { sqlite3_stmt* st; UDb* db; int rc; } UStmt;

static inline UStmt u_db_prepare(UDb* h, const char* sql) {
    UStmt s; s.st = NULL; s.db = h;
    s.rc = sqlite3_prepare_v2(h->db, sql, -1, &s.st, NULL);
    if (s.rc != SQLITE_OK) h->err = sqlite3_errmsg(h->db);
    return s;
}
/* 1-based parameter indexes, matching SQLite. */
static inline int u_db_bind_int(UStmt* s, int idx, int64_t v) {
    return sqlite3_bind_int64(s->st, idx, (sqlite3_int64)v);
}
static inline int u_db_bind_real(UStmt* s, int idx, double v) {
    return sqlite3_bind_double(s->st, idx, v);
}
static inline int u_db_bind_text(UStmt* s, int idx, const char* v) {
    return sqlite3_bind_text(s->st, idx, v, -1, SQLITE_TRANSIENT);
}
static inline int u_db_bind_null(UStmt* s, int idx) {
    return sqlite3_bind_null(s->st, idx);
}
/* Advance one row. Returns 1 if a row is available, 0 when done, -1 on error. */
static inline int u_db_step(UStmt* s) {
    int rc = sqlite3_step(s->st);
    if (rc == SQLITE_ROW)  return 1;
    if (rc == SQLITE_DONE) return 0;
    if (s->db) s->db->err = sqlite3_errmsg(s->db->db);
    return -1;
}
/* 0-based column accessors (SQLite's own convention for reads). */
static inline int64_t     u_db_col_int(UStmt* s, int c) { return (int64_t)sqlite3_column_int64(s->st, c); }
static inline double      u_db_col_real(UStmt* s, int c){ return sqlite3_column_double(s->st, c); }
static inline const char* u_db_col_text(UStmt* s, int c){ return (const char*)sqlite3_column_text(s->st, c); }
static inline int         u_db_col_count(UStmt* s)      { return sqlite3_column_count(s->st); }
static inline const char* u_db_col_name(UStmt* s, int c){ return sqlite3_column_name(s->st, c); }
static inline int         u_db_col_is_null(UStmt* s, int c){ return sqlite3_column_type(s->st, c) == SQLITE_NULL; }

static inline void u_db_finalize(UStmt* s) {
    if (s && s->st) { sqlite3_finalize(s->st); s->st = NULL; }
}
static inline void u_db_reset(UStmt* s) { if (s && s->st) sqlite3_reset(s->st); }

/* Transactions — U's +M concurrency policies map onto these. */
static inline int u_db_begin(UDb* h)    { return u_db_exec(h, "BEGIN"); }
static inline int u_db_commit(UDb* h)   { return u_db_exec(h, "COMMIT"); }
static inline int u_db_rollback(UDb* h) { return u_db_exec(h, "ROLLBACK"); }

static inline int64_t u_db_last_insert_id(UDb* h) {
    return (int64_t)sqlite3_last_insert_rowid(h->db);
}
static inline int u_db_changes(UDb* h) { return sqlite3_changes(h->db); }
static inline const char* u_db_version(void) { return sqlite3_libversion(); }

/* ── KV Store: simple key-value on top of SQLite ────────────────── */
/* Used by the webserver for configuration, session, and cache storage.
 * Single table with TEXT key, BLOB value, and INTEGER expiry (unix ts). */

typedef struct { UDb db; int initialized; } UKVStore;

static inline int u_kv_open(UKVStore* kv, const char* path) {
    kv->db = u_db_open(path);
    kv->initialized = 0;
    if (kv->db.rc != SQLITE_OK) return -1;
    /* Enable WAL mode for concurrent readers */
    u_db_exec(&kv->db, "PRAGMA journal_mode=WAL");
    /* Create table if not exists */
    int rc = u_db_exec(&kv->db,
        "CREATE TABLE IF NOT EXISTS kv ("
        "  key TEXT PRIMARY KEY,"
        "  value BLOB,"
        "  expires INTEGER DEFAULT 0"
        ")");
    if (rc == SQLITE_OK) kv->initialized = 1;
    return rc == SQLITE_OK ? 0 : -1;
}

static inline void u_kv_close(UKVStore* kv) {
    u_db_close(&kv->db);
    kv->initialized = 0;
}

/* Get a value by key. Returns value (caller must free), or NULL.
 * out_len receives the value length. Expired entries return NULL. */
static inline char* u_kv_get(UKVStore* kv, const char* key, size_t* out_len) {
    if (!kv->initialized) return NULL;
    UStmt s = u_db_prepare(&kv->db,
        "SELECT value, expires FROM kv WHERE key = ?1");
    if (s.rc != SQLITE_OK) return NULL;
    u_db_bind_text(&s, 1, key);

    char* result = NULL;
    if (u_db_step(&s) == 1) {
        int64_t expires = u_db_col_int(&s, 1);
        /* Check expiry (0 = never expires) */
        if (expires == 0 || expires > (int64_t)time(NULL)) {
            const void* blob = sqlite3_column_blob(s.st, 0);
            int blen = sqlite3_column_bytes(s.st, 0);
            if (blob && blen > 0) {
                result = (char*)malloc((size_t)blen);
                if (result) {
                    memcpy(result, blob, (size_t)blen);
                    if (out_len) *out_len = (size_t)blen;
                }
            }
        }
    }
    u_db_finalize(&s);
    return result;
}

/* Set a key-value pair with optional TTL (0 = no expiry). */
static inline int u_kv_set(UKVStore* kv, const char* key,
                           const void* value, size_t value_len,
                           int ttl_seconds) {
    if (!kv->initialized) return -1;
    UStmt s = u_db_prepare(&kv->db,
        "INSERT OR REPLACE INTO kv (key, value, expires) VALUES (?1, ?2, ?3)");
    if (s.rc != SQLITE_OK) return -1;
    u_db_bind_text(&s, 1, key);
    sqlite3_bind_blob(s.st, 2, value, (int)value_len, SQLITE_TRANSIENT);
    int64_t exp = ttl_seconds > 0 ? (int64_t)time(NULL) + ttl_seconds : 0;
    u_db_bind_int(&s, 3, exp);
    int rc = u_db_step(&s);
    u_db_finalize(&s);
    return rc >= 0 ? 0 : -1;
}

/* Delete a key. Returns 0 on success. */
static inline int u_kv_delete(UKVStore* kv, const char* key) {
    if (!kv->initialized) return -1;
    UStmt s = u_db_prepare(&kv->db, "DELETE FROM kv WHERE key = ?1");
    if (s.rc != SQLITE_OK) return -1;
    u_db_bind_text(&s, 1, key);
    u_db_step(&s);
    u_db_finalize(&s);
    return 0;
}

/* Purge expired entries. Returns count of deleted rows. */
static inline int u_kv_purge_expired(UKVStore* kv) {
    if (!kv->initialized) return 0;
    UStmt s = u_db_prepare(&kv->db,
        "DELETE FROM kv WHERE expires > 0 AND expires <= ?1");
    if (s.rc != SQLITE_OK) return 0;
    u_db_bind_int(&s, 1, (int64_t)time(NULL));
    u_db_step(&s);
    u_db_finalize(&s);
    return u_db_changes(&kv->db);
}

/* Check if key exists (and is not expired). Returns 1 if exists. */
static inline int u_kv_exists(UKVStore* kv, const char* key) {
    if (!kv->initialized) return 0;
    UStmt s = u_db_prepare(&kv->db,
        "SELECT 1 FROM kv WHERE key = ?1 AND (expires = 0 OR expires > ?2)");
    if (s.rc != SQLITE_OK) return 0;
    u_db_bind_text(&s, 1, key);
    u_db_bind_int(&s, 2, (int64_t)time(NULL));
    int exists = u_db_step(&s) == 1;
    u_db_finalize(&s);
    return exists;
}

/* List keys matching a prefix. Returns count written to out[].
 * Each out[i] is malloc'd — caller must free each. */
static inline int u_kv_list(UKVStore* kv, const char* prefix,
                            char** out, int out_cap) {
    if (!kv->initialized) return 0;

    /* Build LIKE pattern: prefix% */
    size_t plen = prefix ? strlen(prefix) : 0;
    char* pattern = (char*)malloc(plen + 2);
    if (!pattern) return 0;
    if (prefix) memcpy(pattern, prefix, plen);
    pattern[plen] = '%';
    pattern[plen + 1] = '\0';

    UStmt s = u_db_prepare(&kv->db,
        "SELECT key FROM kv WHERE key LIKE ?1 AND "
        "(expires = 0 OR expires > ?2) ORDER BY key LIMIT ?3");
    if (s.rc != SQLITE_OK) { free(pattern); return 0; }
    u_db_bind_text(&s, 1, pattern);
    u_db_bind_int(&s, 2, (int64_t)time(NULL));
    u_db_bind_int(&s, 3, out_cap);

    int n = 0;
    while (u_db_step(&s) == 1 && n < out_cap) {
        const char* k = u_db_col_text(&s, 0);
        if (k) {
            out[n] = (char*)malloc(strlen(k) + 1);
            if (out[n]) { strcpy(out[n], k); n++; }
        }
    }
    u_db_finalize(&s);
    free(pattern);
    return n;
}

#endif /* U_SQLITE_H */
