/* u_dns.h — hostname resolution.
 * Sockets took IP literals only; this is what makes `connect("example.com")`
 * possible. Uses getaddrinfo, which handles IPv4, IPv6, /etc/hosts, and the
 * system resolver configuration rather than reimplementing any of it.
 * TARGET NOTE: native and WASI-with-sockets. Browsers resolve implicitly
 * inside fetch(), so there is no separate DNS step there. */
#ifndef U_DNS_H
#define U_DNS_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>

#define U_DNS_MAX 8

typedef struct {
    char  addr[U_DNS_MAX][46];   /* INET6_ADDRSTRLEN */
    int   family[U_DNS_MAX];     /* AF_INET | AF_INET6 */
    int   count;
    int   error;                 /* getaddrinfo code, 0 on success */
} UDnsResult;

/* Resolve a hostname to every address the system knows.
   Returning ALL of them (not just the first) is what lets a caller implement
   happy-eyeballs or fail over when one address is unreachable. */
static inline UDnsResult u_dns_resolve(const char* host, const char* service) {
    UDnsResult out;
    memset(&out, 0, sizeof(out));
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;          /* v4 and v6 */
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = NULL;
    int rc = getaddrinfo(host, service, &hints, &res);
    if (rc != 0) { out.error = rc; return out; }
    for (struct addrinfo* p = res; p && out.count < U_DNS_MAX; p = p->ai_next) {
        void* src = NULL;
        if (p->ai_family == AF_INET)
            src = &((struct sockaddr_in*)p->ai_addr)->sin_addr;
        else if (p->ai_family == AF_INET6)
            src = &((struct sockaddr_in6*)p->ai_addr)->sin6_addr;
        else continue;
        if (inet_ntop(p->ai_family, src, out.addr[out.count],
                      sizeof(out.addr[0]))) {
            out.family[out.count] = p->ai_family;
            out.count++;
        }
    }
    freeaddrinfo(res);
    return out;
}
static inline const char* u_dns_error(int code) { return gai_strerror(code); }

/* First IPv4 address, or "" — the common case for code that only speaks v4. */
static inline const char* u_dns_first_v4(const UDnsResult* r) {
    for (int i = 0; i < r->count; i++)
        if (r->family[i] == AF_INET) return r->addr[i];
    return "";
}
static inline int u_dns_is_ip_literal(const char* s) {
    struct in_addr a4; struct in6_addr a6;
    return inet_pton(AF_INET, s, &a4) == 1 || inet_pton(AF_INET6, s, &a6) == 1;
}
#endif /* U_DNS_H */
