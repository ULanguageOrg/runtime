/* u_tls_ext.h — TLS & transport extensions for U runtime (Wave 3)
 *
 * Builds on u_tls.h (UTlsCtx, UTlsConn, basic SSL operations).
 * Adds: SNI multi-domain, Unix domain sockets, trusted-proxy CIDR,
 *       ACME auto-TLS (HTTP-01), TLS-wrapped accept loop, hot reload.
 *
 * Everything is behind #ifdef U_HAVE_OPENSSL except Unix sockets.
 * All functions static or static inline.
 */

#ifndef U_TLS_EXT_H
#define U_TLS_EXT_H

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <signal.h>

#ifndef _WIN32
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#endif

#ifdef U_HAVE_OPENSSL

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/bn.h>
#include <openssl/sha.h>
#include <openssl/rand.h>
#include <openssl/bio.h>
#include <openssl/buffer.h>

/* Forward-declare types from u_tls.h so this file is self-contained
 * when included after it (the typedefs won't conflict because the
 * include guard in u_tls.h prevents re-definition). */


/* ═══════════════════════════════════════════════════════════════════
 *  1. SNI (Server Name Indication) — multi-domain cert dispatch
 * ═══════════════════════════════════════════════════════════════════ */

#define U_SNI_MAX_HOSTS 64

typedef struct {
    char     hostname[256];
    SSL_CTX* ctx;            /* owned externally (the UTlsCtx that wraps it) */
} USniBind;

typedef struct {
    USniBind entries[U_SNI_MAX_HOSTS];
    int      count;
} USniTable;

static USniTable u_sni_table = {{{0}}, 0};

/* Register a hostname → SSL_CTX mapping. Returns 0 on success, -1 if full. */
static int u_tls_sni_add(const char* hostname, SSL_CTX* ctx) {
    if (u_sni_table.count >= U_SNI_MAX_HOSTS) return -1;
    USniBind* e = &u_sni_table.entries[u_sni_table.count++];
    strncpy(e->hostname, hostname, 255);
    e->hostname[255] = '\0';
    e->ctx = ctx;
    return 0;
}

/* SNI callback invoked by OpenSSL during ClientHello. */
static int u_sni_callback(SSL* ssl, int* al, void* arg) {
    (void)al; (void)arg;
    const char* name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (!name) return SSL_TLSEXT_ERR_OK; /* no SNI → use default ctx */

    for (int i = 0; i < u_sni_table.count; i++) {
        if (strcasecmp(u_sni_table.entries[i].hostname, name) == 0) {
            SSL_set_SSL_CTX(ssl, u_sni_table.entries[i].ctx);
            return SSL_TLSEXT_ERR_OK;
        }
    }
    return SSL_TLSEXT_ERR_OK; /* unknown host → keep default ctx */
}

/* Install the SNI callback on a default context.
 * Call after adding all per-host contexts with u_tls_sni_add(). */
static void u_tls_ctx_with_sni(SSL_CTX* default_ctx) {
    SSL_CTX_set_tlsext_servername_callback(default_ctx, u_sni_callback);
}


/* ═══════════════════════════════════════════════════════════════════
 *  2. Unix domain socket listener (non-Windows only)
 * ═══════════════════════════════════════════════════════════════════ */

#ifndef _WIN32

typedef struct {
    int  fd;
    char path[256];
} UUnixListener;

/* Create a Unix domain socket, bind, and listen.
 * Returns listener fd (>= 0) on success, -1 on error. */
