/* u_panel.h — Admin panel API for the U webserver
 *
 * Header-only (static inline). #include from u_runtime.h under U_WEBSERVER.
 *
 * Provides:
 *   - Bearer-token authentication with bcrypt password
 *   - Brute-force protection (rate limiting per IP)
 *   - API route dispatch for /Q/api/* endpoints
 *   - Session token management (create, validate, revoke)
 *   - Localhost-only by default (configurable for remote access)
 *
 * Design mirrors Qbix WebServer Panel: a single panel.json config
 * file stores password_hash and active sessions. The API exposes
 * worker management, metrics, domain provisioning, etc.
 */

#ifndef U_PANEL_H
#define U_PANEL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_PANEL_MAX_SESSIONS      64
#define U_PANEL_TOKEN_LEN         64     /* hex string (32 bytes random) */
#define U_PANEL_SESSION_TTL       604800 /* 7 days in seconds */
#define U_PANEL_MAX_LOGIN_ATTEMPTS 5
#define U_PANEL_LOCKOUT_WINDOW    300    /* 5 minutes */
#define U_PANEL_MAX_RATE_IPS      256
#define U_PANEL_PASSWORD_MAX      256
#define U_PANEL_PATH_MAX          1024

/* ── Session entry ───────────────────────────────────────────────── */

typedef struct {
    char    token[U_PANEL_TOKEN_LEN + 1];
    time_t  expires;
    char    created_ip[46];  /* IPv4 or IPv6 */
} UPanelSession;

/* ── Rate-limit entry (per IP) ───────────────────────────────────── */

typedef struct {
    char     ip[46];
    time_t   attempts[U_PANEL_MAX_LOGIN_ATTEMPTS];
    int      attempt_count;
} UPanelRateEntry;

/* ── Panel config (persisted to panel.json) ──────────────────────── */

typedef struct {
    char    password_hash[128];   /* bcrypt hash */
    int     password_set;         /* 0 = needs setup */
    int     allow_remote;         /* 0 = localhost only */

    /* Active sessions */
    UPanelSession sessions[U_PANEL_MAX_SESSIONS];
    int     session_count;

    /* Config file path */
    char    config_path[U_PANEL_PATH_MAX];
} UPanelConfig;

/* ── Main panel struct ───────────────────────────────────────────── */

typedef struct {
    UPanelConfig     config;
    UPanelRateEntry  rate_limits[U_PANEL_MAX_RATE_IPS];
    int              rate_count;
} UPanel;

/* ── Initialization ──────────────────────────────────────────────── */

static inline void u_panel_init(UPanel* p, const char* config_path) {
    memset(p, 0, sizeof(*p));
    if (config_path)
        snprintf(p->config.config_path, U_PANEL_PATH_MAX, "%s", config_path);
}

/* ── Rate limiting ───────────────────────────────────────────────── */

/* Find or create rate entry for an IP */
static inline UPanelRateEntry* _u_panel_rate_entry(UPanel* p, const char* ip) {
    for (int i = 0; i < p->rate_count; i++) {
        if (strcmp(p->rate_limits[i].ip, ip) == 0) return &p->rate_limits[i];
    }
    if (p->rate_count >= U_PANEL_MAX_RATE_IPS) {
        /* Evict oldest */
        p->rate_count = 0;
    }
    UPanelRateEntry* e = &p->rate_limits[p->rate_count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->ip, sizeof(e->ip), "%s", ip);
    return e;
}

/* Check if IP is locked out. Returns 1 if locked. */
static inline int u_panel_is_locked(UPanel* p, const char* ip) {
    UPanelRateEntry* e = _u_panel_rate_entry(p, ip);
    time_t now = time(NULL);

    /* Count recent attempts within window */
    int recent = 0;
    for (int i = 0; i < e->attempt_count; i++) {
        if (now - e->attempts[i] < U_PANEL_LOCKOUT_WINDOW) recent++;
    }
    return recent >= U_PANEL_MAX_LOGIN_ATTEMPTS;
}

/* Record a failed login attempt */
static inline void u_panel_record_attempt(UPanel* p, const char* ip) {
    UPanelRateEntry* e = _u_panel_rate_entry(p, ip);
    if (e->attempt_count < U_PANEL_MAX_LOGIN_ATTEMPTS) {
        e->attempts[e->attempt_count++] = time(NULL);
    } else {
        /* Shift window */
        for (int i = 0; i < U_PANEL_MAX_LOGIN_ATTEMPTS - 1; i++)
            e->attempts[i] = e->attempts[i + 1];
        e->attempts[U_PANEL_MAX_LOGIN_ATTEMPTS - 1] = time(NULL);
    }
}

