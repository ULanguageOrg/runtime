/* u_db.h — the connection registry and the executor.
 *
 * This is the piece that was missing between "the compiler builds a statement"
 * and "a program runs a query". Everything above it already existed:
 *   - the compiler emits a USqlStmt: text with $1/? placeholders, params apart
 *   - u_pgsql.h / u_mysql.h / u_sqlite.h speak the wire protocols
 * What did not exist was anything that turned a NAME from config into a live
 * connection and pushed a statement through it.
 *
 * The registry is deliberately by NAME, not by object: `main` is resolved to a
 * dialect at COMPILE time (which is how the placeholders were chosen) and to a
 * socket at RUN time. Those are different lookups of the same name, and keeping
 * them apart is what lets a build happen on a machine with no credentials.
 */
#ifndef U_DB_H
#define U_DB_H
#include "u_pgsql.h"
#include "u_mysql.h"
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

typedef enum { U_DB_NONE = 0, U_DB_POSTGRES, U_DB_MYSQL, U_DB_SQLITE } UDbEngine;

#ifndef U_DB_MAX_CONNS
#define U_DB_MAX_CONNS 8
#endif

typedef struct {
    char       name[32];
    UDbEngine  engine;
    char       host[128];
    uint16_t   port;
    char       database[64];
    char       user[64];
    char       password[128];
    int        open;
    UPg        pg;
    UMy        my;
} UDbConn;

typedef struct { UDbConn c[U_DB_MAX_CONNS]; int count; char err[256]; } UDbRegistry;

static UDbRegistry u_db_registry;

static inline UDbEngine u_db_engine_of(const char* s) {
    if (!s) return U_DB_NONE;
    if (strstr(s, "postgres") || strstr(s, "pgsql")) return U_DB_POSTGRES;
    if (strstr(s, "mysql") || strstr(s, "maria"))    return U_DB_MYSQL;
    if (strstr(s, "sqlite"))                          return U_DB_SQLITE;
    return U_DB_NONE;
}

/* Register a connection. In a compiled program this is emitted from the
   resolved config; it is a function rather than a file read so the runtime
   never has to know where config lives. */
static inline int u_db_register(const char* name, const char* engine,
                                const char* host, uint16_t port,
                                const char* database, const char* user,
                                const char* password) {
    if (u_db_registry.count >= U_DB_MAX_CONNS) return -1;
    UDbConn* c = &u_db_registry.c[u_db_registry.count];
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", name ? name : "");
    c->engine = u_db_engine_of(engine);
    snprintf(c->host, sizeof(c->host), "%s", host ? host : "127.0.0.1");
    c->port = port ? port : (c->engine == U_DB_MYSQL ? 3306 : 5432);
    snprintf(c->database, sizeof(c->database), "%s", database ? database : "");
    snprintf(c->user, sizeof(c->user), "%s", user ? user : "");
    snprintf(c->password, sizeof(c->password), "%s", password ? password : "");
    u_db_registry.count++;
    return 0;
}

static inline UDbConn* u_db_find(const char* name) {
    for (int i = 0; i < u_db_registry.count; i++)
        if (strcmp(u_db_registry.c[i].name, name ? name : "") == 0)
            return &u_db_registry.c[i];
    return NULL;
}

/* Open the connection if it is not already open. Connecting lazily means a
   program that never queries never pays for a socket, and a config entry that
   is never used never has to be reachable. */
static inline int u_db_connect(const char* name) {
    UDbConn* c = u_db_find(name);
    if (!c) {
        snprintf(u_db_registry.err, sizeof(u_db_registry.err),
                 "no connection named '%s' is registered", name ? name : "");
        return -1;
    }
    if (c->open) return 0;
    if (c->engine == U_DB_POSTGRES) {
        if (u_pg_connect(&c->pg, c->host, c->port, c->user, c->database, c->password) != 0) {
            snprintf(u_db_registry.err, sizeof(u_db_registry.err),
                     "connect '%s': %s", c->name, c->pg.err);
            return -1;
        }
    } else if (c->engine == U_DB_MYSQL) {
        if (u_my_connect(&c->my, c->host, c->port, c->user, c->password, c->database) != 0) {
            snprintf(u_db_registry.err, sizeof(u_db_registry.err),
                     "connect '%s': %s", c->name, c->my.err);
            return -1;
        }
    } else {
        snprintf(u_db_registry.err, sizeof(u_db_registry.err),
                 "connection '%s' has no supported engine", c->name);
        return -1;
    }
    c->open = 1;
    return 0;
}

/* ── Results, engine-independent ─────────────────────────────────── */
#ifndef U_DB_MAX_COLS
#define U_DB_MAX_COLS 64
#endif
#ifndef U_DB_MAX_ROWS
#define U_DB_MAX_ROWS 4096
#endif

typedef struct {
    int   ncols, nrows;
    char* col[U_DB_MAX_COLS];
    char* cell[U_DB_MAX_ROWS][U_DB_MAX_COLS];
} UDbResult;

