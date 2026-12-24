/* u_pcre.h — PCRE2 wrapper for PHP-compatible regex functions.
 *
 * The existing u_regex.h wraps POSIX ERE, which is good enough for U's own
 * RegEx module. PHP's preg_* family requires full PCRE2 semantics: lookahead,
 * lookbehind, lazy quantifiers, named groups, backreferences, \d \w \s
 * shorthands, and the full modifier set (/i /m /s /x /u).
 *
 * This header provides the C functions that stdlib_bind wires to the PhpCompat
 * preg_match / preg_match_all / preg_replace / preg_replace_callback /
 * preg_split / preg_grep / preg_quote / preg_last_error family.
 *
 * Link with: -lpcre2-8
 */
#ifndef U_PCRE_H
#define U_PCRE_H

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ── Error tracking (thread-local for PHP compat) ──────────────────────── */
#ifndef U_PCRE_TLS
#ifdef _Thread_local
#define U_PCRE_TLS _Thread_local
#elif defined(__GNUC__)
#define U_PCRE_TLS __thread
#else
#define U_PCRE_TLS
#endif
#endif

static U_PCRE_TLS int u_pcre_last_error = 0;   /* PREG_NO_ERROR = 0 */
static U_PCRE_TLS int u_pcre_last_error_offset = -1;

static inline int  u_pcre_get_last_error(void) { return u_pcre_last_error; }
static inline void u_pcre_set_last_error(int e) { u_pcre_last_error = e; }

/* PHP PREG error codes */
#define PREG_NO_ERROR              0
#define PREG_INTERNAL_ERROR        1
#define PREG_BACKTRACK_LIMIT_ERROR 2
#define PREG_RECURSION_LIMIT_ERROR 3
#define PREG_BAD_UTF8_ERROR        4
#define PREG_BAD_UTF8_OFFSET_ERROR 5
#define PREG_JIT_STACKLIMIT_ERROR  6

/* ── Parse PHP-style pattern: "/pattern/flags" → raw pattern + options ── */

typedef struct {
    const char* pattern;   /* points INTO input, past the opening delimiter */
    size_t      pat_len;
    uint32_t    options;   /* PCRE2_* flags */
    int         global;    /* 'g' modifier (for preg_match_all) */
} UPcrePattern;

static inline int u_pcre_parse_pattern(const char* php_pattern, UPcrePattern* out) {
    memset(out, 0, sizeof(*out));
    if (!php_pattern || !*php_pattern) return -1;

    char delim = php_pattern[0];
    if (delim == '{') delim = '}';
    else if (delim == '(') delim = ')';
    else if (delim == '[') delim = ']';
    else if (delim == '<') delim = '>';
    /* else delim stays as-is (typically / or ~ or #) */

    /* Find closing delimiter, not preceded by unescaped backslash */
    const char* p = php_pattern + 1;
    const char* end = NULL;
    while (*p) {
        if (*p == '\\' && p[1]) { p += 2; continue; }
        if (*p == delim) { end = p; break; }
        p++;
    }
    if (!end) return -1;

    out->pattern = php_pattern + 1;
    out->pat_len = (size_t)(end - out->pattern);

    /* Parse flags after closing delimiter */
    const char* flags = end + 1;
    out->options = PCRE2_UTF;  /* PHP always uses UTF-8 mode with /u, but we default it */
    while (*flags) {
        switch (*flags) {
        case 'i': out->options |= PCRE2_CASELESS;      break;
        case 'm': out->options |= PCRE2_MULTILINE;     break;
        case 's': out->options |= PCRE2_DOTALL;         break;
        case 'x': out->options |= PCRE2_EXTENDED;       break;
        case 'u': out->options |= PCRE2_UTF | PCRE2_UCP; break;
        case 'A': out->options |= PCRE2_ANCHORED;       break;
        case 'D': out->options |= PCRE2_DOLLAR_ENDONLY;  break;
        case 'S': /* study hint — PCRE2 does this automatically */ break;
        case 'U': out->options |= PCRE2_UNGREEDY;       break;
        case 'J': out->options |= PCRE2_DUPNAMES;       break;
        case 'g': out->global = 1;                       break;
        }
        flags++;
    }
    return 0;
}

