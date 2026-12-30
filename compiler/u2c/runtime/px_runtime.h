/*
 * px_runtime.h — Minimal C runtime for the selfhost compiler.
 *
 * These are the 120 primitives the word machine needs: memory operations,
 * POSIX I/O, math, regex (PCRE2), crypto (libsodium), bignum (libtommath),
 * and zlib.  Each is a thin wrapper around a libc/library call.
 *
 * The word machine itself (px_obj, px_test, px_op_*, GC, dispatch) is
 * implemented in U — this file is only the FFI floor.
 */

#ifndef PX_RUNTIME_H
#define PX_RUNTIME_H

#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <math.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <spawn.h>

/* Optional: compile with -DPXR_NO_SODIUM, -DPXR_NO_PCRE2, -DPXR_NO_BIGNUM,
 *           -DPXR_NO_ZLIB to stub out external library deps.              */

#ifndef PXR_NO_SODIUM
#include <sodium.h>
#endif

#ifndef PXR_NO_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#endif

#ifndef PXR_NO_BIGNUM
#include <tommath.h>
#endif

#ifndef PXR_NO_ZLIB
#include <zlib.h>
#endif

extern char **environ;

/* ── Memory ─────────────────────────────────────────────────────────── */

static inline int64_t px_alloc(int64_t bytes) {
    return (int64_t)(intptr_t)calloc(1, (size_t)bytes);
}

static inline int64_t px_resize(int64_t ptr, int64_t bytes) {
    return (int64_t)(intptr_t)realloc((void*)(intptr_t)ptr, (size_t)bytes);
}

static inline void px_free(int64_t ptr) {
    free((void*)(intptr_t)ptr);
}

static inline int64_t px_rd(int64_t base, int64_t index) {
    return ((int64_t*)(intptr_t)base)[index];
}

static inline void px_wr(int64_t base, int64_t index, int64_t value) {
    ((int64_t*)(intptr_t)base)[index] = value;
}

static inline int64_t px_byte(int64_t base, int64_t index) {
    return ((uint8_t*)(intptr_t)base)[index];
}

static inline void px_putbyte(int64_t base, int64_t index, int64_t value) {
    ((uint8_t*)(intptr_t)base)[index] = (uint8_t)value;
}

static inline double px_real(int64_t ptr) {
    return *(double*)(intptr_t)ptr;
}

static inline void px_putreal(int64_t ptr, double value) {
    *(double*)(intptr_t)ptr = value;
}

static inline void px_move(int64_t dst, int64_t src, int64_t bytes) {
    memmove((void*)(intptr_t)dst, (const void*)(intptr_t)src, (size_t)bytes);
}

static inline void px_zero(int64_t ptr, int64_t bytes) {
    memset((void*)(intptr_t)ptr, 0, (size_t)bytes);
}

static inline int64_t px_cmp(int64_t a, int64_t b, int64_t bytes) {
    return memcmp((const void*)(intptr_t)a, (const void*)(intptr_t)b, (size_t)bytes);
}

static inline int64_t px_scan(int64_t ptr, int64_t ch, int64_t bytes) {
    return (int64_t)(intptr_t)memchr((const void*)(intptr_t)ptr, (int)ch, (size_t)bytes);
}

/* ── String / pointer bridge ────────────────────────────────────────── */

static inline const char* px_cstring(int64_t ptr) {
    return (const char*)(intptr_t)ptr;
}

static inline int64_t px_address(const char* s) {
    return (int64_t)(intptr_t)s;
}

static inline int64_t px_strlen(int64_t ptr) {
    return (int64_t)strlen((const char*)(intptr_t)ptr);
}

/* ── Arithmetic ─────────────────────────────────────────────────────── */

static inline int64_t px_quot(int64_t a, int64_t b) {
    return a / b;
}

static inline int64_t px_modword(int64_t a, int64_t b) {
    return a % b;
}

static inline int64_t px_signedshift(int64_t a, int64_t b) {
    return a >> b;
}

static inline double px_powreal(double a, double b) {
    return pow(a, b);
}

static inline int64_t px_atoi(int64_t ptr, int64_t base) {
    return (int64_t)strtoll((const char*)(intptr_t)ptr, NULL, (int)base);
}

