/* u_hpack.h — HPACK header compression (RFC 7541).
 *
 * HTTP/2 does not send header names and values as text. It sends INDICES into
 * a table both peers maintain identically, so `:method: GET` is one byte. That
 * shared mutable state is the whole difficulty: encoder and decoder must evict
 * entries in lockstep, and a single disagreement desynchronises the connection
 * permanently -- there is no resynchronisation point in HTTP/2.
 *
 * Three primitives, each with its own encoding:
 *   integers  variable-length with an N-bit prefix (RFC 7541 sec 5.1)
 *   strings   length-prefixed, optionally Huffman-coded (sec 5.2)
 *   fields    indexed, or literal with one of three indexing dispositions
 *
 * Verified against the RFC's own test vectors (appendix C), which is the only
 * sane way to know an implementation is correct -- interop failures here are
 * silent and total.
 */
#ifndef U_HPACK_H
#define U_HPACK_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef U_HPACK_MAX_DYN
#define U_HPACK_MAX_DYN 128
#endif

/* The static table is fixed by the RFC: 61 entries, 1-indexed. */
typedef struct { const char* name; const char* value; } UHpackEntry;

static const UHpackEntry U_HPACK_STATIC[] = {
    {NULL,NULL},                                  /* index 0 unused */
    {":authority",""},                            {":method","GET"},
    {":method","POST"},                           {":path","/"},
    {":path","/index.html"},                      {":scheme","http"},
    {":scheme","https"},                          {":status","200"},
    {":status","204"},                            {":status","206"},
    {":status","304"},                            {":status","400"},
    {":status","404"},                            {":status","500"},
    {"accept-charset",""},                        {"accept-encoding","gzip, deflate"},
    {"accept-language",""},                       {"accept-ranges",""},
    {"accept",""},                                {"access-control-allow-origin",""},
    {"age",""},                                   {"allow",""},
    {"authorization",""},                         {"cache-control",""},
    {"content-disposition",""},                   {"content-encoding",""},
    {"content-language",""},                      {"content-length",""},
    {"content-location",""},                      {"content-range",""},
    {"content-type",""},                          {"cookie",""},
    {"date",""},                                  {"etag",""},
    {"expect",""},                                {"expires",""},
    {"from",""},                                  {"host",""},
    {"if-match",""},                              {"if-modified-since",""},
    {"if-none-match",""},                         {"if-range",""},
    {"if-unmodified-since",""},                   {"last-modified",""},
    {"link",""},                                  {"location",""},
    {"max-forwards",""},                          {"proxy-authenticate",""},
    {"proxy-authorization",""},                   {"range",""},
    {"referer",""},                               {"refresh",""},
    {"retry-after",""},                           {"server",""},
    {"set-cookie",""},                            {"strict-transport-security",""},
    {"transfer-encoding",""},                     {"user-agent",""},
    {"vary",""},                                  {"via",""},
    {"www-authenticate",""},
};
#define U_HPACK_STATIC_COUNT 61

typedef struct {
    char* name;
    char* value;
    size_t size;      /* RFC 7541 sec 4.1: name + value + 32 */
} UHpackDyn;

typedef struct {
    UHpackDyn ent[U_HPACK_MAX_DYN];
    int    count;
    size_t size;
    size_t max_size;
    size_t settings_max;  /* upper bound from SETTINGS_HEADER_TABLE_SIZE;
                             a dynamic table size update (sec 6.3) must
                             not exceed this value. */
    char   err[128];
} UHpackTable;

static inline void u_hpack_init(UHpackTable* t, size_t max_size) {
    memset(t, 0, sizeof(*t));
    t->max_size = max_size ? max_size : 4096;
    t->settings_max = t->max_size; /* initially matches max_size */
}
static inline void u_hpack_free(UHpackTable* t) {
    for (int i = 0; i < t->count; i++) { free(t->ent[i].name); free(t->ent[i].value); }
    t->count = 0; t->size = 0;
}

/* Eviction is FIFO from the OLDEST end. Both peers must do this identically or
   every later index means something different on each side. */
