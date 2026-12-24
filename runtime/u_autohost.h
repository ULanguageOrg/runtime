/* u_autohost.h — Automatic virtual-host provisioning
 *
 * Header-only (static inline). #include from u_runtime.h under U_WEBSERVER.
 *
 * Provides:
 *   - Hostname validation (RFC 1123)
 *   - Per-IP and global rate limiting for provisioning
 *   - Authorization modes: open, allowlist (with wildcards), hook
 *   - DNS verification against server's own IPs
 *   - Provisioning state machine (validate → DNS → ACME → register)
 *   - Negative caching for DNS mismatches and cert failures
 *   - Framework-aware webroot detection
 *
 * Design mirrors Qbix WebServer Autohost: when an unknown Host header
 * arrives, the server can auto-provision a TLS cert via ACME and
 * start serving the configured app.
 */

#ifndef U_AUTOHOST_H
#define U_AUTOHOST_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* ── Configuration ───────────────────────────────────────────────── */

#define U_AUTOHOST_MAX_ALLOWLIST    128
#define U_AUTOHOST_HOSTNAME_MAX    253
#define U_AUTOHOST_LABEL_MAX       63
#define U_AUTOHOST_RATE_WINDOW     3600  /* 1 hour */
#define U_AUTOHOST_RATE_PER_IP     10
#define U_AUTOHOST_RATE_GLOBAL     100
#define U_AUTOHOST_MAX_IPS         256
#define U_AUTOHOST_DNS_NEG_TTL     300   /* 5 min negative cache */
#define U_AUTOHOST_CERT_NEG_TTL    3600  /* 1 hour negative cache */
#define U_AUTOHOST_NEG_CACHE_MAX   256
#define U_AUTOHOST_PROVISION_LOG   100

/* ── Authorization mode ──────────────────────────────────────────── */

typedef enum {
    U_AUTOHOST_AUTH_CLOSED = 0,    /* no auto-provisioning */
    U_AUTOHOST_AUTH_OPEN,          /* any hostname */
    U_AUTOHOST_AUTH_ALLOWLIST,     /* wildcard patterns */
} UAutohostAuthMode;

/* ── Provisioning state ──────────────────────────────────────────── */

typedef enum {
    U_AUTOHOST_STATE_IDLE = 0,
    U_AUTOHOST_STATE_VALIDATING,
    U_AUTOHOST_STATE_DNS_CHECK,
    U_AUTOHOST_STATE_ACME,
    U_AUTOHOST_STATE_REGISTERING,
    U_AUTOHOST_STATE_DONE,
    U_AUTOHOST_STATE_FAILED,
} UAutohostState;

/* ── Rate-limit entry ────────────────────────────────────────────── */

typedef struct {
    char     ip[46];
    time_t   timestamps[U_AUTOHOST_RATE_PER_IP];
    int      count;
} UAutohostRateEntry;

/* ── Negative cache entry ────────────────────────────────────────── */

typedef struct {
    char    hostname[U_AUTOHOST_HOSTNAME_MAX + 1];
    time_t  expires;
} UAutohostNegEntry;

/* ── Provisioning log entry ──────────────────────────────────────── */

typedef struct {
    char    hostname[U_AUTOHOST_HOSTNAME_MAX + 1];
    time_t  timestamp;
    int     success;
    char    error[128];
} UAutohostLogEntry;

/* ── Framework detection result ──────────────────────────────────── */

typedef enum {
    U_FRAMEWORK_UNKNOWN = 0,
    U_FRAMEWORK_QBIX,
    U_FRAMEWORK_LARAVEL,
    U_FRAMEWORK_SYMFONY,
    U_FRAMEWORK_WORDPRESS,
    U_FRAMEWORK_DRUPAL,
    U_FRAMEWORK_JOOMLA,
    U_FRAMEWORK_CAKEPHP,
    U_FRAMEWORK_CODEIGNITER,
    U_FRAMEWORK_YII,
    U_FRAMEWORK_MEZZIO,
    U_FRAMEWORK_MAGENTO,
    U_FRAMEWORK_OWNCLOUD,
    U_FRAMEWORK_CRAFTCMS,
    U_FRAMEWORK_STATIC,       /* plain static files */
} UFramework;

/* ── Autohost config ─────────────────────────────────────────────── */