static inline double px_atof(int64_t ptr) {
    return strtod((const char*)(intptr_t)ptr, NULL);
}

static inline double px_readfloat(int64_t ptr, int64_t stop) {
    return strtod((const char*)(intptr_t)ptr, (char**)(intptr_t)stop);
}

/* ── Number formatting ──────────────────────────────────────────────── */

static inline int64_t px_integer(int64_t buf, int64_t size, int64_t value) {
    return snprintf((char*)(intptr_t)buf, (size_t)size, "%lld", (long long)value);
}

static inline int64_t px_fixedreal(int64_t buf, int64_t size, int64_t prec, double value) {
    return snprintf((char*)(intptr_t)buf, (size_t)size, "%.*f", (int)prec, value);
}

static inline int64_t px_scientific(int64_t buf, int64_t size, int64_t prec, double value) {
    return snprintf((char*)(intptr_t)buf, (size_t)size, "%.*e", (int)prec, value);
}

static inline int64_t px_decimal(int64_t buf, int64_t size, int64_t prec, double value) {
    return snprintf((char*)(intptr_t)buf, (size_t)size, "%.*g", (int)prec, value);
}

/* ── File descriptor I/O ────────────────────────────────────────────── */

static inline int64_t px_writefd(int64_t fd, int64_t buf, int64_t size) {
    return (int64_t)write((int)fd, (const void*)(intptr_t)buf, (size_t)size);
}

static inline int64_t px_readfd(int64_t fd, int64_t buf, int64_t size) {
    return (int64_t)read((int)fd, (void*)(intptr_t)buf, (size_t)size);
}

static inline int64_t px_closefd(int64_t fd) {
    return close((int)fd);
}

/* ── Buffered file I/O (FILE*) ──────────────────────────────────────── */

static inline int64_t px_fileopen(int64_t path, int64_t mode) {
    return (int64_t)(intptr_t)fopen((const char*)(intptr_t)path, (const char*)(intptr_t)mode);
}

static inline int64_t px_fileread(int64_t buf, int64_t size, int64_t stream) {
    return (int64_t)fread((void*)(intptr_t)buf, 1, (size_t)size, (FILE*)(intptr_t)stream);
}

static inline int64_t px_filewrite(int64_t buf, int64_t size, int64_t stream) {
    return (int64_t)fwrite((void*)(intptr_t)buf, 1, (size_t)size, (FILE*)(intptr_t)stream);
}

static inline int64_t px_fileerror(int64_t stream) {
    return ferror((FILE*)(intptr_t)stream);
}

static inline int64_t px_fileclose(int64_t stream) {
    return fclose((FILE*)(intptr_t)stream);
}

static inline int64_t px_fileno(int64_t stream) {
    return fileno((FILE*)(intptr_t)stream);
}

static inline void px_fileback(int64_t stream) {
    rewind((FILE*)(intptr_t)stream);
}

static inline int64_t px_tmpstream(void) {
    return (int64_t)(intptr_t)tmpfile();
}

static inline int64_t px_temppath(int64_t template) {
    return mkstemp((char*)(intptr_t)template);
}

/* ── Environment ────────────────────────────────────────────────────── */

static inline int64_t px_getenv(const char* name) {
    char* v = getenv(name);
    return (int64_t)(intptr_t)v;
}

static inline void px_exit(int64_t code) {
    exit((int)code);
}

static inline int64_t px_envptr(void) {
    return (int64_t)(intptr_t)environ;
}

/* ── Filesystem ─────────────────────────────────────────────────────── */

static inline int64_t px_getwd(int64_t buf, int64_t size) {
    return (int64_t)(intptr_t)getcwd((char*)(intptr_t)buf, (size_t)size);
}

static inline int64_t px_resolvepath(int64_t path) {
    return (int64_t)(intptr_t)realpath((const char*)(intptr_t)path, NULL);
}

static inline int64_t px_statbytes(void) {
    return (int64_t)sizeof(struct stat);
}

static inline int64_t px_statpath(int64_t path, int64_t buf) {
    return stat((const char*)(intptr_t)path, (struct stat*)(intptr_t)buf);
}

