/* u_dbq.h — Database query builder for U's Database.Query type
 *
 * Header-only (static inline). Provides the u_dbq_* functions that
 * the transpiler emits for Database.Query construction and method chains.
 *
 * The builder pattern works like:
 *   Database.Query(conn, "users").select(["id","name"]).where("age",">",18).limit(10).fetchAll()
 * which lowers to:
 *   u_dbq_fetch_all(u_dbq_limit(u_dbq_where(u_dbq_select(u_dbq_new("main","users"),
 *     (const char*[]){"id","name"}, 2), "age", ">", "18"), 10))
 *
 * This is an in-memory SQL builder — it constructs SQL strings without
 * actually executing queries. Execution hooks (fetchAll, fetchRow, execute)
 * return the built SQL or stubs until a real database backend is wired in.
 */

#ifndef U_DBQ_H
#define U_DBQ_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_DBQ_SQL_MAX       8192
#define U_DBQ_WHERE_MAX     32
#define U_DBQ_COLUMNS_MAX   64
#define U_DBQ_ORDERBY_MAX   16
#define U_DBQ_GROUPBY_MAX   16

/* ── Query builder struct ────────────────────────────────────────── */

typedef struct {
    char    conn[64];
    char    table[256];
    /* SELECT columns (NULL = "*") */
    char    columns[U_DBQ_COLUMNS_MAX][256];
    int     column_count;
    /* WHERE clauses */
    struct {
        char col[256];
        char op[16];
        char val[512];
    } wheres[U_DBQ_WHERE_MAX];
    int     where_count;
    /* ORDER BY */
    struct {
        char col[256];
        char dir[8]; /* "ASC" or "DESC" */
    } order_bys[U_DBQ_ORDERBY_MAX];
    int     order_by_count;
    /* GROUP BY */
    char    group_bys[U_DBQ_GROUPBY_MAX][256];
    int     group_by_count;
    /* HAVING */
    struct {
        char col[256];
        char op[16];
        char val[512];
    } havings[U_DBQ_WHERE_MAX];
    int     having_count;
    /* LIMIT / OFFSET */
    int     limit;
    int     offset;
    int     has_limit;
    int     has_offset;
    /* Lock mode */
    char    lock_mode[64];
} UDbQuery;

/* ── Constructor ─────────────────────────────────────────────────── */

static inline UDbQuery* u_dbq_new(const char* conn, const char* table) {
    UDbQuery* q = (UDbQuery*)calloc(1, sizeof(UDbQuery));
    if (!q) return NULL;
    snprintf(q->conn, sizeof(q->conn), "%s", conn ? conn : "main");
    snprintf(q->table, sizeof(q->table), "%s", table ? table : "unknown");
    return q;
}

/* ── Chain methods (each returns the same query pointer) ─────────── */

static inline UDbQuery* u_dbq_select(UDbQuery* q, const char* cols[], int n) {
    if (!q) return NULL;
    for (int i = 0; i < n && q->column_count < U_DBQ_COLUMNS_MAX; i++) {
        snprintf(q->columns[q->column_count], 256, "%s", cols[i]);
        q->column_count++;
    }
    return q;
}

static inline UDbQuery* u_dbq_where(UDbQuery* q, const char* col,
                                     const char* op, const char* val) {
    if (!q || q->where_count >= U_DBQ_WHERE_MAX) return q;
    snprintf(q->wheres[q->where_count].col, 256, "%s", col);
    snprintf(q->wheres[q->where_count].op, 16, "%s", op);
    snprintf(q->wheres[q->where_count].val, 512, "%s", val ? val : "NULL");
    q->where_count++;
    return q;
}

static inline UDbQuery* u_dbq_order_by(UDbQuery* q, const char* col, const char* dir) {
    if (!q || q->order_by_count >= U_DBQ_ORDERBY_MAX) return q;
    snprintf(q->order_bys[q->order_by_count].col, 256, "%s", col);
    snprintf(q->order_bys[q->order_by_count].dir, 8, "%s",
             (dir && (dir[0] == 'd' || dir[0] == 'D')) ? "DESC" : "ASC");
    q->order_by_count++;
    return q;
}

static inline UDbQuery* u_dbq_limit(UDbQuery* q, int n) {
    if (!q) return q;
    q->limit = n;
    q->has_limit = 1;
    return q;
}