/* ── Compile ───────────────────────────────────────────────────────────── */

static inline pcre2_code* u_pcre_compile(const char* php_pattern, UPcrePattern* parsed) {
    if (u_pcre_parse_pattern(php_pattern, parsed) != 0) {
        u_pcre_last_error = PREG_INTERNAL_ERROR;
        return NULL;
    }
    int errcode;
    PCRE2_SIZE erroffset;
    pcre2_code* re = pcre2_compile(
        (PCRE2_SPTR)parsed->pattern, parsed->pat_len,
        parsed->options, &errcode, &erroffset, NULL);
    if (!re) {
        u_pcre_last_error = PREG_INTERNAL_ERROR;
        u_pcre_last_error_offset = (int)erroffset;
        return NULL;
    }
    /* JIT compile for performance (best-effort, ignore failures) */
    pcre2_jit_compile(re, PCRE2_JIT_COMPLETE);
    u_pcre_last_error = PREG_NO_ERROR;
    return re;
}

/* ── preg_match / preg_match_all helpers ───────────────────────────────── */

/* Maximum capture groups we'll report */
#define U_PCRE_MAX_CAPTURES 99

typedef struct {
    int         matched;       /* 0 or 1 for preg_match; count for match_all */
    int         ncaptures;     /* number of capturing groups + group 0 */
    /* For preg_match: one set of captures.
     * For preg_match_all: ncaptures * matched entries (row-major). */
    char**      captures;      /* array of strdup'd strings, NULL for unmatched */
    PCRE2_SIZE* offsets;        /* start offset of each capture, SIZE_MAX for unmatched */
    int         cap_alloc;     /* allocated slots in captures/offsets */
} UPcreResult;

static inline void u_pcre_result_free(UPcreResult* r) {
    if (!r) return;
    for (int i = 0; i < r->cap_alloc; i++) {
        if (r->captures && r->captures[i]) free(r->captures[i]);
    }
    if (r->captures) free(r->captures);
    if (r->offsets)  free(r->offsets);
    memset(r, 0, sizeof(*r));
}

/* Single match. Returns 1 if matched, 0 if not, -1 on error. */
static inline int u_pcre_match(const char* php_pattern, const char* subject,
                               size_t subject_len, size_t start_offset,
                               UPcreResult* result) {
    memset(result, 0, sizeof(*result));
    UPcrePattern parsed;
    pcre2_code* re = u_pcre_compile(php_pattern, &parsed);
    if (!re) return -1;

    pcre2_match_data* md = pcre2_match_data_create_from_pattern(re, NULL);
    int rc = pcre2_match(re, (PCRE2_SPTR)subject, subject_len,
                         start_offset, 0, md, NULL);

    if (rc == PCRE2_ERROR_NOMATCH) {
        pcre2_match_data_free(md);
        pcre2_code_free(re);
        return 0;
    }
    if (rc < 0) {
        /* Map PCRE2 errors to PHP error codes */
        if (rc == PCRE2_ERROR_MATCHLIMIT)
            u_pcre_last_error = PREG_BACKTRACK_LIMIT_ERROR;
        else if (rc == PCRE2_ERROR_RECURSIONLIMIT)
            u_pcre_last_error = PREG_RECURSION_LIMIT_ERROR;
        else if (rc == PCRE2_ERROR_BADUTFOFFSET)
            u_pcre_last_error = PREG_BAD_UTF8_OFFSET_ERROR;
        else
            u_pcre_last_error = PREG_INTERNAL_ERROR;
        pcre2_match_data_free(md);
        pcre2_code_free(re);
        return -1;
    }

    result->matched = 1;
    result->ncaptures = (int)pcre2_get_ovector_count(md);
    result->cap_alloc = result->ncaptures;
    result->captures = (char**)calloc((size_t)result->ncaptures, sizeof(char*));
    result->offsets  = (PCRE2_SIZE*)calloc((size_t)result->ncaptures, sizeof(PCRE2_SIZE));

    PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
    for (int i = 0; i < result->ncaptures; i++) {
        if (ov[2*i] == PCRE2_UNSET) {
            result->captures[i] = strdup("");
            result->offsets[i] = (PCRE2_SIZE)-1;
        } else {
            size_t len = ov[2*i+1] - ov[2*i];
            result->captures[i] = (char*)malloc(len + 1);
            memcpy(result->captures[i], subject + ov[2*i], len);
            result->captures[i][len] = '\0';
            result->offsets[i] = ov[2*i];
        }
    }

    pcre2_match_data_free(md);
    pcre2_code_free(re);
    return 1;
}

