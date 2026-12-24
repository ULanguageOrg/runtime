/* u_log.h — structured logging.
 * Log lines are DATA, not prose. A message with typed key/value fields can be
 * filtered, aggregated, and alerted on; a sentence with values glued into it
 * cannot. Two sinks from the same call: human-readable for a terminal, JSON
 * for anything that ingests logs. */
#ifndef U_LOG_H
#define U_LOG_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef enum { U_LOG_DEBUG=10, U_LOG_INFO=20, U_LOG_WARN=30,
               U_LOG_ERROR=40, U_LOG_FATAL=50 } ULogLevel;
typedef enum { U_LOG_TEXT=0, U_LOG_JSON=1 } ULogFormat;

#ifndef U_LOG_MAX_FIELDS
#define U_LOG_MAX_FIELDS 16
#endif

typedef struct {
    const char* key;
    char        val[256];
    int         quoted;      /* strings are quoted in JSON, numbers are not */
} ULogField;

typedef struct {
    ULogLevel   min_level;
    ULogFormat  format;
    FILE*       sink;
    const char* service;     /* attached to every line, so lines are attributable */
} ULogger;

static inline ULogger u_log_new(ULogLevel min, ULogFormat fmt, const char* service) {
    ULogger l; l.min_level = min; l.format = fmt;
    l.sink = stderr;                 /* logs go to stderr; stdout is for output */
    l.service = service ? service : "";
    return l;
}
static inline const char* u_log_level_name(ULogLevel v) {
    switch (v) {
        case U_LOG_DEBUG: return "debug"; case U_LOG_INFO:  return "info";
        case U_LOG_WARN:  return "warn";  case U_LOG_ERROR: return "error";
        default:          return "fatal";
    }
}
/* Field constructors — typed, so JSON output is correctly typed too. */
static inline ULogField u_log_str(const char* k, const char* v) {
    ULogField f; f.key = k; f.quoted = 1;
    snprintf(f.val, sizeof(f.val), "%s", v ? v : "");
    return f;
}
static inline ULogField u_log_int(const char* k, int64_t v) {
    ULogField f; f.key = k; f.quoted = 0;
    snprintf(f.val, sizeof(f.val), "%lld", (long long)v);
    return f;
}
static inline ULogField u_log_num(const char* k, double v) {
    ULogField f; f.key = k; f.quoted = 0;
    snprintf(f.val, sizeof(f.val), "%.6g", v);
    return f;
}
static inline ULogField u_log_bool(const char* k, int v) {
    ULogField f; f.key = k; f.quoted = 0;
    snprintf(f.val, sizeof(f.val), "%s", v ? "true" : "false");
    return f;
}

static inline void _u_log_json_escape(FILE* out, const char* s) {
    for (; *s; s++) {
        switch (*s) {
            case '"':  fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\n': fputs("\\n", out);  break;
            case '\r': fputs("\\r", out);  break;
            case '\t': fputs("\\t", out);  break;
            default:
                if ((unsigned char)*s < 0x20) fprintf(out, "\\u%04x", *s);
                else fputc(*s, out);
        }
    }
}

static inline void u_log_emit(ULogger* l, ULogLevel lvl, const char* msg,
                              const ULogField* fields, int nfields) {
    if (!l || lvl < l->min_level) return;               /* filtered out */
    FILE* out = l->sink ? l->sink : stderr;
    char ts[32];
    time_t now = time(NULL);
    struct tm g; gmtime_r(&now, &g);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &g);

    if (l->format == U_LOG_JSON) {
        fprintf(out, "{\"ts\":\"%s\",\"level\":\"%s\"", ts, u_log_level_name(lvl));
        if (l->service && *l->service) {
            fputs(",\"service\":\"", out); _u_log_json_escape(out, l->service); fputc('"', out);
        }
        fputs(",\"msg\":\"", out); _u_log_json_escape(out, msg ? msg : ""); fputc('"', out);
        for (int i = 0; i < nfields && i < U_LOG_MAX_FIELDS; i++) {
            fputs(",\"", out); _u_log_json_escape(out, fields[i].key); fputs("\":", out);
            if (fields[i].quoted) {
                fputc('"', out); _u_log_json_escape(out, fields[i].val); fputc('"', out);
            } else {
                fputs(fields[i].val, out);
            }
        }
        fputs("}\n", out);
    } else {
        fprintf(out, "%s %-5s", ts, u_log_level_name(lvl));
        if (l->service && *l->service) fprintf(out, " [%s]", l->service);
        fprintf(out, " %s", msg ? msg : "");
        for (int i = 0; i < nfields && i < U_LOG_MAX_FIELDS; i++)
            fprintf(out, " %s=%s", fields[i].key, fields[i].val);
        fputc('\n', out);
    }
    fflush(out);
}
/* Convenience: no fields. */
static inline void u_log_msg(ULogger* l, ULogLevel lvl, const char* msg) {
    u_log_emit(l, lvl, msg, NULL, 0);
}
#endif /* U_LOG_H */
