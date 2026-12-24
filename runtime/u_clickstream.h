/* u_clickstream.h — Page-flow tracking and session analytics
 *
 * Header-only (static inline). #include from u_runtime.h under U_WEBSERVER.
 *
 * Provides:
 *   - Session tracking via configurable cookie names
 *   - Page-transition (from → to) flow graph
 *   - Per-path hit/session/latency aggregates
 *   - Periodic flush to backing store (SQLite or metrics struct)
 *   - Capped session table with LRU eviction
 *
 * Design mirrors Qbix WebServer clickstream tracking: maintains
 * an in-memory session map and flow buffer, flushed periodically
 * to SQLite page_stats and flow tables.
 */

#ifndef U_CLICKSTREAM_H
#define U_CLICKSTREAM_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_CLICK_MAX_SESSIONS      10000
#define U_CLICK_EVICT_TO          5000   /* evict down to this when full */
#define U_CLICK_MAX_FLOWS         4096
#define U_CLICK_MAX_PAGES         512
#define U_CLICK_PATH_MAX          256
#define U_CLICK_SID_MAX           128
#define U_CLICK_MAX_COOKIES       4
#define U_CLICK_COOKIE_LEN        32

/* ── Session entry ───────────────────────────────────────────────── */

typedef struct {
    char    session_id[U_CLICK_SID_MAX];
    char    last_path[U_CLICK_PATH_MAX];
    time_t  last_seen;
    int     in_use;
} UClickSession;

/* ── Flow edge (from → to transition) ────────────────────────────── */

typedef struct {
    char     from_path[U_CLICK_PATH_MAX];
    char     to_path[U_CLICK_PATH_MAX];
    uint64_t count;
} UClickFlow;

/* ── Per-page stats ──────────────────────────────────────────────── */

typedef struct {
    char     path[U_CLICK_PATH_MAX];
    uint64_t hits;
    uint64_t unique_sessions;
    uint64_t total_ms;         /* sum of durations * 1000 */
    time_t   last_hit;
    int      in_use;
} UClickPage;

/* ── Clickstream config ──────────────────────────────────────────── */

typedef struct {
    /* Cookie names used to identify sessions */
    char    session_cookies[U_CLICK_MAX_COOKIES][U_CLICK_COOKIE_LEN];
    int     cookie_count;

    /* Flush interval in seconds */
    int     flush_interval;    /* default 60 */
} UClickConfig;

/* ── Main clickstream struct ─────────────────────────────────────── */

typedef struct {
    UClickConfig   config;

    /* Session table */
    UClickSession  sessions[U_CLICK_MAX_SESSIONS];
    int            session_count;

    /* Flow buffer */
    UClickFlow     flows[U_CLICK_MAX_FLOWS];
    int            flow_count;

    /* Per-page stats */
    UClickPage     pages[U_CLICK_MAX_PAGES];
    int            page_count;

    /* Flush tracking */
    time_t         last_flush;
} UClickstream;

/* ── Initialization ──────────────────────────────────────────────── */

static inline void u_click_config_default(UClickConfig* cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->session_cookies[0], U_CLICK_COOKIE_LEN, "Q_sid");
    snprintf(cfg->session_cookies[1], U_CLICK_COOKIE_LEN, "PHPSESSID");
    cfg->cookie_count = 2;
    cfg->flush_interval = 60;
}

static inline void u_click_init(UClickstream* cs, const UClickConfig* cfg) {
    memset(cs, 0, sizeof(*cs));
    if (cfg) cs->config = *cfg;
    else u_click_config_default(&cs->config);
    cs->last_flush = time(NULL);
}

/* ── Extract session ID from cookies ─────────────────────────────── */

/* Parse a session ID from the Cookie header using configured cookie names.
 * Returns pointer to the extracted session ID or NULL. */