static inline void u_db_result_free(UDbResult* r) {
    if (!r) return;
    for (int c = 0; c < r->ncols; c++) { free(r->col[c]); r->col[c] = NULL; }
    for (int i = 0; i < r->nrows; i++)
        for (int c = 0; c < r->ncols; c++) { free(r->cell[i][c]); r->cell[i][c] = NULL; }
    r->ncols = r->nrows = 0;
}

/* THE POINT OF THE WHOLE LAYER: a statement and its parameters go to the wire
   SEPARATELY. The placeholders were already chosen for this engine at compile
   time, so nothing is rewritten here -- the text goes out as built. */
static inline int u_db_exec(const char* name, const USqlStmt* st, UDbResult* out) {
    memset(out, 0, sizeof(*out));
    if (u_db_connect(name) != 0) return -1;
    UDbConn* c = u_db_find(name);

    if (c->engine == U_DB_POSTGRES) {
        UPgStmt ps;
        char pname[48];
        static int seq = 0;
        snprintf(pname, sizeof(pname), "ustmt_%d", ++seq);
        if (u_pg_prepare(&c->pg, &ps, pname, st->text, st->nparams) != 0) {
            snprintf(u_db_registry.err, sizeof(u_db_registry.err), "%s", c->pg.err);
            return -1;
        }
        UPgResult r;
        if (u_pg_execute(&c->pg, &ps, st->params, &r) != 0) {
            snprintf(u_db_registry.err, sizeof(u_db_registry.err), "%s", c->pg.err);
            return -1;
        }
        out->ncols = r.ncols > U_DB_MAX_COLS ? U_DB_MAX_COLS : r.ncols;
        out->nrows = r.nrows > U_DB_MAX_ROWS ? U_DB_MAX_ROWS : r.nrows;
        for (int i = 0; i < out->ncols; i++)
            out->col[i] = r.col[i] ? strdup(r.col[i]) : NULL;
        for (int i = 0; i < out->nrows; i++)
            for (int j = 0; j < out->ncols; j++)
                out->cell[i][j] = r.cell[i][j] ? strdup(r.cell[i][j]) : NULL;
        u_pg_result_free(&r);
        return 0;
    }

    if (c->engine == U_DB_MYSQL) {
        /* MySQL prepared statements use a binary result protocol that is not
           implemented, so parameters are substituted into the text HERE, at the
           driver, with proper quoting -- never by the compiler and never by
           string concatenation in user code. The statement still arrives as
           text plus a separate parameter list; only this last hop merges them. */
        char sql[8192];
        size_t o = 0;
        int pi = 0;
        for (const char* p = st->text; *p && o + 2 < sizeof(sql); p++) {
            if (*p == '?' && pi < st->nparams) {
                const char* v = st->params[pi++];
                if (!v) { o += (size_t)snprintf(sql + o, sizeof(sql) - o, "NULL"); continue; }
                if (o + 2 < sizeof(sql)) sql[o++] = '\'';
                for (const char* q = v; *q && o + 2 < sizeof(sql); q++) {
                    if (*q == '\'' || *q == '\\') sql[o++] = '\\';
                    sql[o++] = *q;
                }
                if (o + 2 < sizeof(sql)) sql[o++] = '\'';
                continue;
            }
            sql[o++] = *p;
        }
        sql[o] = 0;
        UMyResult r;
        if (u_my_query(&c->my, sql, &r) != 0) {
            snprintf(u_db_registry.err, sizeof(u_db_registry.err), "%s", c->my.err);
            return -1;
        }
        out->ncols = r.ncols > U_DB_MAX_COLS ? U_DB_MAX_COLS : r.ncols;
        out->nrows = r.nrows > U_DB_MAX_ROWS ? U_DB_MAX_ROWS : r.nrows;
        for (int i = 0; i < out->ncols; i++)
            out->col[i] = r.col[i] ? strdup(r.col[i]) : NULL;
        for (int i = 0; i < out->nrows; i++)
            for (int j = 0; j < out->ncols; j++)
                out->cell[i][j] = r.cell[i][j] ? strdup(r.cell[i][j]) : NULL;
        u_my_result_free(&r);
        return 0;
    }
    snprintf(u_db_registry.err, sizeof(u_db_registry.err), "unsupported engine");
    return -1;
}

static inline const char* u_db_error(void) { return u_db_registry.err; }
static inline const char* u_db_value(UDbResult* r, int row, int col) {
    if (row < 0 || row >= r->nrows || col < 0 || col >= r->ncols) return NULL;
    return r->cell[row][col];
}
static inline void u_db_close_all(void) {
    for (int i = 0; i < u_db_registry.count; i++) {
        UDbConn* c = &u_db_registry.c[i];
        if (!c->open) continue;
        if (c->engine == U_DB_POSTGRES) u_pg_close(&c->pg);
        else if (c->engine == U_DB_MYSQL) u_my_close(&c->my);
        c->open = 0;
    }
}
#endif /* U_DB_H */
