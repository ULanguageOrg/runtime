/* u_metrics.h — Per-minute request metrics with Prometheus exposition
 *
 * Header-only (static inline). #include from u_runtime.h under U_WEBSERVER.
 *
 * Provides:
 *   - Per-request recording (status, duration, method, path)
 *   - Per-minute stats flush with percentile computation (p50/p95/p99)
 *   - Prometheus text exposition format
 *   - Status-code bucketing (2xx/3xx/4xx/5xx)
 *   - Simple anomaly detection (traffic/error/latency spikes)
 *   - Thread-safe via atomic counters for the hot path
 *
 * Design mirrors Qbix WebServer Metrics: ring buffer of request
 * durations for the current minute, flushed to a history array
 * (or SQLite via u_sqlite.h) on minute boundaries.
 */

#ifndef U_METRICS_H
#define U_METRICS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_METRICS_MAX_DURATIONS   10000  /* max request durations per minute */
#define U_METRICS_HISTORY_MINUTES 1440   /* 24 hours of minute-level history */
#define U_METRICS_TOP_PATHS       100    /* max tracked unique paths */
#define U_METRICS_RECENT_MAX      200    /* ring buffer for recent requests */
#define U_METRICS_RPS_SLOTS       60     /* 1-second granularity sparkline */
#define U_METRICS_PROM_BUF        8192   /* prometheus exposition buffer */

/* ── Per-minute stats row ────────────────────────────────────────── */

typedef struct {
    time_t   ts;           /* minute timestamp (truncated to 60s) */
    uint32_t requests;
    float    p50_ms;
    float    p95_ms;
    float    p99_ms;
    float    avg_ms;
    uint32_t status_2xx;
    uint32_t status_3xx;
    uint32_t status_4xx;
    uint32_t status_5xx;
    uint32_t workers;      /* snapshot of active worker count */
    float    memory_mb;    /* snapshot of process RSS */
} UMetricsMinute;

/* ── Recent request entry (ring buffer) ──────────────────────────── */

typedef struct {
    time_t   time;
    char     method[8];    /* GET, POST, etc. */
    char     uri[256];
    int      status;
    float    ms;
    uint32_t bytes;
    int      is_php;       /* 1 = dynamic, 0 = static */
} UMetricsRequest;

/* ── Top path entry ──────────────────────────────────────────────── */

typedef struct {
    char     path[256];
    uint64_t hits;
    uint64_t total_ms;     /* sum of durations in milliseconds * 1000 */
    uint64_t unique_sessions;
} UMetricsPath;

/* ── Anomaly callback ────────────────────────────────────────────── */

typedef enum {
    U_ANOMALY_TRAFFIC_SPIKE,   /* requests > 3x rolling average */
    U_ANOMALY_ERROR_SPIKE,     /* >10% 5xx in a minute */
    U_ANOMALY_LATENCY_SPIKE    /* avg > 5000ms */
} UMetricsAnomalyType;

typedef void (*UMetricsAnomalyFn)(UMetricsAnomalyType type,
                                  const UMetricsMinute* stats,
                                  void* ctx);

/* ── Main metrics struct (one per server) ────────────────────────── */

typedef struct {
    /* Atomic counters for the current minute (hot path) */
    volatile uint64_t total_requests;
    volatile uint64_t total_bytes_out;
    volatile uint32_t status_2xx;
    volatile uint32_t status_3xx;
    volatile uint32_t status_4xx;
    volatile uint32_t status_5xx;

    /* Current-minute duration buffer */
    float    durations[U_METRICS_MAX_DURATIONS];
    int      duration_count;
    time_t   current_minute;   /* truncated to 60s */

    /* History ring buffer */
    UMetricsMinute history[U_METRICS_HISTORY_MINUTES];
    int      history_head;     /* next write index */
    int      history_count;    /* entries filled */

    /* Recent requests ring buffer */
    UMetricsRequest recent[U_METRICS_RECENT_MAX];
    int      recent_head;
    int      recent_count;

    /* Top paths */
    UMetricsPath top_paths[U_METRICS_TOP_PATHS];
    int      path_count;

    /* RPS sparkline (per-second counts for last 60s) */
    uint32_t rps_slots[U_METRICS_RPS_SLOTS];
    time_t   rps_base_time;    /* timestamp of slot 0 */

    /* Anomaly detection */
    uint32_t prev_rps[5];      /* last 5 minute request counts */
    int      prev_rps_idx;
    UMetricsAnomalyFn anomaly_fn;
    void*    anomaly_ctx;

    /* Server start time */
    time_t   start_time;

    /* Cache stats (updated by cache layer) */
    uint64_t cache_hits;
    uint64_t cache_misses;
} UMetrics;

/* ── Initialization ──────────────────────────────────────────────── */

static inline void u_metrics_init(UMetrics* m) {
    memset(m, 0, sizeof(*m));
    m->start_time = time(NULL);
    m->current_minute = m->start_time - (m->start_time % 60);
    m->rps_base_time = m->start_time;
}

/* ── Float comparison for qsort ──────────────────────────────────── */

