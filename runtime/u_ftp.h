/* u_ftp.h — FTP client (RFC 959), control and data channels.
 *
 * FTP is unusual in using TWO connections: a text CONTROL channel for commands,
 * and a separate DATA connection per transfer. Passive mode is used throughout
 * because active mode asks the server to dial back to the client, which no
 * NAT or firewall in the last twenty years permits.
 *
 * Replies are a 3-digit code and may span lines: a hyphen after the code
 * ("220-") means more lines follow, terminated by the same code with a space.
 * Reading only the first line is the classic bug -- the remaining lines then
 * arrive as if they were the reply to the NEXT command, and everything after is
 * off by one.
 */
#ifndef U_FTP_H
#define U_FTP_H
#include "u_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef struct {
    int  ctrl;
    int  code;
    char reply[1024];
    char err[256];
} UFtp;

static inline int _ftp_read_reply(UFtp* f) {
    char line[512];
    size_t total = 0;
    f->reply[0] = 0;
    for (;;) {
        size_t n = 0;
        /* read one CRLF-terminated line */
        while (n + 1 < sizeof(line)) {
            char ch;
            ssize_t k = recv(f->ctrl, &ch, 1, 0);
            if (k == 1) {
                if (ch == '\n') break;
                if (ch != '\r') line[n++] = ch;
                continue;
            }
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                int fds[1] = { f->ctrl }; int evs[1] = { U_SEL_READ }; int rdy[1] = {0};
                if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
                    snprintf(f->err, sizeof(f->err), "timed out reading reply");
                    return -1;
                }
                continue;
            }
            snprintf(f->err, sizeof(f->err), "control connection closed");
            return -1;
        }
        line[n] = 0;
        if (total + n + 2 < sizeof(f->reply)) {
            total += (size_t)snprintf(f->reply + total, sizeof(f->reply) - total,
                                      "%s\n", line);
        }
        /* a MULTILINE reply is "220-..." and ends with "220 ..." */
        if (n >= 4 && line[0] >= '0' && line[0] <= '9'
                   && line[1] >= '0' && line[1] <= '9'
                   && line[2] >= '0' && line[2] <= '9') {
            if (line[3] == ' ') { f->code = atoi(line); return f->code; }
            /* line[3] == '-' : continuation, keep reading */
        }
    }
}

static inline int _ftp_cmd(UFtp* f, const char* fmt, ...) {
    char cmd[512];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(cmd, sizeof(cmd) - 3, fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    snprintf(cmd + n, sizeof(cmd) - (size_t)n, "\r\n");
    if (u_net_write_all(f->ctrl, cmd, strlen(cmd)) < 0) {
        snprintf(f->err, sizeof(f->err), "failed to send command");
        return -1;
    }
    return _ftp_read_reply(f);
}

static inline int u_ftp_connect(UFtp* f, const char* host, uint16_t port,
                                const char* user, const char* password) {
    memset(f, 0, sizeof(*f));
    f->ctrl = u_tcp_connect(host, port ? port : 21);
    if (f->ctrl < 0) { snprintf(f->err, sizeof(f->err), "connect failed"); return -1; }
    { int fds[1] = { f->ctrl }; int evs[1] = { U_SEL_WRITE }; int rdy[1] = {0};
      if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
          snprintf(f->err, sizeof(f->err), "connect timed out"); return -1; } }
    if (_ftp_read_reply(f) / 100 != 2) return -1;        /* 220 greeting */
    int rc = _ftp_cmd(f, "USER %s", user ? user : "anonymous");
    if (rc / 100 == 3) {                                  /* 331: password wanted */
        rc = _ftp_cmd(f, "PASS %s", password ? password : "anonymous@");
    }
    if (rc / 100 != 2) {
        snprintf(f->err, sizeof(f->err), "login refused: %.120s", f->reply);
        return -1;
    }
    _ftp_cmd(f, "TYPE I");                                /* binary; ASCII mangles */
    return 0;
}

/* PASV replies "227 Entering Passive Mode (h1,h2,h3,h4,p1,p2)". The port is
   split across two bytes, which is the part people get backwards. */