/* Match all occurrences. Returns count of matches found. */
static inline int u_pcre_match_all(const char* php_pattern, const char* subject,
                                   size_t subject_len, size_t start_offset,
                                   UPcreResult* result) {
    memset(result, 0, sizeof(*result));
    UPcrePattern parsed;
    pcre2_code* re = u_pcre_compile(php_pattern, &parsed);
    if (!re) return -1;

    pcre2_match_data* md = pcre2_match_data_create_from_pattern(re, NULL);
    uint32_t ngroups;
    pcre2_pattern_info(re, PCRE2_INFO_CAPTURECOUNT, &ngroups);
    ngroups++;  /* group 0 */

    /* Dynamic arrays for all matches */
    int match_cap = 32;
    int match_count = 0;
    char*** all_captures = (char***)calloc((size_t)match_cap, sizeof(char**));

    size_t offset = start_offset;
    while (offset <= subject_len) {
        int rc = pcre2_match(re, (PCRE2_SPTR)subject, subject_len,
                             offset, 0, md, NULL);
        if (rc == PCRE2_ERROR_NOMATCH) break;
        if (rc < 0) {
            u_pcre_last_error = PREG_INTERNAL_ERROR;
            break;
        }

        if (match_count >= match_cap) {
            match_cap *= 2;
            all_captures = (char***)realloc(all_captures, (size_t)match_cap * sizeof(char**));
        }

        PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
        char** caps = (char**)calloc(ngroups, sizeof(char*));
        for (uint32_t i = 0; i < ngroups; i++) {
            if (i < (uint32_t)rc && ov[2*i] != PCRE2_UNSET) {
                size_t len = ov[2*i+1] - ov[2*i];
                caps[i] = (char*)malloc(len + 1);
                memcpy(caps[i], subject + ov[2*i], len);
                caps[i][len] = '\0';
            } else {
                caps[i] = strdup("");
            }
        }
        all_captures[match_count++] = caps;

        /* Advance past this match; handle zero-length matches */
        size_t new_offset = ov[1];
        if (new_offset == offset) {
            if (offset >= subject_len) break;
            new_offset = offset + 1;
        }
        offset = new_offset;
    }

    /* Flatten into result: PHP's default PREG_PATTERN_ORDER groups by capture number */
    result->matched = match_count;
    result->ncaptures = (int)ngroups;
    result->cap_alloc = (int)ngroups * match_count;
    result->captures = (char**)calloc((size_t)result->cap_alloc + 1, sizeof(char*));
    /* Layout: captures[group * match_count + match_idx] */
    for (int g = 0; g < (int)ngroups; g++) {
        for (int m = 0; m < match_count; m++) {
            result->captures[g * match_count + m] = all_captures[m][g];
            all_captures[m][g] = NULL;  /* transferred ownership */
        }
    }

    for (int m = 0; m < match_count; m++) free(all_captures[m]);
    free(all_captures);
    pcre2_match_data_free(md);
    pcre2_code_free(re);
    return match_count;
}

/* ── preg_replace ──────────────────────────────────────────────────────── */

/* Replace all occurrences of pattern in subject with replacement.
 * Returns a newly allocated string (caller must free). */
