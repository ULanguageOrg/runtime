/*
 * u_websocket.h — RFC 6455 WebSocket protocol for the U webserver runtime
 *
 * Self-contained: includes its own SHA-1 and Base64 so there is no
 * dependency on OpenSSL.  All functions are static or static inline.
 *
 * Provides:
 *   - WebSocket upgrade handshake
 *   - Frame encode / decode (text, binary, ping, pong, close)
 *   - Per-connection accumulation buffer with DoS limits
 *   - Channel pub/sub and broadcast
 *   - Global client registry
 *   - Minimal Socket.IO / Engine.IO compatibility shim
 */

#ifndef U_WEBSOCKET_H
#define U_WEBSOCKET_H

/* Ensure strdup is declared on strict C11 builds */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <errno.h>
#include <time.h>

#ifdef __linux__
#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0x4000
#  endif
#else
#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0
#  endif
#endif

/* --------------------------------------------------------------------------
 * Tuning constants
 * ----------------------------------------------------------------------- */

#define U_WS_MAX_FRAME_SIZE   1048576   /* 1 MB  */
#define U_WS_MAX_BUFFER_SIZE  2097152   /* 2 MB  */
#define U_WS_MAX_CHANNELS     64
#define U_WS_MAX_CLIENTS      4096
#define U_WS_MAX_CLIENTS_PER_IP  64    /* per-IP connection limit */
#define U_WS_GUID             "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

/* --------------------------------------------------------------------------
 * Forward declarations
 * ----------------------------------------------------------------------- */

typedef struct UWebSocket       UWebSocket;
typedef struct UWsFrame         UWsFrame;
typedef struct UWsChannel       UWsChannel;
typedef struct UWsChannels      UWsChannels;
typedef struct UWsRegistry      UWsRegistry;

/* --------------------------------------------------------------------------
 * SHA-1 (FIPS 180-4, self-contained)
 * ----------------------------------------------------------------------- */

static inline uint32_t u_sha1_rotl(uint32_t v, int n)
{
    return (v << n) | (v >> (32 - n));
}