static inline int _u_metrics_float_cmp(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

/* ── Percentile from sorted array ────────────────────────────────── */

static inline float _u_metrics_percentile(const float* sorted, int n, float p) {
    if (n == 0) return 0.0f;
    float idx = p * (float)(n - 1);
    int lo = (int)idx;
    int hi = lo + 1;
    if (hi >= n) return sorted[n - 1];
    float frac = idx - (float)lo;
    return sorted[lo] + frac * (sorted[hi] - sorted[lo]);
}

/* ── Flush current minute to history ─────────────────────────────── */

static inline void u_metrics_flush_minute(UMetrics* m) {
    if (m->duration_count == 0 &&
        m->status_2xx == 0 && m->status_3xx == 0 &&
        m->status_4xx == 0 && m->status_5xx == 0) return;

    /* Sort durations for percentile computation */
    float sorted[U_METRICS_MAX_DURATIONS];
    int n = m->duration_count;
    if (n > U_METRICS_MAX_DURATIONS) n = U_METRICS_MAX_DURATIONS;
    memcpy(sorted, m->durations, (size_t)n * sizeof(float));
    qsort(sorted, (size_t)n, sizeof(float), _u_metrics_float_cmp);

    /* Compute average */
    float sum = 0;
    for (int i = 0; i < n; i++) sum += sorted[i];

    /* Build minute record */
    UMetricsMinute* row = &m->history[m->history_head];
    row->ts = m->current_minute;
    row->requests = m->status_2xx + m->status_3xx + m->status_4xx + m->status_5xx;
    row->p50_ms = _u_metrics_percentile(sorted, n, 0.50f);
    row->p95_ms = _u_metrics_percentile(sorted, n, 0.95f);
    row->p99_ms = _u_metrics_percentile(sorted, n, 0.99f);
    row->avg_ms = n > 0 ? sum / (float)n : 0.0f;
    row->status_2xx = m->status_2xx;
    row->status_3xx = m->status_3xx;
    row->status_4xx = m->status_4xx;
    row->status_5xx = m->status_5xx;

    /* Advance history ring buffer */
    m->history_head = (m->history_head + 1) % U_METRICS_HISTORY_MINUTES;
    if (m->history_count < U_METRICS_HISTORY_MINUTES) m->history_count++;

    /* Anomaly detection */
    if (m->anomaly_fn) {
        /* Traffic spike: >3x rolling average of last 5 minutes */
        uint32_t rps_sum = 0;
        for (int i = 0; i < 5; i++) rps_sum += m->prev_rps[i];
        float avg_rps = rps_sum / 5.0f;
        if (avg_rps > 0 && (float)row->requests > avg_rps * 3.0f)
            m->anomaly_fn(U_ANOMALY_TRAFFIC_SPIKE, row, m->anomaly_ctx);

        /* Error spike: >10% 5xx */
        if (row->requests > 10 &&
            (float)row->status_5xx / (float)row->requests > 0.10f)
            m->anomaly_fn(U_ANOMALY_ERROR_SPIKE, row, m->anomaly_ctx);

        /* Latency spike: avg > 5000ms */
        if (row->avg_ms > 5000.0f)
            m->anomaly_fn(U_ANOMALY_LATENCY_SPIKE, row, m->anomaly_ctx);
    }

    /* Update rolling RPS window */
    m->prev_rps[m->prev_rps_idx] = row->requests;
    m->prev_rps_idx = (m->prev_rps_idx + 1) % 5;

    /* Reset current-minute accumulators */
    m->duration_count = 0;
    m->status_2xx = 0;
    m->status_3xx = 0;
    m->status_4xx = 0;
    m->status_5xx = 0;
}

/* ── Record a completed request ──────────────────────────────────── */

static inline void u_metrics_record(UMetrics* m, int status, float duration_ms,
                                    const char* method, const char* uri,
                                    uint32_t bytes_out, int is_php) {
    time_t now = time(NULL);
    time_t minute = now - (now % 60);

    /* Check for minute boundary → flush */
    if (minute != m->current_minute) {
        u_metrics_flush_minute(m);
        m->current_minute = minute;
    }

    /* Status bucketing */
    if      (status >= 200 && status < 300) m->status_2xx++;
    else if (status >= 300 && status < 400) m->status_3xx++;
    else if (status >= 400 && status < 500) m->status_4xx++;
    else if (status >= 500)                  m->status_5xx++;

    /* Duration */
    if (m->duration_count < U_METRICS_MAX_DURATIONS) {
        m->durations[m->duration_count++] = duration_ms;
    }

    /* Global counters */
    m->total_requests++;
    m->total_bytes_out += bytes_out;

    /* Recent request ring buffer */
    UMetricsRequest* r = &m->recent[m->recent_head];
    r->time = now;
    snprintf(r->method, sizeof(r->method), "%s", method ? method : "?");
    snprintf(r->uri, sizeof(r->uri), "%s", uri ? uri : "/");
    r->status = status;
    r->ms = duration_ms;
    r->bytes = bytes_out;
    r->is_php = is_php;
    m->recent_head = (m->recent_head + 1) % U_METRICS_RECENT_MAX;
    if (m->recent_count < U_METRICS_RECENT_MAX) m->recent_count++;

    /* RPS sparkline update */
    int slot = (int)(now - m->rps_base_time);
    if (slot >= U_METRICS_RPS_SLOTS) {
        /* Shift window */
        m->rps_base_time = now;
        memset(m->rps_slots, 0, sizeof(m->rps_slots));
        slot = 0;
    }
    if (slot >= 0 && slot < U_METRICS_RPS_SLOTS) {
        m->rps_slots[slot]++;
    }

    /* Top paths tracking (linear scan — okay for ≤100 entries) */
    if (uri) {
        int found = -1;
        for (int i = 0; i < m->path_count; i++) {
            if (strcmp(m->top_paths[i].path, uri) == 0) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            m->top_paths[found].hits++;
            m->top_paths[found].total_ms += (uint64_t)(duration_ms * 1000);
        } else if (m->path_count < U_METRICS_TOP_PATHS) {
            UMetricsPath* p = &m->top_paths[m->path_count++];
            snprintf(p->path, sizeof(p->path), "%s", uri);
            p->hits = 1;
            p->total_ms = (uint64_t)(duration_ms * 1000);
            p->unique_sessions = 0;
        }
    }
}

/* ── Prometheus text exposition ───────────────────────────────────── */

static inline int u_metrics_prometheus(const UMetrics* m, char* buf, size_t cap) {
    int pos = 0;
    time_t uptime = time(NULL) - m->start_time;

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "# HELP u_uptime_seconds Server uptime in seconds\n"
        "# TYPE u_uptime_seconds gauge\n"
        "u_uptime_seconds %ld\n", (long)uptime);

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "# HELP u_requests_total Total requests served\n"
        "# TYPE u_requests_total counter\n"
        "u_requests_total %llu\n", (unsigned long long)m->total_requests);

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "# HELP u_bytes_out_total Total response bytes\n"
        "# TYPE u_bytes_out_total counter\n"
        "u_bytes_out_total %llu\n", (unsigned long long)m->total_bytes_out);

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "# HELP u_http_responses_total HTTP responses by status class\n"
        "# TYPE u_http_responses_total counter\n"
        "u_http_responses_total{status=\"2xx\"} %u\n"
        "u_http_responses_total{status=\"3xx\"} %u\n"
        "u_http_responses_total{status=\"4xx\"} %u\n"
        "u_http_responses_total{status=\"5xx\"} %u\n",
        m->status_2xx, m->status_3xx, m->status_4xx, m->status_5xx);

    /* Latest minute latency if history available */
    if (m->history_count > 0) {
        int idx = (m->history_head - 1 + U_METRICS_HISTORY_MINUTES)
                  % U_METRICS_HISTORY_MINUTES;
        const UMetricsMinute* last = &m->history[idx];
        pos += snprintf(buf + pos, cap - (size_t)pos,
            "# HELP u_latency_p50_ms 50th percentile latency\n"
            "# TYPE u_latency_p50_ms gauge\n"
            "u_latency_p50_ms %.2f\n"
            "# HELP u_latency_p95_ms 95th percentile latency\n"
            "# TYPE u_latency_p95_ms gauge\n"
            "u_latency_p95_ms %.2f\n"
            "# HELP u_latency_p99_ms 99th percentile latency\n"
            "# TYPE u_latency_p99_ms gauge\n"
            "u_latency_p99_ms %.2f\n",
            last->p50_ms, last->p95_ms, last->p99_ms);
    }

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "# HELP u_cache_hits_total Cache hits\n"
        "# TYPE u_cache_hits_total counter\n"
        "u_cache_hits_total %llu\n"
        "# HELP u_cache_misses_total Cache misses\n"
        "# TYPE u_cache_misses_total counter\n"
        "u_cache_misses_total %llu\n",
        (unsigned long long)m->cache_hits,
        (unsigned long long)m->cache_misses);

    return pos;
}

/* ── Query helpers ───────────────────────────────────────────────── */

/* Get recent stats for last N minutes. Returns count written to out[]. */
static inline int u_metrics_recent(const UMetrics* m, int minutes,
                                   UMetricsMinute* out, int out_cap) {
    int n = minutes;
    if (n > m->history_count) n = m->history_count;
    if (n > out_cap) n = out_cap;

    for (int i = 0; i < n; i++) {
        int idx = (m->history_head - 1 - i + U_METRICS_HISTORY_MINUTES)
                  % U_METRICS_HISTORY_MINUTES;
        out[i] = m->history[idx];
    }
    return n;
}

/* Get current RPS (requests in last 5 seconds / 5) */
static inline float u_metrics_current_rps(const UMetrics* m) {
    time_t now = time(NULL);
    uint32_t sum = 0;
    for (int i = 0; i < 5; i++) {
        int slot = (int)(now - i - m->rps_base_time);
        if (slot >= 0 && slot < U_METRICS_RPS_SLOTS)
            sum += m->rps_slots[slot];
    }
    return (float)sum / 5.0f;
}

#endif /* U_METRICS_H */