static inline char* u_pcre_replace(const char* php_pattern, const char* replacement,
                                   const char* subject, size_t subject_len) {
    UPcrePattern parsed;
    pcre2_code* re = u_pcre_compile(php_pattern, &parsed);
    if (!re) return strdup(subject);

    /* PCRE2 substitute does all the work */
    size_t out_cap = subject_len * 2 + 256;
    PCRE2_UCHAR* output = (PCRE2_UCHAR*)malloc(out_cap);
    size_t out_len = out_cap;

    uint32_t sub_opts = PCRE2_SUBSTITUTE_OVERFLOW_LENGTH | PCRE2_SUBSTITUTE_GLOBAL;
    int rc = pcre2_substitute(re, (PCRE2_SPTR)subject, subject_len, 0,
                              sub_opts, NULL, NULL,
                              (PCRE2_SPTR)replacement, PCRE2_ZERO_TERMINATED,
                              output, &out_len);

    if (rc == PCRE2_ERROR_NOMEMORY) {
        /* out_len now has the required size */
        output = (PCRE2_UCHAR*)realloc(output, out_len + 1);
        out_len = out_len + 1;
        rc = pcre2_substitute(re, (PCRE2_SPTR)subject, subject_len, 0,
                              sub_opts, NULL, NULL,
                              (PCRE2_SPTR)replacement, PCRE2_ZERO_TERMINATED,
                              output, &out_len);
    }

    pcre2_code_free(re);

    if (rc < 0) {
        free(output);
        return strdup(subject);
    }
    output[out_len] = '\0';
    return (char*)output;
}

/* ── preg_split ────────────────────────────────────────────────────────── */

/* Split subject by pattern. Returns array of strings and sets *count.
 * limit <= 0 means no limit. Caller must free each string and the array. */
static inline char** u_pcre_split(const char* php_pattern, const char* subject,
                                  size_t subject_len, int limit, int* count) {
    *count = 0;
    UPcrePattern parsed;
    pcre2_code* re = u_pcre_compile(php_pattern, &parsed);
    if (!re) {
        char** r = (char**)malloc(sizeof(char*));
        r[0] = strdup(subject);
        *count = 1;
        return r;
    }

    pcre2_match_data* md = pcre2_match_data_create_from_pattern(re, NULL);
    int cap = 32;
    char** parts = (char**)calloc((size_t)cap, sizeof(char*));
    int n = 0;
    size_t offset = 0;
    int max_splits = (limit > 0) ? limit - 1 : -1;

    while (offset <= subject_len && max_splits != 0) {
        int rc = pcre2_match(re, (PCRE2_SPTR)subject, subject_len,
                             offset, 0, md, NULL);
        if (rc == PCRE2_ERROR_NOMATCH || rc < 0) break;

        PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
        size_t match_start = ov[0];
        size_t match_end   = ov[1];

        /* Part before the match */
        if (n >= cap) { cap *= 2; parts = (char**)realloc(parts, (size_t)cap * sizeof(char*)); }
        size_t plen = match_start - offset;
        parts[n] = (char*)malloc(plen + 1);
        memcpy(parts[n], subject + offset, plen);
        parts[n][plen] = '\0';
        n++;

        offset = match_end;
        if (match_end == match_start) {
            if (offset >= subject_len) break;
            offset++;
        }
        if (max_splits > 0) max_splits--;
    }

    /* Remainder */
    if (n >= cap) { cap *= 2; parts = (char**)realloc(parts, (size_t)cap * sizeof(char*)); }
    size_t rlen = subject_len - offset;
    parts[n] = (char*)malloc(rlen + 1);
    memcpy(parts[n], subject + offset, rlen);
    parts[n][rlen] = '\0';
    n++;

    pcre2_match_data_free(md);
    pcre2_code_free(re);
    *count = n;
    return parts;
}

/* ── preg_quote ────────────────────────────────────────────────────────── */

