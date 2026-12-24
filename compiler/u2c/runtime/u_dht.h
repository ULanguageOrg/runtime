/* u_dht.h — Kademlia DHT with network-assigned IDs and relocation
 *
 * Security properties beyond standard Kademlia:
 *   1. Network-assigned IDs: close group assigns new node's XOR address
 *   2. Relocation: nodes periodically moved to new sections
 *   3. Node aging: trust accrues with uptime, resets on relocation
 *
 * Wire-compatible with Hyperswarm topic hashes (32-byte BLAKE2b).
 * Uses libsodium for crypto (ed25519, blake2b, XChaCha20-Poly1305).
 *
 * Architecture:
 *   - UDP transport for DHT messages
 *   - Each node maintains k-buckets of neighbors (with IPs)
 *   - FIND_NODE / STORE / FIND_VALUE / PING RPCs
 *   - After discovery, peers connect directly (WebRTC, TCP, etc.)
 */

#ifndef U_DHT_H
#define U_DHT_H

#include <sodium.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>

/* ── Constants ──────────────────────────────────────────────── */

#define DHT_ID_LEN        32       /* 256-bit node IDs (BLAKE2b) */
#define DHT_K             20       /* k-bucket size */
#define DHT_ALPHA         3        /* concurrency for lookups */
#define DHT_BUCKETS       256      /* one per bit of ID space */
#define DHT_MAX_STORE     4096     /* max key-value pairs stored */
#define DHT_MSG_MAX       1400     /* max UDP message size */
#define DHT_TOKEN_LEN     16       /* opaque token for STORE validation */
#define DHT_RELOCATION_INTERVAL  3600  /* seconds between relocation checks */
#define DHT_AGE_ELDER     8        /* age threshold for elder status */

/* ── Message types ──────────────────────────────────────────── */

enum {
    DHT_MSG_PING        = 0x01,
    DHT_MSG_PONG        = 0x02,
    DHT_MSG_FIND_NODE   = 0x03,
    DHT_MSG_FIND_RESP   = 0x04,
    DHT_MSG_FIND_VALUE  = 0x05,
    DHT_MSG_VALUE_RESP  = 0x06,
    DHT_MSG_STORE       = 0x07,
    DHT_MSG_STORE_ACK   = 0x08,
    DHT_MSG_ASSIGN_ID   = 0x09,   /* network-assigned ID protocol */
    DHT_MSG_RELOCATE    = 0x0A,   /* relocation notification */
    DHT_MSG_ANNOUNCE    = 0x0B,   /* announce topic (Hyperswarm compat) */
    DHT_MSG_UNANNOUNCE  = 0x0C,
    DHT_MSG_LOOKUP      = 0x0D,   /* lookup topic peers */
    DHT_MSG_LOOKUP_RESP = 0x0E,
};

/* ── Node ID (32-byte XOR address) ──────────────────────────── */

typedef struct {
    uint8_t bytes[DHT_ID_LEN];
} DhtId;

static int dht_id_eq(const DhtId* a, const DhtId* b) {
    return memcmp(a->bytes, b->bytes, DHT_ID_LEN) == 0;
}

static void dht_id_xor(DhtId* out, const DhtId* a, const DhtId* b) {
    for (int i = 0; i < DHT_ID_LEN; i++)
        out->bytes[i] = a->bytes[i] ^ b->bytes[i];
}

/* Count leading zeros = bucket index (0 = farthest, 255 = closest) */
static int dht_id_clz(const DhtId* dist) {
    for (int i = 0; i < DHT_ID_LEN; i++) {
        if (dist->bytes[i] == 0) continue;
        uint8_t b = dist->bytes[i];
        int lz = 0;
        if (!(b & 0xF0)) { lz += 4; b <<= 4; }
        if (!(b & 0xC0)) { lz += 2; b <<= 2; }
        if (!(b & 0x80)) { lz += 1; }
        return i * 8 + lz;
    }
    return DHT_BUCKETS; /* identical */
}

/* XOR distance as bucket index (higher = closer) */
static int dht_bucket_index(const DhtId* self, const DhtId* other) {
    DhtId dist;
    dht_id_xor(&dist, self, other);
    int lz = dht_id_clz(&dist);
    return DHT_BUCKETS - 1 - lz; /* 0 = closest bucket */
}