static int u_unix_listen(const char* path) {
    /* Remove stale socket file */
    unlink(path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    if (listen(fd, 128) < 0) {
        close(fd);
        unlink(path);
        return -1;
    }

    return fd;
}

/* Accept on a Unix domain socket. Returns client fd or -1. */
static int u_unix_accept(int server_fd) {
    struct sockaddr_un addr;
    socklen_t len = sizeof(addr);
    return accept(server_fd, (struct sockaddr*)&addr, &len);
}

/* Close a Unix listener and remove the socket file. */
static void u_unix_close(int fd, const char* path) {
    if (fd >= 0) close(fd);
    if (path && path[0]) unlink(path);
}

#endif /* !_WIN32 */


/* ═══════════════════════════════════════════════════════════════════
 *  3. Trusted proxy support — CIDR matching + X-Forwarded-For
 * ═══════════════════════════════════════════════════════════════════ */

#define U_TRUSTED_PROXY_MAX 32

typedef struct {
    uint32_t network;   /* host byte order */
    uint32_t mask;      /* host byte order, e.g. 0xFFFFFF00 for /24 */
} UTrustedRange;

typedef struct {
    UTrustedRange ranges[U_TRUSTED_PROXY_MAX];
    int           count;
} UTrustedProxy;

static UTrustedProxy u_trusted_proxies = {{}, 0};

/* Parse "a.b.c.d" or "a.b.c.d/N" and add to the trusted list.
 * Returns 0 on success, -1 on parse error or list full. */
static int u_trusted_proxy_add(const char* cidr) {
    if (u_trusted_proxies.count >= U_TRUSTED_PROXY_MAX) return -1;

    char buf[64];
    strncpy(buf, cidr, 63);
    buf[63] = '\0';

    int prefix_len = 32;
    char* slash = strchr(buf, '/');
    if (slash) {
        *slash = '\0';
        prefix_len = atoi(slash + 1);
        if (prefix_len < 0 || prefix_len > 32) return -1;
    }

    struct in_addr addr;
    if (inet_pton(AF_INET, buf, &addr) != 1) return -1;

    uint32_t mask = (prefix_len == 0) ? 0 : (0xFFFFFFFFu << (32 - prefix_len));

    UTrustedRange* r = &u_trusted_proxies.ranges[u_trusted_proxies.count++];
    r->network = ntohl(addr.s_addr) & mask;
    r->mask    = mask;
    return 0;
}

/* Check whether a dotted-quad client IP is in a trusted range.
 * Returns 1 if trusted, 0 otherwise. */
static int u_trusted_proxy_check(const char* client_ip) {
    struct in_addr addr;
    if (inet_pton(AF_INET, client_ip, &addr) != 1) return 0;
    uint32_t ip = ntohl(addr.s_addr);

    for (int i = 0; i < u_trusted_proxies.count; i++) {
        UTrustedRange* r = &u_trusted_proxies.ranges[i];
        if ((ip & r->mask) == r->network) return 1;
    }
    return 0;
}

/* Extract the real client IP from proxy headers.
 *
 * header_xff: value of X-Forwarded-For (may be NULL)
 * header_xri: value of X-Real-IP (may be NULL)
 * client_ip:  the direct peer address
 *
 * If client_ip is a trusted proxy and a forwarding header exists,
 * returns the leftmost non-trusted IP from X-Forwarded-For, or
 * X-Real-IP. Otherwise returns client_ip.
 *
 * The returned pointer is either client_ip, header_xri, or points
 * into the caller-owned xff_buf (a mutable copy of header_xff). */
static const char* u_get_real_ip(const char* header_xff,
                                 const char* header_xri,
                                 const char* client_ip,
                                 char* xff_buf, int xff_buf_len) {
    if (!u_trusted_proxy_check(client_ip))
        return client_ip;

    /* Try X-Forwarded-For first: "client, proxy1, proxy2" */
    if (header_xff && header_xff[0] && xff_buf) {
        strncpy(xff_buf, header_xff, xff_buf_len - 1);
        xff_buf[xff_buf_len - 1] = '\0';

        /* Walk from the rightmost entry leftward, skipping trusted proxies.
         * The first non-trusted entry is the real client. */
        char* entries[64];
        int n = 0;
        char* tok = strtok(xff_buf, ",");
        while (tok && n < 64) {
            /* trim leading whitespace */
            while (*tok == ' ') tok++;
            /* trim trailing whitespace */
            char* end = tok + strlen(tok) - 1;
            while (end > tok && *end == ' ') *end-- = '\0';
            entries[n++] = tok;
            tok = strtok(NULL, ",");
        }

        for (int i = n - 1; i >= 0; i--) {
            if (!u_trusted_proxy_check(entries[i]))
                return entries[i];
        }
        /* All entries are trusted — fall through */
    }

    /* Try X-Real-IP */
    if (header_xri && header_xri[0])
        return header_xri;

    return client_ip;
}


/* ═══════════════════════════════════════════════════════════════════
 *  4. ACME auto-TLS (Let's Encrypt) — HTTP-01 challenge framework
 * ═══════════════════════════════════════════════════════════════════ */

/* ACME directory endpoints */
typedef struct {
    char new_nonce[512];
    char new_account[512];
    char new_order[512];
} UAcmeDirectory;

/* ACME challenge state */
typedef struct {
    char token[256];           /* challenge token from server */
    char key_auth[512];        /* token.thumbprint (the HTTP-01 response) */
    char url[512];             /* challenge URL for responding */
} UAcmeChallenge;

/* ACME order state */
typedef struct {
    char order_url[512];       /* order location */
    char finalize_url[512];    /* finalize endpoint */
    char cert_url[512];        /* certificate download URL (set after finalize) */
    char domain[256];
    UAcmeChallenge challenge;
} UAcmeOrder;

/* ACME client */
typedef struct {
    EVP_PKEY*       account_key;    /* ECDSA P-256 account key */
    char            directory_url[512];
    UAcmeDirectory  directory;
    char            nonce[256];     /* replay-nonce for next request */
    char            account_url[512];
    char            kid[512];       /* key ID after registration */
} UAcmeClient;

/* Active HTTP-01 challenges, served by the built-in handler */
#define U_ACME_MAX_CHALLENGES 8

typedef struct {
    char token[256];
    char key_auth[512];
} UAcmePending;

static UAcmePending u_acme_pending[U_ACME_MAX_CHALLENGES] = {{{0}}};
static int u_acme_pending_count = 0;

/* ── Base64url encoding (no padding) ──────────────────────────── */

static int u_base64url_encode(const unsigned char* in, int in_len,
                              char* out, int out_max) {
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int i, j = 0;
    for (i = 0; i + 2 < in_len; i += 3) {
        if (j + 4 > out_max) return -1;
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i+1] << 8) | in[i+2];
        out[j++] = b64[(v >> 18) & 0x3F];
        out[j++] = b64[(v >> 12) & 0x3F];
        out[j++] = b64[(v >> 6)  & 0x3F];
        out[j++] = b64[v & 0x3F];
    }
    if (i < in_len) {
        if (j + 4 > out_max) return -1;
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < in_len) v |= (uint32_t)in[i+1] << 8;
        out[j++] = b64[(v >> 18) & 0x3F];
        out[j++] = b64[(v >> 12) & 0x3F];
        if (i + 1 < in_len) out[j++] = b64[(v >> 6) & 0x3F];
    }
    /* Convert +/ to -_ for base64url */
    for (int k = 0; k < j; k++) {
        if (out[k] == '+') out[k] = '-';
        else if (out[k] == '/') out[k] = '_';
    }
    out[j] = '\0';
    return j;
}

