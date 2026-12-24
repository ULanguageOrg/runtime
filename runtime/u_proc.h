/* u_proc.h — running another program.
 * Uses fork/exec with an explicit argv rather than system(), because system()
 * hands the string to a shell: any interpolated value becomes an injection
 * vector. There is deliberately no "run this command line" entry point here.
 * NATIVE ONLY: neither WASI nor the browser has a process model, so this is
 * one of the few places where a target genuinely cannot participate. */
#ifndef U_PROC_H
#define U_PROC_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <errno.h>

typedef struct {
    int   exit_code;
    int   signaled;
    char* out;        /* stdout, heap; caller frees */
    size_t out_len;
    char* err;        /* stderr, heap; caller frees */
    size_t err_len;
    int   failed;     /* 1 when the process could not be started at all */
} UProcResult;

static inline void u_proc_free(UProcResult* r) {
    if (!r) return;
    free(r->out); free(r->err);
    r->out = r->err = NULL; r->out_len = r->err_len = 0;
}

static inline char* _u_proc_slurp(int fd, size_t* len) {
    size_t cap = 4096, n = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) return NULL;
    for (;;) {
        if (n + 1024 > cap) {
            cap *= 2;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        ssize_t got = read(fd, buf + n, cap - n - 1);
        if (got > 0) { n += (size_t)got; continue; }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
    buf[n] = 0;
    if (len) *len = n;
    return buf;
}

/* Run argv[0] with argv, capture stdout and stderr, wait, return the result.
   argv MUST be NULL-terminated. Nothing is passed through a shell. */
static inline UProcResult u_proc_run(char* const argv[]) {
    UProcResult r; memset(&r, 0, sizeof(r));
    int op[2], ep[2];
    if (pipe(op) != 0) { r.failed = 1; return r; }
    if (pipe(ep) != 0) { close(op[0]); close(op[1]); r.failed = 1; return r; }
    pid_t pid = fork();
    if (pid < 0) {
        close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
        r.failed = 1; return r;
    }
    if (pid == 0) {
        dup2(op[1], STDOUT_FILENO);
        dup2(ep[1], STDERR_FILENO);
        close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
        execvp(argv[0], argv);
        _exit(127);                    /* exec failed */
    }
    close(op[1]); close(ep[1]);
    r.out = _u_proc_slurp(op[0], &r.out_len);
    r.err = _u_proc_slurp(ep[0], &r.err_len);
    close(op[0]); close(ep[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    if (WIFEXITED(status))        r.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) { r.signaled = 1; r.exit_code = 128 + WTERMSIG(status); }
    return r;
}
static inline int u_proc_which(const char* prog, char* out, size_t cap) {
    const char* path = getenv("PATH");
    if (!path) return -1;
    char buf[4096]; snprintf(buf, sizeof(buf), "%s", path);
    char* save = NULL;
    for (char* dir = strtok_r(buf, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char cand[4096];
        snprintf(cand, sizeof(cand), "%s/%s", dir, prog);
        if (access(cand, X_OK) == 0) { snprintf(out, cap, "%s", cand); return 0; }
    }
    return -1;
}
#endif /* U_PROC_H */
