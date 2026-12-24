/* U multicore listener — compile with -DU_ENABLE_MULTICORE */
#ifndef U_MULTICORE_H
#define U_MULTICORE_H

/* Network includes for multicore listener */
#ifdef U_ENABLE_MULTICORE
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#endif

/* ── Multi-core: SO_REUSEPORT ────────────────────────────────────────── */
#ifdef U_ENABLE_MULTICORE
#include <sys/wait.h>
static inline int u_multicore_listen(int port, int workers, void (*handler)(int)) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_addr.s_addr = INADDR_ANY; a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(fd); return -1; }
    listen(fd, 512);
    for (int i = 1; i < workers; i++) { if (fork() == 0) { handler(fd); _exit(0); } }
    handler(fd);
    for (int i = 1; i < workers; i++) wait(NULL);
    close(fd);
    return 0;
}
#endif

#endif /* U_MULTICORE_H */