/* ── JWK thumbprint (SHA-256 of canonical JWK) ───────────────── */

static int u_acme_jwk_thumbprint(EVP_PKEY* key, char* out, int out_max) {
    /* Extract the EC public key coordinates */
    EC_KEY* ec = EVP_PKEY_get1_EC_KEY(key);
    if (!ec) return -1;

    const EC_POINT* pub = EC_KEY_get0_public_key(ec);
    const EC_GROUP* grp = EC_KEY_get0_group(ec);
    BIGNUM* x = BN_new();
    BIGNUM* y = BN_new();
    EC_POINT_get_affine_coordinates(grp, pub, x, y, NULL);

    unsigned char x_bin[32], y_bin[32];
    BN_bn2binpad(x, x_bin, 32);
    BN_bn2binpad(y, y_bin, 32);
    BN_free(x);
    BN_free(y);
    EC_KEY_free(ec);

    char x_b64[64], y_b64[64];
    u_base64url_encode(x_bin, 32, x_b64, 64);
    u_base64url_encode(y_bin, 32, y_b64, 64);

    /* Canonical JWK for thumbprint (members sorted lexicographically) */
    char jwk[512];
    int jwk_len = snprintf(jwk, sizeof(jwk),
        "{\"crv\":\"P-256\",\"kty\":\"EC\",\"x\":\"%s\",\"y\":\"%s\"}",
        x_b64, y_b64);

    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256((unsigned char*)jwk, jwk_len, hash);
    return u_base64url_encode(hash, SHA256_DIGEST_LENGTH, out, out_max);
}

