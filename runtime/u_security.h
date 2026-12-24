/* u_security.h — Automatic security-header injection for the U webserver
 *
 * Header-only (static inline). #include from u_runtime.h under U_WEBSERVER.
 *
 * Provides per-response security header injection matching OWASP best
 * practices: HSTS, CSP, X-Content-Type-Options, X-Frame-Options,
 * Referrer-Policy, Permissions-Policy, Cross-Origin headers.
 *
 * Design:
 *   - Global policy struct (one per server) configurable at startup
 *   - u_security_inject() appends headers to a response buffer
 *   - HSTS only injected over TLS connections
 *   - CSP nonce generation for inline scripts
 *   - Policies can be overridden per-route via u_security_override()
 */

#ifndef U_SECURITY_H
#define U_SECURITY_H

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ── Policy configuration ─────────────────────────────────────────── */

#define U_SEC_CSP_MAX     2048
#define U_SEC_PERMS_MAX   1024
#define U_SEC_HSTS_MAX    256

typedef struct {
    /* HSTS — only injected when is_tls is true */
    int     hsts_enabled;
    int     hsts_max_age;         /* seconds; default 31536000 (1 year) */
    int     hsts_include_subs;    /* includeSubDomains */
    int     hsts_preload;

    /* Content-Security-Policy */
    int     csp_enabled;
    char    csp_policy[U_SEC_CSP_MAX];

    /* X-Content-Type-Options */
    int     xcto_nosniff;         /* default 1 */

    /* X-Frame-Options */
    int     xfo_enabled;
    char    xfo_value[64];        /* "DENY", "SAMEORIGIN", or "" */

    /* Referrer-Policy */
    int     referrer_enabled;
    char    referrer_policy[64];  /* default "strict-origin-when-cross-origin" */

    /* Permissions-Policy (feature policy) */
    int     permissions_enabled;
    char    permissions_policy[U_SEC_PERMS_MAX];

    /* Cross-Origin headers */
    int     coep_enabled;         /* Cross-Origin-Embedder-Policy */
    char    coep_value[64];       /* "require-corp", "credentialless", etc. */
    int     coop_enabled;         /* Cross-Origin-Opener-Policy */
    char    coop_value[64];       /* "same-origin", "same-origin-allow-popups" */
    int     corp_enabled;         /* Cross-Origin-Resource-Policy */
    char    corp_value[64];       /* "same-origin", "same-site", "cross-origin" */

    /* X-Permitted-Cross-Domain-Policies */
    int     xpcdp_enabled;
    char    xpcdp_value[32];      /* "none", "master-only", etc. */
} USecurityPolicy;

/* ── Default policy (OWASP recommended) ───────────────────────────── */

static inline void u_security_policy_default(USecurityPolicy* p) {
    memset(p, 0, sizeof(*p));

    p->hsts_enabled       = 1;
    p->hsts_max_age       = 31536000;  /* 1 year */
    p->hsts_include_subs  = 1;
    p->hsts_preload       = 0;

    p->csp_enabled = 1;
    snprintf(p->csp_policy, U_SEC_CSP_MAX,
             "default-src 'self'; script-src 'self'; "
             "style-src 'self' 'unsafe-inline'; "
             "img-src 'self' data:; "
             "font-src 'self'; "
             "connect-src 'self'; "
             "frame-ancestors 'self'; "
             "base-uri 'self'; "
             "form-action 'self'");

    p->xcto_nosniff = 1;

    p->xfo_enabled = 1;
    snprintf(p->xfo_value, sizeof(p->xfo_value), "SAMEORIGIN");

    p->referrer_enabled = 1;
    snprintf(p->referrer_policy, sizeof(p->referrer_policy),
             "strict-origin-when-cross-origin");

    p->permissions_enabled = 1;
    snprintf(p->permissions_policy, U_SEC_PERMS_MAX,
             "camera=(), microphone=(), geolocation=(), "
             "payment=(), usb=(), magnetometer=(), "
             "gyroscope=(), accelerometer=()");

    p->coep_enabled = 0;  /* off by default — breaks many embeds */
    p->coop_enabled = 1;
    snprintf(p->coop_value, sizeof(p->coop_value), "same-origin");
    p->corp_enabled = 1;
    snprintf(p->corp_value, sizeof(p->corp_value), "same-origin");

    p->xpcdp_enabled = 1;
    snprintf(p->xpcdp_value, sizeof(p->xpcdp_value), "none");
}