static inline int64_t px_statmode(int64_t buf) {
    return ((struct stat*)(intptr_t)buf)->st_mode;
}

static inline int64_t px_direopen(int64_t path) {
    return (int64_t)(intptr_t)opendir((const char*)(intptr_t)path);
}

static inline int64_t px_direread(int64_t dir) {
    return (int64_t)(intptr_t)readdir((DIR*)(intptr_t)dir);
}

static inline int64_t px_direclose(int64_t dir) {
    return closedir((DIR*)(intptr_t)dir);
}

static inline int64_t px_direname(int64_t entry) {
    return (int64_t)(intptr_t)((struct dirent*)(intptr_t)entry)->d_name;
}

static inline int64_t px_newdir(int64_t path, int64_t mode) {
    return mkdir((const char*)(intptr_t)path, (mode_t)mode);
}

static inline int64_t px_chmodfile(int64_t path, int64_t mode) {
    return chmod((const char*)(intptr_t)path, (mode_t)mode);
}

static inline int64_t px_unlinkfile(int64_t path) {
    return unlink((const char*)(intptr_t)path);
}

static inline int64_t px_deldir(int64_t path) {
    return rmdir((const char*)(intptr_t)path);
}

static inline int64_t px_tempdir(int64_t template) {
    return (int64_t)(intptr_t)mkdtemp((char*)(intptr_t)template);
}

/* ── Errors ─────────────────────────────────────────────────────────── */

static inline int64_t px_errorno(void) {
    return errno;
}

static inline int64_t px_invalidsequence(void) {
    return EILSEQ;
}

static inline int64_t px_errormsg(int64_t code) {
    return (int64_t)(intptr_t)strerror((int)code);
}

/* ── Process control ────────────────────────────────────────────────── */

static inline int64_t px_actionsize(void) {
    return (int64_t)sizeof(posix_spawn_file_actions_t);
}

static inline int64_t px_actioninit(int64_t actions) {
    return posix_spawn_file_actions_init((posix_spawn_file_actions_t*)(intptr_t)actions);
}

static inline int64_t px_actionfree(int64_t actions) {
    return posix_spawn_file_actions_destroy((posix_spawn_file_actions_t*)(intptr_t)actions);
}

static inline int64_t px_actiondup(int64_t actions, int64_t fd, int64_t newfd) {
    return posix_spawn_file_actions_adddup2(
        (posix_spawn_file_actions_t*)(intptr_t)actions, (int)fd, (int)newfd);
}

static inline int64_t px_actioncwd(int64_t actions, int64_t path) {
#ifdef __APPLE__
    return posix_spawn_file_actions_addchdir_np(
        (posix_spawn_file_actions_t*)(intptr_t)actions, (const char*)(intptr_t)path);
#else
    /* Linux glibc 2.29+ */
    return posix_spawn_file_actions_addchdir_np(
        (posix_spawn_file_actions_t*)(intptr_t)actions, (const char*)(intptr_t)path);
#endif
}

static inline int64_t px_startproc(int64_t pidp, int64_t prog, int64_t actions,
                                    int64_t argv, int64_t envp) {
    return posix_spawnp((pid_t*)(intptr_t)pidp, (const char*)(intptr_t)prog,
                        (posix_spawn_file_actions_t*)(intptr_t)actions, NULL,
                        (char* const*)(intptr_t)argv, (char* const*)(intptr_t)envp);
}

static inline int64_t px_trywait(int64_t pid, int64_t status) {
    return waitpid((pid_t)pid, (int*)(intptr_t)status, WNOHANG);
}

static inline int64_t px_waitproc(int64_t pid, int64_t status) {
    return waitpid((pid_t)pid, (int*)(intptr_t)status, 0);
}

static inline int64_t px_endchild(int64_t pid) {
    return kill((pid_t)pid, SIGKILL);
}

static inline int64_t px_interrupted(void) {
    return EINTR;
}

static inline int64_t px_exited(int64_t status) {
    int s = (int)status;
    return WIFEXITED(s);
}