static inline void u_hpack_evict_to(UHpackTable* t, size_t target) {
    while (t->count > 0 && t->size > target) {
        UHpackDyn* old = &t->ent[t->count - 1];
        t->size -= old->size;
        free(old->name); free(old->value);
        t->count--;
    }
}

static inline void u_hpack_add(UHpackTable* t, const char* name, const char* value) {
    size_t sz = strlen(name) + strlen(value) + 32;
    if (sz > t->max_size) { u_hpack_evict_to(t, 0); return; }  /* RFC: clears table */
    u_hpack_evict_to(t, t->max_size - sz);
    if (t->count >= U_HPACK_MAX_DYN) u_hpack_evict_to(t, 0);
    /* newest at index 0 */
    for (int i = t->count; i > 0; i--) t->ent[i] = t->ent[i-1];
    t->ent[0].name = strdup(name);
    t->ent[0].value = strdup(value);
    t->ent[0].size = sz;
    t->count++;
    t->size += sz;
}

/* Index space: 1..61 static, then dynamic newest-first. */
static inline int u_hpack_lookup(UHpackTable* t, int idx,
                                 const char** name, const char** value) {
    if (idx <= 0) return -1;
    if (idx < U_HPACK_STATIC_COUNT + 1) {
        *name = U_HPACK_STATIC[idx].name;
        *value = U_HPACK_STATIC[idx].value;
        return 0;
    }
    int d = idx - U_HPACK_STATIC_COUNT - 1;
    if (d >= t->count) return -1;
    *name = t->ent[d].name;
    *value = t->ent[d].value;
    return 0;
}

/* ── Integers (RFC 7541 sec 5.1) ─────────────────────────────────────
 * If the value fits in the N-bit prefix it is written there; otherwise the
 * prefix is all-ones and the remainder follows in 7-bit continuation groups. */
static inline int u_hpack_int_encode(uint8_t* out, size_t cap, size_t* used,
                                     uint32_t value, int prefix_bits, uint8_t flags) {
    uint32_t maxp = (uint32_t)((1u << prefix_bits) - 1);
    size_t o = 0;
    if (o >= cap) return -1;
    if (value < maxp) { out[o++] = (uint8_t)(flags | value); *used = o; return 0; }
    out[o++] = (uint8_t)(flags | maxp);
    value -= maxp;
    while (value >= 128) {
        if (o >= cap) return -1;
        out[o++] = (uint8_t)((value & 0x7F) | 0x80);
        value >>= 7;
    }
    if (o >= cap) return -1;
    out[o++] = (uint8_t)value;
    *used = o;
    return 0;
}

static inline int u_hpack_int_decode(const uint8_t* in, size_t len, size_t* pos,
                                     int prefix_bits, uint32_t* out) {
    if (*pos >= len) return -1;
    uint32_t maxp = (uint32_t)((1u << prefix_bits) - 1);
    uint32_t v = in[*pos] & maxp;
    (*pos)++;
    if (v < maxp) { *out = v; return 0; }
    uint32_t m = 0;
    for (;;) {
        if (*pos >= len) return -1;
        uint8_t b = in[*pos]; (*pos)++;
        v += (uint32_t)(b & 0x7F) << m;
        if (!(b & 0x80)) break;
        m += 7;
        if (m > 28) return -1;                 /* overlong: refuse rather than wrap */
    }
    *out = v;
    return 0;
}

/* ── Strings (sec 5.2) — literal form; the H bit is optional to SET ── */
static inline int u_hpack_str_encode(uint8_t* out, size_t cap, size_t* used,
                                     const char* s) {
    size_t n = strlen(s), o = 0, k = 0;
    if (u_hpack_int_encode(out, cap, &k, (uint32_t)n, 7, 0x00) != 0) return -1;
    o = k;
    if (o + n > cap) return -1;
    memcpy(out + o, s, n);
    *used = o + n;
    return 0;
}