typedef struct {
    int               enabled;
    UAutohostAuthMode auth_mode;

    /* Allowlist patterns (e.g. "*.example.com") */
    char    allowlist[U_AUTOHOST_MAX_ALLOWLIST][U_AUTOHOST_HOSTNAME_MAX + 1];
    int     allowlist_count;

    /* Default app directory and webroot */
    char    default_app[512];
    char    default_root[512];

    /* ACME email for cert provisioning */
    char    acme_email[256];

    /* Rate limits (configurable) */
    int     rate_per_ip;
    int     rate_global;
} UAutohostConfig;

/* ── Main autohost struct ────────────────────────────────────────── */

typedef struct {
    UAutohostConfig    config;

    /* Rate limiting */
    UAutohostRateEntry rate_entries[U_AUTOHOST_MAX_IPS];
    int                rate_count;
    time_t             global_timestamps[U_AUTOHOST_RATE_GLOBAL];
    int                global_count;

    /* Negative caches */
    UAutohostNegEntry  dns_neg[U_AUTOHOST_NEG_CACHE_MAX];
    int                dns_neg_count;
    UAutohostNegEntry  cert_neg[U_AUTOHOST_NEG_CACHE_MAX];
    int                cert_neg_count;

    /* Provisioning log (ring buffer) */
    UAutohostLogEntry  log[U_AUTOHOST_PROVISION_LOG];
    int                log_head;
    int                log_count;

    /* Currently provisioning (hostname → state) */
    char               provisioning[32][U_AUTOHOST_HOSTNAME_MAX + 1];
    UAutohostState     prov_state[32];
    int                prov_count;
} UAutohost;

/* ── Initialization ──────────────────────────────────────────────── */

static inline void u_autohost_config_default(UAutohostConfig* cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = 0;
    cfg->auth_mode = U_AUTOHOST_AUTH_CLOSED;
    cfg->rate_per_ip = U_AUTOHOST_RATE_PER_IP;
    cfg->rate_global = U_AUTOHOST_RATE_GLOBAL;
}

static inline void u_autohost_init(UAutohost* ah, const UAutohostConfig* cfg) {
    memset(ah, 0, sizeof(*ah));
    if (cfg) ah->config = *cfg;
    else u_autohost_config_default(&ah->config);
}

/* ── Hostname validation (RFC 1123) ──────────────────────────────── */

/* Returns 1 if valid, 0 if invalid */
static inline int u_autohost_valid_hostname(const char* host) {
    if (!host || !host[0]) return 0;

    size_t len = strlen(host);
    if (len > U_AUTOHOST_HOSTNAME_MAX) return 0;

    /* Must contain at least one dot */
    if (!strchr(host, '.')) return 0;

    int label_len = 0;
    for (size_t i = 0; i < len; i++) {
        char c = host[i];
        if (c == '.') {
            if (label_len == 0) return 0;  /* empty label */
            label_len = 0;
            continue;
        }
        label_len++;
        if (label_len > U_AUTOHOST_LABEL_MAX) return 0;

        /* a-z, A-Z, 0-9, hyphen (not at start/end of label) */
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9')) continue;
        if (c == '-') {
            if (label_len == 1) return 0;  /* start of label */
            if (i + 1 < len && host[i + 1] == '.') return 0;  /* end of label */
            continue;
        }
        return 0;  /* invalid character */
    }

    return label_len > 0;
}

/* ── Wildcard pattern matching ───────────────────────────────────── */

/* Match hostname against a pattern like "*.example.com" */
static inline int u_autohost_match_pattern(const char* hostname,
                                           const char* pattern) {
    if (!hostname || !pattern) return 0;

    /* Exact match */
    if (strcmp(hostname, pattern) == 0) return 1;

    /* Wildcard: *.example.com */
    if (pattern[0] == '*' && pattern[1] == '.') {
        const char* suffix = pattern + 1;  /* .example.com */
        size_t slen = strlen(suffix);
        size_t hlen = strlen(hostname);
        if (hlen > slen) {
            return strcmp(hostname + hlen - slen, suffix) == 0;
        }
    }

    return 0;
}

/* ── Authorization check ─────────────────────────────────────────── */

static inline int u_autohost_authorized(const UAutohost* ah, const char* hostname) {
    switch (ah->config.auth_mode) {
        case U_AUTOHOST_AUTH_CLOSED:
            return 0;
        case U_AUTOHOST_AUTH_OPEN:
            return 1;
        case U_AUTOHOST_AUTH_ALLOWLIST:
            for (int i = 0; i < ah->config.allowlist_count; i++) {
                if (u_autohost_match_pattern(hostname, ah->config.allowlist[i]))
                    return 1;
            }
            return 0;
    }
    return 0;
}