/* ── CSP nonce generation ─────────────────────────────────────────── */

/* Generate a base64-encoded random nonce for CSP script-src.
 * The caller must free the returned string. */
static inline char* u_security_csp_nonce(void) {
    /* 16 bytes of randomness → 22-char base64 */
    uint8_t raw[16];
    /* Use platform random if available */
#if defined(__linux__)
    extern ssize_t getrandom(void*, size_t, unsigned int);
    if (getrandom(raw, sizeof(raw), 0) != sizeof(raw)) {
        /* fallback */
        for (int i = 0; i < 16; i++) raw[i] = (uint8_t)(rand() & 0xFF);
    }
#elif defined(__APPLE__)
    arc4random_buf(raw, sizeof(raw));
#else
    for (int i = 0; i < 16; i++) raw[i] = (uint8_t)(rand() & 0xFF);
#endif

    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char* out = (char*)malloc(25);
    int j = 0;
    for (int i = 0; i < 15; i += 3) {
        uint32_t v = ((uint32_t)raw[i] << 16) | ((uint32_t)raw[i+1] << 8) | raw[i+2];
        out[j++] = b64[(v >> 18) & 0x3F];
        out[j++] = b64[(v >> 12) & 0x3F];
        out[j++] = b64[(v >>  6) & 0x3F];
        out[j++] = b64[ v        & 0x3F];
    }
    /* last byte */
    out[j++] = b64[(raw[15] >> 2) & 0x3F];
    out[j++] = b64[(raw[15] << 4) & 0x3F];
    out[j] = '\0';
    return out;
}

/* ── Inject headers into a response buffer ────────────────────────── */

/* Append security headers to buf. Returns bytes written.
 * is_tls: 1 if this connection is over TLS (controls HSTS).
 * nonce: if non-NULL, inject 'nonce-<value>' into CSP script-src. */