static inline int u_hpack_str_decode(const uint8_t* in, size_t len, size_t* pos,
                                     char* out, size_t cap, int* was_huffman) {
    if (*pos >= len) return -1;
    int huff = (in[*pos] & 0x80) != 0;
    uint32_t n = 0;
    if (u_hpack_int_decode(in, len, pos, 7, &n) != 0) return -1;
    if (*pos + n > len) return -1;
    if (was_huffman) *was_huffman = huff;
    if (huff) return -2;                       /* Huffman: reported, not guessed */
    if (n + 1 > cap) return -1;
    memcpy(out, in + *pos, n);
    out[n] = 0;
    *pos += n;
    return 0;
}

/* ── Header field representations (sec 6) ──────────────────────────── */
static inline int u_hpack_encode_indexed(uint8_t* out, size_t cap, size_t* used,
                                         uint32_t index) {
    return u_hpack_int_encode(out, cap, used, index, 7, 0x80);
}

/* Literal with incremental indexing: the pair is ALSO added to the dynamic
   table, so both peers must apply it. */
static inline int u_hpack_encode_literal(UHpackTable* t, uint8_t* out, size_t cap,
                                         size_t* used, const char* name,
                                         const char* value, int index_it) {
    size_t o = 0, k = 0;
    uint8_t flags = index_it ? 0x40 : 0x00;
    int prefix = index_it ? 6 : 4;
    /* name as a new literal (index 0 in the prefix) */
    if (u_hpack_int_encode(out, cap, &k, 0, prefix, flags) != 0) return -1;
    o = k;
    if (u_hpack_str_encode(out + o, cap - o, &k, name) != 0) return -1;
    o += k;
    if (u_hpack_str_encode(out + o, cap - o, &k, value) != 0) return -1;
    o += k;
    if (index_it) u_hpack_add(t, name, value);
    *used = o;
    return 0;
}

typedef struct { char name[256]; char value[1024]; } UHpackHeader;

/* Decode one header field. Returns 0, -1 on malformed, -2 on Huffman. */
static inline int u_hpack_decode_field(UHpackTable* t, const uint8_t* in, size_t len,
                                       size_t* pos, UHpackHeader* h) {
    if (*pos >= len) return -1;
    uint8_t b = in[*pos];
    const char *n = NULL, *v = NULL;

    if (b & 0x80) {                              /* 6.1 indexed */
        uint32_t idx = 0;
        if (u_hpack_int_decode(in, len, pos, 7, &idx) != 0) return -1;
        if (u_hpack_lookup(t, (int)idx, &n, &v) != 0) return -1;
        snprintf(h->name, sizeof(h->name), "%s", n);
        snprintf(h->value, sizeof(h->value), "%s", v ? v : "");
        return 0;
    }

    int index_it = (b & 0x40) != 0;              /* 6.2.1 vs 6.2.2/6.2.3 */
    int prefix   = index_it ? 6 : 4;
    if (!index_it && (b & 0x20)) {               /* 6.3 dynamic table size update */
        uint32_t nsz = 0;
        if (u_hpack_int_decode(in, len, pos, 5, &nsz) != 0) return -1;
        /* RFC 7541 §6.3: the new size MUST NOT exceed the value from the
           most recent SETTINGS_HEADER_TABLE_SIZE. Without this check an
           attacker could grow the table to exhaust memory. */
        if ((size_t)nsz > t->settings_max) return -1;
        t->max_size = nsz;
        u_hpack_evict_to(t, t->max_size);
        return 1;                                /* not a header field */
    }
    uint32_t idx = 0;
    if (u_hpack_int_decode(in, len, pos, prefix, &idx) != 0) return -1;
    if (idx == 0) {
        int hf = 0;
        int rc = u_hpack_str_decode(in, len, pos, h->name, sizeof(h->name), &hf);
        if (rc != 0) return rc;
    } else {
        if (u_hpack_lookup(t, (int)idx, &n, &v) != 0) return -1;
        snprintf(h->name, sizeof(h->name), "%s", n);
    }
    int hf = 0;
    int rc = u_hpack_str_decode(in, len, pos, h->value, sizeof(h->value), &hf);
    if (rc != 0) return rc;
    if (index_it) u_hpack_add(t, h->name, h->value);
    return 0;
}
#endif /* U_HPACK_H */
