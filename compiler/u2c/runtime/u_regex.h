/* u_regex.h — regular expressions.
 * Wraps POSIX <regex.h>, which is in libc and in wasi-libc, so this needs no
 * third-party dependency and works on both targets. POSIX ERE is less
 * featureful than PCRE (no lookaround, no lazy quantifiers, no \d shorthand)
 * but it is available everywhere and has no catastrophic-backtracking
 * surprises from those features. Named honestly rather than implying PCRE. */
#ifndef U_REGEX_H
#define U_REGEX_H
#include <regex.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define U_RE_MAX_GROUPS 16

typedef struct {
    regex_t  prog;
    int      compiled;
    char     error[128];
} URegex;

typedef struct {
    int    matched;
    int    ngroups;
    int    start[U_RE_MAX_GROUPS];   /* -1 when the group did not participate */
    int    end[U_RE_MAX_GROUPS];
} UReMatch;

/* flags: ignore_case, multiline (^/$ match at line breaks) */
static inline int u_re_compile(URegex* re, const char* pattern,
                               int ignore_case, int multiline) {
    memset(re, 0, sizeof(*re));
    int f = REG_EXTENDED;
    if (ignore_case) f |= REG_ICASE;
    if (multiline)   f |= REG_NEWLINE;
    int rc = regcomp(&re->prog, pattern, f);
    if (rc != 0) {
        regerror(rc, &re->prog, re->error, sizeof(re->error));
        re->compiled = 0;
        return -1;
    }
    re->compiled = 1;
    return 0;
}
static inline void u_re_free(URegex* re) {
    if (re && re->compiled) { regfree(&re->prog); re->compiled = 0; }
}

static inline UReMatch u_re_search(URegex* re, const char* text) {
    UReMatch m;
    memset(&m, 0, sizeof(m));
    for (int i = 0; i < U_RE_MAX_GROUPS; i++) { m.start[i] = -1; m.end[i] = -1; }
    if (!re || !re->compiled) return m;
    regmatch_t g[U_RE_MAX_GROUPS];
    if (regexec(&re->prog, text, U_RE_MAX_GROUPS, g, 0) != 0) return m;
    m.matched = 1;
    for (int i = 0; i < U_RE_MAX_GROUPS; i++) {
        if (g[i].rm_so < 0) continue;
        m.start[i] = (int)g[i].rm_so;
        m.end[i]   = (int)g[i].rm_eo;
        m.ngroups  = i + 1;
    }
    return m;
}
static inline int u_re_test(URegex* re, const char* text) {
    return u_re_search(re, text).matched;
}
/* Copy capture group `n` of the last match into out. Group 0 is the whole match. */
static inline int u_re_group(const UReMatch* m, int n, const char* text,
                             char* out, size_t cap) {
    if (!m->matched || n < 0 || n >= U_RE_MAX_GROUPS || m->start[n] < 0) {
        if (cap) out[0] = 0;
        return -1;
    }
    size_t len = (size_t)(m->end[n] - m->start[n]);
    if (len + 1 > cap) return -1;
    memcpy(out, text + m->start[n], len);
    out[len] = 0;
    return (int)len;
}

/* Replace every match with `repl`. Returns the new length, or -1 if it would
   not fit. A zero-width match advances by one byte so this cannot spin. */
static inline long u_re_replace_all(URegex* re, const char* text,
                                    const char* repl, char* out, size_t cap) {
    if (!re || !re->compiled) return -1;
    size_t o = 0, rl = strlen(repl);
    const char* p = text;
    regmatch_t g[1];
    while (*p && regexec(&re->prog, p, 1, g, p == text ? 0 : REG_NOTBOL) == 0) {
        size_t pre = (size_t)g[0].rm_so;
        if (o + pre + rl + 1 > cap) return -1;
        memcpy(out + o, p, pre); o += pre;
        memcpy(out + o, repl, rl); o += rl;
        size_t adv = (size_t)(g[0].rm_eo - g[0].rm_so);
        p += g[0].rm_eo;
        if (adv == 0) {                    /* zero-width: emit one byte, move on */
            if (!*p) break;
            if (o + 1 >= cap) return -1;
            out[o++] = *p++;
        }
    }
    size_t rest = strlen(p);
    if (o + rest + 1 > cap) return -1;
    memcpy(out + o, p, rest); o += rest;
    out[o] = 0;
    return (long)o;
}

/* Count matches — handy and avoids callers writing their own loop wrong. */
static inline int u_re_count(URegex* re, const char* text) {
    if (!re || !re->compiled) return 0;
    int n = 0;
    const char* p = text;
    regmatch_t g[1];
    while (*p && regexec(&re->prog, p, 1, g, p == text ? 0 : REG_NOTBOL) == 0) {
        n++;
        size_t adv = (size_t)(g[0].rm_eo - g[0].rm_so);
        p += g[0].rm_eo;
        if (adv == 0) { if (!*p) break; p++; }
    }
    return n;
}
#endif /* U_REGEX_H */