static inline UDbQuery* u_dbq_offset(UDbQuery* q, int n) {
    if (!q) return q;
    q->offset = n;
    q->has_offset = 1;
    return q;
}

static inline UDbQuery* u_dbq_group_by(UDbQuery* q, const char* cols[], int n) {
    if (!q) return NULL;
    for (int i = 0; i < n && q->group_by_count < U_DBQ_GROUPBY_MAX; i++) {
        snprintf(q->group_bys[q->group_by_count], 256, "%s", cols[i]);
        q->group_by_count++;
    }
    return q;
}

static inline UDbQuery* u_dbq_having(UDbQuery* q, const char* col,
                                      const char* op, const char* val) {
    if (!q || q->having_count >= U_DBQ_WHERE_MAX) return q;
    snprintf(q->havings[q->having_count].col, 256, "%s", col);
    snprintf(q->havings[q->having_count].op, 16, "%s", op);
    snprintf(q->havings[q->having_count].val, 512, "%s", val ? val : "NULL");
    q->having_count++;
    return q;
}

static inline UDbQuery* u_dbq_lock(UDbQuery* q, const char* mode) {
    if (!q) return q;
    snprintf(q->lock_mode, sizeof(q->lock_mode), "%s",
             mode ? mode : "FOR UPDATE");
    return q;
}

/* ── SQL generation ──────────────────────────────────────────────── */

static inline char* u_dbq_get_sql(UDbQuery* q) {
    if (!q) return NULL;
    char* sql = (char*)malloc(U_DBQ_SQL_MAX);
    if (!sql) return NULL;
    int pos = 0;

    /* SELECT */
    pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "SELECT ");
    if (q->column_count == 0) {
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "*");
    } else {
        for (int i = 0; i < q->column_count; i++) {
            if (i > 0) pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, ", ");
            pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "%s", q->columns[i]);
        }
    }

    /* FROM */
    pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " FROM %s", q->table);

    /* WHERE */
    for (int i = 0; i < q->where_count; i++) {
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "%s%s %s '%s'",
                       i == 0 ? " WHERE " : " AND ",
                       q->wheres[i].col, q->wheres[i].op, q->wheres[i].val);
    }

    /* GROUP BY */
    if (q->group_by_count > 0) {
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " GROUP BY ");
        for (int i = 0; i < q->group_by_count; i++) {
            if (i > 0) pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, ", ");
            pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "%s", q->group_bys[i]);
        }
    }

    /* HAVING */
    for (int i = 0; i < q->having_count; i++) {
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "%s%s %s '%s'",
                       i == 0 ? " HAVING " : " AND ",
                       q->havings[i].col, q->havings[i].op, q->havings[i].val);
    }

    /* ORDER BY */
    if (q->order_by_count > 0) {
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " ORDER BY ");
        for (int i = 0; i < q->order_by_count; i++) {
            if (i > 0) pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, ", ");
            pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, "%s %s",
                           q->order_bys[i].col, q->order_bys[i].dir);
        }
    }

    /* LIMIT / OFFSET */
    if (q->has_limit)
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " LIMIT %d", q->limit);
    if (q->has_offset)
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " OFFSET %d", q->offset);

    /* Lock mode */
    if (q->lock_mode[0])
        pos += snprintf(sql + pos, U_DBQ_SQL_MAX - pos, " %s", q->lock_mode);

    (void)pos;
    return sql;
}

/* ── Terminal methods (execute the query) ────────────────────────── */

/* fetchAll — returns the built SQL as a string (stub: real impl
 * would execute via the connection and return rows as a UTree list). */
static inline const char* u_dbq_fetch_all(UDbQuery* q) {
    char* sql = u_dbq_get_sql(q);
    free(q);
    return sql ? sql : "";
}

/* fetchRow — returns the SQL with LIMIT 1 appended (stub). */
static inline const char* u_dbq_fetch_row(UDbQuery* q) {
    if (q && !q->has_limit) { q->limit = 1; q->has_limit = 1; }
    char* sql = u_dbq_get_sql(q);
    free(q);
    return sql ? sql : "";
}

/* execute — returns affected row count (stub: always 0). */
static inline int32_t u_dbq_execute(UDbQuery* q) {
    free(u_dbq_get_sql(q));
    free(q);
    return 0;
}

/* Free a query builder without executing. */
static inline void u_dbq_free(UDbQuery* q) {
    free(q);
}

#endif /* U_DBQ_H */