/* ── ES256 JWS signing ────────────────────────────────────────── */

/* Sign a payload with ES256, producing a compact JWS.
 * protected_b64 and payload_b64 are already base64url-encoded.
 * Returns 0 on success, writing the JWS to out. */
static int u_acme_jws_sign(EVP_PKEY* key,
                           const char* protected_b64,
                           const char* payload_b64,
                           char* out, int out_max) {
    /* Signing input: protected.payload */
    char signing_input[4096];
    int si_len = snprintf(signing_input, sizeof(signing_input),
        "%s.%s", protected_b64, payload_b64);
    if (si_len < 0 || si_len >= (int)sizeof(signing_input)) return -1;

    /* Sign with ECDSA SHA-256 */
    EVP_MD_CTX* md_ctx = EVP_MD_CTX_new();
    if (!md_ctx) return -1;

    if (EVP_DigestSignInit(md_ctx, NULL, EVP_sha256(), NULL, key) <= 0) {
        EVP_MD_CTX_free(md_ctx);
        return -1;
    }

    if (EVP_DigestSignUpdate(md_ctx, signing_input, si_len) <= 0) {
        EVP_MD_CTX_free(md_ctx);
        return -1;
    }

    size_t sig_len = 0;
    EVP_DigestSignFinal(md_ctx, NULL, &sig_len);
    unsigned char* der_sig = (unsigned char*)malloc(sig_len);
    if (EVP_DigestSignFinal(md_ctx, der_sig, &sig_len) <= 0) {
        free(der_sig);
        EVP_MD_CTX_free(md_ctx);
        return -1;
    }
    EVP_MD_CTX_free(md_ctx);

    /* Convert DER ECDSA signature to raw r||s (each 32 bytes for P-256) */
    const unsigned char* p = der_sig;
    ECDSA_SIG* ec_sig = d2i_ECDSA_SIG(NULL, &p, (long)sig_len);
    free(der_sig);
    if (!ec_sig) return -1;

    const BIGNUM* r_bn;
    const BIGNUM* s_bn;
    ECDSA_SIG_get0(ec_sig, &r_bn, &s_bn);

    unsigned char raw_sig[64];
    BN_bn2binpad(r_bn, raw_sig, 32);
    BN_bn2binpad(s_bn, raw_sig + 32, 32);
    ECDSA_SIG_free(ec_sig);

    /* Base64url encode the raw signature */
    char sig_b64[128];
    u_base64url_encode(raw_sig, 64, sig_b64, 128);

    /* Assemble compact JWS */
    int n = snprintf(out, out_max,
        "{\"protected\":\"%s\",\"payload\":\"%s\",\"signature\":\"%s\"}",
        protected_b64, payload_b64, sig_b64);
    return (n > 0 && n < out_max) ? 0 : -1;
}

/* ── ACME client lifecycle ────────────────────────────────────── */

/* Generate an ECDSA P-256 key for the ACME account. */
static EVP_PKEY* u_acme_generate_key(void) {
    EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    if (!pctx) return NULL;
    if (EVP_PKEY_keygen_init(pctx) <= 0) {
        EVP_PKEY_CTX_free(pctx);
        return NULL;
    }
    if (EVP_PKEY_CTX_set_ec_paramgen_curve_nid(pctx, NID_X9_62_prime256v1) <= 0) {
        EVP_PKEY_CTX_free(pctx);
        return NULL;
    }
    EVP_PKEY* key = NULL;
    EVP_PKEY_keygen(pctx, &key);
    EVP_PKEY_CTX_free(pctx);
    return key;
}

/* Create an ACME client with a fresh account key.
 * directory_url is e.g. "https://acme-v02.api.letsencrypt.org/directory"
 *
 * NOTE: This allocates the client and generates the key. The directory
 * endpoints (new_nonce, new_account, new_order) must be fetched from
 * the ACME server via an HTTP GET to directory_url. That fetch is
 * stubbed — the caller must populate client->directory after creation. */
