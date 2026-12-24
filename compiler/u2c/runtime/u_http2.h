/* u_http2.h — HTTP/2 framing (RFC 7540).
 *
 * HTTP/2 replaces HTTP/1.1's text with a binary frame layer so that many
 * requests share one connection. Every frame is a 9-byte header plus a payload:
 *
 *   3 bytes length | 1 type | 1 flags | 1 reserved bit + 31-bit stream id
 *
 * The stream id is what makes multiplexing work -- frames for different
 * requests interleave on the wire and are reassembled per stream. Stream 0 is
 * the connection itself (SETTINGS, PING, GOAWAY); requests use odd ids from the
 * client and even from the server.
 *
 * Headers are HPACK-compressed (u_hpack.h). Bodies are DATA frames.
 */
#ifndef U_HTTP2_H
#define U_HTTP2_H
#include "u_hpack.h"
#include <stdint.h>
#include <string.h>

#define U_H2_DATA          0x0
#define U_H2_HEADERS       0x1
#define U_H2_PRIORITY      0x2
#define U_H2_RST_STREAM    0x3
#define U_H2_SETTINGS      0x4
#define U_H2_PUSH_PROMISE  0x5
#define U_H2_PING          0x6
#define U_H2_GOAWAY        0x7
#define U_H2_WINDOW_UPDATE 0x8
#define U_H2_CONTINUATION  0x9

#define U_H2_FLAG_END_STREAM  0x01
#define U_H2_FLAG_END_HEADERS 0x04
#define U_H2_FLAG_PADDED      0x08
#define U_H2_FLAG_PRIORITY    0x20
#define U_H2_FLAG_ACK         0x01

/* Every HTTP/2 connection opens with this exact string. It is deliberately
   invalid HTTP/1.1 so a 1.1 server cannot misinterpret what follows. */
#define U_H2_PREFACE "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define U_H2_PREFACE_LEN 24

typedef struct {
    uint32_t length;      /* 24-bit */
    uint8_t  type;
    uint8_t  flags;
    uint32_t stream_id;   /* 31-bit; the high bit is reserved and MUST be ignored */
} UH2Frame;

static inline void u_h2_put_frame(uint8_t hdr[9], uint32_t len, uint8_t type,
                                  uint8_t flags, uint32_t stream) {
    hdr[0] = (uint8_t)((len >> 16) & 0xFF);
    hdr[1] = (uint8_t)((len >> 8) & 0xFF);
    hdr[2] = (uint8_t)(len & 0xFF);
    hdr[3] = type;
    hdr[4] = flags;
    hdr[5] = (uint8_t)((stream >> 24) & 0x7F);   /* clear the reserved bit */
    hdr[6] = (uint8_t)((stream >> 16) & 0xFF);
    hdr[7] = (uint8_t)((stream >> 8) & 0xFF);
    hdr[8] = (uint8_t)(stream & 0xFF);
}

static inline int u_h2_get_frame(const uint8_t* buf, size_t len, UH2Frame* f) {
    if (len < 9) return -1;
    f->length = ((uint32_t)buf[0] << 16) | ((uint32_t)buf[1] << 8) | buf[2];
    f->type = buf[3];
    f->flags = buf[4];
    /* the top bit is RESERVED: masking it rather than trusting it is required,
       and forgetting to is a classic interop bug */
    f->stream_id = (((uint32_t)buf[5] & 0x7F) << 24) | ((uint32_t)buf[6] << 16)
                 | ((uint32_t)buf[7] << 8) | buf[8];
    return 0;
}

/* SETTINGS is a sequence of 6-byte (id, value) pairs on stream 0. */
#define U_H2_SETTINGS_HEADER_TABLE_SIZE      0x1
#define U_H2_SETTINGS_ENABLE_PUSH            0x2
#define U_H2_SETTINGS_MAX_CONCURRENT_STREAMS 0x3
#define U_H2_SETTINGS_INITIAL_WINDOW_SIZE    0x4
#define U_H2_SETTINGS_MAX_FRAME_SIZE         0x5
#define U_H2_SETTINGS_MAX_HEADER_LIST_SIZE   0x6

