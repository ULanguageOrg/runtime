/* u_bytes.h — Byte buffer type for U's Bytes[T]
 *
 * Header-only (static inline). UBytes is a length-prefixed byte buffer
 * used by Crypto, Encoding, Network, and IO bindings. All three core
 * functions (u_bytes_data, u_bytes_len, u_bytes_from) are used pervasively
 * across stdlib_bind.py.
 *
 * Layout: [uint32_t len][uint8_t data[len]]
 * The pointer returned by u_bytes_from points to the UBytes struct.
 * u_bytes_data returns &data[0], u_bytes_len returns len.
 */

#ifndef U_BYTES_H
#define U_BYTES_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ── UBytes: length-prefixed byte buffer ────────────────────────── */

typedef struct {
    uint32_t len;
    uint8_t  data[];   /* flexible array member */
} UBytes;

/* Return pointer to the raw byte data. */
static inline const uint8_t* u_bytes_data(const UBytes* b) {
    return b ? b->data : (const uint8_t*)"";
}

/* Return the byte length. */
static inline uint32_t u_bytes_len(const UBytes* b) {
    return b ? b->len : 0;
}

/* Allocate a new UBytes from a pointer and length. Caller owns the result. */
static inline UBytes* u_bytes_from(const uint8_t* ptr, size_t len) {
    UBytes* b = (UBytes*)malloc(sizeof(UBytes) + len);
    if (!b) return NULL;
    b->len = (uint32_t)len;
    if (ptr && len > 0) memcpy(b->data, ptr, len);
    return b;
}

/* Create UBytes from a C string (excluding null terminator). */
static inline UBytes* u_bytes_from_str(const char* s) {
    size_t len = s ? strlen(s) : 0;
    return u_bytes_from((const uint8_t*)s, len);
}

/* Convert UBytes to a null-terminated C string. Caller must free. */
static inline char* u_bytes_to_cstr(const UBytes* b) {
    uint32_t len = u_bytes_len(b);
    char* s = (char*)malloc(len + 1);
    if (!s) return NULL;
    if (len > 0) memcpy(s, u_bytes_data(b), len);
    s[len] = '\0';
    return s;
}

/* Duplicate a UBytes. */
static inline UBytes* u_bytes_dup(const UBytes* b) {
    if (!b) return u_bytes_from(NULL, 0);
    return u_bytes_from(b->data, b->len);
}

/* Compare two UBytes for equality. */
static inline int u_bytes_eq(const UBytes* a, const UBytes* b) {
    uint32_t la = u_bytes_len(a), lb = u_bytes_len(b);
    if (la != lb) return 0;
    return la == 0 || memcmp(u_bytes_data(a), u_bytes_data(b), la) == 0;
}

/* Concatenate two UBytes. */
static inline UBytes* u_bytes_concat(const UBytes* a, const UBytes* b) {
    uint32_t la = u_bytes_len(a), lb = u_bytes_len(b);
    UBytes* r = (UBytes*)malloc(sizeof(UBytes) + la + lb);
    if (!r) return NULL;
    r->len = la + lb;
    if (la > 0) memcpy(r->data, u_bytes_data(a), la);
    if (lb > 0) memcpy(r->data + la, u_bytes_data(b), lb);
    return r;
}

/* Slice a UBytes [start, start+len). */
static inline UBytes* u_bytes_slice(const UBytes* b, uint32_t start, uint32_t len) {
    uint32_t blen = u_bytes_len(b);
    if (start >= blen) return u_bytes_from(NULL, 0);
    if (start + len > blen) len = blen - start;
    return u_bytes_from(u_bytes_data(b) + start, len);
}

/* Free a UBytes (just free — it's a single allocation). */
static inline void u_bytes_free(UBytes* b) {
    free(b);
}

#endif /* U_BYTES_H */