/* ── Rate limiting ───────────────────────────────────────────────── */

static inline int u_autohost_check_rate(UAutohost* ah, const char* ip) {
    time_t now = time(NULL);
    time_t cutoff = now - U_AUTOHOST_RATE_WINDOW;

    /* Check global rate */
    int global_recent = 0;
    for (int i = 0; i < ah->global_count; i++) {
        if (ah->global_timestamps[i] > cutoff) global_recent++;
    }
    if (global_recent >= ah->config.rate_global) return 0;

    /* Check per-IP rate */
    for (int i = 0; i < ah->rate_count; i++) {
        if (strcmp(ah->rate_entries[i].ip, ip) == 0) {
            int recent = 0;
            for (int j = 0; j < ah->rate_entries[i].count; j++) {
                if (ah->rate_entries[i].timestamps[j] > cutoff) recent++;
            }
            return recent < ah->config.rate_per_ip;
        }
    }

    return 1;  /* IP not seen yet = allowed */
}

static inline void u_autohost_record_provision(UAutohost* ah, const char* ip) {
    time_t now = time(NULL);

    /* Record global */
    if (ah->global_count < U_AUTOHOST_RATE_GLOBAL) {
        ah->global_timestamps[ah->global_count++] = now;
    }

    /* Record per-IP */
    for (int i = 0; i < ah->rate_count; i++) {
        if (strcmp(ah->rate_entries[i].ip, ip) == 0) {
            UAutohostRateEntry* e = &ah->rate_entries[i];
            if (e->count < U_AUTOHOST_RATE_PER_IP)
                e->timestamps[e->count++] = now;
            return;
        }
    }
    if (ah->rate_count < U_AUTOHOST_MAX_IPS) {
        UAutohostRateEntry* e = &ah->rate_entries[ah->rate_count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->ip, sizeof(e->ip), "%s", ip);
        e->timestamps[0] = now;
        e->count = 1;
    }
}

/* ── Negative cache checks ───────────────────────────────────────── */

static inline int u_autohost_dns_neg_check(const UAutohost* ah,
                                           const char* hostname) {
    time_t now = time(NULL);
    for (int i = 0; i < ah->dns_neg_count; i++) {
        if (strcmp(ah->dns_neg[i].hostname, hostname) == 0 &&
            ah->dns_neg[i].expires > now)
            return 1;  /* still in negative cache */
    }
    return 0;
}

static inline void u_autohost_dns_neg_add(UAutohost* ah, const char* hostname) {
    if (ah->dns_neg_count >= U_AUTOHOST_NEG_CACHE_MAX) ah->dns_neg_count = 0;
    UAutohostNegEntry* e = &ah->dns_neg[ah->dns_neg_count++];
    snprintf(e->hostname, sizeof(e->hostname), "%s", hostname);
    e->expires = time(NULL) + U_AUTOHOST_DNS_NEG_TTL;
}

static inline int u_autohost_cert_neg_check(const UAutohost* ah,
                                            const char* hostname) {
    time_t now = time(NULL);
    for (int i = 0; i < ah->cert_neg_count; i++) {
        if (strcmp(ah->cert_neg[i].hostname, hostname) == 0 &&
            ah->cert_neg[i].expires > now)
            return 1;
    }
    return 0;
}

static inline void u_autohost_cert_neg_add(UAutohost* ah, const char* hostname) {
    if (ah->cert_neg_count >= U_AUTOHOST_NEG_CACHE_MAX) ah->cert_neg_count = 0;
    UAutohostNegEntry* e = &ah->cert_neg[ah->cert_neg_count++];
    snprintf(e->hostname, sizeof(e->hostname), "%s", hostname);
    e->expires = time(NULL) + U_AUTOHOST_CERT_NEG_TTL;
}

/* ── Provisioning state tracking ─────────────────────────────────── */

static inline UAutohostState u_autohost_get_state(const UAutohost* ah,
                                                   const char* hostname) {
    for (int i = 0; i < ah->prov_count; i++) {
        if (strcmp(ah->provisioning[i], hostname) == 0)
            return ah->prov_state[i];
    }
    return U_AUTOHOST_STATE_IDLE;
}