static inline int u_h2_put_setting(uint8_t* out, size_t cap, size_t* used,
                                   uint16_t id, uint32_t value) {
    if (cap < 6) return -1;
    out[0] = (uint8_t)(id >> 8); out[1] = (uint8_t)id;
    out[2] = (uint8_t)(value >> 24); out[3] = (uint8_t)(value >> 16);
    out[4] = (uint8_t)(value >> 8);  out[5] = (uint8_t)value;
    *used = 6;
    return 0;
}
static inline int u_h2_get_setting(const uint8_t* in, size_t len, size_t* pos,
                                   uint16_t* id, uint32_t* value) {
    if (*pos + 6 > len) return -1;
    *id = (uint16_t)((in[*pos] << 8) | in[*pos + 1]);
    *value = ((uint32_t)in[*pos+2] << 24) | ((uint32_t)in[*pos+3] << 16)
           | ((uint32_t)in[*pos+4] << 8) | in[*pos+5];
    *pos += 6;
    return 0;
}

/* ── Error codes (RFC 7540 §7) ──────────────────────────────────── */

#define U_H2_NO_ERROR            0x0
#define U_H2_PROTOCOL_ERROR      0x1
#define U_H2_INTERNAL_ERROR      0x2
#define U_H2_FLOW_CONTROL_ERROR  0x3
#define U_H2_SETTINGS_TIMEOUT    0x4
#define U_H2_ERR_STREAM_CLOSED   0x5
#define U_H2_FRAME_SIZE_ERROR    0x6
#define U_H2_REFUSED_STREAM      0x7
#define U_H2_CANCEL              0x8
#define U_H2_COMPRESSION_ERROR   0x9
#define U_H2_CONNECT_ERROR       0xA
#define U_H2_ENHANCE_YOUR_CALM   0xB
#define U_H2_INADEQUATE_SECURITY 0xC
#define U_H2_HTTP_1_1_REQUIRED   0xD

/* ── Stream states (RFC 7540 §5.1) ──────────────────────────────── */

typedef enum {
    U_H2_STREAM_IDLE = 0,
    U_H2_STREAM_OPEN,
    U_H2_STREAM_RESERVED_LOCAL,
    U_H2_STREAM_RESERVED_REMOTE,
    U_H2_STREAM_HALF_CLOSED_LOCAL,
    U_H2_STREAM_HALF_CLOSED_REMOTE,
    U_H2_STREAM_CLOSED,
} UH2StreamState;

/* ── Per-stream state ───────────────────────────────────────────── */

#define U_H2_MAX_STREAMS         128
#define U_H2_HEADER_BUF          8192
#define U_H2_DATA_BUF            65536

/* ── Security limits ────────────────────────────────────────────────
 * These defend against the class of HTTP/2 DoS attacks that exploit
 * the protocol's multiplexing: Rapid Reset (CVE-2023-44487),
 * CONTINUATION flood (CVE-2024-27316), PING flood, and SETTINGS flood.
 */
#define U_H2_RST_RATE_LIMIT      100   /* max RST_STREAM frames per window */
#define U_H2_RST_RATE_WINDOW_S   10    /* rate-limit window in seconds */
#define U_H2_PING_RATE_LIMIT     20    /* max PINGs per window */
#define U_H2_PING_RATE_WINDOW_S  10
#define U_H2_MAX_CONTINUATION    4     /* max CONTINUATION frames per HEADERS */
#define U_H2_MAX_HEADER_LIST_DEFAULT (64 * 1024)  /* 64 KiB */
#define U_H2_MAX_EMPTY_FRAMES    20    /* max consecutive empty DATA/etc */

typedef struct {
    uint32_t       id;
    UH2StreamState state;
    int32_t        send_window;    /* flow control: bytes we can send */
    int32_t        recv_window;    /* flow control: bytes peer can send */
    int            weight;         /* priority weight 1-256 */
    uint32_t       dependency;     /* stream dependency */
    int            exclusive;      /* exclusive flag */

    /* Accumulated header block (may span HEADERS + CONTINUATION) */
    uint8_t        header_buf[U_H2_HEADER_BUF];
    size_t         header_len;
    int            headers_complete;

    /* Request metadata (decoded from headers) */
    char           method[16];
    char           path[1024];
    char           authority[256];
    char           scheme[8];

    int            in_use;
} UH2Stream;