/* Escape PCRE metacharacters. Returns newly allocated string. */
static inline char* u_pcre_quote(const char* str, const char* delim) {
    size_t len = strlen(str);
    char* out = (char*)malloc(len * 2 + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        char c = str[i];
        /* PCRE metacharacters */
        if (c == '\\' || c == '^' || c == '$' || c == '.' || c == '[' ||
            c == ']'  || c == '|' || c == '(' || c == ')' || c == '?' ||
            c == '*'  || c == '+' || c == '{' || c == '}' || c == '-' ||
            c == '#') {
            out[j++] = '\\';
        } else if (delim && *delim && c == *delim) {
            out[j++] = '\\';
        }
        out[j++] = c;
    }
    out[j] = '\0';
    return out;
}


/* Native compiler regex foundation. This is an explicit PCRE2 UTF-8 API,
 * not a general Python re binding. Callers must establish pattern/flag
 * equivalence before lowering Python operations to it. No PHP TLS state.
 * Results own their capture bytes and survive iterator destruction.
 * Byte offsets are deliberate; Python codepoint offsets need conversion.
 */
#define U_CRX_MAX_TEXT (16u*1024u*1024u)
#define U_CRX_MAX_PATTERN 65536u
#define U_CRX_MAX_GROUPS 64u
#define U_CRX_MATCH_LIMIT 1000000u
#define U_CRX_DEPTH_LIMIT 1000u
#define U_CRX_HEAP_LIMIT 8192u

typedef enum { U_CRX_END=0, U_CRX_MATCH=1, U_CRX_INVALID=-1,
    U_CRX_NOMEM=-2, U_CRX_LIMIT=-3, U_CRX_ENGINE=-4 } UCrxStatus;
typedef struct { size_t start,end,offset; } UCrxSpan;
typedef struct { uint32_t count; UCrxSpan spans[U_CRX_MAX_GROUPS]; char bytes[]; } UCrxResult;
typedef struct {
    pcre2_code *code; pcre2_match_data *data; pcre2_match_context *context;
    char *text; size_t length, next; uint32_t count;
    int retry_empty, finished;
} UCrxIterator;