static inline const char* u_click_extract_sid(const UClickstream* cs,
                                              const char* cookie_header,
                                              char* sid_buf, size_t sid_len) {
    if (!cookie_header) return NULL;

    for (int i = 0; i < cs->config.cookie_count; i++) {
        const char* name = cs->config.session_cookies[i];
        size_t nlen = strlen(name);
        const char* pos = cookie_header;

        while ((pos = strstr(pos, name)) != NULL) {
            /* Check it's the start of a cookie name */
            if (pos != cookie_header && *(pos - 1) != ' ' && *(pos - 1) != ';') {
                pos += nlen;
                continue;
            }
            if (pos[nlen] != '=') { pos += nlen; continue; }

            const char* val = pos + nlen + 1;
            const char* end = strchr(val, ';');
            size_t vlen = end ? (size_t)(end - val) : strlen(val);
            if (vlen >= sid_len) vlen = sid_len - 1;
            memcpy(sid_buf, val, vlen);
            sid_buf[vlen] = '\0';
            return sid_buf;
        }
    }
    return NULL;
}

/* ── Find or create session ──────────────────────────────────────── */

static inline UClickSession* _u_click_find_session(UClickstream* cs,
                                                    const char* sid) {
    for (int i = 0; i < U_CLICK_MAX_SESSIONS; i++) {
        if (cs->sessions[i].in_use &&
            strcmp(cs->sessions[i].session_id, sid) == 0)
            return &cs->sessions[i];
    }
    return NULL;
}

/* Evict oldest sessions when at capacity */
static inline void _u_click_evict_sessions(UClickstream* cs) {
    if (cs->session_count < U_CLICK_MAX_SESSIONS) return;

    /* Sort by last_seen is expensive; just remove the oldest half.
     * Find the Nth oldest time and evict everything older. */
    time_t cutoff = 0;
    int found = 0;
    for (int pass = 0; pass < 2 && !found; pass++) {
        time_t oldest = 0, newest = 0;
        for (int i = 0; i < U_CLICK_MAX_SESSIONS; i++) {
            if (!cs->sessions[i].in_use) continue;
            if (!oldest || cs->sessions[i].last_seen < oldest)
                oldest = cs->sessions[i].last_seen;
            if (cs->sessions[i].last_seen > newest)
                newest = cs->sessions[i].last_seen;
        }
        cutoff = oldest + (newest - oldest) / 2;
        found = 1;
    }

    int evicted = 0;
    for (int i = 0; i < U_CLICK_MAX_SESSIONS; i++) {
        if (cs->sessions[i].in_use && cs->sessions[i].last_seen <= cutoff) {
            cs->sessions[i].in_use = 0;
            evicted++;
        }
    }
    cs->session_count -= evicted;
}

static inline UClickSession* _u_click_get_session(UClickstream* cs,
                                                    const char* sid) {
    UClickSession* s = _u_click_find_session(cs, sid);
    if (s) return s;

    /* Evict if at capacity */
    if (cs->session_count >= U_CLICK_MAX_SESSIONS)
        _u_click_evict_sessions(cs);

    /* Find empty slot */
    for (int i = 0; i < U_CLICK_MAX_SESSIONS; i++) {
        if (!cs->sessions[i].in_use) {
            s = &cs->sessions[i];
            memset(s, 0, sizeof(*s));
            snprintf(s->session_id, U_CLICK_SID_MAX, "%s", sid);
            s->in_use = 1;
            cs->session_count++;
            return s;
        }
    }
    return NULL;
}

/* ── Record a flow transition ────────────────────────────────────── */

static inline void _u_click_record_flow(UClickstream* cs,
                                         const char* from, const char* to) {
    /* Find existing edge */
    for (int i = 0; i < cs->flow_count; i++) {
        if (strcmp(cs->flows[i].from_path, from) == 0 &&
            strcmp(cs->flows[i].to_path, to) == 0) {
            cs->flows[i].count++;
            return;
        }
    }

    /* Add new edge */
    if (cs->flow_count < U_CLICK_MAX_FLOWS) {
        UClickFlow* f = &cs->flows[cs->flow_count++];
        snprintf(f->from_path, U_CLICK_PATH_MAX, "%s", from);
        snprintf(f->to_path, U_CLICK_PATH_MAX, "%s", to);
        f->count = 1;
    }
}