static UAcmeClient* u_acme_new(const char* directory_url) {
    UAcmeClient* c = (UAcmeClient*)calloc(1, sizeof(UAcmeClient));
    if (!c) return NULL;

    strncpy(c->directory_url, directory_url, 511);
    c->directory_url[511] = '\0';

    c->account_key = u_acme_generate_key();
    if (!c->account_key) {
        free(c);
        return NULL;
    }

    /* STUB: In production, fetch directory_url via HTTP GET and parse
     * the JSON to populate c->directory.new_nonce, new_account, new_order.
     * Example with libcurl:
     *   curl_easy_perform(curl) → parse JSON body
     *   c->directory.new_nonce   = body["newNonce"]
     *   c->directory.new_account = body["newAccount"]
     *   c->directory.new_order   = body["newOrder"]
     */

    return c;
}

/* Build the JWK object for the account key (used in JWS protected header). */
static int u_acme_build_jwk(EVP_PKEY* key, char* out, int out_max) {
    EC_KEY* ec = EVP_PKEY_get1_EC_KEY(key);
    if (!ec) return -1;

    const EC_POINT* pub = EC_KEY_get0_public_key(ec);
    const EC_GROUP* grp = EC_KEY_get0_group(ec);
    BIGNUM* x = BN_new();
    BIGNUM* y = BN_new();
    EC_POINT_get_affine_coordinates(grp, pub, x, y, NULL);

    unsigned char x_bin[32], y_bin[32];
    BN_bn2binpad(x, x_bin, 32);
    BN_bn2binpad(y, y_bin, 32);
    BN_free(x);
    BN_free(y);
    EC_KEY_free(ec);

    char x_b64[64], y_b64[64];
    u_base64url_encode(x_bin, 32, x_b64, 64);
    u_base64url_encode(y_bin, 32, y_b64, 64);

    int n = snprintf(out, out_max,
        "{\"crv\":\"P-256\",\"kty\":\"EC\",\"x\":\"%s\",\"y\":\"%s\"}",
        x_b64, y_b64);
    return (n > 0 && n < out_max) ? 0 : -1;
}

/* Create or find an ACME account.
 * Returns 0 on success (client->kid and client->account_url set).
 *
 * STUB: The actual HTTP POST to new_account is not implemented.
 * The caller must:
 *   1. Get a fresh nonce (HEAD new_nonce → Replay-Nonce header)
 *   2. POST to new_account with JWS body containing:
 *      {"termsOfServiceAgreed": true, "contact": ["mailto:<email>"]}
 *   3. Parse the response Location header → client->kid
 *   4. Store the Replay-Nonce from the response → client->nonce */
static int u_acme_account_create(UAcmeClient* client, const char* email) {
    if (!client || !email) return -1;

    /* Build the payload */
    char payload[512];
    snprintf(payload, sizeof(payload),
        "{\"termsOfServiceAgreed\":true,\"contact\":[\"mailto:%s\"]}", email);

    /* Build the JWK for the protected header (first request uses jwk, not kid) */
    char jwk[512];
    if (u_acme_build_jwk(client->account_key, jwk, sizeof(jwk)) < 0)
        return -1;

    /* STUB: Encode protected header, sign, POST to client->directory.new_account
     *
     * protected = {"alg":"ES256","jwk":<jwk>,"nonce":"<nonce>","url":"<new_account>"}
     * JWS = u_acme_jws_sign(client->account_key, protected_b64, payload_b64, ...)
     * POST JWS to client->directory.new_account
     * client->kid = response Location header
     * client->nonce = response Replay-Nonce header
     */

    (void)payload;
    (void)jwk;
    return 0; /* caller must complete the HTTP round-trip */
}

/* Create an order for a domain.
 * Returns 0, populating order->order_url, order->finalize_url.
 *
 * STUB: POST to new_order with JWS. */