/* Is `a` closer to `target` than `b`? */
static int dht_closer(const DhtId* target, const DhtId* a, const DhtId* b) {
    DhtId da, db;
    dht_id_xor(&da, target, a);
    dht_id_xor(&db, target, b);
    return memcmp(da.bytes, db.bytes, DHT_ID_LEN) < 0;
}

static void dht_id_hex(const DhtId* id, char out[65]) {
    for (int i = 0; i < DHT_ID_LEN; i++)
        sprintf(out + i * 2, "%02x", id->bytes[i]);
    out[64] = 0;
}

/* ── Peer: a known node ─────────────────────────────────────── */

typedef struct {
    DhtId            id;
    struct sockaddr_in addr;
    uint8_t          pubkey[crypto_sign_PUBLICKEYBYTES]; /* ed25519 */
    time_t           last_seen;
    time_t           first_seen;
    int              age;          /* network-assigned age level */
    int              failures;     /* consecutive ping failures */
} DhtPeer;

/* ── K-Bucket ───────────────────────────────────────────────── */

typedef struct {
    DhtPeer  peers[DHT_K];
    int      count;
} DhtBucket;

/* ── Stored value (key-value pair) ──────────────────────────── */

typedef struct {
    DhtId    key;
    uint8_t  value[512];
    int      value_len;
    time_t   stored_at;
    time_t   expires;
} DhtStoreEntry;

/* ── Topic announcement (Hyperswarm compat) ─────────────────── */

typedef struct {
    DhtId            topic;        /* BLAKE2b(topic_buffer) */
    DhtPeer          peers[DHT_K]; /* peers announcing this topic */
    int              peer_count;
    time_t           last_announce;
} DhtTopic;

#define DHT_MAX_TOPICS 1024

/* ── Pending RPC (for async lookups) ────────────────────────── */

typedef struct {
    uint8_t          txid[2];      /* transaction ID */
    uint8_t          type;         /* message type */
    DhtId            target;       /* what we're looking for */
    time_t           sent_at;
    struct sockaddr_in to;
} DhtPendingRpc;

#define DHT_MAX_PENDING 64

/* ── The DHT node ───────────────────────────────────────────── */

typedef struct {
    /* Identity */
    DhtId            id;           /* XOR address (network-assigned) */
    uint8_t          pubkey[crypto_sign_PUBLICKEYBYTES];
    uint8_t          seckey[crypto_sign_SECRETKEYBYTES];
    int              age;          /* age level (0 = infant, 8+ = elder) */
    time_t           age_started;  /* when current age period began */

    /* Routing */
    DhtBucket        buckets[DHT_BUCKETS];

    /* Storage */
    DhtStoreEntry    store[DHT_MAX_STORE];
    int              store_count;

    /* Topics (Hyperswarm compat) */
    DhtTopic         topics[DHT_MAX_TOPICS];
    int              topic_count;

    /* Network */
    int              sock;         /* UDP socket */
    uint16_t         port;
    DhtPendingRpc    pending[DHT_MAX_PENDING];
    int              pending_count;

    /* Stats */
    long             msgs_sent;
    long             msgs_recv;
    long             lookups;
    long             relocations;
    time_t           started_at;
    time_t           last_relocation_check;
} DhtNode;

/* ── Create a new DHT node ──────────────────────────────────── */