/* ── Connection-level settings ──────────────────────────────────── */

typedef struct {
    uint32_t header_table_size;     /* default 4096 */
    int      enable_push;           /* default 1 (server), 0 (client) */
    uint32_t max_concurrent;        /* default 100 */
    uint32_t initial_window;        /* default 65535 */
    uint32_t max_frame_size;        /* default 16384, max 16777215 */
    uint32_t max_header_list_size;  /* default unlimited */
} UH2Settings;

static inline void u_h2_settings_default(UH2Settings* s) {
    s->header_table_size = 4096;
    s->enable_push = 1;
    s->max_concurrent = 100;
    s->initial_window = 65535;
    s->max_frame_size = 16384;
    s->max_header_list_size = U_H2_MAX_HEADER_LIST_DEFAULT; /* 64 KiB */
}

/* ── Connection state ───────────────────────────────────────────── */

typedef struct {
    UH2Settings  local_settings;   /* our settings */
    UH2Settings  peer_settings;    /* peer's settings */
    int          settings_acked;   /* 1 if peer acked our SETTINGS */

    /* Streams */
    UH2Stream    streams[U_H2_MAX_STREAMS];
    uint32_t     next_stream_id;   /* next server-initiated (even) stream */
    uint32_t     last_peer_stream; /* highest peer-initiated stream seen */
    int          active_streams;   /* count of non-idle, non-closed */

    /* Connection-level flow control */
    int32_t      send_window;      /* connection send window */
    int32_t      recv_window;      /* connection receive window */

    /* HPACK codec */
    UHpackTable  hpack_encode;
    UHpackTable  hpack_decode;

    /* GOAWAY tracking */
    int          goaway_sent;
    int          goaway_received;
    uint32_t     goaway_last_stream;
    uint32_t     goaway_error;

    /* Preface received? */
    int          preface_received;

    /* ── Rate-limiting counters (DoS protection) ─────────────────── */
    /* Rapid Reset (CVE-2023-44487): count RST_STREAM frames per window. */
    uint32_t     rst_count;
    time_t       rst_window_start;

    /* PING flood: count PING frames per window. */
    uint32_t     ping_count;
    time_t       ping_window_start;

    /* CONTINUATION flood (CVE-2024-27316): count per HEADERS sequence. */
    uint32_t     continuation_count;
    uint32_t     continuation_stream;  /* which stream is accumulating */

    /* Empty frame flood: consecutive frames with zero-length payload. */
    uint32_t     empty_frame_count;
} UH2Connection;

/* ── Connection initialization ──────────────────────────────────── */

static inline void u_h2_conn_init(UH2Connection* c) {
    memset(c, 0, sizeof(*c));
    u_h2_settings_default(&c->local_settings);
    u_h2_settings_default(&c->peer_settings);
    c->next_stream_id = 2;  /* server uses even IDs */
    c->send_window = 65535;
    c->recv_window = 65535;
    u_hpack_init(&c->hpack_encode, 4096);
    u_hpack_init(&c->hpack_decode, 4096);
}

/* ── Stream lookup / creation ───────────────────────────────────── */

static inline UH2Stream* u_h2_find_stream(UH2Connection* c, uint32_t id) {
    for (int i = 0; i < U_H2_MAX_STREAMS; i++) {
        if (c->streams[i].in_use && c->streams[i].id == id)
            return &c->streams[i];
    }
    return NULL;
}