static inline int64_t px_exitcode(int64_t status) {
    int s = (int)status;
    return WEXITSTATUS(s);
}

static inline int64_t px_termsig(int64_t status) {
    int s = (int)status;
    return WTERMSIG(s);
}

/* ── Time ───────────────────────────────────────────────────────────── */

static inline int64_t px_timestamp(void) {
    return (int64_t)time(NULL);
}

static inline int64_t px_gmt(int64_t timep) {
    return (int64_t)(intptr_t)gmtime((const time_t*)(intptr_t)timep);
}

static inline int64_t px_timeformat(int64_t buf, int64_t size, int64_t fmt, int64_t tm) {
    return (int64_t)strftime((char*)(intptr_t)buf, (size_t)size,
                              (const char*)(intptr_t)fmt, (const struct tm*)(intptr_t)tm);
}

static inline int64_t px_nowmonotonic(int64_t buf) {
    return clock_gettime(CLOCK_MONOTONIC, (struct timespec*)(intptr_t)buf);
}

static inline int64_t px_msdelay(int64_t us) {
    return usleep((useconds_t)us);
}

/* ── Args ───────────────────────────────────────────────────────────── */

static inline void px_argrelease(void* args) {
    /* The arg list is managed by u_runtime — this is a no-op in the
     * selfhost since the args live on the C stack. */
    (void)args;
}

/* ── Crypto (libsodium) ─────────────────────────────────────────────── */