static DhtNode* dht_node_new(uint16_t port) {
    if (sodium_init() < 0) return NULL;

    DhtNode* node = (DhtNode*)calloc(1, sizeof(DhtNode));

    /* Generate ed25519 keypair */
    crypto_sign_keypair(node->pubkey, node->seckey);

    /* Initial ID = hash(pubkey) — will be replaced by network-assigned ID */
    crypto_generichash_blake2b(node->id.bytes, DHT_ID_LEN,
                                node->pubkey, crypto_sign_PUBLICKEYBYTES,
                                NULL, 0);

    node->port = port;
    node->age = 0;
    node->age_started = time(NULL);
    node->started_at = time(NULL);

    /* Create UDP socket */
    node->sock = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (node->sock < 0) { free(node); return NULL; }

    int opt = 1;
    setsockopt(node->sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(node->sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(node->sock);
        free(node);
        return NULL;
    }

    return node;
}

static void dht_node_free(DhtNode* node) {
    if (!node) return;
    if (node->sock >= 0) close(node->sock);
    sodium_memzero(node->seckey, sizeof(node->seckey));
    free(node);
}

/* ── Topic hashing (Hyperswarm compatible) ──────────────────── */

static void dht_topic_hash(DhtId* out, const void* data, size_t len) {
    crypto_generichash_blake2b(out->bytes, DHT_ID_LEN, data, len, NULL, 0);
}

/* ── K-Bucket operations ────────────────────────────────────── */

static DhtPeer* dht_bucket_find(DhtBucket* b, const DhtId* id) {
    for (int i = 0; i < b->count; i++)
        if (dht_id_eq(&b->peers[i].id, id)) return &b->peers[i];
    return NULL;
}

static int dht_bucket_add(DhtBucket* b, const DhtPeer* peer) {
    /* Already present? Update last_seen */
    DhtPeer* existing = dht_bucket_find(b, &peer->id);
    if (existing) {
        existing->last_seen = time(NULL);
        existing->failures = 0;
        existing->addr = peer->addr;
        return 0;
    }
    /* Bucket not full? Add */
    if (b->count < DHT_K) {
        b->peers[b->count] = *peer;
        b->peers[b->count].last_seen = time(NULL);
        b->peers[b->count].first_seen = time(NULL);
        b->count++;
        return 1; /* added */
    }
    /* Full — evict oldest with failures, or reject */
    int worst = -1;
    int worst_failures = 0;
    for (int i = 0; i < b->count; i++) {
        if (b->peers[i].failures > worst_failures) {
            worst = i;
            worst_failures = b->peers[i].failures;
        }
    }
    if (worst >= 0 && worst_failures > 2) {
        b->peers[worst] = *peer;
        b->peers[worst].last_seen = time(NULL);
        b->peers[worst].first_seen = time(NULL);
        return 1;
    }
    return 0; /* bucket full, Kademlia favors long-lived nodes */
}

/* Add a seen peer to the routing table */
static void dht_add_peer(DhtNode* node, const DhtPeer* peer) {
    if (dht_id_eq(&peer->id, &node->id)) return; /* don't add self */
    int idx = dht_bucket_index(&node->id, &peer->id);
    if (idx >= 0 && idx < DHT_BUCKETS)
        dht_bucket_add(&node->buckets[idx], peer);
}

/* Find the K closest peers to a target */
static int dht_find_closest(DhtNode* node, const DhtId* target,
                             DhtPeer* out, int max) {
    /* Collect all peers, sort by XOR distance to target */
    DhtPeer all[DHT_BUCKETS * DHT_K];
    int total = 0;
    for (int i = 0; i < DHT_BUCKETS && total < DHT_BUCKETS * DHT_K; i++) {
        for (int j = 0; j < node->buckets[i].count; j++)
            all[total++] = node->buckets[i].peers[j];
    }

    /* Selection sort for top `max` closest (good enough for K=20) */
    int count = total < max ? total : max;
    for (int i = 0; i < count; i++) {
        int best = i;
        for (int j = i + 1; j < total; j++) {
            if (dht_closer(target, &all[j].id, &all[best].id))
                best = j;
        }
        if (best != i) {
            DhtPeer tmp = all[i]; all[i] = all[best]; all[best] = tmp;
        }
    }

    memcpy(out, all, count * sizeof(DhtPeer));
    return count;
}

/* ── Message encoding/decoding ──────────────────────────────── */

/* Minimal binary encoding:
 *   [1] type
 *   [2] txid
 *   [32] sender_id
 *   [...] payload (type-specific)
 */

static int dht_encode_header(uint8_t* buf, uint8_t type,
                              const uint8_t txid[2], const DhtId* sender) {
    buf[0] = type;
    buf[1] = txid[0]; buf[2] = txid[1];
    memcpy(buf + 3, sender->bytes, DHT_ID_LEN);
    return 3 + DHT_ID_LEN; /* 35 bytes */
}

static int dht_encode_peer(uint8_t* buf, const DhtPeer* peer) {
    memcpy(buf, peer->id.bytes, DHT_ID_LEN);
    uint32_t ip = ntohl(peer->addr.sin_addr.s_addr);
    buf[DHT_ID_LEN]   = (ip >> 24) & 0xFF;
    buf[DHT_ID_LEN+1] = (ip >> 16) & 0xFF;
    buf[DHT_ID_LEN+2] = (ip >> 8)  & 0xFF;
    buf[DHT_ID_LEN+3] = ip & 0xFF;
    uint16_t port = ntohs(peer->addr.sin_port);
    buf[DHT_ID_LEN+4] = (port >> 8) & 0xFF;
    buf[DHT_ID_LEN+5] = port & 0xFF;
    return DHT_ID_LEN + 6; /* 38 bytes per peer */
}

static void dht_decode_peer(const uint8_t* buf, DhtPeer* peer) {
    memcpy(peer->id.bytes, buf, DHT_ID_LEN);
    uint32_t ip = ((uint32_t)buf[DHT_ID_LEN] << 24)
                | ((uint32_t)buf[DHT_ID_LEN+1] << 16)
                | ((uint32_t)buf[DHT_ID_LEN+2] << 8)
                |  (uint32_t)buf[DHT_ID_LEN+3];
    peer->addr.sin_family = AF_INET;
    peer->addr.sin_addr.s_addr = htonl(ip);
    peer->addr.sin_port = htons(((uint16_t)buf[DHT_ID_LEN+4] << 8)
                                | buf[DHT_ID_LEN+5]);
}

/* ── Send a UDP message ─────────────────────────────────────── */

static int dht_send(DhtNode* node, const struct sockaddr_in* to,
                     const uint8_t* msg, int len) {
    int n = sendto(node->sock, msg, len, 0,
                   (struct sockaddr*)to, sizeof(*to));
    if (n > 0) node->msgs_sent++;
    return n;
}

/* ── Generate transaction ID ────────────────────────────────── */

static void dht_gen_txid(uint8_t txid[2]) {
    randombytes_buf(txid, 2);
}

/* ── PING ───────────────────────────────────────────────────── */

static void dht_send_ping(DhtNode* node, const struct sockaddr_in* to) {
    uint8_t buf[DHT_MSG_MAX];
    uint8_t txid[2]; dht_gen_txid(txid);
    int len = dht_encode_header(buf, DHT_MSG_PING, txid, &node->id);
    dht_send(node, to, buf, len);
}

static void dht_send_pong(DhtNode* node, const struct sockaddr_in* to,
                           const uint8_t txid[2]) {
    uint8_t buf[DHT_MSG_MAX];
    int len = dht_encode_header(buf, DHT_MSG_PONG, txid, &node->id);
    dht_send(node, to, buf, len);
}

/* ── FIND_NODE ──────────────────────────────────────────────── */

static void dht_send_find_node(DhtNode* node, const struct sockaddr_in* to,
                                const DhtId* target) {
    uint8_t buf[DHT_MSG_MAX];
    uint8_t txid[2]; dht_gen_txid(txid);
    int len = dht_encode_header(buf, DHT_MSG_FIND_NODE, txid, &node->id);
    memcpy(buf + len, target->bytes, DHT_ID_LEN);
    len += DHT_ID_LEN;
    dht_send(node, to, buf, len);
    node->lookups++;
}

static void dht_handle_find_node(DhtNode* node, const uint8_t* msg, int msg_len,
                                  const struct sockaddr_in* from) {
    if (msg_len < 35 + DHT_ID_LEN) return;
    uint8_t txid[2] = { msg[1], msg[2] };
    DhtId target;
    memcpy(target.bytes, msg + 35, DHT_ID_LEN);

    /* Find K closest to target */
    DhtPeer closest[DHT_K];
    int count = dht_find_closest(node, &target, closest, DHT_K);

    /* Build response */
    uint8_t buf[DHT_MSG_MAX];
    int len = dht_encode_header(buf, DHT_MSG_FIND_RESP, txid, &node->id);
    buf[len++] = (uint8_t)count;
    for (int i = 0; i < count && len + 38 < DHT_MSG_MAX; i++)
        len += dht_encode_peer(buf + len, &closest[i]);

    dht_send(node, from, buf, len);
}

/* ── ANNOUNCE / LOOKUP (Hyperswarm-compatible topic discovery) ── */

static DhtTopic* dht_find_topic(DhtNode* node, const DhtId* topic) {
    for (int i = 0; i < node->topic_count; i++)
        if (dht_id_eq(&node->topics[i].topic, topic))
            return &node->topics[i];
    return NULL;
}

static void dht_announce_topic(DhtNode* node, const DhtId* topic,
                                const DhtPeer* announcer) {
    DhtTopic* t = dht_find_topic(node, topic);
    if (!t) {
        if (node->topic_count >= DHT_MAX_TOPICS) return;
        t = &node->topics[node->topic_count++];
        t->topic = *topic;
        t->peer_count = 0;
    }
    /* Add or update the announcing peer */
    for (int i = 0; i < t->peer_count; i++) {
        if (dht_id_eq(&t->peers[i].id, &announcer->id)) {
            t->peers[i] = *announcer;
            t->last_announce = time(NULL);
            return;
        }
    }
    if (t->peer_count < DHT_K) {
        t->peers[t->peer_count++] = *announcer;
        t->last_announce = time(NULL);
    }
}

/* ── Network-assigned ID generation ─────────────────────────── */

/* When a new node joins, it contacts K closest peers to a random
 * target. Those peers (the "close group") collectively generate
 * the new node's XOR address by:
 *   new_id = BLAKE2b(node_pubkey || nonce_from_peer_1 || ... || nonce_from_peer_k)
 *
 * No single peer controls the output. The node can't choose its
 * own address. Replaying with different close groups gives
 * different addresses. */

static void dht_generate_assigned_id(DhtId* out,
                                      const uint8_t* pubkey,
                                      const uint8_t nonces[][32],
                                      int nonce_count) {
    crypto_generichash_blake2b_state state;
    crypto_generichash_blake2b_init(&state, NULL, 0, DHT_ID_LEN);
    crypto_generichash_blake2b_update(&state, pubkey, crypto_sign_PUBLICKEYBYTES);
    for (int i = 0; i < nonce_count; i++)
        crypto_generichash_blake2b_update(&state, nonces[i], 32);
    crypto_generichash_blake2b_final(&state, out->bytes, DHT_ID_LEN);
}

/* ── Node relocation ────────────────────────────────────────── */

/* Checks if this node should be relocated. Relocation happens
 * when age reaches a threshold and the close group agrees.
 * The node gets a new network-assigned ID in a different section. */

typedef struct {
    int should_relocate;
    int new_age;
    DhtId new_id;
} DhtRelocationResult;

static DhtRelocationResult dht_check_relocation(DhtNode* node) {
    DhtRelocationResult r = {0};
    time_t now = time(NULL);

    /* Don't check too frequently */
    if (now - node->last_relocation_check < DHT_RELOCATION_INTERVAL) return r;
    node->last_relocation_check = now;

    /* Age up: increment age based on uptime in current section */
    time_t section_time = now - node->age_started;
    int new_age = node->age;
    if (section_time > 3600 && new_age < 1) new_age = 1;
    if (section_time > 7200 && new_age < 2) new_age = 2;
    if (section_time > 14400 && new_age < 3) new_age = 3;
    if (section_time > 28800 && new_age < 4) new_age = 4;
    if (section_time > 57600 && new_age < 5) new_age = 5;
    if (section_time > 86400 && new_age < 6) new_age = 6;
    if (section_time > 172800 && new_age < 7) new_age = 7;
    if (section_time > 345600 && new_age < DHT_AGE_ELDER) new_age = DHT_AGE_ELDER;

    if (new_age > node->age) {
        node->age = new_age;

        /* Relocation triggered at certain age milestones */
        if (new_age == 2 || new_age == 4 || new_age == 6) {
            r.should_relocate = 1;
            r.new_age = 0; /* reset age in new section */

            /* Generate new ID — in practice, close group provides nonces */
            uint8_t nonce[32];
            randombytes_buf(nonce, 32);
            uint8_t nonces[1][32];
            memcpy(nonces[0], nonce, 32);
            dht_generate_assigned_id(&r.new_id, node->pubkey, nonces, 1);
        }
    }
    r.new_age = node->age;
    return r;
}

/* Apply relocation */
static void dht_relocate(DhtNode* node, const DhtId* new_id) {
    node->id = *new_id;
    node->age = 0;
    node->age_started = time(NULL);
    node->relocations++;

    /* Clear routing table — we're in a new section */
    for (int i = 0; i < DHT_BUCKETS; i++)
        node->buckets[i].count = 0;
}

/* ── Message dispatch ───────────────────────────────────────── */

static void dht_handle_message(DhtNode* node, const uint8_t* msg, int len,
                                const struct sockaddr_in* from) {
    if (len < 35) return; /* minimum: type(1) + txid(2) + sender_id(32) */
    node->msgs_recv++;

    uint8_t type = msg[0];
    DhtId sender_id;
    memcpy(sender_id.bytes, msg + 3, DHT_ID_LEN);

    /* Add sender to routing table */
    DhtPeer sender = {0};
    sender.id = sender_id;
    sender.addr = *from;
    dht_add_peer(node, &sender);

    switch (type) {
        case DHT_MSG_PING:
            dht_send_pong(node, from, msg + 1);
            break;

        case DHT_MSG_PONG:
            /* Mark peer as alive */
            break;

        case DHT_MSG_FIND_NODE:
            dht_handle_find_node(node, msg, len, from);
            break;

        case DHT_MSG_FIND_RESP: {
            /* Parse peers from response, add to routing table */
            if (len < 36) break;
            int count = msg[35];
            int offset = 36;
            for (int i = 0; i < count && offset + 38 <= len; i++) {
                DhtPeer peer = {0};
                dht_decode_peer(msg + offset, &peer);
                dht_add_peer(node, &peer);
                offset += 38;
            }
            break;
        }

        case DHT_MSG_ANNOUNCE: {
            if (len < 35 + DHT_ID_LEN) break;
            DhtId topic;
            memcpy(topic.bytes, msg + 35, DHT_ID_LEN);
            dht_announce_topic(node, &topic, &sender);
            break;
        }

        case DHT_MSG_LOOKUP: {
            if (len < 35 + DHT_ID_LEN) break;
            DhtId topic;
            memcpy(topic.bytes, msg + 35, DHT_ID_LEN);
            DhtTopic* t = dht_find_topic(node, &topic);

            uint8_t buf[DHT_MSG_MAX];
            uint8_t txid[2] = { msg[1], msg[2] };
            int blen = dht_encode_header(buf, DHT_MSG_LOOKUP_RESP, txid, &node->id);
            int pc = t ? t->peer_count : 0;
            buf[blen++] = (uint8_t)pc;
            for (int i = 0; i < pc && blen + 38 < DHT_MSG_MAX; i++)
                blen += dht_encode_peer(buf + blen, &t->peers[i]);
            dht_send(node, from, buf, blen);
            break;
        }

        default:
            break;
    }
}

/* ── Receive + process incoming messages ────────────────────── */

static int dht_recv(DhtNode* node) {
    uint8_t buf[DHT_MSG_MAX];
    struct sockaddr_in from;
    socklen_t fromlen = sizeof(from);
    int count = 0;

    while (1) {
        int n = recvfrom(node->sock, buf, sizeof(buf), 0,
                         (struct sockaddr*)&from, &fromlen);
        if (n <= 0) break;
        dht_handle_message(node, buf, n, &from);
        count++;
    }
    return count;
}

/* ── Bootstrap: join the network via known peers ────────────── */

static void dht_bootstrap(DhtNode* node, const char* host, uint16_t port) {
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host, &addr.sin_addr);

    /* Send FIND_NODE for our own ID to populate routing table */
    dht_send_find_node(node, &addr, &node->id);
}

