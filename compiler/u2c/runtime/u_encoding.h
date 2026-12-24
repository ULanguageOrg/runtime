/* u_encoding.h — base64, hex, percent-encoding, UTF-8.
 * Small, dependency-free, and used constantly: HTTP headers, URLs, JSON,
 * crypto output, data URIs. Everything writes into a caller-supplied buffer
 * and returns the byte count (or -1 if it would not fit), so no allocation and
 * no truncation surprises. */
#ifndef U_ENCODING_H
#define U_ENCODING_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ── Base64 (RFC 4648) ───────────────────────────────────────────── */
static const char _U_B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static inline size_t u_b64_encoded_len(size_t n) { return ((n + 2) / 3) * 4; }

static inline long u_b64_encode(const unsigned char* in, size_t n,
                                char* out, size_t cap) {
    size_t need = u_b64_encoded_len(n);
    if (cap < need + 1) return -1;
    size_t i = 0, o = 0;
    while (i + 2 < n) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i+1] << 8) | in[i+2];
        out[o++] = _U_B64[(v >> 18) & 63]; out[o++] = _U_B64[(v >> 12) & 63];
        out[o++] = _U_B64[(v >> 6) & 63];  out[o++] = _U_B64[v & 63];
        i += 3;
    }
    if (i < n) {
        uint32_t v = (uint32_t)in[i] << 16;
        int rem = (int)(n - i);
        if (rem == 2) v |= (uint32_t)in[i+1] << 8;
        out[o++] = _U_B64[(v >> 18) & 63];
        out[o++] = _U_B64[(v >> 12) & 63];
        out[o++] = (rem == 2) ? _U_B64[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = 0;
    return (long)o;
}

static inline int _u_b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '-') return 62;          /* URL-safe alphabet accepted on input */
    if (c == '_') return 63;
    return -1;
}

static inline long u_b64_decode(const char* in, size_t n,
                                unsigned char* out, size_t cap) {
    size_t o = 0; uint32_t acc = 0; int bits = 0;
    for (size_t i = 0; i < n; i++) {
        char c = in[i];
        if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        int v = _u_b64_val(c);
        if (v < 0) return -1;                 /* reject junk rather than guess */
        acc = (acc << 6) | (uint32_t)v; bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    return (long)o;
}

/* URL-safe variant: '+' -> '-', '/' -> '_', no padding. */
static inline long u_b64url_encode(const unsigned char* in, size_t n,
                                   char* out, size_t cap) {
    long m = u_b64_encode(in, n, out, cap);
    if (m < 0) return -1;
    long w = 0;
    for (long i = 0; i < m; i++) {
        if (out[i] == '=') continue;
        out[w++] = (out[i] == '+') ? '-' : (out[i] == '/') ? '_' : out[i];
    }
    out[w] = 0;
    return w;
}

/* ── Hex ─────────────────────────────────────────────────────────── */
/* NOTE: u_runtime.h also has a u_hex_encode(data,len,out) with NO capacity
   argument. This one is bounded, so it is named distinctly rather than
   silently shadowing (or being shadowed by) the unbounded one. */
static inline long u_hex_encode_n(const unsigned char* in, size_t n,
                                char* out, size_t cap, int upper) {
    if (cap < n * 2 + 1) return -1;
    const char* d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i*2]     = d[(in[i] >> 4) & 0xF];
        out[i*2 + 1] = d[in[i] & 0xF];
    }
    out[n*2] = 0;
    return (long)(n * 2);
}
static inline int _u_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static inline long u_hex_decode(const char* in, size_t n,
                                unsigned char* out, size_t cap) {
    if (n % 2) return -1;                      /* odd length is malformed */
    if (cap < n / 2) return -1;
    for (size_t i = 0; i < n; i += 2) {
        int hi = _u_hex_val(in[i]), lo = _u_hex_val(in[i+1]);
        if (hi < 0 || lo < 0) return -1;
        out[i/2] = (unsigned char)((hi << 4) | lo);
    }
    return (long)(n / 2);
}