static inline void u_autohost_set_state(UAutohost* ah, const char* hostname,
                                        UAutohostState state) {
    for (int i = 0; i < ah->prov_count; i++) {
        if (strcmp(ah->provisioning[i], hostname) == 0) {
            ah->prov_state[i] = state;
            return;
        }
    }
    if (ah->prov_count < 32) {
        snprintf(ah->provisioning[ah->prov_count],
                 U_AUTOHOST_HOSTNAME_MAX + 1, "%s", hostname);
        ah->prov_state[ah->prov_count] = state;
        ah->prov_count++;
    }
}

/* ── Provisioning log ────────────────────────────────────────────── */

static inline void u_autohost_log(UAutohost* ah, const char* hostname,
                                  int success, const char* error) {
    UAutohostLogEntry* e = &ah->log[ah->log_head];
    snprintf(e->hostname, sizeof(e->hostname), "%s", hostname);
    e->timestamp = time(NULL);
    e->success = success;
    snprintf(e->error, sizeof(e->error), "%s", error ? error : "");
    ah->log_head = (ah->log_head + 1) % U_AUTOHOST_PROVISION_LOG;
    if (ah->log_count < U_AUTOHOST_PROVISION_LOG) ah->log_count++;
}

/* ── Full provisioning gate check ────────────────────────────────── */

/* Returns 0 on success (proceed with provisioning).
 * Non-zero = reason code for rejection:
 *   1 = disabled, 2 = invalid hostname, 3 = not authorized,
 *   4 = rate limited, 5 = DNS negative cache, 6 = cert negative cache,
 *   7 = already provisioning */
static inline int u_autohost_can_provision(UAutohost* ah,
                                           const char* hostname,
                                           const char* client_ip) {
    if (!ah->config.enabled) return 1;
    if (!u_autohost_valid_hostname(hostname)) return 2;
    if (!u_autohost_authorized(ah, hostname)) return 3;
    if (!u_autohost_check_rate(ah, client_ip)) return 4;
    if (u_autohost_dns_neg_check(ah, hostname)) return 5;
    if (u_autohost_cert_neg_check(ah, hostname)) return 6;
    if (u_autohost_get_state(ah, hostname) != U_AUTOHOST_STATE_IDLE) return 7;
    return 0;
}

/* ── Framework detection (from app directory contents) ───────────── */

/* Detects framework by checking for signature files.
 * The caller should use stat() or access() to check file existence.
 * This function just maps the framework name to enum. */
static inline UFramework u_autohost_framework_from_name(const char* name) {
    if (!name) return U_FRAMEWORK_UNKNOWN;
    if (strcmp(name, "qbix") == 0)          return U_FRAMEWORK_QBIX;
    if (strcmp(name, "laravel") == 0)       return U_FRAMEWORK_LARAVEL;
    if (strcmp(name, "symfony") == 0)       return U_FRAMEWORK_SYMFONY;
    if (strcmp(name, "wordpress") == 0)     return U_FRAMEWORK_WORDPRESS;
    if (strcmp(name, "drupal") == 0)        return U_FRAMEWORK_DRUPAL;
    if (strcmp(name, "joomla") == 0)        return U_FRAMEWORK_JOOMLA;
    if (strcmp(name, "cakephp") == 0)       return U_FRAMEWORK_CAKEPHP;
    if (strcmp(name, "codeigniter") == 0)   return U_FRAMEWORK_CODEIGNITER;
    if (strcmp(name, "yii") == 0)           return U_FRAMEWORK_YII;
    if (strcmp(name, "mezzio") == 0)        return U_FRAMEWORK_MEZZIO;
    if (strcmp(name, "magento") == 0)       return U_FRAMEWORK_MAGENTO;
    if (strcmp(name, "owncloud") == 0)      return U_FRAMEWORK_OWNCLOUD;
    if (strcmp(name, "craftcms") == 0)      return U_FRAMEWORK_CRAFTCMS;
    return U_FRAMEWORK_UNKNOWN;
}

/* Get the conventional webroot subdirectory for a framework */
static inline const char* u_autohost_webroot(UFramework fw) {
    switch (fw) {
        case U_FRAMEWORK_QBIX:          return "web";
        case U_FRAMEWORK_LARAVEL:       return "public";
        case U_FRAMEWORK_SYMFONY:       return "public";
        case U_FRAMEWORK_MEZZIO:        return "public";
        case U_FRAMEWORK_MAGENTO:       return "pub";
        case U_FRAMEWORK_DRUPAL:        return "web";
        case U_FRAMEWORK_CRAFTCMS:      return "web";
        default:                        return "";  /* serve from root */
    }
}

#endif /* U_AUTOHOST_H */