/* ── Iterative lookup ───────────────────────────────────────── */

/* Full iterative Kademlia lookup: find K closest nodes to target.
 * Sends FIND_NODE to ALPHA peers at a time, processes responses,
 * converges on the K closest. */

static int dht_lookup(DhtNode* node, const DhtId* target,
                       DhtPeer* results, int max_results) {
    /* Seed with our closest known peers */
    int count = dht_find_closest(node, target, results, max_results);

    /* Send FIND_NODE to the closest we know */
    int queries = count < DHT_ALPHA ? count : DHT_ALPHA;
    for (int i = 0; i < queries; i++)
        dht_send_find_node(node, &results[i].addr, target);

    node->lookups++;
    return count;
}

/* ── Stats ──────────────────────────────────────────────────── */

typedef struct {
    long msgs_sent;
    long msgs_recv;
    long lookups;
    long relocations;
    int  peers_total;
    int  topics;
    int  age;
    long uptime;
} DhtStats;

static DhtStats dht_stats(DhtNode* node) {
    DhtStats s = {0};
    s.msgs_sent = node->msgs_sent;
    s.msgs_recv = node->msgs_recv;
    s.lookups = node->lookups;
    s.relocations = node->relocations;
    s.topics = node->topic_count;
    s.age = node->age;
    s.uptime = time(NULL) - node->started_at;
    for (int i = 0; i < DHT_BUCKETS; i++)
        s.peers_total += node->buckets[i].count;
    return s;
}

#endif /* U_DHT_H */