static int u_acme_order(UAcmeClient* client, const char* domain, UAcmeOrder* order) {
    if (!client || !domain || !order) return -1;
    memset(order, 0, sizeof(*order));
    strncpy(order->domain, domain, 255);
    order->domain[255] = '\0';

    /* STUB: POST to client->directory.new_order with payload:
     * {"identifiers":[{"type":"dns","value":"<domain>"}]}
     *
     * Parse response:
     *   order->order_url   = Location header
     *   order->finalize_url = body["finalize"]
     *   authorization_url  = body["authorizations"][0]
     *
     * Then GET authorization_url to find the http-01 challenge:
     *   order->challenge.token = challenge["token"]
     *   order->challenge.url   = challenge["url"]
     */

    return 0;
}

/* Compute the HTTP-01 key authorization for a challenge.
 * key_auth = token "." base64url(SHA-256(JWK thumbprint of account key))
 * This is both the value served at /.well-known/acme-challenge/TOKEN
 * and what the ACME server will fetch to validate. */
static int u_acme_http01_challenge(UAcmeClient* client, UAcmeOrder* order) {
    if (!client || !order || !order->challenge.token[0]) return -1;

    char thumbprint[128];
    if (u_acme_jwk_thumbprint(client->account_key, thumbprint, sizeof(thumbprint)) < 0)
        return -1;

    snprintf(order->challenge.key_auth, sizeof(order->challenge.key_auth),
        "%s.%s", order->challenge.token, thumbprint);

    /* Register this challenge so the HTTP-01 handler can serve it */
    if (u_acme_pending_count < U_ACME_MAX_CHALLENGES) {
        UAcmePending* p = &u_acme_pending[u_acme_pending_count++];
        strncpy(p->token, order->challenge.token, 255);
        p->token[255] = '\0';
        strncpy(p->key_auth, order->challenge.key_auth, 511);
        p->key_auth[511] = '\0';
    }

    return 0;
}

/* Tell the ACME server we're ready for validation.
 * STUB: POST to order->challenge.url with empty payload "{}". */
static int u_acme_respond(UAcmeClient* client, UAcmeOrder* order) {
    if (!client || !order) return -1;

    /* STUB: POST JWS with payload "{}" to order->challenge.url
     * using client->kid (not jwk) in the protected header.
     * Then poll the order URL until status == "ready". */

    (void)client;
    return 0;
}

/* Submit a CSR and finalize the order.
 * csr_der / csr_len: DER-encoded PKCS#10 CSR.
 * STUB: POST to order->finalize_url. */
static int u_acme_finalize(UAcmeClient* client, UAcmeOrder* order,
                           const unsigned char* csr_der, int csr_len) {
    if (!client || !order || !csr_der) return -1;

    char csr_b64[4096];
    if (u_base64url_encode(csr_der, csr_len, csr_b64, sizeof(csr_b64)) < 0)
        return -1;

    /* STUB: POST JWS with payload {"csr":"<csr_b64>"} to order->finalize_url.
     * Poll order URL until status == "valid".
     * Set order->cert_url = body["certificate"]. */

    (void)csr_b64;
    return 0;
}

/* Download the certificate chain.
 * out_pem is filled with the PEM cert chain.
 * STUB: GET order->cert_url with JWS POST-as-GET. */
static int u_acme_cert_download(UAcmeClient* client, UAcmeOrder* order,
                                char* out_pem, int out_max) {
    if (!client || !order || !order->cert_url[0]) return -1;

    /* STUB: POST-as-GET to order->cert_url
     * (JWS with empty payload "").
     * Response body is the PEM certificate chain.
     * Copy into out_pem. */

    (void)out_pem;
    (void)out_max;
    return 0;
}

/* HTTP-01 challenge handler.
 * Call this from your HTTP request handler for paths starting with
 * "/.well-known/acme-challenge/".
 *
 * uri:      the request URI
 * out_body: buffer to receive the response body (key authorization)
 * out_max:  size of out_body
 *
 * Returns the response body length (> 0) if this is a known challenge,
 * 0 if the token is not recognized (serve 404). */
static int u_acme_http01_handler(const char* uri, char* out_body, int out_max) {
    static const char prefix[] = "/.well-known/acme-challenge/";
    const int prefix_len = sizeof(prefix) - 1;

    if (strncmp(uri, prefix, prefix_len) != 0) return 0;
    const char* token = uri + prefix_len;
    if (!token[0]) return 0;

    for (int i = 0; i < u_acme_pending_count; i++) {
        if (strcmp(u_acme_pending[i].token, token) == 0) {
            int len = (int)strlen(u_acme_pending[i].key_auth);
            if (len >= out_max) len = out_max - 1;
            memcpy(out_body, u_acme_pending[i].key_auth, len);
            out_body[len] = '\0';
            return len;
        }
    }
    return 0; /* unknown token */
}

