/* u_env.h — environment, process arguments, exit, and identity.
 *
 * TARGET NOTE: this is the clearest case of one interface / three backends.
 * Natively everything works. On WASI, env vars and argv are provided by the
 * host (wasi-libc maps them), so getenv/args work. In a BROWSER there is no
 * process environment at all — getenv returns NULL and args are empty rather
 * than failing, so portable code degrades instead of breaking.
 */
#ifndef U_ENV_H
#define U_ENV_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#if !defined(__wasm__)
#include <unistd.h>
#endif

/* ── Environment ────────────────────────────────────────────────── */
static inline const char* u_env_get(const char* name) {
    const char* v = getenv(name);
    return v ? v : "";
}
static inline int u_env_has(const char* name) { return getenv(name) != NULL; }
static inline const char* u_env_or(const char* name, const char* fallback) {
    const char* v = getenv(name);
    return (v && *v) ? v : fallback;
}
static inline int u_env_set(const char* name, const char* value) {
#if defined(__wasm__)
    (void)name; (void)value; return -1;   /* no writable env on wasm */
#else
    return setenv(name, value, 1);
#endif
}
static inline int u_env_get_int(const char* name, int fallback) {
    const char* v = getenv(name);
    if (!v || !*v) return fallback;
    char* end = NULL;
    long n = strtol(v, &end, 10);
    return (end && *end == 0) ? (int)n : fallback;
}

/* ── Arguments ──────────────────────────────────────────────────── */
/* argc/argv are captured once at startup; a U `main` shim calls this. */
static int    _u_argc = 0;
static char** _u_argv = NULL;
static inline void u_env_set_args(int argc, char** argv) {
    _u_argc = argc; _u_argv = argv;
}
static inline int u_env_arg_count(void) { return _u_argc; }
static inline const char* u_env_arg(int i) {
    return (i >= 0 && i < _u_argc && _u_argv) ? _u_argv[i] : "";
}

/* ── Process ────────────────────────────────────────────────────── */
static inline void u_env_exit(int code) { exit(code); }

static inline int u_env_cwd(char* out, size_t cap) {
#if defined(__wasm__)
    if (cap) out[0] = 0; return -1;       /* wasm has no cwd concept */
#else
    return getcwd(out, cap) ? 0 : -1;
#endif
}
static inline int64_t u_env_pid(void) {
#if defined(__wasm__)
    return 0;
#else
    return (int64_t)getpid();
#endif
}
static inline int u_env_hostname(char* out, size_t cap) {
#if defined(__wasm__)
    if (cap) out[0] = 0; return -1;
#else
    return gethostname(out, cap);
#endif
}
#endif /* U_ENV_H */
