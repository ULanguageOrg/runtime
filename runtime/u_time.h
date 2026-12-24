/* u_time.h — clocks, calendar, formatting, sleeping.
 *
 * Two clocks, kept separate BY CONSTRUCTION because conflating them is the
 * classic timer bug:
 *   MONOTONIC  — for durations and deadlines. Never jumps; immune to NTP
 *                corrections, DST, and the user setting the clock.
 *   REALTIME   — for timestamps a human will read, and for calendar work.
 * Portable: clock_gettime is POSIX and is provided by wasi-libc, so the same
 * source works natively and on the WASM/WASI target.
 */
#ifndef U_TIME_H
#define U_TIME_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ── Clocks ─────────────────────────────────────────────────────── */
static inline int64_t u_time_mono_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static inline int64_t u_time_mono_us(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
static inline int64_t u_time_wall_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static inline int64_t u_time_unix(void) { return u_time_wall_ms() / 1000; }

/* ── Calendar components ────────────────────────────────────────── */
typedef struct {
    int32_t year, month, day;     /* month 1-12, day 1-31 */
    int32_t hour, minute, second;
    int32_t weekday;              /* 0 = Sunday */
    int32_t yearday;              /* 1-366 */
} UDateTime;

static inline UDateTime u_time_utc(int64_t unix_sec) {
    time_t tt = (time_t)unix_sec; struct tm g;
    gmtime_r(&tt, &g);
    UDateTime d;
    d.year = g.tm_year + 1900; d.month = g.tm_mon + 1; d.day = g.tm_mday;
    d.hour = g.tm_hour; d.minute = g.tm_min; d.second = g.tm_sec;
    d.weekday = g.tm_wday; d.yearday = g.tm_yday + 1;
    return d;
}
static inline UDateTime u_time_local(int64_t unix_sec) {
    time_t tt = (time_t)unix_sec; struct tm g;
    localtime_r(&tt, &g);
    UDateTime d;
    d.year = g.tm_year + 1900; d.month = g.tm_mon + 1; d.day = g.tm_mday;
    d.hour = g.tm_hour; d.minute = g.tm_min; d.second = g.tm_sec;
    d.weekday = g.tm_wday; d.yearday = g.tm_yday + 1;
    return d;
}
/* Calendar -> unix seconds (UTC). Normalises out-of-range fields. */
static inline int64_t u_time_from_utc(UDateTime d) {
    struct tm g; memset(&g, 0, sizeof(g));
    g.tm_year = d.year - 1900; g.tm_mon = d.month - 1; g.tm_mday = d.day;
    g.tm_hour = d.hour; g.tm_min = d.minute; g.tm_sec = d.second;
    return (int64_t)timegm(&g);
}

/* ── Formatting ─────────────────────────────────────────────────── */
/* ISO-8601 UTC, e.g. 2026-07-22T13:37:00Z — the interchange default. */
static inline int u_time_iso8601(int64_t unix_sec, char* out, size_t cap) {
    time_t tt = (time_t)unix_sec; struct tm g; gmtime_r(&tt, &g);
    return (int)strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &g);
}
static inline int u_time_format(int64_t unix_sec, const char* fmt,
                                char* out, size_t cap) {
    time_t tt = (time_t)unix_sec; struct tm g; localtime_r(&tt, &g);
    return (int)strftime(out, cap, fmt, &g);
}
/* Parse ISO-8601 (UTC, "...Z"). Returns unix seconds, or -1 on a bad string. */
static inline int64_t u_time_parse_iso8601(const char* s) {
    int Y, M, D, h, m, sec;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return -1;
    UDateTime d; memset(&d, 0, sizeof(d));
    d.year = Y; d.month = M; d.day = D; d.hour = h; d.minute = m; d.second = sec;
    return u_time_from_utc(d);
}

/* ── Sleeping ───────────────────────────────────────────────────── */
/* Blocking sleep. In a fibered program prefer a scheduler timer — this parks
   the whole thread, which is exactly what the reactor exists to avoid. */
static inline void u_time_sleep_ms(int64_t ms) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000);
    ts.tv_nsec = (long)((ms % 1000) * 1000000L);
    nanosleep(&ts, NULL);
}

/* ── Durations ──────────────────────────────────────────────────── */
/* Human-readable elapsed time: "1.5s", "320ms", "2m 5s". */
static inline int u_time_humanize(int64_t ms, char* out, size_t cap) {
    if (ms < 1000)      return snprintf(out, cap, "%lldms", (long long)ms);
    if (ms < 60000)     return snprintf(out, cap, "%.2fs", (double)ms / 1000.0);
    if (ms < 3600000)   return snprintf(out, cap, "%lldm %llds",
                                        (long long)(ms / 60000),
                                        (long long)((ms % 60000) / 1000));
    return snprintf(out, cap, "%lldh %lldm", (long long)(ms / 3600000),
                    (long long)((ms % 3600000) / 60000));
}
#endif /* U_TIME_H */
