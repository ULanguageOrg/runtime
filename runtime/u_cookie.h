/* u_cookie.h — an HTTP cookie jar.
 * Parses Set-Cookie, stores with domain/path/expiry/secure/httponly, and
 * serialises the correct subset back into a Cookie header. The matching rules
 * are the point: sending a cookie to the wrong domain or over plain http when
 * it is marked Secure is a real leak, so those checks live here rather than in
 * every call site. */
#ifndef U_COOKIE_H
#define U_COOKIE_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef U_COOKIE_MAX
#define U_COOKIE_MAX 64
#endif

typedef struct {
    char    name[128];
    char    value[1024];
    char    domain[256];
    char    path[256];
    int64_t expires;      /* unix seconds; 0 = session cookie */
    int     secure;
    int     http_only;
    int     host_only;    /* no Domain attribute -> exact host match only */
    int     in_use;
} UCookie;

typedef struct { UCookie c[U_COOKIE_MAX]; int count; } UCookieJar;

static inline void u_cookie_jar_init(UCookieJar* j) { memset(j, 0, sizeof(*j)); }

static inline void _u_ck_trim(char* s) {
    size_t n = strlen(s);
    while (n && (s[n-1]==' '||s[n-1]=='\t'||s[n-1]=='\r'||s[n-1]=='\n')) s[--n]=0;
    size_t i = 0; while (s[i]==' '||s[i]=='\t') i++;
    if (i) memmove(s, s+i, strlen(s+i)+1);
}
static inline int _u_ck_ieq(const char* a, const char* b) {
    while (*a && *b) {
        char ca = *a>='A'&&*a<='Z' ? (char)(*a+32) : *a;
        char cb = *b>='A'&&*b<='Z' ? (char)(*b+32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}
/* RFC 1123 / 850 / asctime all appear in the wild; parse the common one. */
static inline int64_t _u_ck_parse_date(const char* s) {
    struct tm tm; memset(&tm, 0, sizeof(tm));
    const char* fmts[] = {"%a, %d %b %Y %H:%M:%S", "%a, %d-%b-%Y %H:%M:%S",
                          "%a %b %d %H:%M:%S %Y"};
    for (int i = 0; i < 3; i++) {
        memset(&tm, 0, sizeof(tm));
        if (strptime(s, fmts[i], &tm)) return (int64_t)timegm(&tm);
    }
    return 0;
}

/* Parse one Set-Cookie header value into the jar.
   `host` is the origin host, used when no Domain attribute is present. */
static inline int u_cookie_set(UCookieJar* j, const char* header, const char* host) {
    UCookie ck; memset(&ck, 0, sizeof(ck));
    ck.host_only = 1;
    snprintf(ck.domain, sizeof(ck.domain), "%s", host ? host : "");
    snprintf(ck.path, sizeof(ck.path), "/");

    char buf[2048];
    snprintf(buf, sizeof(buf), "%s", header);
    char* save = NULL;
    char* part = strtok_r(buf, ";", &save);
    if (!part) return -1;

    /* first part is name=value */
    char* eq = strchr(part, '=');
    if (!eq) return -1;
    *eq = 0;
    _u_ck_trim(part);
    snprintf(ck.name, sizeof(ck.name), "%s", part);
    char* v = eq + 1; _u_ck_trim(v);
    snprintf(ck.value, sizeof(ck.value), "%s", v);
    if (!ck.name[0]) return -1;

    while ((part = strtok_r(NULL, ";", &save)) != NULL) {
        char* pe = strchr(part, '=');
        char key[64] = {0}, val[512] = {0};
        if (pe) {
            *pe = 0;
            snprintf(key, sizeof(key), "%s", part);
            snprintf(val, sizeof(val), "%s", pe + 1);
        } else {
            snprintf(key, sizeof(key), "%s", part);
        }
        _u_ck_trim(key); _u_ck_trim(val);
        if      (_u_ck_ieq(key, "domain") && val[0]) {
            const char* d = val[0]=='.' ? val+1 : val;
            snprintf(ck.domain, sizeof(ck.domain), "%s", d);
            ck.host_only = 0;                     /* Domain set -> subdomains */
        }
        else if (_u_ck_ieq(key, "path") && val[0])
            snprintf(ck.path, sizeof(ck.path), "%s", val);
        else if (_u_ck_ieq(key, "expires") && val[0])
            ck.expires = _u_ck_parse_date(val);
        else if (_u_ck_ieq(key, "max-age") && val[0]) {
            long ma = strtol(val, NULL, 10);
            ck.expires = ma <= 0 ? 1 : (int64_t)time(NULL) + ma;  /* <=0 deletes */
        }
        else if (_u_ck_ieq(key, "secure"))   ck.secure = 1;
        else if (_u_ck_ieq(key, "httponly")) ck.http_only = 1;
    }

    /* Max-Age<=0 or a past Expires deletes the cookie. */
    int64_t now = (int64_t)time(NULL);
    int deleting = (ck.expires != 0 && ck.expires <= now);

    for (int i = 0; i < U_COOKIE_MAX; i++) {
        if (j->c[i].in_use && _u_ck_ieq(j->c[i].name, ck.name)
            && _u_ck_ieq(j->c[i].domain, ck.domain)
            && strcmp(j->c[i].path, ck.path) == 0) {
            if (deleting) { j->c[i].in_use = 0; j->count--; return 0; }
            ck.in_use = 1; j->c[i] = ck; return 0;     /* replace */
        }
    }
    if (deleting) return 0;
    for (int i = 0; i < U_COOKIE_MAX; i++) {
        if (!j->c[i].in_use) { ck.in_use = 1; j->c[i] = ck; j->count++; return 0; }
    }
    return -1;                                          /* jar full */
}

static inline int _u_ck_domain_match(const UCookie* ck, const char* host) {
    if (_u_ck_ieq(ck->domain, host)) return 1;
    if (ck->host_only) return 0;                        /* exact match only */
    size_t dl = strlen(ck->domain), hl = strlen(host);
    if (hl <= dl) return 0;
    /* host must end with ".domain" — "evilexample.com" must NOT match
       "example.com", which is why the dot is checked explicitly. */
    return host[hl - dl - 1] == '.' && _u_ck_ieq(host + hl - dl, ck->domain);
}
static inline int _u_ck_path_match(const UCookie* ck, const char* path) {
    size_t pl = strlen(ck->path);
    if (pl == 0) return 1;
    if (strncmp(path, ck->path, pl) != 0) return 0;
    return ck->path[pl-1] == '/' || path[pl] == '/' || path[pl] == 0;
}

/* Build the Cookie header value for a request. Returns length, or -1. */
static inline long u_cookie_header(UCookieJar* j, const char* host,
                                   const char* path, int is_secure,
                                   char* out, size_t cap) {
    size_t o = 0;
    int64_t now = (int64_t)time(NULL);
    out[0] = 0;
    for (int i = 0; i < U_COOKIE_MAX; i++) {
        UCookie* ck = &j->c[i];
        if (!ck->in_use) continue;
        if (ck->expires != 0 && ck->expires <= now) { ck->in_use = 0; j->count--; continue; }
        if (ck->secure && !is_secure) continue;         /* never leak over http */
        if (!_u_ck_domain_match(ck, host)) continue;
        if (!_u_ck_path_match(ck, path)) continue;
        size_t need = strlen(ck->name) + strlen(ck->value) + 3;
        if (o + need + 1 > cap) return -1;
        if (o) { out[o++] = ';'; out[o++] = ' '; }
        o += (size_t)snprintf(out + o, cap - o, "%s=%s", ck->name, ck->value);
    }
    out[o] = 0;
    return (long)o;
}
static inline int u_cookie_count(const UCookieJar* j) { return j->count; }
static inline void u_cookie_clear(UCookieJar* j) { u_cookie_jar_init(j); }
#endif /* U_COOKIE_H */