static inline UH2Stream* u_h2_create_stream(UH2Connection* c, uint32_t id) {
    /* Check concurrent stream limit */
    if (c->active_streams >= (int)c->local_settings.max_concurrent)
        return NULL;

    for (int i = 0; i < U_H2_MAX_STREAMS; i++) {
        if (!c->streams[i].in_use) {
            UH2Stream* s = &c->streams[i];
            memset(s, 0, sizeof(*s));
            s->id = id;
            s->state = U_H2_STREAM_OPEN;
            s->send_window = (int32_t)c->peer_settings.initial_window;
            s->recv_window = (int32_t)c->local_settings.initial_window;
            s->weight = 16;  /* default weight */
            s->in_use = 1;
            c->active_streams++;
            if (id > c->last_peer_stream && (id & 1))  /* odd = client */
                c->last_peer_stream = id;
            return s;
        }
    }
    return NULL;
}

static inline void u_h2_close_stream(UH2Connection* c, UH2Stream* s) {
    if (s && s->in_use && s->state != U_H2_STREAM_CLOSED) {
        s->state = U_H2_STREAM_CLOSED;
        c->active_streams--;
    }
}

/* ── Apply a received SETTINGS frame ─────────────────────────────── */

static inline int u_h2_apply_settings(UH2Connection* c,
                                      const uint8_t* payload, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        uint16_t id;
        uint32_t value;
        if (u_h2_get_setting(payload, len, &pos, &id, &value) < 0) break;

        switch (id) {
            case U_H2_SETTINGS_HEADER_TABLE_SIZE:
                c->peer_settings.header_table_size = value;
                break;
            case U_H2_SETTINGS_ENABLE_PUSH:
                c->peer_settings.enable_push = (int)value;
                break;
            case U_H2_SETTINGS_MAX_CONCURRENT_STREAMS:
                c->peer_settings.max_concurrent = value;
                break;
            case U_H2_SETTINGS_INITIAL_WINDOW_SIZE:
                if (value > 0x7FFFFFFF) return U_H2_FLOW_CONTROL_ERROR;
                /* Adjust existing streams' send windows */
                {
                    int32_t delta = (int32_t)value -
                                    (int32_t)c->peer_settings.initial_window;
                    for (int i = 0; i < U_H2_MAX_STREAMS; i++) {
                        if (c->streams[i].in_use &&
                            c->streams[i].state != U_H2_STREAM_CLOSED)
                            c->streams[i].send_window += delta;
                    }
                }
                c->peer_settings.initial_window = value;
                break;
            case U_H2_SETTINGS_MAX_FRAME_SIZE:
                if (value < 16384 || value > 16777215)
                    return U_H2_PROTOCOL_ERROR;
                c->peer_settings.max_frame_size = value;
                break;
            case U_H2_SETTINGS_MAX_HEADER_LIST_SIZE:
                c->peer_settings.max_header_list_size = value;
                break;
            default:
                /* Unknown settings are ignored (RFC 7540 §6.5.2) */
                break;
        }
    }
    return U_H2_NO_ERROR;
}

/* ── Build SETTINGS ACK frame ────────────────────────────────────── */

static inline void u_h2_build_settings_ack(uint8_t out[9]) {
    u_h2_put_frame(out, 0, U_H2_SETTINGS, U_H2_FLAG_ACK, 0);
}

/* ── Build GOAWAY frame ──────────────────────────────────────────── */

static inline int u_h2_build_goaway(uint8_t* out, size_t cap,
                                    uint32_t last_stream, uint32_t error_code) {
    if (cap < 17) return -1;
    u_h2_put_frame(out, 8, U_H2_GOAWAY, 0, 0);
    out[9]  = (uint8_t)((last_stream >> 24) & 0x7F);
    out[10] = (uint8_t)((last_stream >> 16) & 0xFF);
    out[11] = (uint8_t)((last_stream >> 8) & 0xFF);
    out[12] = (uint8_t)(last_stream & 0xFF);
    out[13] = (uint8_t)((error_code >> 24) & 0xFF);
    out[14] = (uint8_t)((error_code >> 16) & 0xFF);
    out[15] = (uint8_t)((error_code >> 8) & 0xFF);
    out[16] = (uint8_t)(error_code & 0xFF);
    return 17;
}

/* ── Build RST_STREAM frame ──────────────────────────────────────── */

