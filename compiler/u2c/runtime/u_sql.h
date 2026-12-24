/* u_sql.h — a SQL statement and its parameters, kept apart.
 *
 * THE POINT: the statement text and the values travel SEPARATELY, all the way
 * to the wire. A parameter is never spliced into the SQL string, so no value —
 * whatever it contains — can be parsed as SQL. That is the actual fix for
 * injection; escaping is not.
 *
 * `SQL`SELECT ... WHERE age > {{age}}`` therefore lowers to a statement whose
 * text contains a PLACEHOLDER ($1, $2, ...) and a params array holding the
 * value. u_pg_prepare/u_pg_execute consume exactly that shape.
 */
#ifndef U_SQL_H
#define U_SQL_H
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef U_SQL_MAX_PARAMS
#define U_SQL_MAX_PARAMS 32
#endif

typedef struct {
    const char* text;                       /* SQL with $1..$n placeholders */
    int         nparams;
    const char* params[U_SQL_MAX_PARAMS];   /* NULL entry == SQL NULL */
} USqlStmt;

/* Build a statement. The variadic values are parameters, NOT text — they are
   stored beside the SQL, never concatenated into it. */
static inline USqlStmt u_sql_build(const char* text, int nparams, ...) {
    USqlStmt st;
    memset(&st, 0, sizeof(st));
    st.text = text;
    st.nparams = nparams > U_SQL_MAX_PARAMS ? U_SQL_MAX_PARAMS : nparams;
    va_list ap;
    va_start(ap, nparams);
    for (int i = 0; i < st.nparams; i++) st.params[i] = va_arg(ap, const char*);
    va_end(ap);
    return st;
}
static inline const char* u_sql_text(const USqlStmt* st) { return st ? st->text : ""; }
static inline int u_sql_nparams(const USqlStmt* st) { return st ? st->nparams : 0; }
static inline const char* u_sql_param(const USqlStmt* st, int i) {
    return (st && i >= 0 && i < st->nparams) ? st->params[i] : NULL;
}
#endif /* U_SQL_H */