/* Remove a completed challenge from the pending list. */
static void u_acme_challenge_done(const char* token) {
    for (int i = 0; i < u_acme_pending_count; i++) {
        if (strcmp(u_acme_pending[i].token, token) == 0) {
            /* Shift remaining entries */
            for (int j = i; j < u_acme_pending_count - 1; j++)
                u_acme_pending[j] = u_acme_pending[j + 1];
            u_acme_pending_count--;
            return;
        }
    }
}

/* Free an ACME client. */
static void u_acme_free(UAcmeClient* client) {
    if (!client) return;
    if (client->account_key) EVP_PKEY_free(client->account_key);
    free(client);
}


/* ═══════════════════════════════════════════════════════════════════
 *  5. TLS-wrapped accept loop
 * ═══════════════════════════════════════════════════════════════════ */

#ifndef _WIN32

/* TLS connection with read/write wrappers.
 * (Reuses UTlsConn from u_tls.h but provides the serve loop.) */

#define U_TLS_HANDSHAKE_TIMEOUT_MS 5000

/* Set a socket to non-blocking mode. */
static int u_set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* Set a socket to blocking mode. */
static int u_set_blocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
}

/* Perform TLS handshake with a timeout.
 * Returns the SSL* on success, NULL on failure (cleans up). */
static SSL* u_tls_handshake_timeout(SSL_CTX* ctx, int fd, int timeout_ms) {
    SSL* ssl = SSL_new(ctx);
    if (!ssl) return NULL;
    SSL_set_fd(ssl, fd);

    u_set_nonblock(fd);

    int deadline = timeout_ms;
    while (deadline > 0) {
        int ret = SSL_accept(ssl);
        if (ret == 1) {
            u_set_blocking(fd);
            return ssl; /* handshake complete */
        }

        int err = SSL_get_error(ssl, ret);
        if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
            /* Fatal error */
            SSL_free(ssl);
            u_set_blocking(fd);
            return NULL;
        }

        /* Poll for readiness */
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
        pfd.revents = 0;

        int poll_ms = (deadline < 100) ? deadline : 100;
        int pr = poll(&pfd, 1, poll_ms);
        if (pr < 0 && errno != EINTR) {
            SSL_free(ssl);
            u_set_blocking(fd);
            return NULL;
        }
        deadline -= poll_ms;
    }

    /* Timeout */
    SSL_free(ssl);
    u_set_blocking(fd);
    return NULL;
}

/* Handler function type for u_tls_serve.
 * Receives the SSL* and the client fd. Return 0 to continue serving,
 * non-zero to shut down the serve loop. */
typedef int (*UTlsHandler)(SSL* ssl, int client_fd, void* userdata);

/* TLS-wrapped accept loop.
 * Accepts TCP connections on server_fd, performs a TLS handshake
 * (with timeout), and calls the handler for each connection.
 *
 * server_fd: a listening TCP socket (already bound and listening)
 * ctx:       the SSL_CTX to use (may have SNI callback installed)
 * handler:   called for each successfully handshaken connection
 * userdata:  opaque pointer forwarded to handler
 *
 * Runs until handler returns non-zero or a fatal accept error.
 * Returns 0 on clean shutdown, -1 on error. */
static int u_tls_serve(int server_fd, SSL_CTX* ctx, UTlsHandler handler,
                       void* userdata) {
    if (server_fd < 0 || !ctx || !handler) return -1;

    for (;;) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr*)&client_addr, &addr_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            return -1;
        }

        SSL* ssl = u_tls_handshake_timeout(ctx, client_fd, U_TLS_HANDSHAKE_TIMEOUT_MS);
        if (!ssl) {
            close(client_fd);
            continue; /* handshake failed — skip this client */
        }

        int ret = handler(ssl, client_fd, userdata);

        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(client_fd);

        if (ret != 0) return 0; /* handler requested shutdown */
    }
}