static inline int u_h2_build_rst_stream(uint8_t* out, size_t cap,
                                        uint32_t stream_id,
                                        uint32_t error_code) {
    if (cap < 13) return -1;
    u_h2_put_frame(out, 4, U_H2_RST_STREAM, 0, stream_id);
    out[9]  = (uint8_t)((error_code >> 24) & 0xFF);
    out[10] = (uint8_t)((error_code >> 16) & 0xFF);
    out[11] = (uint8_t)((error_code >> 8) & 0xFF);
    out[12] = (uint8_t)(error_code & 0xFF);
    return 13;
}

/* ── Build WINDOW_UPDATE frame ───────────────────────────────────── */

static inline int u_h2_build_window_update(uint8_t* out, size_t cap,
                                           uint32_t stream_id,
                                           uint32_t increment) {
    if (cap < 13 || increment == 0 || increment > 0x7FFFFFFF) return -1;
    u_h2_put_frame(out, 4, U_H2_WINDOW_UPDATE, 0, stream_id);
    out[9]  = (uint8_t)((increment >> 24) & 0x7F);
    out[10] = (uint8_t)((increment >> 16) & 0xFF);
    out[11] = (uint8_t)((increment >> 8) & 0xFF);
    out[12] = (uint8_t)(increment & 0xFF);
    return 13;
}

/* ── Build PING frame ────────────────────────────────────────────── */

static inline int u_h2_build_ping(uint8_t* out, size_t cap,
                                  const uint8_t opaque[8], int is_ack) {
    if (cap < 17) return -1;
    u_h2_put_frame(out, 8, U_H2_PING, is_ack ? U_H2_FLAG_ACK : 0, 0);
    memcpy(out + 9, opaque, 8);
    return 17;
}

/* ── Build our local SETTINGS payload ────────────────────────────── */

static inline int u_h2_build_settings(const UH2Settings* s,
                                      uint8_t* out, size_t cap) {
    size_t used = 0, total = 0;
    if (cap < 9 + 36) return -1;  /* up to 6 settings × 6 bytes + 9 header */

    uint8_t payload[36];
    u_h2_put_setting(payload + total, 6, &used,
                     U_H2_SETTINGS_MAX_CONCURRENT_STREAMS, s->max_concurrent);
    total += used;
    u_h2_put_setting(payload + total, 6, &used,
                     U_H2_SETTINGS_INITIAL_WINDOW_SIZE, s->initial_window);
    total += used;
    u_h2_put_setting(payload + total, 6, &used,
                     U_H2_SETTINGS_MAX_FRAME_SIZE, s->max_frame_size);
    total += used;
    if (s->max_header_list_size > 0) {
        u_h2_put_setting(payload + total, 6, &used,
                         U_H2_SETTINGS_MAX_HEADER_LIST_SIZE,
                         s->max_header_list_size);
        total += used;
    }

    u_h2_put_frame(out, (uint32_t)total, U_H2_SETTINGS, 0, 0);
    memcpy(out + 9, payload, total);
    return (int)(9 + total);
}

/* ── Preface validation ──────────────────────────────────────────── */

static inline int u_h2_check_preface(const uint8_t* buf, size_t len) {
    if (len < U_H2_PREFACE_LEN) return -1;
    return memcmp(buf, U_H2_PREFACE, U_H2_PREFACE_LEN) == 0 ? 0 : -1;
}

/* ── Frame validation ────────────────────────────────────────────── */

/*
 * Validate a received frame against security limits.
 * Returns U_H2_NO_ERROR if the frame is acceptable, or an error code
 * that should be sent in a GOAWAY if the connection is under attack.
 *
 * Call this for every received frame BEFORE processing it.
 */
