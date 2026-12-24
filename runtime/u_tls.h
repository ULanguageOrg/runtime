/* u_tls.h — TLS over U's sockets, via OpenSSL.
 *
 * TLS WRAPS a transport rather than replacing it, so everything above it —
 * HTTP, MySQL, Postgres — gets encryption without knowing anything about it.
 * The handshake is NON-BLOCKING and returns WANT_READ / WANT_WRITE so a fiber
 * can suspend to the epoll reactor instead of parking a thread, which is what
 * keeps `https` on the same concurrency model as plain sockets.
 *
 * Certificate verification is ON by default and the hostname is checked. Both
 * are trivially disableable, which is exactly why the defaults must be strict:
 * a TLS client that silently accepts any certificate is worse than no TLS,
 * because it looks secure.
 */
#ifndef U_TLS_H
#define U_TLS_H
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

typedef enum {
    U_TLS_OK = 0, U_TLS_WANT_READ, U_TLS_WANT_WRITE, U_TLS_ERROR, U_TLS_CLOSED
} UTlsStatus;

typedef struct {
    SSL_CTX* ctx;
    SSL*     ssl;
    int      fd;
    int      handshaken;
    SSL_SESSION* captured;   /* set by the NewSessionTicket callback */
    char     err[192];
} UTls;

/* A ticket can arrive at any point after the handshake, so it is captured by
   this callback and stashed on the UTls via the SSL's app data. */
static int _u_tls_new_session_cb(SSL* ssl, SSL_SESSION* sess);

static inline void _u_tls_init_once(void) {
    static int done = 0;
    if (!done) { SSL_library_init(); SSL_load_error_strings(); done = 1; }
}
static int _u_tls_new_session_cb(SSL* ssl, SSL_SESSION* sess) {
    UTls* t = (UTls*)SSL_get_app_data(ssl);
    if (t) {
        if (t->captured) SSL_SESSION_free(t->captured);
        SSL_SESSION_up_ref(sess);
        t->captured = sess;
    }
    return 1;   /* we took a reference */
}

static inline void _u_tls_capture(UTls* t, const char* what) {
    unsigned long e = ERR_get_error();
    if (e) snprintf(t->err, sizeof(t->err), "%s: %s", what, ERR_error_string(e, NULL));
    else   snprintf(t->err, sizeof(t->err), "%s", what);
}

/* Create a client TLS session over an existing (connected, non-blocking) fd.
   `verify` should be 1 in anything resembling production. */
