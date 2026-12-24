/* u_sched.h — U's Scheduler: clock, timers, intervals, and cron.
 *
 * Gives U what PHP gets from a cron daemon + a stream_select loop: run a
 * handler after a delay, on an interval, or on a calendar schedule — all
 * driven by the SAME event loop that drives sockets.
 *
 * THE KEY INTEGRATION (and the reason this belongs next to u_net.h): timers and
 * I/O must share ONE wait. If they don't, you either spin (checking timers in a
 * busy loop) or miss deadlines (blocking in epoll past a timer). So the loop
 * computes the next timer deadline and passes it as the reactor's epoll
 * timeout: the process sleeps until EITHER a socket becomes ready OR the next
 * timer is due, whichever comes first. That is the classic event-loop design
 * and it is what makes a U service both responsive and idle-cheap.
 *
 * Clocks: MONOTONIC for scheduling (immune to wall-clock jumps / NTP / DST),
 * REALTIME only for cron's calendar matching. Mixing these up is the classic
 * timer bug.
 */
#ifndef U_SCHED_H
#define U_SCHED_H
/* clock_gettime/CLOCK_MONOTONIC need POSIX.1-2001 exposed; under a strict
   -std=c11 build __STRICT_ANSI__ hides them, so request them explicitly. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ── Clock ──────────────────────────────────────────────────────── */
/* Monotonic milliseconds since an arbitrary epoch — for durations/deadlines. */
static inline int64_t u_now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
/* Wall-clock milliseconds since the Unix epoch — for timestamps/cron. */
static inline int64_t u_now_wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static inline int64_t u_now_unix_sec(void) { return u_now_wall_ms() / 1000; }

/* ── Cron matching ──────────────────────────────────────────────── */
/* Supports the 5 standard fields: minute hour day-of-month month day-of-week.
   Each field accepts: '*', a number, a comma list (1,3,5), a range (1-5),
   and a step (asterisk-slash-N or range-slash-N). Sunday is 0 (and 7). */
typedef struct { const char* spec; } UCron;