static inline void u_crx_close(UCrxIterator *it) {
    if (!it) return;
    if (it->context) pcre2_match_context_free(it->context);
    if (it->data) pcre2_match_data_free(it->data);
    if (it->code) pcre2_code_free(it->code);
    free(it->text); memset(it,0,sizeof(*it));
}
static inline UCrxStatus u_crx_open(UCrxIterator *it,const char *pattern,size_t plen,
                                    const char *text,size_t length) {
    if (!it) return U_CRX_INVALID;
    /* Caller supplies a fresh zero-initialized iterator, or closes first. */
    if (it->code || it->data || it->context || it->text) return U_CRX_INVALID;
    if (!pattern || !text) return U_CRX_INVALID;
    if (plen>U_CRX_MAX_PATTERN || length>U_CRX_MAX_TEXT) return U_CRX_LIMIT;
    if (memchr(pattern,0,plen) || memchr(text,0,length)) return U_CRX_INVALID;
    int error; PCRE2_SIZE error_offset;
    pcre2_compile_context *cc=pcre2_compile_context_create(NULL);
    if (!cc) return U_CRX_NOMEM;
    pcre2_set_newline(cc,PCRE2_NEWLINE_LF);
    /* Disallow byte-wise backslash-C matches in UTF mode. */
    it->code=pcre2_compile((PCRE2_SPTR)pattern,plen,PCRE2_UTF|PCRE2_NEVER_BACKSLASH_C,
                          &error,&error_offset,cc);
    pcre2_compile_context_free(cc);
    if (!it->code) return error==PCRE2_ERROR_HEAP_FAILED ? U_CRX_NOMEM : U_CRX_INVALID;
    uint32_t groups=0;
    if (pcre2_pattern_info(it->code,PCRE2_INFO_CAPTURECOUNT,&groups)!=0) {u_crx_close(it);return U_CRX_ENGINE;}
    if (groups>=U_CRX_MAX_GROUPS) {u_crx_close(it);return U_CRX_LIMIT;}
    it->count=groups+1;
    it->data=pcre2_match_data_create_from_pattern(it->code,NULL);
    it->context=pcre2_match_context_create(NULL);
    it->text=malloc(length+1);
    if (!it->data || !it->context || !it->text) {u_crx_close(it);return U_CRX_NOMEM;}
    memcpy(it->text,text,length);it->text[length]=0;it->length=length;
    pcre2_set_match_limit(it->context,U_CRX_MATCH_LIMIT);
    pcre2_set_depth_limit(it->context,U_CRX_DEPTH_LIMIT);
    pcre2_set_heap_limit(it->context,U_CRX_HEAP_LIMIT);
    return U_CRX_MATCH;
}
static inline UCrxStatus u_crx_next(UCrxIterator *it,UCrxResult **out) {
    if (!out) return U_CRX_INVALID;
    *out=NULL;
    if (!it || !it->code) return U_CRX_INVALID;
    if (it->finished) return U_CRX_END;
    for (;;) {
        uint32_t options=it->retry_empty ? PCRE2_NOTEMPTY_ATSTART|PCRE2_ANCHORED : 0;
        int rc=pcre2_match(it->code,(PCRE2_SPTR)it->text,it->length,it->next,options,it->data,it->context);
        if (rc==PCRE2_ERROR_NOMATCH && it->retry_empty) {
            it->retry_empty=0;
            if (it->next==it->length) {it->finished=1;return U_CRX_END;}
            do {++it->next;} while(it->next<it->length && ((unsigned char)it->text[it->next]&0xc0)==0x80);
            continue;
        }
        if (rc<0) {
            it->finished=1;
            if (rc==PCRE2_ERROR_NOMATCH) return U_CRX_END;
            if (rc==PCRE2_ERROR_MATCHLIMIT || rc==PCRE2_ERROR_DEPTHLIMIT || rc==PCRE2_ERROR_HEAPLIMIT) return U_CRX_LIMIT;
            if (rc==PCRE2_ERROR_NOMEMORY) return U_CRX_NOMEM;
            if (rc<=PCRE2_ERROR_UTF8_ERR1 && rc>=PCRE2_ERROR_UTF8_ERR21) return U_CRX_INVALID;
            return U_CRX_ENGINE;
        }
        PCRE2_SIZE *v=pcre2_get_ovector_pointer(it->data);
        size_t total=0;
        for(uint32_t i=0;i<it->count;i++) {
            if(i>=(uint32_t)rc || v[2*i]==PCRE2_UNSET) continue;
            if(v[2*i]>v[2*i+1] || v[2*i+1]>it->length) {it->finished=1;return U_CRX_ENGINE;}
            size_t n=v[2*i+1]-v[2*i]+1;
            if(n>U_CRX_MAX_TEXT-total) {it->finished=1;return U_CRX_LIMIT;}
            total+=n;
        }
        UCrxResult *r=malloc(sizeof(*r)+total);
        if(!r) {it->finished=1;return U_CRX_NOMEM;}
        r->count=it->count;size_t at=0;
        for(uint32_t i=0;i<it->count;i++) {
            if(i>=(uint32_t)rc || v[2*i]==PCRE2_UNSET) {r->spans[i]=(UCrxSpan){SIZE_MAX,SIZE_MAX,SIZE_MAX};continue;}
            size_t n=v[2*i+1]-v[2*i];r->spans[i]=(UCrxSpan){v[2*i],v[2*i+1],at};
            memcpy(r->bytes+at,it->text+v[2*i],n);r->bytes[at+n]=0;at+=n+1;
        }
        it->next=v[1];it->retry_empty=v[0]==v[1];*out=r;return U_CRX_MATCH;
    }
}
static inline const char *u_crx_group(const UCrxResult *r,uint32_t group) {
    if(!r || group>=r->count || r->spans[group].offset==SIZE_MAX) return NULL;
    return r->bytes+r->spans[group].offset;
}
static inline void u_crx_result_free(UCrxResult *r) {free(r);}

#endif /* U_PCRE_H */