static void u_ws_sha1(const uint8_t *input, size_t input_len,
                       uint8_t output[20])
{
    uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89,
             h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;

    /* Pre-processing: pad to 64-byte blocks */
    size_t padded_len = ((input_len + 8) / 64 + 1) * 64;
    uint8_t *msg = (uint8_t *)calloc(1, padded_len);
    if (!msg) return;
    memcpy(msg, input, input_len);
    msg[input_len] = 0x80;

    /* Append original length in bits as big-endian 64-bit */
    uint64_t bits = (uint64_t)input_len * 8;
    for (int i = 0; i < 8; i++)
        msg[padded_len - 1 - i] = (uint8_t)(bits >> (i * 8));

    /* Process each 64-byte block */
    for (size_t offset = 0; offset < padded_len; offset += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)msg[offset + i*4 + 0] << 24)
                  | ((uint32_t)msg[offset + i*4 + 1] << 16)
                  | ((uint32_t)msg[offset + i*4 + 2] <<  8)
                  | ((uint32_t)msg[offset + i*4 + 3]);
        }
        for (int i = 16; i < 80; i++)
            w[i] = u_sha1_rotl(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);

        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if      (i < 20) { f = (b & c) | ((~b) & d);       k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else              { f = b ^ c ^ d;                   k = 0xCA62C1D6; }

            uint32_t temp = u_sha1_rotl(a, 5) + f + e + k + w[i];
            e = d; d = c; c = u_sha1_rotl(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    free(msg);

    /* Write digest as big-endian */
    uint32_t h[5] = { h0, h1, h2, h3, h4 };
    for (int i = 0; i < 5; i++) {
        output[i*4 + 0] = (uint8_t)(h[i] >> 24);
        output[i*4 + 1] = (uint8_t)(h[i] >> 16);
        output[i*4 + 2] = (uint8_t)(h[i] >>  8);
        output[i*4 + 3] = (uint8_t)(h[i]);
    }
}

/* --------------------------------------------------------------------------
 * Base64 encode (RFC 4648, self-contained)
 * ----------------------------------------------------------------------- */

static const char u_ws_b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* Returns a malloc'd null-terminated Base64 string.  Caller frees. */
static char *u_ws_base64_encode(const uint8_t *input, size_t input_len)
{
    size_t out_len = 4 * ((input_len + 2) / 3);
    char *out = (char *)malloc(out_len + 1);
    if (!out) return NULL;

    size_t j = 0;
    for (size_t i = 0; i < input_len; ) {
        uint32_t a = (i < input_len) ? input[i++] : 0;
        uint32_t b = (i < input_len) ? input[i++] : 0;
        uint32_t c = (i < input_len) ? input[i++] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;

        out[j++] = u_ws_b64_table[(triple >> 18) & 0x3F];
        out[j++] = u_ws_b64_table[(triple >> 12) & 0x3F];
        out[j++] = u_ws_b64_table[(triple >>  6) & 0x3F];
        out[j++] = u_ws_b64_table[triple         & 0x3F];
    }

    /* Pad */
    size_t mod = input_len % 3;
    if (mod == 1) { out[j - 1] = '='; out[j - 2] = '='; }
    else if (mod == 2) { out[j - 1] = '='; }

    out[j] = '\0';
    return out;
}

/* --------------------------------------------------------------------------
 * WebSocket opcodes
 * ----------------------------------------------------------------------- */

#define U_WS_OP_CONTINUATION 0x0
#define U_WS_OP_TEXT         0x1
#define U_WS_OP_BINARY       0x2
#define U_WS_OP_CLOSE        0x8
#define U_WS_OP_PING         0x9
#define U_WS_OP_PONG         0xA

/* --------------------------------------------------------------------------
 * WebSocket frame
 * ----------------------------------------------------------------------- */

struct UWsFrame {
    uint8_t  opcode;
    uint8_t  fin;
    uint8_t *payload;
    size_t   payload_len;
};

/* --------------------------------------------------------------------------
 * WebSocket connection state
 * ----------------------------------------------------------------------- */

enum UWsState {
    U_WS_OPEN    = 0,
    U_WS_CLOSING = 1,
    U_WS_CLOSED  = 2
};

typedef void (*UWsOnMessage)(UWebSocket *ws, const char *data,
                              int len, int opcode);
typedef void (*UWsOnClose)(UWebSocket *ws);

struct UWebSocket {
    int             fd;
    enum UWsState   state;

    /* Accumulation buffer for partial reads */
    uint8_t        *buffer;
    size_t          buf_len;
    size_t          buf_cap;

    /* Callbacks */
    UWsOnMessage    on_message;
    UWsOnClose      on_close;
    void           *user_data;

    /* Channel subscriptions (names, null-terminated list) */
    char           *channels[U_WS_MAX_CHANNELS];
    int             channel_count;

    /* Socket.IO session id */
    char            sid[32];
};

/* --------------------------------------------------------------------------
 * Frame decode — returns 1 complete, 0 need-more, -1 error
 *
 * On success *consumed is set to the number of bytes the frame occupied
 * in the buffer.  frame->payload points into the buffer (unmasked in
 * place) and is valid until the next decode call or buffer compaction.
 * ----------------------------------------------------------------------- */

static int u_ws_decode_frame(const uint8_t *buf, size_t buf_len,
                              UWsFrame *frame, size_t *consumed)
{
    if (buf_len < 2) return 0;

    frame->fin    = (buf[0] >> 7) & 1;
    frame->opcode = buf[0] & 0x0F;

    int masked      = (buf[1] >> 7) & 1;
    uint64_t length = buf[1] & 0x7F;
    size_t header   = 2;

    if (length == 126) {
        if (buf_len < 4) return 0;
        length = ((uint64_t)buf[2] << 8) | (uint64_t)buf[3];
        header = 4;
    } else if (length == 127) {
        if (buf_len < 10) return 0;
        length = 0;
        for (int i = 0; i < 8; i++)
            length = (length << 8) | (uint64_t)buf[2 + i];
        header = 10;
        /* High bit must be zero per RFC 6455 */
        if (length & ((uint64_t)1 << 63)) return -1;
    }

    if (length > U_WS_MAX_FRAME_SIZE) return -1;

    size_t mask_len = masked ? 4 : 0;
    size_t total    = header + mask_len + (size_t)length;
    if (buf_len < total) return 0;

    const uint8_t *mask_key = buf + header;
    uint8_t *payload = (uint8_t *)buf + header + mask_len;

    /* Unmask in place */
    if (masked) {
        for (size_t i = 0; i < (size_t)length; i++)
            payload[i] ^= mask_key[i & 3];
    }

    frame->payload     = payload;
    frame->payload_len = (size_t)length;
    *consumed          = total;
    return 1;
}

/* --------------------------------------------------------------------------
 * Frame encode (server->client, no mask)
 *
 * *out_buf is set to a malloc'd buffer; caller frees.
 * Returns 0 on success, -1 on allocation failure.
 * ----------------------------------------------------------------------- */

static int u_ws_encode_frame(uint8_t opcode, const uint8_t *payload,
                              size_t payload_len,
                              uint8_t **out_buf, size_t *out_len)
{
    size_t header;
    if      (payload_len <= 125)   header = 2;
    else if (payload_len <= 65535) header = 4;
    else                           header = 10;

    *out_len = header + payload_len;
    *out_buf = (uint8_t *)malloc(*out_len);
    if (!*out_buf) return -1;

    (*out_buf)[0] = 0x80 | (opcode & 0x0F);  /* FIN=1 */

    if (payload_len <= 125) {
        (*out_buf)[1] = (uint8_t)payload_len;
    } else if (payload_len <= 65535) {
        (*out_buf)[1] = 126;
        (*out_buf)[2] = (uint8_t)(payload_len >> 8);
        (*out_buf)[3] = (uint8_t)(payload_len);
    } else {
        (*out_buf)[1] = 127;
        for (int i = 0; i < 8; i++)
            (*out_buf)[2 + i] = (uint8_t)(payload_len >> ((7 - i) * 8));
    }

    if (payload_len > 0)
        memcpy(*out_buf + header, payload, payload_len);

    return 0;
}

/* --------------------------------------------------------------------------
 * Low-level send helper — writes the full buffer, retries on EINTR
 * ----------------------------------------------------------------------- */

static int u_ws_raw_send(int fd, const uint8_t *data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/* --------------------------------------------------------------------------
 * Send helpers
 * ----------------------------------------------------------------------- */

static int u_ws_send_frame(UWebSocket *ws, uint8_t opcode,
                            const uint8_t *payload, size_t payload_len)
{
    if (!ws || ws->state != U_WS_OPEN) return -1;

    uint8_t *buf = NULL;
    size_t   len = 0;
    if (u_ws_encode_frame(opcode, payload, payload_len, &buf, &len) != 0)
        return -1;

    int rc = u_ws_raw_send(ws->fd, buf, len);
    free(buf);
    return rc;
}

static int u_ws_send_text(UWebSocket *ws, const char *data, size_t len)
{
    return u_ws_send_frame(ws, U_WS_OP_TEXT, (const uint8_t *)data, len);
}

static int u_ws_send_binary(UWebSocket *ws, const uint8_t *data, size_t len)
{
    return u_ws_send_frame(ws, U_WS_OP_BINARY, data, len);
}

static int u_ws_send_ping(UWebSocket *ws)
{
    return u_ws_send_frame(ws, U_WS_OP_PING, NULL, 0);
}

static int u_ws_send_pong(UWebSocket *ws, const uint8_t *data, size_t len)
{
    return u_ws_send_frame(ws, U_WS_OP_PONG, data, len);
}

static int u_ws_send_close(UWebSocket *ws, uint16_t code,
                            const char *reason)
{
    if (!ws || ws->state == U_WS_CLOSED) return -1;

    uint8_t payload[125];
    size_t  plen = 0;

    payload[0] = (uint8_t)(code >> 8);
    payload[1] = (uint8_t)(code);
    plen = 2;

    if (reason) {
        size_t rlen = strlen(reason);
        if (rlen > sizeof(payload) - 2)
            rlen = sizeof(payload) - 2;
        memcpy(payload + 2, reason, rlen);
        plen += rlen;
    }

    ws->state = U_WS_CLOSING;
    return u_ws_send_frame(ws, U_WS_OP_CLOSE, payload, plen);
}

/* --------------------------------------------------------------------------
 * Client registry — global table of every connected WebSocket
 * ----------------------------------------------------------------------- */

struct UWsRegistry {
    UWebSocket *clients[U_WS_MAX_CLIENTS];
    int         count;
};

static UWsRegistry u_ws_registry_g = { .count = 0 };

static int u_ws_registry_add(UWebSocket *ws)
{
    if (u_ws_registry_g.count >= U_WS_MAX_CLIENTS) return -1;
    u_ws_registry_g.clients[u_ws_registry_g.count++] = ws;
    return 0;
}

static void u_ws_registry_remove(UWebSocket *ws)
{
    for (int i = 0; i < u_ws_registry_g.count; i++) {
        if (u_ws_registry_g.clients[i] == ws) {
            u_ws_registry_g.clients[i] =
                u_ws_registry_g.clients[--u_ws_registry_g.count];
            return;
        }
    }
}

/* --------------------------------------------------------------------------
 * Channel pub/sub
 * ----------------------------------------------------------------------- */

#define U_WS_CHAN_NAME_MAX  128
#define U_WS_CHAN_MAX_SUBS  1024

struct UWsChannel {
    char        name[U_WS_CHAN_NAME_MAX];
    UWebSocket *subs[U_WS_CHAN_MAX_SUBS];
    int         sub_count;
};

struct UWsChannels {
    UWsChannel  channels[U_WS_MAX_CHANNELS];
    int         count;
};

static UWsChannels u_ws_channels_g = { .count = 0 };

static UWsChannel *u_ws_channel_find(const char *name)
{
    for (int i = 0; i < u_ws_channels_g.count; i++) {
        if (strcmp(u_ws_channels_g.channels[i].name, name) == 0)
            return &u_ws_channels_g.channels[i];
    }
    return NULL;
}

static UWsChannel *u_ws_channel_get_or_create(const char *name)
{
    UWsChannel *ch = u_ws_channel_find(name);
    if (ch) return ch;
    if (u_ws_channels_g.count >= U_WS_MAX_CHANNELS) return NULL;

    ch = &u_ws_channels_g.channels[u_ws_channels_g.count++];
    memset(ch, 0, sizeof(*ch));
    snprintf(ch->name, sizeof(ch->name), "%s", name);
    return ch;
}

static int u_ws_subscribe(UWebSocket *ws, const char *channel)
{
    if (!ws || !channel) return -1;

    UWsChannel *ch = u_ws_channel_get_or_create(channel);
    if (!ch) return -1;

    /* Already subscribed? */
    for (int i = 0; i < ch->sub_count; i++)
        if (ch->subs[i] == ws) return 0;

    if (ch->sub_count >= U_WS_CHAN_MAX_SUBS) return -1;
    ch->subs[ch->sub_count++] = ws;

    /* Track on the socket side */
    if (ws->channel_count < U_WS_MAX_CHANNELS) {
        ws->channels[ws->channel_count] = strdup(channel);
        if (ws->channels[ws->channel_count])
            ws->channel_count++;
    }
    return 0;
}

static void u_ws_unsubscribe(UWebSocket *ws, const char *channel)
{
    if (!ws || !channel) return;

    UWsChannel *ch = u_ws_channel_find(channel);
    if (!ch) return;

    for (int i = 0; i < ch->sub_count; i++) {
        if (ch->subs[i] == ws) {
            ch->subs[i] = ch->subs[--ch->sub_count];
            break;
        }
    }

    /* Remove from socket's channel list */
    for (int i = 0; i < ws->channel_count; i++) {
        if (ws->channels[i] && strcmp(ws->channels[i], channel) == 0) {
            free(ws->channels[i]);
            ws->channels[i] = ws->channels[--ws->channel_count];
            ws->channels[ws->channel_count] = NULL;
            break;
        }
    }
}

static void u_ws_unsubscribe_all(UWebSocket *ws)
{
    while (ws->channel_count > 0) {
        char *name = ws->channels[0];
        if (name) u_ws_unsubscribe(ws, name);
        else ws->channel_count--;  /* defensive: skip NULL */
    }
}

static int u_ws_broadcast(const char *channel, const char *data, size_t len)
{
    UWsChannel *ch = u_ws_channel_find(channel);
    if (!ch) return -1;

    for (int i = 0; i < ch->sub_count; i++)
        u_ws_send_text(ch->subs[i], data, len);

    return 0;
}

static int u_ws_broadcast_all(const char *data, size_t len)
{
    for (int i = 0; i < u_ws_registry_g.count; i++)
        u_ws_send_text(u_ws_registry_g.clients[i], data, len);
    return 0;
}

/* --------------------------------------------------------------------------
 * Disconnect — clean close, remove from everywhere
 * ----------------------------------------------------------------------- */

static void u_ws_disconnect(UWebSocket *ws)
{
    if (!ws) return;

    if (ws->state == U_WS_OPEN)
        u_ws_send_close(ws, 1000, "normal closure");

    ws->state = U_WS_CLOSED;

    if (ws->on_close)
        ws->on_close(ws);

    u_ws_unsubscribe_all(ws);
    u_ws_registry_remove(ws);

    if (ws->fd >= 0) {
        close(ws->fd);
        ws->fd = -1;
    }

    free(ws->buffer);
    ws->buffer  = NULL;
    ws->buf_len = 0;
    ws->buf_cap = 0;

    free(ws);
}

/* --------------------------------------------------------------------------
 * Receive / event-loop integration
 *
 * Call u_ws_on_data(ws) whenever poll/epoll reports the fd is readable.
 * It reads from the fd, appends to the accumulation buffer, decodes
 * complete frames, and dispatches callbacks.
 * ----------------------------------------------------------------------- */

static void u_ws_on_data(UWebSocket *ws)
{
    if (!ws || ws->state == U_WS_CLOSED) return;

    /* Grow buffer if needed */
    if (ws->buf_len + 4096 > ws->buf_cap) {
        size_t new_cap = ws->buf_cap ? ws->buf_cap * 2 : 8192;
        if (new_cap > U_WS_MAX_BUFFER_SIZE) new_cap = U_WS_MAX_BUFFER_SIZE;
        if (ws->buf_len + 4096 > new_cap) {
            /* Buffer overflow — disconnect */
            u_ws_disconnect(ws);
            return;
        }
        uint8_t *nb = (uint8_t *)realloc(ws->buffer, new_cap);
        if (!nb) { u_ws_disconnect(ws); return; }
        ws->buffer  = nb;
        ws->buf_cap = new_cap;
    }

    ssize_t n = recv(ws->fd, ws->buffer + ws->buf_len,
                     ws->buf_cap - ws->buf_len, 0);
    if (n <= 0) {
        /* EOF or error */
        u_ws_disconnect(ws);
        return;
    }
    ws->buf_len += (size_t)n;

    /* Decode as many complete frames as possible */
    while (ws->buf_len > 0) {
        UWsFrame frame;
        size_t   consumed = 0;
        int rc = u_ws_decode_frame(ws->buffer, ws->buf_len,
                                    &frame, &consumed);
        if (rc == 0) break;       /* need more data */
        if (rc < 0) {             /* protocol error */
            u_ws_disconnect(ws);
            return;
        }

        /* Dispatch by opcode */
        switch (frame.opcode) {
        case U_WS_OP_TEXT:
        case U_WS_OP_BINARY:
            if (ws->on_message) {
                ws->on_message(ws, (const char *)frame.payload,
                               (int)frame.payload_len, frame.opcode);
            }
            break;

        case U_WS_OP_PING:
            /* Auto-pong with same payload */
            u_ws_send_pong(ws, frame.payload, frame.payload_len);
            break;

        case U_WS_OP_PONG:
            /* Solicited pong — nothing to do */
            break;

        case U_WS_OP_CLOSE:
            if (ws->state == U_WS_OPEN) {
                /* Echo the close back, then disconnect */
                u_ws_send_frame(ws, U_WS_OP_CLOSE,
                                frame.payload, frame.payload_len);
            }
            u_ws_disconnect(ws);
            return;

        default:
            break;
        }

        /* Compact the buffer */
        if (consumed < ws->buf_len) {
            memmove(ws->buffer, ws->buffer + consumed,
                    ws->buf_len - consumed);
        }
        ws->buf_len -= consumed;
    }
}

/* --------------------------------------------------------------------------
 * Header parsing helpers (for the upgrade handshake)
 * ----------------------------------------------------------------------- */

/* Case-insensitive header value lookup.  Returns pointer into `headers`
 * (just past ": ") or NULL.  `vlen` receives the value length. */
static const char *u_ws_find_header(const char *headers, size_t hlen,
                                     const char *name, size_t *vlen)
{
    size_t nlen = strlen(name);
    const char *p = headers;
    const char *end = headers + hlen;

    while (p < end) {
        const char *eol = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;

        size_t line_len = (size_t)(eol - p);
        /* Trim trailing \r */
        size_t trim = line_len;
        if (trim > 0 && p[trim - 1] == '\r') trim--;

        if (trim > nlen + 1 && p[nlen] == ':') {
            /* Case-insensitive name compare */
            int match = 1;
            for (size_t i = 0; i < nlen; i++) {
                char a = p[i], b = name[i];
                if (a >= 'A' && a <= 'Z') a += 32;
                if (b >= 'A' && b <= 'Z') b += 32;
                if (a != b) { match = 0; break; }
            }
            if (match) {
                const char *val = p + nlen + 1;
                while (val < p + trim && *val == ' ') val++;
                *vlen = (size_t)((p + trim) - val);
                return val;
            }
        }

        p = eol + 1;
    }
    return NULL;
}

/* Case-insensitive substring check */
static int u_ws_header_contains(const char *val, size_t vlen,
                                 const char *needle)
{
    size_t nlen = strlen(needle);
    if (vlen < nlen) return 0;

    for (size_t i = 0; i <= vlen - nlen; i++) {
        int match = 1;
        for (size_t j = 0; j < nlen; j++) {
            char a = val[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) { match = 0; break; }
        }
        if (match) return 1;
    }
    return 0;
}

/* --------------------------------------------------------------------------
 * WebSocket upgrade handshake
 *
 * `headers` is the raw HTTP request (the full header block including the
 * request line, terminated by \r\n\r\n).  `hlen` is its length.
 *
 * On success, sends a 101 response on `fd` and returns a heap-allocated
 * UWebSocket* with the fd set and state OPEN.  On failure returns NULL.
 * ----------------------------------------------------------------------- */

static UWebSocket *u_ws_upgrade(int fd, const char *headers, size_t hlen)
{
    /* Check Upgrade: websocket */
    size_t vlen = 0;
    const char *upgrade = u_ws_find_header(headers, hlen, "Upgrade", &vlen);
    if (!upgrade || !u_ws_header_contains(upgrade, vlen, "websocket"))
        return NULL;

    /* Check Connection: Upgrade */
    const char *conn = u_ws_find_header(headers, hlen, "Connection", &vlen);
    if (!conn || !u_ws_header_contains(conn, vlen, "upgrade"))
        return NULL;

    /* Check Sec-WebSocket-Version: 13 */
    const char *ver = u_ws_find_header(headers, hlen,
                                        "Sec-WebSocket-Version", &vlen);
    if (!ver || vlen < 2 || ver[0] != '1' || ver[1] != '3')
        return NULL;

    /* Get Sec-WebSocket-Key */
    const char *key = u_ws_find_header(headers, hlen,
                                        "Sec-WebSocket-Key", &vlen);
    if (!key || vlen == 0 || vlen > 128)
        return NULL;

    /* Compute accept: base64(sha1(key + GUID)) */
    size_t guid_len = strlen(U_WS_GUID);
    size_t cat_len  = vlen + guid_len;
    char *cat = (char *)malloc(cat_len + 1);
    if (!cat) return NULL;
    memcpy(cat, key, vlen);
    memcpy(cat + vlen, U_WS_GUID, guid_len);
    cat[cat_len] = '\0';

    uint8_t sha[20];
    u_ws_sha1((const uint8_t *)cat, cat_len, sha);
    free(cat);

    char *accept = u_ws_base64_encode(sha, 20);
    if (!accept) return NULL;

    /* Send 101 Switching Protocols */
    char resp[512];
    int rlen = snprintf(resp, sizeof(resp),
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n"
        "\r\n", accept);
    free(accept);

    if (rlen <= 0 || (size_t)rlen >= sizeof(resp)) return NULL;
    if (u_ws_raw_send(fd, (const uint8_t *)resp, (size_t)rlen) != 0)
        return NULL;

    /* Allocate the connection object */
    UWebSocket *ws = (UWebSocket *)calloc(1, sizeof(UWebSocket));
    if (!ws) return NULL;

    ws->fd      = fd;
    ws->state   = U_WS_OPEN;
    ws->buf_cap = 8192;
    ws->buffer  = (uint8_t *)malloc(ws->buf_cap);
    if (!ws->buffer) { free(ws); return NULL; }
    ws->buf_len = 0;

    /* Generate a session id for Socket.IO compat.
     * Use /dev/urandom for unpredictability — time+pointer is guessable. */
    {
        uint8_t rnd[12];
        FILE *urand = fopen("/dev/urandom", "rb");
        if (urand) {
            size_t got = fread(rnd, 1, sizeof(rnd), urand);
            fclose(urand);
            if (got == sizeof(rnd)) {
                snprintf(ws->sid, sizeof(ws->sid),
                         "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
                         rnd[0],rnd[1],rnd[2],rnd[3],rnd[4],rnd[5],
                         rnd[6],rnd[7],rnd[8],rnd[9],rnd[10],rnd[11]);
            } else {
                snprintf(ws->sid, sizeof(ws->sid), "u%08x%08x",
                         (unsigned)time(NULL), (unsigned)(uintptr_t)ws);
            }
        } else {
            snprintf(ws->sid, sizeof(ws->sid), "u%08x%08x",
                     (unsigned)time(NULL), (unsigned)(uintptr_t)ws);
        }
    }

    u_ws_registry_add(ws);
    return ws;
}

/*
 * u_ws_upgrade_check_origin — upgrade with Origin header validation.
 *
 * `allowed_origins` is a NULL-terminated array of allowed origin strings
 * (e.g. {"https://example.com", "https://app.example.com", NULL}).
 * If NULL, any origin is accepted (same as u_ws_upgrade).
 *
 * Returns NULL if the Origin doesn't match any allowed origin, sending
 * a 403 Forbidden response.
 */
static UWebSocket *u_ws_upgrade_check_origin(int fd, const char *headers,
                                              size_t hlen,
                                              const char **allowed_origins)
{
    if (allowed_origins) {
        size_t vlen = 0;
        const char *origin = u_ws_find_header(headers, hlen, "Origin", &vlen);
        if (!origin || vlen == 0) {
            /* No Origin header — reject to prevent CSRF */
            const char *resp = "HTTP/1.1 403 Forbidden\r\n"
                               "Content-Length: 0\r\n\r\n";
            u_ws_raw_send(fd, (const uint8_t *)resp, strlen(resp));
            return NULL;
        }

        int matched = 0;
        for (int i = 0; allowed_origins[i]; i++) {
            size_t olen = strlen(allowed_origins[i]);
            if (vlen == olen && memcmp(origin, allowed_origins[i], olen) == 0) {
                matched = 1;
                break;
            }
        }
        if (!matched) {
            const char *resp = "HTTP/1.1 403 Forbidden\r\n"
                               "Content-Length: 0\r\n\r\n";
            u_ws_raw_send(fd, (const uint8_t *)resp, strlen(resp));
            return NULL;
        }
    }

    return u_ws_upgrade(fd, headers, hlen);
}

/* --------------------------------------------------------------------------
 * Socket.IO / Engine.IO compatibility shim
 *
 * Engine.IO packet types (single-char prefix):
 *   0 = open, 1 = close, 2 = ping, 3 = pong, 4 = message
 *
 * Socket.IO packet types (second char after Engine.IO '4'):
 *   0 = CONNECT, 2 = EVENT, 3 = ACK
 *
 * This shim is intentionally minimal — just enough so a Socket.IO 4.x
 * client can connect and exchange EVENT messages.
 * ----------------------------------------------------------------------- */

/* Check whether a request path starts with /socket.io/ */
static int u_ws_is_socketio_path(const char *headers, size_t hlen)
{
    /* Find the request line */
    const char *space = (const char *)memchr(headers, ' ',
                                             hlen > 256 ? 256 : hlen);
    if (!space) return 0;
    space++; /* skip past method */
    return (strncmp(space, "/socket.io/", 11) == 0);
}

/* Send the Engine.IO OPEN packet immediately after upgrade */
static int u_ws_socketio_open(UWebSocket *ws)
{
    char pkt[256];
    int plen = snprintf(pkt, sizeof(pkt),
        "0{\"sid\":\"%s\","
        "\"upgrades\":[],"
        "\"pingInterval\":25000,"
        "\"pingTimeout\":20000}",
        ws->sid);
    if (plen <= 0) return -1;
    return u_ws_send_text(ws, pkt, (size_t)plen);
}

/* Send a Socket.IO CONNECT ack for namespace "/" */
static int u_ws_socketio_connect_ack(UWebSocket *ws)
{
    char pkt[128];
    int plen = snprintf(pkt, sizeof(pkt),
        "40{\"sid\":\"%s\"}", ws->sid);
    if (plen <= 0) return -1;
    return u_ws_send_text(ws, pkt, (size_t)plen);
}

/*
 * u_ws_socketio_handle — process an incoming text frame through the
 * Engine.IO / Socket.IO protocol layer.
 *
 * Returns 1 if the frame was consumed as a Socket.IO control frame
 * (ping/pong/connect), 0 if it is a Socket.IO EVENT that the
 * application should handle (the payload is the JSON array after "42").
 *
 * If event_data and event_len are non-NULL and the return is 0, they
 * are set to point into `data` at the event payload.
 */
static int u_ws_socketio_handle(UWebSocket *ws,
                                 const char *data, int len,
                                 const char **event_data, int *event_len)
{
    if (len < 1) return 1;

    switch (data[0]) {
    case '2':
        /* Engine.IO PING -> respond with PONG */
        u_ws_send_text(ws, "3", 1);
        return 1;

    case '3':
        /* Engine.IO PONG — nothing to do */
        return 1;

    case '4':
        /* Socket.IO message */
        if (len < 2) return 1;

        if (data[1] == '0') {
            /* CONNECT request — send ack */
            u_ws_socketio_connect_ack(ws);
            return 1;
        }

        if (data[1] == '2') {
            /* EVENT — pass JSON payload to application */
            if (event_data) *event_data = data + 2;
            if (event_len)  *event_len  = len - 2;
            return 0;
        }

        /* Other Socket.IO types (ACK, etc.) — ignore */
        return 1;

    default:
        return 1;
    }
}

/* Wrap an outgoing event name + args array as a Socket.IO EVENT frame.
 * `json_payload` should be a JSON array, e.g. ["chat","hello"].
 * Returns 0 on success. */
static int u_ws_socketio_emit(UWebSocket *ws,
                               const char *json_payload, size_t len)
{
    /* Prefix: Engine.IO message (4) + Socket.IO EVENT (2) */
    size_t total = 2 + len;
    char *buf = (char *)malloc(total);
    if (!buf) return -1;
    buf[0] = '4';
    buf[1] = '2';
    memcpy(buf + 2, json_payload, len);
    int rc = u_ws_send_text(ws, buf, total);
    free(buf);
    return rc;
}

#endif /* U_WEBSOCKET_H */
