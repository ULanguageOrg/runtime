/* u_js.h — embedding values safely in JavaScript source.
 *
 * JSON encoding is NECESSARY but NOT SUFFICIENT for dropping a value into JS.
 * Three things a plain JSON encoder gets wrong in this context:
 *
 *   1. `</script>` — NOT a JavaScript problem. `<` is unremarkable in JS; the
 *      hazard belongs to the HTML parser, which scans for `</script` inside a
 *      <script> element regardless of JavaScript string context. So that
 *      escaping lives in u_js_for_script(), applied when a JS value is
 *      COMPOSED INTO HTML — the tag that owns the context does the escaping.
 *      Plain JS destined for a .js file is not over-escaped.
 *
 *   2. U+2028 / U+2029 — legal inside a JSON string, but historically ILLEGAL
 *      as literal characters in a JS string literal. ES2019 legalised them, but
 *      older engines throw a SyntaxError, so they are escaped explicitly.
 *
 *   3. Position — a JSON value is safe on the RIGHT-HAND SIDE of an expression
 *      (`var x = <value>;`). It is NOT safe inside a JS string literal, inside
 *      a JS template literal (where `${...}` re-opens interpolation), or in a
 *      comment. The compiler enforces that; this file only guarantees the
 *      ENCODING.
 */
#ifndef U_JS_H
#define U_JS_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* Escape one string as a JS-safe double-quoted literal (JSON + the three
   fixes above). Writes into out; returns the length, or -1 if it will not fit. */
static inline long u_js_string(const char* s, char* out, size_t cap) {
    size_t o = 0;
    #define _JS_PUT(str) do { size_t _n = strlen(str); \
        if (o + _n + 1 > cap) return -1; memcpy(out + o, (str), _n); o += _n; } while (0)
    _JS_PUT("\"");
    for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"':  _JS_PUT("\\\""); break;
            case '\\': _JS_PUT("\\\\"); break;
            case '\n': _JS_PUT("\\n");  break;
            case '\r': _JS_PUT("\\r");  break;
            case '\t': _JS_PUT("\\t");  break;
            case '\b': _JS_PUT("\\b");  break;
            case '\f': _JS_PUT("\\f");  break;
            default:
                if (*p < 0x20) {
                    char e[8]; snprintf(e, sizeof e, "\\u%04x", *p); _JS_PUT(e);
                } else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
                    /* U+2028 LINE SEPARATOR / U+2029 PARAGRAPH SEPARATOR */
                    _JS_PUT(p[2] == 0xA8 ? "\\u2028" : "\\u2029");
                    p += 2;
                } else {
                    char c[2] = { (char)*p, 0 }; _JS_PUT(c);
                }
        }
    }
    _JS_PUT("\"");
    #undef _JS_PUT
    out[o] = 0;
    return (long)o;
}

static inline long u_js_int(int64_t v, char* out, size_t cap) {
    int n = snprintf(out, cap, "%lld", (long long)v);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
/* Non-finite doubles have no JSON spelling; emitting NaN/Infinity would be a
   syntax error in JSON and a silent surprise in JS, so they become null. */
static inline long u_js_num(double v, char* out, size_t cap) {
    int n;
    if (v != v || v > 1.7976931348623157e308 || v < -1.7976931348623157e308)
        n = snprintf(out, cap, "null");
    else
        n = snprintf(out, cap, "%.17g", v);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
static inline long u_js_bool(int v, char* out, size_t cap) {
    int n = snprintf(out, cap, "%s", v ? "true" : "false");
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
static inline long u_js_null(char* out, size_t cap) {
    int n = snprintf(out, cap, "null");
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

/* Escape a finished JavaScript source string for embedding inside an HTML
   <script> element. This is a COMPOSITION concern, not a JavaScript one: the
   HTML parser looks for `</script` and for the HTML comment openers regardless
   of what the JavaScript means, so the sequences are broken up in a way that is
   invisible to JS (`<\/script>` is the same string to a JS parser). Called by
   the HTML tag when a JS value lands in a script position -- never by the JS
   tag itself. */
static inline long u_js_for_script(const char* js, char* out, size_t cap) {
    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)(js ? js : ""); *p; p++) {
        const char* rep = NULL;
        char one[2];
        if (p[0] == '<' && (p[1] == '/' || p[1] == '!')) rep = "<\\";   /* <\/script, <\!-- */
        if (!rep) { one[0] = (char)*p; one[1] = 0; rep = one; }
        size_t n = strlen(rep);
        if (o + n + 1 > cap) return -1;
        memcpy(out + o, rep, n); o += n;
    }
    out[o] = 0;
    return (long)o;
}

/* Re-escape an already-encoded JSON document for safe embedding in <script>.
   Used when a Tree or JSON value is interpolated: the runtime's u_json_enc
   produces correct JSON, and this pass applies the three JS-context fixes. */
static inline long u_js_from_json(const char* json, char* out, size_t cap) {
    size_t o = 0;
    int in_str = 0, esc = 0;
    for (const unsigned char* p = (const unsigned char*)(json ? json : ""); *p; p++) {
        const char* rep = NULL;
        char buf[8];
        if (esc) { esc = 0; }
        else if (*p == '\\' && in_str) { esc = 1; }
        else if (*p == '"') { in_str = !in_str; }
        else if (*p == '<') rep = "\\u003c";
        else if (*p == '>') rep = "\\u003e";
        else if (*p == '&') rep = "\\u0026";
        else if (p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0xA8) { rep = "\\u2028"; p += 2; }
        else if (p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0xA9) { rep = "\\u2029"; p += 2; }
        if (!rep) { buf[0] = (char)*p; buf[1] = 0; rep = buf; }
        size_t n = strlen(rep);
        if (o + n + 1 > cap) return -1;
        memcpy(out + o, rep, n); o += n;
    }
    out[o] = 0;
    return (long)o;
}
#endif /* U_JS_H */