static inline uint32_t u_h2_validate_frame(UH2Connection* c,
                                           const UH2Frame* f,
                                           time_t now) {
    /* Frame payload must not exceed the negotiated max frame size. */
    if (f->length > c->local_settings.max_frame_size)
        return U_H2_FRAME_SIZE_ERROR;

    /* Track empty frames — a flood of zero-length frames wastes CPU. */
    if (f->length == 0 && f->type == U_H2_DATA) {
        c->empty_frame_count++;
        if (c->empty_frame_count > U_H2_MAX_EMPTY_FRAMES)
            return U_H2_ENHANCE_YOUR_CALM;
    } else {
        c->empty_frame_count = 0;
    }

    /* ── Rapid Reset (CVE-2023-44487) ─────────────────────────────
     * An attacker opens streams and immediately RSTs them. Each open+RST
     * costs the client almost nothing but forces the server to allocate
     * and tear down state. Rate-limit RST_STREAM frames. */
    if (f->type == U_H2_RST_STREAM) {
        if (now - c->rst_window_start > U_H2_RST_RATE_WINDOW_S) {
            c->rst_count = 0;
            c->rst_window_start = now;
        }
        c->rst_count++;
        if (c->rst_count > U_H2_RST_RATE_LIMIT)
            return U_H2_ENHANCE_YOUR_CALM;
    }

    /* ── PING flood ──────────────────────────────────────────────── */
    if (f->type == U_H2_PING && !(f->flags & U_H2_FLAG_ACK)) {
        if (now - c->ping_window_start > U_H2_PING_RATE_WINDOW_S) {
            c->ping_count = 0;
            c->ping_window_start = now;
        }
        c->ping_count++;
        if (c->ping_count > U_H2_PING_RATE_LIMIT)
            return U_H2_ENHANCE_YOUR_CALM;
    }

    /* ── CONTINUATION flood (CVE-2024-27316) ─────────────────────
     * An attacker sends HEADERS without END_HEADERS and then an endless
     * stream of CONTINUATION frames, forcing the server to buffer header
     * data indefinitely. Cap the number of CONTINUATION frames. */
    if (f->type == U_H2_HEADERS) {
        c->continuation_count = 0;
        c->continuation_stream = f->stream_id;
        if (!(f->flags & U_H2_FLAG_END_HEADERS)) {
            /* Will need CONTINUATIONs — start counting. */
        }
    } else if (f->type == U_H2_CONTINUATION) {
        if (f->stream_id != c->continuation_stream)
            return U_H2_PROTOCOL_ERROR;
        c->continuation_count++;
        if (c->continuation_count > U_H2_MAX_CONTINUATION)
            return U_H2_ENHANCE_YOUR_CALM;
    }

    /* ── SETTINGS payload must be a multiple of 6 bytes ──────────── */
    if (f->type == U_H2_SETTINGS && !(f->flags & U_H2_FLAG_ACK)) {
        if (f->length % 6 != 0)
            return U_H2_FRAME_SIZE_ERROR;
    }

    /* ── SETTINGS ACK must have zero length ──────────────────────── */
    if (f->type == U_H2_SETTINGS && (f->flags & U_H2_FLAG_ACK)) {
        if (f->length != 0)
            return U_H2_FRAME_SIZE_ERROR;
    }

    /* ── PING must be exactly 8 bytes ────────────────────────────── */
    if (f->type == U_H2_PING && f->length != 8)
        return U_H2_FRAME_SIZE_ERROR;

    /* ── RST_STREAM must be exactly 4 bytes ──────────────────────── */
    if (f->type == U_H2_RST_STREAM && f->length != 4)
        return U_H2_FRAME_SIZE_ERROR;

    /* ── WINDOW_UPDATE must be exactly 4 bytes ───────────────────── */
    if (f->type == U_H2_WINDOW_UPDATE && f->length != 4)
        return U_H2_FRAME_SIZE_ERROR;

    /* ── PRIORITY must be exactly 5 bytes ────────────────────────── */
    if (f->type == U_H2_PRIORITY && f->length != 5)
        return U_H2_FRAME_SIZE_ERROR;

    return U_H2_NO_ERROR;
}

/* ── Connection cleanup ──────────────────────────────────────────── */

static inline void u_h2_conn_free(UH2Connection* c) {
    u_hpack_free(&c->hpack_encode);
    u_hpack_free(&c->hpack_decode);
    memset(c, 0, sizeof(*c));
}

#endif /* U_HTTP2_H */