static inline int u_tls_client(UTls* t, int fd, const char* hostname, int verify) {
    _u_tls_init_once();
    memset(t, 0, sizeof(*t));
    t->fd = fd;
    t->ctx = SSL_CTX_new(TLS_client_method());
    if (!t->ctx) { _u_tls_capture(t, "SSL_CTX_new"); return -1; }
    /* TLS 1.2 floor: 1.0 and 1.1 are deprecated and broken in practice. */
    SSL_CTX_set_min_proto_version(t->ctx, TLS1_2_VERSION);
    /* Enable the client session cache HERE, before SSL_new copies the context.
       Under TLS 1.3 a session arrives as a NewSessionTicket AFTER the
       handshake, so it has to be captured by a callback rather than read off
       the connection at a moment of our choosing. */
    SSL_CTX_set_session_cache_mode(t->ctx,
        SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
    SSL_CTX_sess_set_new_cb(t->ctx, _u_tls_new_session_cb);
    if (verify) {
        SSL_CTX_set_verify(t->ctx, SSL_VERIFY_PEER, NULL);
        if (SSL_CTX_set_default_verify_paths(t->ctx) != 1) {
            _u_tls_capture(t, "load system CA bundle");
            /* keep going: an explicit CA file may be set by the caller */
        }
    } else {
        SSL_CTX_set_verify(t->ctx, SSL_VERIFY_NONE, NULL);
    }
    t->ssl = SSL_new(t->ctx);
    if (!t->ssl) { _u_tls_capture(t, "SSL_new"); return -1; }
    SSL_set_fd(t->ssl, fd);
    SSL_set_app_data(t->ssl, t);      /* so the ticket callback can reach us */
    if (hostname && *hostname) {
        SSL_set_tlsext_host_name(t->ssl, hostname);      /* SNI */
        if (verify) {
            /* Verify the hostname too. Certificate-valid but wrong-host is a
               real attack, and OpenSSL does NOT check this for you. */
            X509_VERIFY_PARAM* p = SSL_get0_param(t->ssl);
            X509_VERIFY_PARAM_set_hostflags(p, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
            X509_VERIFY_PARAM_set1_host(p, hostname, 0);
        }
    }
    return 0;
}
static inline int u_tls_use_ca_file(UTls* t, const char* path) {
    return SSL_CTX_load_verify_locations(t->ctx, path, NULL) == 1 ? 0 : -1;
}
static inline int u_tls_set_alpn(UTls* t, const unsigned char* protos, unsigned len) {
    return SSL_CTX_set_alpn_protos(t->ctx, protos, len) == 0 ? 0 : -1;
}

/* Drive the handshake. Call again on WANT_READ/WANT_WRITE after the reactor
   reports the socket ready — that is the fiber-friendly path. */
static inline UTlsStatus u_tls_handshake(UTls* t) {
    if (t->handshaken) return U_TLS_OK;
    int rc = SSL_connect(t->ssl);
    if (rc == 1) { t->handshaken = 1; return U_TLS_OK; }
    int e = SSL_get_error(t->ssl, rc);
    if (e == SSL_ERROR_WANT_READ)  return U_TLS_WANT_READ;
    if (e == SSL_ERROR_WANT_WRITE) return U_TLS_WANT_WRITE;
    _u_tls_capture(t, "handshake");
    return U_TLS_ERROR;
}

static inline long u_tls_read(UTls* t, void* buf, size_t n, UTlsStatus* st) {
    int rc = SSL_read(t->ssl, buf, (int)n);
    if (rc > 0) { if (st) *st = U_TLS_OK; return rc; }
    int e = SSL_get_error(t->ssl, rc);
    if (e == SSL_ERROR_ZERO_RETURN) { if (st) *st = U_TLS_CLOSED; return 0; }
    if (e == SSL_ERROR_WANT_READ)   { if (st) *st = U_TLS_WANT_READ;  return -1; }
    if (e == SSL_ERROR_WANT_WRITE)  { if (st) *st = U_TLS_WANT_WRITE; return -1; }
    _u_tls_capture(t, "read");
    if (st) *st = U_TLS_ERROR;
    return -1;
}
static inline long u_tls_write(UTls* t, const void* buf, size_t n, UTlsStatus* st) {
    int rc = SSL_write(t->ssl, buf, (int)n);
    if (rc > 0) { if (st) *st = U_TLS_OK; return rc; }
    int e = SSL_get_error(t->ssl, rc);
    if (e == SSL_ERROR_WANT_READ)  { if (st) *st = U_TLS_WANT_READ;  return -1; }
    if (e == SSL_ERROR_WANT_WRITE) { if (st) *st = U_TLS_WANT_WRITE; return -1; }
    _u_tls_capture(t, "write");
    if (st) *st = U_TLS_ERROR;
    return -1;
}
static inline void u_tls_close(UTls* t) {
    if (!t) return;
    if (t->captured) { SSL_SESSION_free(t->captured); t->captured = NULL; }
    if (t->ssl) { SSL_shutdown(t->ssl); SSL_free(t->ssl); t->ssl = NULL; }
    if (t->ctx) { SSL_CTX_free(t->ctx); t->ctx = NULL; }
    t->handshaken = 0;
}
/* ── Client certificates (mutual TLS) ─────────────────────────────
 * Required by a lot of internal infrastructure and by some database servers.
 * Must be set BEFORE the handshake. */
static inline int u_tls_use_client_cert(UTls* t, const char* cert_path,
                                        const char* key_path) {
    if (!t || !t->ssl) return -1;
    /* Set these on the SSL, not the SSL_CTX. SSL_new() has ALREADY copied the
       context's settings by the time a caller can reach this function, so
       configuring the CTX here silently did nothing: the client certificate
       was never sent. Under TLS 1.3 that failure is especially confusing --
       the client's certificate goes out AFTER the client considers the
       handshake finished, so the handshake "succeeds" and then the connection
       dies with zero bytes read. */
    if (SSL_use_certificate_file(t->ssl, cert_path, SSL_FILETYPE_PEM) != 1) {
        _u_tls_capture(t, "load client certificate");
        return -1;
    }
    if (SSL_use_PrivateKey_file(t->ssl, key_path, SSL_FILETYPE_PEM) != 1) {
        _u_tls_capture(t, "load client key");
        return -1;
    }
    /* A cert and key that do not match otherwise fails silently at handshake
       time -- check it here, where the error is actionable. */
    if (SSL_check_private_key(t->ssl) != 1) {
        _u_tls_capture(t, "client key does not match certificate");
        return -1;
    }
    return 0;
}

/* ── Session resumption ───────────────────────────────────────────
 * A full handshake costs a round trip and a signature verification. Resuming
 * skips both, which is the difference between a usable and a painful
 * connection-per-request client. Take the session after a successful
 * handshake, hand it to the next connection before its handshake. */
typedef struct { SSL_SESSION* s; } UTlsSession;

static inline UTlsSession u_tls_save_session(UTls* t) {
    UTlsSession out; out.s = NULL;
    if (!t || !t->ssl || !t->handshaken) return out;
    if (t->captured) {                 /* TLS 1.3: the ticket the server sent */
        SSL_SESSION_up_ref(t->captured);
        out.s = t->captured;
        return out;
    }
    out.s = SSL_get1_session(t->ssl);   /* TLS 1.2 path */
    return out;
}
static inline int u_tls_resume_session(UTls* t, UTlsSession* sess) {
    if (!t || !t->ssl || !sess || !sess->s) return -1;
    return SSL_set_session(t->ssl, sess->s) == 1 ? 0 : -1;
}
static inline void u_tls_free_session(UTlsSession* sess) {
    if (sess && sess->s) { SSL_SESSION_free(sess->s); sess->s = NULL; }
}
/* 1 when THIS connection was resumed rather than fully negotiated. */
static inline int u_tls_was_resumed(UTls* t) {
    return (t && t->ssl) ? SSL_session_reused(t->ssl) : 0;
}
/* Kept for source compatibility: the client session cache is now enabled when
   the context is created, because doing it afterwards is too late -- SSL_new
   has already copied the context. */
static inline void u_tls_enable_session_cache(UTls* t) { (void)t; }

static inline const char* u_tls_version(UTls* t) {
    return t && t->ssl ? SSL_get_version(t->ssl) : "";
}
static inline const char* u_tls_cipher(UTls* t) {
    return t && t->ssl ? SSL_get_cipher(t->ssl) : "";
}
/* 0 when the peer certificate verified, non-zero otherwise (X509_V_ERR_*). */
static inline long u_tls_verify_result(UTls* t) {
    return t && t->ssl ? SSL_get_verify_result(t->ssl) : -1;
}
#endif /* U_TLS_H */