/* ── Update per-page stats ───────────────────────────────────────── */

static inline void _u_click_record_page(UClickstream* cs, const char* path,
                                         float duration_ms, int is_new_session) {
    for (int i = 0; i < cs->page_count; i++) {
        if (cs->pages[i].in_use && strcmp(cs->pages[i].path, path) == 0) {
            cs->pages[i].hits++;
            cs->pages[i].total_ms += (uint64_t)(duration_ms * 1000);
            cs->pages[i].last_hit = time(NULL);
            if (is_new_session) cs->pages[i].unique_sessions++;
            return;
        }
    }

    if (cs->page_count < U_CLICK_MAX_PAGES) {
        UClickPage* p = &cs->pages[cs->page_count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->path, U_CLICK_PATH_MAX, "%s", path);
        p->hits = 1;
        p->total_ms = (uint64_t)(duration_ms * 1000);
        p->last_hit = time(NULL);
        p->unique_sessions = is_new_session ? 1 : 0;
        p->in_use = 1;
    }
}

/* ── Main recording function ─────────────────────────────────────── */

/* Called after each request to record the page visit and flow.
 * cookie_header: raw Cookie header for session extraction. */
static inline void u_click_record(UClickstream* cs, const char* path,
                                  float duration_ms,
                                  const char* cookie_header) {
    char sid_buf[U_CLICK_SID_MAX];
    const char* sid = u_click_extract_sid(cs, cookie_header, sid_buf, sizeof(sid_buf));

    int is_new_session = 0;

    if (sid) {
        UClickSession* s = _u_click_get_session(cs, sid);
        if (s) {
            /* Record flow if we have a previous path */
            if (s->last_path[0] && strcmp(s->last_path, path) != 0) {
                _u_click_record_flow(cs, s->last_path, path);
            }

            /* Check if this is a fresh session */
            is_new_session = (s->last_path[0] == '\0') ? 1 : 0;

            /* Update session */
            snprintf(s->last_path, U_CLICK_PATH_MAX, "%s", path);
            s->last_seen = time(NULL);
        }
    }

    _u_click_record_page(cs, path, duration_ms, is_new_session);
}

/* ── Query: top pages by hits ────────────────────────────────────── */

/* Returns count of pages written to out[]. */
static inline int u_click_top_pages(const UClickstream* cs, UClickPage* out,
                                     int out_cap) {
    /* Copy active pages */
    int n = 0;
    for (int i = 0; i < cs->page_count && n < out_cap; i++) {
        if (cs->pages[i].in_use) {
            out[n++] = cs->pages[i];
        }
    }

    /* Simple insertion sort by hits (descending) */
    for (int i = 1; i < n; i++) {
        UClickPage tmp = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].hits < tmp.hits) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = tmp;
    }

    return n;
}

/* ── Query: flow edges for a specific path ───────────────────────── */

/* Returns count of flow edges involving this path. */
static inline int u_click_page_flow(const UClickstream* cs, const char* path,
                                     UClickFlow* out, int out_cap) {
    int n = 0;
    for (int i = 0; i < cs->flow_count && n < out_cap; i++) {
        if (strcmp(cs->flows[i].from_path, path) == 0 ||
            strcmp(cs->flows[i].to_path, path) == 0) {
            out[n++] = cs->flows[i];
        }
    }
    return n;
}

/* ── Periodic flush check ────────────────────────────────────────── */

/* Returns 1 if it's time to flush (caller should persist to SQLite). */
static inline int u_click_should_flush(const UClickstream* cs) {
    return (time(NULL) - cs->last_flush) >= cs->config.flush_interval;
}

static inline void u_click_mark_flushed(UClickstream* cs) {
    cs->last_flush = time(NULL);
}

#endif /* U_CLICKSTREAM_H */