static inline int u_security_inject(const USecurityPolicy* pol,
                                    char* buf, size_t buf_cap,
                                    int is_tls, const char* nonce) {
    int pos = 0;

    if (pol->hsts_enabled && is_tls) {
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Strict-Transport-Security: max-age=%d",
                        pol->hsts_max_age);
        if (pol->hsts_include_subs)
            pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                            "; includeSubDomains");
        if (pol->hsts_preload)
            pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                            "; preload");
        pos += snprintf(buf + pos, buf_cap - (size_t)pos, "\r\n");
    }

    if (pol->csp_enabled && pol->csp_policy[0]) {
        if (nonce) {
            /* Insert nonce into script-src */
            const char* ss = strstr(pol->csp_policy, "script-src ");
            if (ss) {
                size_t prefix_len = (size_t)(ss - pol->csp_policy) + 11;
                pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                                "Content-Security-Policy: %.*s'nonce-%s' %s\r\n",
                                (int)prefix_len, pol->csp_policy,
                                nonce,
                                ss + 11);
            } else {
                pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                                "Content-Security-Policy: %s\r\n",
                                pol->csp_policy);
            }
        } else {
            pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                            "Content-Security-Policy: %s\r\n",
                            pol->csp_policy);
        }
    }

    if (pol->xcto_nosniff)
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "X-Content-Type-Options: nosniff\r\n");

    if (pol->xfo_enabled && pol->xfo_value[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "X-Frame-Options: %s\r\n", pol->xfo_value);

    if (pol->referrer_enabled && pol->referrer_policy[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Referrer-Policy: %s\r\n", pol->referrer_policy);

    if (pol->permissions_enabled && pol->permissions_policy[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Permissions-Policy: %s\r\n", pol->permissions_policy);

    if (pol->coep_enabled && pol->coep_value[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Cross-Origin-Embedder-Policy: %s\r\n", pol->coep_value);

    if (pol->coop_enabled && pol->coop_value[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Cross-Origin-Opener-Policy: %s\r\n", pol->coop_value);

    if (pol->corp_enabled && pol->corp_value[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Cross-Origin-Resource-Policy: %s\r\n", pol->corp_value);

    if (pol->xpcdp_enabled && pol->xpcdp_value[0])
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "X-Permitted-Cross-Domain-Policies: %s\r\n",
                        pol->xpcdp_value);

    return pos;
}

/* ── Per-route override ───────────────────────────────────────────── */

/* Clone a policy and apply overrides for a specific route.
 * Useful for relaxing CSP on admin pages or disabling XFO for embeds. */
static inline USecurityPolicy u_security_override(const USecurityPolicy* base,
                                                  const char* csp_override,
                                                  const char* xfo_override,
                                                  const char* referrer_override) {
    USecurityPolicy p = *base;
    if (csp_override) {
        if (csp_override[0] == '\0') {
            p.csp_enabled = 0;
        } else {
            snprintf(p.csp_policy, U_SEC_CSP_MAX, "%s", csp_override);
        }
    }
    if (xfo_override) {
        if (xfo_override[0] == '\0') {
            p.xfo_enabled = 0;
        } else {
            snprintf(p.xfo_value, sizeof(p.xfo_value), "%s", xfo_override);
        }
    }
    if (referrer_override) {
        if (referrer_override[0] == '\0') {
            p.referrer_enabled = 0;
        } else {
            snprintf(p.referrer_policy, sizeof(p.referrer_policy),
                     "%s", referrer_override);
        }
    }
    return p;
}

/* ── CORS helper ──────────────────────────────────────────────────── */

#define U_CORS_MAX_ORIGINS  32
#define U_CORS_ORIGIN_LEN   256
#define U_CORS_METHODS_LEN  256
#define U_CORS_HEADERS_LEN  512

typedef struct {
    char    allowed_origins[U_CORS_MAX_ORIGINS][U_CORS_ORIGIN_LEN];
    int     origin_count;
    int     allow_credentials;
    char    allowed_methods[U_CORS_METHODS_LEN];
    char    allowed_headers[U_CORS_HEADERS_LEN];
    int     max_age;              /* Access-Control-Max-Age in seconds */
} UCorsPolicy;

static inline void u_cors_policy_default(UCorsPolicy* c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->allowed_methods, U_CORS_METHODS_LEN,
             "GET, POST, PUT, DELETE, OPTIONS, PATCH");
    snprintf(c->allowed_headers, U_CORS_HEADERS_LEN,
             "Content-Type, Authorization, X-Requested-With");
    c->max_age = 86400;
    c->allow_credentials = 0;
}

static inline void u_cors_add_origin(UCorsPolicy* c, const char* origin) {
    if (c->origin_count >= U_CORS_MAX_ORIGINS) return;
    snprintf(c->allowed_origins[c->origin_count], U_CORS_ORIGIN_LEN,
             "%s", origin);
    c->origin_count++;
}

/* Check if an origin is allowed. Returns 1 if match, 0 otherwise. */
static inline int u_cors_check_origin(const UCorsPolicy* c,
                                      const char* request_origin) {
    if (!request_origin || !request_origin[0]) return 0;
    for (int i = 0; i < c->origin_count; i++) {
        if (strcmp(c->allowed_origins[i], "*") == 0) return 1;
        if (strcmp(c->allowed_origins[i], request_origin) == 0) return 1;
    }
    return 0;
}

/* Inject CORS headers into response. Returns bytes written.
 * For OPTIONS preflight, caller should also set 204 status. */
static inline int u_cors_inject(const UCorsPolicy* c,
                                const char* request_origin,
                                int is_preflight,
                                char* buf, size_t buf_cap) {
    int pos = 0;
    if (!u_cors_check_origin(c, request_origin)) return 0;

    pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                    "Access-Control-Allow-Origin: %s\r\n", request_origin);

    if (c->allow_credentials)
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Access-Control-Allow-Credentials: true\r\n");

    /* Vary header so caches don't conflate different origins */
    pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                    "Vary: Origin\r\n");

    if (is_preflight) {
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Access-Control-Allow-Methods: %s\r\n",
                        c->allowed_methods);
        pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                        "Access-Control-Allow-Headers: %s\r\n",
                        c->allowed_headers);
        if (c->max_age > 0)
            pos += snprintf(buf + pos, buf_cap - (size_t)pos,
                            "Access-Control-Max-Age: %d\r\n", c->max_age);
    }

    return pos;
}

#endif /* U_SECURITY_H */