static int u_cron_field_match(const char* f, int val, int lo, int hi) {
    /* iterate comma-separated terms */
    const char* p = f;
    while (*p) {
        const char* end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char term[32];
        if (len >= sizeof(term)) len = sizeof(term) - 1;
        memcpy(term, p, len); term[len] = 0;

        int step = 1;
        char* slash = strchr(term, '/');
        if (slash) { step = atoi(slash + 1); *slash = 0; if (step <= 0) step = 1; }

        int a, b;
        if (term[0] == '*') { a = lo; b = hi; }
        else {
            char* dash = strchr(term, '-');
            if (dash) { *dash = 0; a = atoi(term); b = atoi(dash + 1); }
            else { a = b = atoi(term); }
        }
        if (val >= a && val <= b && ((val - a) % step) == 0) return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

/* Does `spec` match the given broken-down local time? */
static inline int u_cron_matches(const char* spec, const struct tm* t) {
    char buf[256];
    strncpy(buf, spec, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
    char* fields[5] = {0}; int nf = 0;
    char* tok = strtok(buf, " \t");
    while (tok && nf < 5) { fields[nf++] = tok; tok = strtok(NULL, " \t"); }
    if (nf < 5) return 0;
    int dow = t->tm_wday;                       /* 0=Sunday */
    if (!u_cron_field_match(fields[0], t->tm_min,      0, 59)) return 0;
    if (!u_cron_field_match(fields[1], t->tm_hour,     0, 23)) return 0;
    if (!u_cron_field_match(fields[2], t->tm_mday,     1, 31)) return 0;
    if (!u_cron_field_match(fields[3], t->tm_mon + 1,  1, 12)) return 0;
    /* day-of-week: accept 7 as Sunday too */
    if (!u_cron_field_match(fields[4], dow, 0, 6)
        && !(dow == 0 && u_cron_field_match(fields[4], 7, 0, 7))) return 0;
    return 1;
}
static inline int u_cron_matches_unix(const char* spec, int64_t unix_sec) {
    time_t tt = (time_t)unix_sec;
    struct tm tmv;
    localtime_r(&tt, &tmv);
    return u_cron_matches(spec, &tmv);
}

/* ── Timers ─────────────────────────────────────────────────────── */
typedef void (*UTimerFn)(void* ctx);

#define U_SCHED_MAX_TIMERS 256
typedef enum { U_TIMER_ONCE, U_TIMER_INTERVAL, U_TIMER_CRON } UTimerKind;

typedef struct {
    int        in_use;
    UTimerKind kind;
    int64_t    due_ms;        /* monotonic deadline (ONCE/INTERVAL) */
    int64_t    period_ms;     /* for INTERVAL */
    const char* cron;         /* for CRON */
    int64_t    last_cron_min; /* de-dupe: only fire once per matching minute */
    UTimerFn   fn;
    void*      ctx;
    int        cancelled;
    int        fire_count;
} UTimer;

typedef struct {
    UTimer timers[U_SCHED_MAX_TIMERS];
    int    n;
} UScheduler;

static UScheduler u_sched = { {{0}}, 0 };

static inline int u_sched_after(int64_t delay_ms, UTimerFn fn, void* ctx) {
    for (int i = 0; i < U_SCHED_MAX_TIMERS; i++) {
        if (!u_sched.timers[i].in_use) {
            UTimer* t = &u_sched.timers[i];
            memset(t, 0, sizeof(*t));
            t->in_use = 1; t->kind = U_TIMER_ONCE;
            t->due_ms = u_now_mono_ms() + delay_ms;
            t->fn = fn; t->ctx = ctx;
            u_sched.n++;
            return i;
        }
    }
    return -1;
}
static inline int u_sched_every(int64_t period_ms, UTimerFn fn, void* ctx) {
    int id = u_sched_after(period_ms, fn, ctx);
    if (id >= 0) {
        u_sched.timers[id].kind = U_TIMER_INTERVAL;
        u_sched.timers[id].period_ms = period_ms;
    }
    return id;
}
static inline int u_sched_cron(const char* spec, UTimerFn fn, void* ctx) {
    for (int i = 0; i < U_SCHED_MAX_TIMERS; i++) {
        if (!u_sched.timers[i].in_use) {
            UTimer* t = &u_sched.timers[i];
            memset(t, 0, sizeof(*t));
            t->in_use = 1; t->kind = U_TIMER_CRON;
            t->cron = spec; t->fn = fn; t->ctx = ctx;
            t->last_cron_min = -1;
            u_sched.n++;
            return i;
        }
    }
    return -1;
}
static inline void u_sched_cancel(int id) {
    if (id >= 0 && id < U_SCHED_MAX_TIMERS && u_sched.timers[id].in_use) {
        u_sched.timers[id].in_use = 0;
        u_sched.timers[id].cancelled = 1;
        u_sched.n--;
    }
}
static inline int u_sched_fire_count(int id) {
    return (id >= 0 && id < U_SCHED_MAX_TIMERS) ? u_sched.timers[id].fire_count : -1;
}

/* Milliseconds until the next timer is due, or `cap_ms` if none sooner.
   THIS is what gets passed to the reactor's epoll timeout so the process
   sleeps until the earlier of "a socket is ready" and "a timer is due". */
static inline int u_sched_next_timeout_ms(int cap_ms) {
    int64_t now = u_now_mono_ms();
    int64_t best = cap_ms;
    for (int i = 0; i < U_SCHED_MAX_TIMERS; i++) {
        UTimer* t = &u_sched.timers[i];
        if (!t->in_use) continue;
        if (t->kind == U_TIMER_CRON) { if (best > 1000) best = 1000; continue; }
        int64_t d = t->due_ms - now;
        if (d < 0) d = 0;
        if (d < best) best = d;
    }
    if (best < 0) best = 0;
    return (int)best;
}

/* Run every timer that is due now. Returns how many fired. */
static inline int u_sched_run_due(void) {
    int64_t now = u_now_mono_ms();
    int64_t wall = u_now_unix_sec();
    int fired = 0;
    for (int i = 0; i < U_SCHED_MAX_TIMERS; i++) {
        UTimer* t = &u_sched.timers[i];
        if (!t->in_use) continue;
        if (t->kind == U_TIMER_CRON) {
            int64_t minute = wall / 60;
            if (t->last_cron_min != minute && u_cron_matches_unix(t->cron, wall)) {
                t->last_cron_min = minute;
                t->fire_count++;
                if (t->fn) t->fn(t->ctx);
                fired++;
            }
            continue;
        }
        if (now >= t->due_ms) {
            t->fire_count++;
            if (t->fn) t->fn(t->ctx);
            fired++;
            if (t->kind == U_TIMER_INTERVAL) t->due_ms = now + t->period_ms;
            else { t->in_use = 0; u_sched.n--; }
        }
    }
    return fired;
}

#endif /* U_SCHED_H */