#ifndef PXR_NO_SODIUM
static inline int64_t px_sodium(void) { return sodium_init(); }
static inline void px_randomdata(int64_t buf, int64_t size) {
    randombytes_buf((void*)(intptr_t)buf, (size_t)size);
}
static inline int64_t px_shasize(void) { return sizeof(crypto_hash_sha256_state); }
static inline int64_t px_shalongsize(void) { return sizeof(crypto_hash_sha512_state); }
static inline int64_t px_shainit(int64_t state) {
    return crypto_hash_sha256_init((crypto_hash_sha256_state*)(intptr_t)state);
}
static inline int64_t px_shalonginit(int64_t state) {
    return crypto_hash_sha512_init((crypto_hash_sha512_state*)(intptr_t)state);
}
static inline int64_t px_shaadd(int64_t state, int64_t data, int64_t len) {
    return crypto_hash_sha256_update(
        (crypto_hash_sha256_state*)(intptr_t)state, (const unsigned char*)(intptr_t)data, (unsigned long long)len);
}
static inline int64_t px_shalongadd(int64_t state, int64_t data, int64_t len) {
    return crypto_hash_sha512_update(
        (crypto_hash_sha512_state*)(intptr_t)state, (const unsigned char*)(intptr_t)data, (unsigned long long)len);
}
static inline int64_t px_shaend(int64_t state, int64_t out) {
    return crypto_hash_sha256_final((crypto_hash_sha256_state*)(intptr_t)state, (unsigned char*)(intptr_t)out);
}
static inline int64_t px_shalongend(int64_t state, int64_t out) {
    return crypto_hash_sha512_final((crypto_hash_sha512_state*)(intptr_t)state, (unsigned char*)(intptr_t)out);
}
static inline int64_t px_keypair(int64_t pk, int64_t sk, int64_t seed) {
    return crypto_sign_seed_keypair((unsigned char*)(intptr_t)pk, (unsigned char*)(intptr_t)sk,
                                    (const unsigned char*)(intptr_t)seed);
}
static inline int64_t px_signbytes(int64_t sig, int64_t msg, int64_t len, int64_t sk) {
    return crypto_sign_detached((unsigned char*)(intptr_t)sig, NULL,
                                 (const unsigned char*)(intptr_t)msg, (unsigned long long)len,
                                 (const unsigned char*)(intptr_t)sk);
}
static inline int64_t px_verifybytes(int64_t sig, int64_t msg, int64_t len, int64_t pk) {
    return crypto_sign_verify_detached((const unsigned char*)(intptr_t)sig,
                                        (const unsigned char*)(intptr_t)msg, (unsigned long long)len,
                                        (const unsigned char*)(intptr_t)pk);
}
static inline void px_wipe(int64_t ptr, int64_t size) {
    sodium_memzero((void*)(intptr_t)ptr, (size_t)size);
}
#else
/* Stubs when libsodium is not available */
static inline int64_t px_sodium(void) { return -1; }
static inline void px_randomdata(int64_t b, int64_t s) { (void)b; (void)s; }
static inline int64_t px_shasize(void) { return 0; }
static inline int64_t px_shalongsize(void) { return 0; }
static inline int64_t px_shainit(int64_t s) { (void)s; return -1; }
static inline int64_t px_shalonginit(int64_t s) { (void)s; return -1; }
static inline int64_t px_shaadd(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_shalongadd(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_shaend(int64_t a, int64_t b) { (void)a;(void)b; return -1; }
static inline int64_t px_shalongend(int64_t a, int64_t b) { (void)a;(void)b; return -1; }
static inline int64_t px_keypair(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_signbytes(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a;(void)b;(void)c;(void)d; return -1; }
static inline int64_t px_verifybytes(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a;(void)b;(void)c;(void)d; return -1; }
static inline void px_wipe(int64_t p, int64_t s) { memset((void*)(intptr_t)p, 0, (size_t)s); }
#endif

/* ── Bignum (libtommath) ────────────────────────────────────────────── */

#ifndef PXR_NO_BIGNUM
static inline int64_t px_bigsize(void) { return sizeof(mp_int); }
static inline int64_t px_biginit(int64_t p) { return mp_init((mp_int*)(intptr_t)p); }
static inline void px_bigclear(int64_t p) { mp_clear((mp_int*)(intptr_t)p); }
static inline int64_t px_bigread(int64_t p, int64_t s) {
    return mp_read_radix((mp_int*)(intptr_t)p, (const char*)(intptr_t)s, 10);
}
static inline int64_t px_biglen(int64_t p, int64_t out) {
    size_t sz;
    mp_err err = mp_radix_size((mp_int*)(intptr_t)p, 10, &sz);
    if (out) *(int64_t*)(intptr_t)out = (int64_t)sz;
    return err;
}
static inline int64_t px_bigtext(int64_t p, int64_t buf, int64_t size) {
    return mp_to_radix((mp_int*)(intptr_t)p, (char*)(intptr_t)buf, (size_t)size, NULL, 10);
}
static inline int64_t px_bigadd(int64_t a, int64_t b, int64_t c) {
    return mp_add((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigsub(int64_t a, int64_t b, int64_t c) {
    return mp_sub((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigmul(int64_t a, int64_t b, int64_t c) {
    return mp_mul((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigdiv(int64_t a, int64_t b, int64_t c) {
    return mp_div((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c, NULL);
}
static inline int64_t px_bigmod(int64_t a, int64_t b, int64_t c) {
    return mp_mod((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigleft(int64_t a, int64_t bits, int64_t c) {
    return mp_mul_2d((mp_int*)(intptr_t)a, (int)bits, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigright(int64_t a, int64_t bits, int64_t c) {
    return mp_signed_rsh((mp_int*)(intptr_t)a, (int)bits, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigor(int64_t a, int64_t b, int64_t c) {
    return mp_or((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigand(int64_t a, int64_t b, int64_t c) {
    return mp_and((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigxor(int64_t a, int64_t b, int64_t c) {
    return mp_xor((mp_int*)(intptr_t)a, (mp_int*)(intptr_t)b, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigpow(int64_t a, int64_t exp, int64_t c) {
    return mp_expt_n((mp_int*)(intptr_t)a, (int)exp, (mp_int*)(intptr_t)c);
}
static inline int64_t px_bigpowmod(int64_t base, int64_t exp, int64_t mod, int64_t c) {
    return mp_exptmod((mp_int*)(intptr_t)base, (mp_int*)(intptr_t)exp,
                       (mp_int*)(intptr_t)mod, (mp_int*)(intptr_t)c);
}
#else
static inline int64_t px_bigsize(void) { return 0; }
static inline int64_t px_biginit(int64_t p) { (void)p; return -1; }
static inline void px_bigclear(int64_t p) { (void)p; }
static inline int64_t px_bigread(int64_t a, int64_t b) { (void)a;(void)b; return -1; }
static inline int64_t px_biglen(int64_t a, int64_t b) { (void)a;(void)b; return -1; }
static inline int64_t px_bigtext(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigadd(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigsub(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigmul(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigdiv(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigmod(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigleft(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigright(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigor(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigand(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigxor(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigpow(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
static inline int64_t px_bigpowmod(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a;(void)b;(void)c;(void)d; return -1; }
#endif

/* ── Regex (PCRE2) ──────────────────────────────────────────────────── */

#ifndef PXR_NO_PCRE2
static inline int64_t px_renew(int64_t pattern, int64_t len, int64_t opts,
                                int64_t errcode, int64_t erroff) {
    return (int64_t)(intptr_t)pcre2_compile(
        (PCRE2_SPTR)(intptr_t)pattern, (PCRE2_SIZE)len, (uint32_t)opts,
        (int*)(intptr_t)errcode, (PCRE2_SIZE*)(intptr_t)erroff, NULL);
}
static inline void px_refree(int64_t code) {
    pcre2_code_free((pcre2_code*)(intptr_t)code);
}
static inline int64_t px_rematchdata(int64_t code) {
    return (int64_t)(intptr_t)pcre2_match_data_create_from_pattern(
        (pcre2_code*)(intptr_t)code, NULL);
}
static inline void px_rematchfree(int64_t md) {
    pcre2_match_data_free((pcre2_match_data*)(intptr_t)md);
}
static inline int64_t px_reexec(int64_t code, int64_t subject, int64_t len,
                                 int64_t start, int64_t opts, int64_t md) {
    return pcre2_match((pcre2_code*)(intptr_t)code, (PCRE2_SPTR)(intptr_t)subject,
                        (PCRE2_SIZE)len, (PCRE2_SIZE)start, (uint32_t)opts,
                        (pcre2_match_data*)(intptr_t)md, NULL);
}
static inline int64_t px_revectors(int64_t md) {
    return (int64_t)(intptr_t)pcre2_get_ovector_pointer((pcre2_match_data*)(intptr_t)md);
}
static inline int64_t px_recount(int64_t md) {
    return (int64_t)pcre2_get_ovector_count((pcre2_match_data*)(intptr_t)md);
}
static inline int64_t px_rekey(int64_t code, int64_t name) {
    return pcre2_substring_number_from_name((pcre2_code*)(intptr_t)code, (PCRE2_SPTR)(intptr_t)name);
}
static inline int64_t px_reerror(int64_t errcode, int64_t buf, int64_t size) {
    return pcre2_get_error_message((int)errcode, (PCRE2_UCHAR*)(intptr_t)buf, (PCRE2_SIZE)size);
}
#else
static inline int64_t px_renew(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a;(void)b;(void)c;(void)d;(void)e; return 0; }
static inline void px_refree(int64_t a) { (void)a; }
static inline int64_t px_rematchdata(int64_t a) { (void)a; return 0; }
static inline void px_rematchfree(int64_t a) { (void)a; }
static inline int64_t px_reexec(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f) { (void)a;(void)b;(void)c;(void)d;(void)e;(void)f; return -1; }
static inline int64_t px_revectors(int64_t a) { (void)a; return 0; }
static inline int64_t px_recount(int64_t a) { (void)a; return 0; }
static inline int64_t px_rekey(int64_t a, int64_t b) { (void)a;(void)b; return -1; }
static inline int64_t px_reerror(int64_t a, int64_t b, int64_t c) { (void)a;(void)b;(void)c; return -1; }
#endif

/* ── Compression (zlib) ─────────────────────────────────────────────── */

#ifndef PXR_NO_ZLIB
static inline int64_t px_unzipdata(int64_t dst, int64_t dstp, int64_t src, int64_t srclen) {
    return (int64_t)uncompress((Bytef*)(intptr_t)dst, (uLongf*)(intptr_t)dstp,
                                (const Bytef*)(intptr_t)src, (uLong)srclen);
}
#else
static inline int64_t px_unzipdata(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a;(void)b;(void)c;(void)d; return -1; }
#endif

#endif /* PX_RUNTIME_H */