/* ── Percent-encoding (RFC 3986) ─────────────────────────────────── */
/* Unreserved: A-Z a-z 0-9 - . _ ~   Everything else is escaped. */
static inline int _u_unreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
        || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
}
static inline long u_url_encode(const char* in, size_t n, char* out, size_t cap) {
    size_t o = 0;
    const char* hex = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)in[i];
        if (_u_unreserved(c)) {
            if (o + 1 >= cap) return -1;
            out[o++] = (char)c;
        } else {
            if (o + 3 >= cap) return -1;
            out[o++] = '%'; out[o++] = hex[(c >> 4) & 0xF]; out[o++] = hex[c & 0xF];
        }
    }
    out[o] = 0;
    return (long)o;
}
static inline long u_url_decode(const char* in, size_t n, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (in[i] == '%') {
            if (i + 2 >= n) return -1;
            int hi = _u_hex_val(in[i+1]), lo = _u_hex_val(in[i+2]);
            if (hi < 0 || lo < 0) return -1;
            if (o + 1 >= cap) return -1;
            out[o++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            if (o + 1 >= cap) return -1;
            out[o++] = (in[i] == '+') ? ' ' : in[i];   /* form encoding */
        }
    }
    out[o] = 0;
    return (long)o;
}

/* ── UTF-8 ───────────────────────────────────────────────────────── */
/* Decode one codepoint. Returns bytes consumed, or -1 if invalid. Rejects
   overlong forms, surrogates, and out-of-range values — a validator that
   accepts those is how mojibake and security bugs get in. */
static inline int u_utf8_decode(const char* s, size_t n, uint32_t* cp) {
    if (n == 0) return -1;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0) {
        if (n < 2 || ((unsigned char)s[1] & 0xC0) != 0x80) return -1;
        uint32_t v = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)s[1] & 0x3F);
        if (v < 0x80) return -1;
        *cp = v; return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        if (n < 3 || ((unsigned char)s[1] & 0xC0) != 0x80
                  || ((unsigned char)s[2] & 0xC0) != 0x80) return -1;
        uint32_t v = ((uint32_t)(c & 0x0F) << 12)
                   | (((unsigned char)s[1] & 0x3F) << 6)
                   | ((unsigned char)s[2] & 0x3F);
        if (v < 0x800) return -1;
        if (v >= 0xD800 && v <= 0xDFFF) return -1;   /* surrogate */
        *cp = v; return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        if (n < 4 || ((unsigned char)s[1] & 0xC0) != 0x80
                  || ((unsigned char)s[2] & 0xC0) != 0x80
                  || ((unsigned char)s[3] & 0xC0) != 0x80) return -1;
        uint32_t v = ((uint32_t)(c & 0x07) << 18)
                   | (((unsigned char)s[1] & 0x3F) << 12)
                   | (((unsigned char)s[2] & 0x3F) << 6)
                   | ((unsigned char)s[3] & 0x3F);
        if (v < 0x10000 || v > 0x10FFFF) return -1;
        *cp = v; return 4;
    }
    return -1;
}
static inline int u_utf8_encode(uint32_t cp, char* out, size_t cap) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return -1;
    if (cp < 0x80)    { if (cap < 1) return -1; out[0] = (char)cp; return 1; }
    if (cp < 0x800)   { if (cap < 2) return -1;
        out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) { if (cap < 3) return -1;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    if (cap < 4) return -1;
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
/* Codepoint count, or -1 if the string is not valid UTF-8. */
static inline long u_utf8_length(const char* s, size_t n) {
    size_t i = 0; long count = 0; uint32_t cp;
    while (i < n) {
        int k = u_utf8_decode(s + i, n - i, &cp);
        if (k < 0) return -1;
        i += (size_t)k; count++;
    }
    return count;
}
static inline int u_utf8_valid(const char* s, size_t n) {
    return u_utf8_length(s, n) >= 0;
}
#endif /* U_ENCODING_H */