/* Convenience: SSL_read wrapper with WANT_READ/WANT_WRITE → 0 semantics. */
static inline int u_tls_ext_read(SSL* ssl, void* buf, int max) {
    int n = SSL_read(ssl, buf, max);
    if (n <= 0) {
        int err = SSL_get_error(ssl, n);
        return (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) ? 0 : -1;
    }
    return n;
}

/* Convenience: SSL_write wrapper with WANT_READ/WANT_WRITE → 0 semantics. */
static inline int u_tls_ext_write(SSL* ssl, const void* data, int len) {
    int n = SSL_write(ssl, data, len);
    if (n <= 0) {
        int err = SSL_get_error(ssl, n);
        return (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) ? 0 : -1;
    }
    return n;
}

#endif /* !_WIN32 */


/* ═══════════════════════════════════════════════════════════════════
 *  6. Hot reload of TLS certificates — atomic SSL_CTX swap
 * ═══════════════════════════════════════════════════════════════════ */

/* Atomically reload certificates into a new SSL_CTX and swap it in.
 *
 * Unlike u_tls_ctx_reload() in u_tls.h (which reloads in-place and
 * can briefly serve a broken state on error), this version creates
 * a new SSL_CTX, loads the certs into it, and only swaps on success.
 *
 * ctx_ptr:   pointer to the SSL_CTX* that the server uses (will be
 *            atomically replaced on success)
 * cert_path: path to the certificate chain PEM
 * key_path:  path to the private key PEM
 * min_ver:   "1.2" or "1.3" (NULL defaults to 1.2)
 *
 * Returns 0 on success (old ctx freed), -1 on error (old ctx untouched). */
static int u_tls_reload(SSL_CTX** ctx_ptr, const char* cert_path,
                        const char* key_path, const char* min_ver) {
    if (!ctx_ptr || !cert_path || !key_path) return -1;

    /* Build a new context */
    SSL_CTX* new_ctx = SSL_CTX_new(TLS_server_method());
    if (!new_ctx) return -1;

    SSL_CTX_set_min_proto_version(new_ctx,
        (min_ver && strcmp(min_ver, "1.3") == 0) ? TLS1_3_VERSION : TLS1_2_VERSION);

    if (SSL_CTX_use_certificate_chain_file(new_ctx, cert_path) <= 0 ||
        SSL_CTX_use_PrivateKey_file(new_ctx, key_path, SSL_FILETYPE_PEM) <= 0 ||
        !SSL_CTX_check_private_key(new_ctx)) {
        SSL_CTX_free(new_ctx);
        return -1;
    }

    /* Carry over session cache settings */
    SSL_CTX_set_session_cache_mode(new_ctx, SSL_SESS_CACHE_SERVER);
    SSL_CTX_sess_set_cache_size(new_ctx, 1024);

    /* ALPN: h2, http/1.1 */
    static const unsigned char alpn[] = { 2,'h','2', 8,'h','t','t','p','/','1','.','1' };
    SSL_CTX_set_alpn_protos(new_ctx, alpn, sizeof(alpn));

    /* Re-install SNI callback if the global table has entries */
    if (u_sni_table.count > 0) {
        SSL_CTX_set_tlsext_servername_callback(new_ctx, u_sni_callback);
    }

    /* Atomic swap — existing connections on the old ctx continue until
     * they close (SSL holds a reference to its SSL_CTX). */
    SSL_CTX* old = *ctx_ptr;
    *ctx_ptr = new_ctx;

    /* Caller should arrange a memory barrier if multi-threaded.
     * In practice, the accept loop reads *ctx_ptr for each new
     * connection, so the swap takes effect on the next accept. */

    if (old) SSL_CTX_free(old);
    return 0;
}

/* Convenience: reload certs for a UTlsCtx (from u_tls.h).
 * Re-reads the paths stored in the UTlsCtx and does an atomic swap. */
static int u_tls_ctx_reload_atomic(UTlsCtx* t) {
    if (!t) return -1;
    return u_tls_reload(&t->ctx, t->cert_path, t->key_path, NULL);
}


#endif /* U_HAVE_OPENSSL */
#endif /* U_TLS_EXT_H */