/* Clear rate limit for an IP (on successful login) */
static inline void u_panel_clear_rate(UPanel* p, const char* ip) {
    UPanelRateEntry* e = _u_panel_rate_entry(p, ip);
    e->attempt_count = 0;
}

/* ── Session management ──────────────────────────────────────────── */

/* Validate a bearer token. Returns 1 if valid. */
static inline int u_panel_validate_token(const UPanel* p, const char* token) {
    if (!token || !token[0]) return 0;
    time_t now = time(NULL);
    for (int i = 0; i < p->config.session_count; i++) {
        if (p->config.sessions[i].expires > now &&
            strcmp(p->config.sessions[i].token, token) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Create a new session. Returns pointer to the token string, or NULL. */
static inline const char* u_panel_create_session(UPanel* p, const char* ip) {
    /* Purge expired sessions first */
    time_t now = time(NULL);
    int j = 0;
    for (int i = 0; i < p->config.session_count; i++) {
        if (p->config.sessions[i].expires > now) {
            if (i != j) p->config.sessions[j] = p->config.sessions[i];
            j++;
        }
    }
    p->config.session_count = j;

    if (p->config.session_count >= U_PANEL_MAX_SESSIONS) return NULL;

    UPanelSession* s = &p->config.sessions[p->config.session_count];

    /* Generate random hex token */
    uint8_t raw[32];
#if defined(__linux__)
    extern ssize_t getrandom(void*, size_t, unsigned int);
    if (getrandom(raw, sizeof(raw), 0) != sizeof(raw)) {
        for (int i = 0; i < 32; i++) raw[i] = (uint8_t)(rand() & 0xFF);
    }
#elif defined(__APPLE__)
    arc4random_buf(raw, sizeof(raw));
#else
    for (int i = 0; i < 32; i++) raw[i] = (uint8_t)(rand() & 0xFF);
#endif

    for (int i = 0; i < 32; i++) {
        snprintf(s->token + i * 2, 3, "%02x", raw[i]);
    }
    s->token[64] = '\0';
    s->expires = now + U_PANEL_SESSION_TTL;
    snprintf(s->created_ip, sizeof(s->created_ip), "%s", ip ? ip : "");

    p->config.session_count++;
    return s->token;
}

/* Revoke a session by token */
static inline void u_panel_revoke_session(UPanel* p, const char* token) {
    for (int i = 0; i < p->config.session_count; i++) {
        if (strcmp(p->config.sessions[i].token, token) == 0) {
            /* Shift remaining sessions */
            for (int j = i; j < p->config.session_count - 1; j++)
                p->config.sessions[j] = p->config.sessions[j + 1];
            p->config.session_count--;
            return;
        }
    }
}

/* ── Auth extraction from request ────────────────────────────────── */

/* Extract bearer token from Authorization header, X-Panel-Token, or cookie.
 * Returns pointer to token string or NULL. The caller should not free it. */
static inline const char* u_panel_extract_token(const char* auth_header,
                                                 const char* panel_header,
                                                 const char* cookie_header) {
    /* Check Authorization: Bearer <token> */
    if (auth_header) {
        const char* pfx = "Bearer ";
        if (strncmp(auth_header, pfx, 7) == 0 && auth_header[7])
            return auth_header + 7;
    }
    /* Check X-Panel-Token header */
    if (panel_header && panel_header[0]) return panel_header;
    /* Cookie fallback: look for Q_panel_token=<token> */
    if (cookie_header) {
        const char* pos = strstr(cookie_header, "Q_panel_token=");
        if (pos) {
            pos += 14;
            /* Token ends at ';' or end of string */
            return pos;
        }
    }
    return NULL;
}

/* ── Localhost check ─────────────────────────────────────────────── */

static inline int u_panel_is_localhost(const char* ip) {
    if (!ip) return 0;
    return (strcmp(ip, "127.0.0.1") == 0 ||
            strcmp(ip, "::1") == 0 ||
            strcmp(ip, "localhost") == 0);
}

/* ── Access check (combines auth + localhost + remote policy) ────── */

/* Returns: 0 = denied, 1 = allowed, 2 = needs setup (no password set) */
static inline int u_panel_check_access(const UPanel* p, const char* token,
                                       const char* client_ip) {
    if (!p->config.password_set) return 2;

    /* Localhost bypass if remote access is disabled */
    if (!p->config.allow_remote && !u_panel_is_localhost(client_ip))
        return 0;

    return u_panel_validate_token(p, token) ? 1 : 0;
}

/* ── API route dispatch ──────────────────────────────────────────── */

/* Route identifiers for panel API (caller does switch-case dispatch) */
typedef enum {
    U_PANEL_ROUTE_UNKNOWN = 0,
    U_PANEL_ROUTE_AUTH_SETUP,
    U_PANEL_ROUTE_AUTH_LOGIN,
    U_PANEL_ROUTE_AUTH_LOGOUT,
    U_PANEL_ROUTE_SYSTEM,
    U_PANEL_ROUTE_WORKERS,
    U_PANEL_ROUTE_WORKERS_RESIZE,
    U_PANEL_ROUTE_WORKERS_RECYCLE,
    U_PANEL_ROUTE_METRICS,
    U_PANEL_ROUTE_METRICS_HISTORY,
    U_PANEL_ROUTE_METRICS_SUMMARY,
    U_PANEL_ROUTE_DOMAINS,
    U_PANEL_ROUTE_DOMAINS_ADD,
    U_PANEL_ROUTE_DOMAINS_REMOVE,
    U_PANEL_ROUTE_DOMAINS_PROVISION,
    U_PANEL_ROUTE_CACHE_CLEAR,
    U_PANEL_ROUTE_TRUST,
    U_PANEL_ROUTE_TRUST_VERIFY,
    U_PANEL_ROUTE_ATTESTATION,
} UPanelRoute;

/* Parse a /Q/api/<path> into a route enum. */
static inline UPanelRoute u_panel_route(const char* path) {
    if (!path) return U_PANEL_ROUTE_UNKNOWN;

    /* Skip /Q/api/ prefix */
    if (strncmp(path, "/Q/api/", 7) == 0) path += 7;
    else if (strncmp(path, "Q/api/", 6) == 0) path += 6;

    if (strcmp(path, "auth/setup") == 0)       return U_PANEL_ROUTE_AUTH_SETUP;
    if (strcmp(path, "auth/login") == 0)        return U_PANEL_ROUTE_AUTH_LOGIN;
    if (strcmp(path, "auth/logout") == 0)       return U_PANEL_ROUTE_AUTH_LOGOUT;
    if (strcmp(path, "system") == 0)            return U_PANEL_ROUTE_SYSTEM;
    if (strcmp(path, "workers") == 0)           return U_PANEL_ROUTE_WORKERS;
    if (strcmp(path, "workers/resize") == 0)    return U_PANEL_ROUTE_WORKERS_RESIZE;
    if (strcmp(path, "workers/recycle") == 0)   return U_PANEL_ROUTE_WORKERS_RECYCLE;
    if (strcmp(path, "metrics") == 0)           return U_PANEL_ROUTE_METRICS;
    if (strcmp(path, "metrics/history") == 0)   return U_PANEL_ROUTE_METRICS_HISTORY;
    if (strcmp(path, "metrics/summary") == 0)   return U_PANEL_ROUTE_METRICS_SUMMARY;
    if (strcmp(path, "domains") == 0)           return U_PANEL_ROUTE_DOMAINS;
    if (strcmp(path, "domains/add") == 0)       return U_PANEL_ROUTE_DOMAINS_ADD;
    if (strcmp(path, "domains/remove") == 0)    return U_PANEL_ROUTE_DOMAINS_REMOVE;
    if (strcmp(path, "domains/provision") == 0) return U_PANEL_ROUTE_DOMAINS_PROVISION;
    if (strcmp(path, "cache/clear") == 0)       return U_PANEL_ROUTE_CACHE_CLEAR;
    if (strcmp(path, "trust") == 0)             return U_PANEL_ROUTE_TRUST;
    if (strcmp(path, "trust/verify") == 0)      return U_PANEL_ROUTE_TRUST_VERIFY;
    if (strcmp(path, "attestation") == 0)       return U_PANEL_ROUTE_ATTESTATION;

    return U_PANEL_ROUTE_UNKNOWN;
}

/* Check if a path is a panel API path */
static inline int u_panel_is_api_path(const char* path) {
    return path && strncmp(path, "/Q/api/", 7) == 0;
}

/* Check if a path is the dashboard path */
static inline int u_panel_is_dashboard_path(const char* path) {
    return path && (strcmp(path, "/Q/dashboard") == 0 ||
                    strcmp(path, "/Q/stats") == 0);
}

#endif /* U_PANEL_H */