static inline int u_ftp_pasv(UFtp* f, char* host, size_t hcap, uint16_t* port) {
    if (_ftp_cmd(f, "PASV") != 227) {
        snprintf(f->err, sizeof(f->err), "PASV refused: %.120s", f->reply);
        return -1;
    }
    const char* p = strchr(f->reply, '(');
    if (!p) { snprintf(f->err, sizeof(f->err), "malformed PASV reply"); return -1; }
    int a, b, c, d, p1, p2;
    if (sscanf(p + 1, "%d,%d,%d,%d,%d,%d", &a, &b, &c, &d, &p1, &p2) != 6) {
        snprintf(f->err, sizeof(f->err), "malformed PASV reply"); return -1;
    }
    snprintf(host, hcap, "%d.%d.%d.%d", a, b, c, d);
    *port = (uint16_t)(p1 * 256 + p2);
    return 0;
}

static inline int u_ftp_data_open(UFtp* f) {
    char host[64]; uint16_t port = 0;
    if (u_ftp_pasv(f, host, sizeof(host), &port) != 0) return -1;
    int d = u_tcp_connect(host, port);
    if (d < 0) { snprintf(f->err, sizeof(f->err), "data connect failed"); return -1; }
    int fds[1] = { d }; int evs[1] = { U_SEL_WRITE }; int rdy[1] = {0};
    if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) {
        u_tcp_close(d); snprintf(f->err, sizeof(f->err), "data connect timed out");
        return -1;
    }
    return d;
}

/* Read a whole data connection into a heap buffer. */
static inline char* _ftp_drain(int fd, size_t* len) {
    size_t cap = 8192, n = 0;
    char* buf = (char*)malloc(cap);
    for (;;) {
        if (n + 4096 > cap) {
            cap *= 2;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        ssize_t k = recv(fd, buf + n, 4096, 0);
        if (k > 0) { n += (size_t)k; continue; }
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int fds[1] = { fd }; int evs[1] = { U_SEL_READ }; int rdy[1] = {0};
            if (u_net_select(fds, evs, rdy, 1, 10000) <= 0) break;
            continue;
        }
        break;
    }
    buf[n] = 0;
    if (len) *len = n;
    return buf;
}

static inline char* u_ftp_list(UFtp* f, const char* path, size_t* len) {
    int d = u_ftp_data_open(f);
    if (d < 0) return NULL;
    int rc = path && *path ? _ftp_cmd(f, "LIST %s", path) : _ftp_cmd(f, "LIST");
    if (rc / 100 != 1) { u_tcp_close(d); return NULL; }   /* 150 opening */
    char* out = _ftp_drain(d, len);
    u_tcp_close(d);
    _ftp_read_reply(f);                                    /* 226 complete */
    return out;
}

static inline char* u_ftp_retrieve(UFtp* f, const char* path, size_t* len) {
    int d = u_ftp_data_open(f);
    if (d < 0) return NULL;
    if (_ftp_cmd(f, "RETR %s", path) / 100 != 1) { u_tcp_close(d); return NULL; }
    char* out = _ftp_drain(d, len);
    u_tcp_close(d);
    _ftp_read_reply(f);
    return out;
}

static inline int u_ftp_store(UFtp* f, const char* path, const char* data, size_t len) {
    int d = u_ftp_data_open(f);
    if (d < 0) return -1;
    if (_ftp_cmd(f, "STOR %s", path) / 100 != 1) { u_tcp_close(d); return -1; }
    int rc = u_net_write_all(d, data, len) < 0 ? -1 : 0;
    u_tcp_close(d);
    _ftp_read_reply(f);
    return rc;
}

static inline int u_ftp_cwd(UFtp* f, const char* dir) {
    return _ftp_cmd(f, "CWD %s", dir) / 100 == 2 ? 0 : -1;
}
static inline int u_ftp_delete(UFtp* f, const char* path) {
    return _ftp_cmd(f, "DELE %s", path) / 100 == 2 ? 0 : -1;
}
static inline int u_ftp_mkdir(UFtp* f, const char* path) {
    return _ftp_cmd(f, "MKD %s", path) / 100 == 2 ? 0 : -1;
}
static inline void u_ftp_close(UFtp* f) {
    if (!f || f->ctrl < 0) return;
    _ftp_cmd(f, "QUIT");
    u_tcp_close(f->ctrl);
    f->ctrl = -1;
}
#endif /* U_FTP_H */
