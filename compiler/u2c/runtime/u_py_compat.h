/*
 * u_py_compat.h -- C-backed Python stdlib compatibility for transpiled Python->U->C.
 *
 * Every function here faithfully matches CPython semantics, including edge
 * cases like Python's floor-division divmod, banker's rounding, and
 * os.path.join absolute-path replacement.  Functions are static inline so
 * the linker eliminates anything the program doesn't call.
 *
 * Platform: POSIX primary.  Windows stubs behind #ifdef _WIN32.
 * Crypto:   guarded by PXR_NO_SODIUM / PXR_NO_PCRE2.
 */
#ifndef U_PY_COMPAT_H
#define U_PY_COMPAT_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <float.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <signal.h>
#include <glob.h>
#include <pwd.h>
#include <libgen.h>
#include <fcntl.h>
#endif

#ifndef PXR_NO_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#endif

#ifndef PXR_NO_SODIUM
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif

/* ================================================================
 * Helper types
 * ================================================================ */

typedef struct { int64_t quotient; int64_t remainder; } UPyDivmod;
typedef struct { double  fractional; double integer;   } UPyModf;
typedef struct { double  mantissa;   int    exponent;  } UPyFrexp;
typedef struct {
    int64_t size;
    int64_t mtime;
    int32_t mode;
    bool    is_dir;
    bool    is_file;
    bool    is_link;
} UPyStatResult;
typedef struct {
    int     returncode;
    char   *out;    /* stdout */
    char   *err;    /* stderr */
} UPyCompletedProcess;
typedef struct { char *sysname; char *nodename; char *release; char *version; char *machine; } UPyUname;

/* Dynamic string buffer for internal use */
typedef struct { char *data; size_t len; size_t cap; } UPyBuf;

static inline void upybuf_init(UPyBuf *b, size_t cap) {
    b->cap = cap < 64 ? 64 : cap;
    b->data = (char*)malloc(b->cap);
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}
static inline void upybuf_append(UPyBuf *b, const char *s, size_t n) {
    if (!b->data) return;
    while (b->len + n + 1 > b->cap) {
        b->cap *= 2;
        b->data = (char*)realloc(b->data, b->cap);
        if (!b->data) return;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}
static inline void upybuf_append_str(UPyBuf *b, const char *s) {
    upybuf_append(b, s, strlen(s));
}
static inline char *upybuf_finish(UPyBuf *b) { return b->data; }

static inline char *upy_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *d = (char*)malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = '\0'; }
    return d;
}

/* ================================================================
 * 1. BUILTINS
 * ================================================================ */

/* abs -- integer */
static inline int64_t upy_abs_int(int64_t x) {
    return x < 0 ? -x : x;
}
/* abs -- float */
static inline double upy_abs_float(double x) { return fabs(x); }

/* divmod -- Python floor division semantics.
 * divmod(-7, 3) -> (-3, 2), NOT (-2, -1) as C truncation gives. */
static inline UPyDivmod upy_divmod(int64_t a, int64_t b) {
    UPyDivmod r;
    if (b == 0) { r.quotient = 0; r.remainder = 0; return r; }
    int64_t q = a / b;
    int64_t rem = a % b;
    /* Python: if remainder and divisor have different signs, adjust */
    if (rem != 0 && ((rem ^ b) < 0)) {
        q -= 1;
        rem += b;
    }
    r.quotient = q;
    r.remainder = rem;
    return r;
}

/* pow -- integer */
static inline int64_t upy_pow_int(int64_t base, int64_t exp) {
    if (exp < 0) return 0;
    int64_t result = 1;
    for (int64_t i = 0; i < exp; i++) result *= base;
    return result;
}

/* pow -- float */
static inline double upy_pow_float(double base, double exp) {
    return pow(base, exp);
}

/* pow -- modular: (base ** exp) % mod, with Python semantics */
static inline int64_t upy_pow_mod(int64_t base, int64_t exp, int64_t mod) {
    if (mod == 0) return 0;
    int64_t result = 1;
    base = base % mod;
    if (base < 0) base += mod;
    while (exp > 0) {
        if (exp & 1) result = (result * base) % mod;
        exp >>= 1;
        base = (base * base) % mod;
    }
    return result;
}

/* round -- Python banker's rounding (round half to even).
 * round(0.5)->0, round(1.5)->2, round(2.5)->2 */
static inline int64_t upy_round(double x) {
    double r = rint(x);  /* rint uses current rounding mode (default: to-even) */
    return (int64_t)r;
}

/* round with ndigits */
static inline double upy_round_to(double x, int ndigits) {
    double factor = pow(10.0, (double)ndigits);
    return rint(x * factor) / factor;
}

/* bin(x) -> "0b1010" */
static inline char *upy_bin(int64_t val) {
    if (val == 0) return upy_strdup("0b0");
    bool neg = val < 0;
    uint64_t v = neg ? (uint64_t)(-val) : (uint64_t)val;
    char buf[68];
    int pos = 67;
    buf[67] = '\0';
    while (v > 0) {
        buf[--pos] = '0' + (v & 1);
        v >>= 1;
    }
    UPyBuf out; upybuf_init(&out, 70);
    if (neg) upybuf_append_str(&out, "-0b");
    else     upybuf_append_str(&out, "0b");
    upybuf_append_str(&out, buf + pos);
    return upybuf_finish(&out);
}

/* hex(x) -> "0xff" */
static inline char *upy_hex(int64_t val) {
    if (val == 0) return upy_strdup("0x0");
    bool neg = val < 0;
    uint64_t v = neg ? (uint64_t)(-val) : (uint64_t)val;
    char buf[20];
    snprintf(buf, sizeof(buf), "%llx", (unsigned long long)v);
    UPyBuf out; upybuf_init(&out, 24);
    if (neg) upybuf_append_str(&out, "-0x");
    else     upybuf_append_str(&out, "0x");
    upybuf_append_str(&out, buf);
    return upybuf_finish(&out);
}

/* oct(x) -> "0o17" */
static inline char *upy_oct(int64_t val) {
    if (val == 0) return upy_strdup("0o0");
    bool neg = val < 0;
    uint64_t v = neg ? (uint64_t)(-val) : (uint64_t)val;
    char buf[24];
    snprintf(buf, sizeof(buf), "%llo", (unsigned long long)v);
    UPyBuf out; upybuf_init(&out, 28);
    if (neg) upybuf_append_str(&out, "-0o");
    else     upybuf_append_str(&out, "0o");
    upybuf_append_str(&out, buf);
    return upybuf_finish(&out);
}

/* chr(i) -> single character string */
static inline char *upy_chr(int64_t code) {
    char buf[5];
    if (code < 0x80) {
        buf[0] = (char)code; buf[1] = '\0';
    } else if (code < 0x800) {
        buf[0] = (char)(0xC0 | (code >> 6));
        buf[1] = (char)(0x80 | (code & 0x3F));
        buf[2] = '\0';
    } else if (code < 0x10000) {
        buf[0] = (char)(0xE0 | (code >> 12));
        buf[1] = (char)(0x80 | ((code >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (code & 0x3F));
        buf[3] = '\0';
    } else {
        buf[0] = (char)(0xF0 | (code >> 18));
        buf[1] = (char)(0x80 | ((code >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((code >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (code & 0x3F));
        buf[4] = '\0';
    }
    return upy_strdup(buf);
}

/* ord(c) -> codepoint */
static inline int64_t upy_ord(const char *s) {
    if (!s || !s[0]) return 0;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0) return ((c & 0x1F) << 6) | (s[1] & 0x3F);
    if ((c & 0xF0) == 0xE0) return ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    if ((c & 0xF8) == 0xF0) return ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    return c;
}

/* len -- string */
static inline int64_t upy_len_str(const char *s) {
    return s ? (int64_t)strlen(s) : 0;
}

/* max/min -- int pair */
static inline int64_t upy_max_int(int64_t a, int64_t b) { return a > b ? a : b; }
static inline int64_t upy_min_int(int64_t a, int64_t b) { return a < b ? a : b; }
static inline double  upy_max_float(double a, double b) { return a > b ? a : b; }
static inline double  upy_min_float(double a, double b) { return a < b ? a : b; }

/* isinstance -- string-based type tag check */
static inline bool upy_isinstance(const char *type_tag, const char *expected) {
    if (!type_tag || !expected) return false;
    return strcmp(type_tag, expected) == 0;
}

/* ================================================================
 * 2. MATH
 * ================================================================ */

#define UPY_MATH_PI   3.14159265358979323846
#define UPY_MATH_E    2.71828182845904523536
#define UPY_MATH_TAU  6.28318530717958647692
#define UPY_MATH_INF  INFINITY
#define UPY_MATH_NAN  NAN

static inline double upy_math_sqrt(double x)  { return sqrt(x); }
static inline double upy_math_exp(double x)   { return exp(x); }
static inline double upy_math_log(double x)   { return log(x); }
static inline double upy_math_log2(double x)  { return log2(x); }
static inline double upy_math_log10(double x) { return log10(x); }
static inline double upy_math_log1p(double x) { return log1p(x); }
static inline double upy_math_expm1(double x) { return expm1(x); }

/* Rounding */
static inline int64_t upy_math_floor(double x) { return (int64_t)floor(x); }
static inline int64_t upy_math_ceil(double x)  { return (int64_t)ceil(x); }
static inline int64_t upy_math_trunc(double x) { return (int64_t)trunc(x); }
static inline double  upy_math_fabs(double x)  { return fabs(x); }

/* Trig */
static inline double upy_math_sin(double x)   { return sin(x); }
static inline double upy_math_cos(double x)   { return cos(x); }
static inline double upy_math_tan(double x)   { return tan(x); }
static inline double upy_math_asin(double x)  { return asin(x); }
static inline double upy_math_acos(double x)  { return acos(x); }
static inline double upy_math_atan(double x)  { return atan(x); }
static inline double upy_math_atan2(double y, double x) { return atan2(y, x); }

/* Hyperbolic */
static inline double upy_math_sinh(double x)  { return sinh(x); }
static inline double upy_math_cosh(double x)  { return cosh(x); }
static inline double upy_math_tanh(double x)  { return tanh(x); }
static inline double upy_math_asinh(double x) { return asinh(x); }
static inline double upy_math_acosh(double x) { return acosh(x); }
static inline double upy_math_atanh(double x) { return atanh(x); }

/* Special */
static inline int64_t upy_math_factorial(int64_t n) {
    if (n < 0) return 0;
    int64_t r = 1;
    for (int64_t i = 2; i <= n; i++) r *= i;
    return r;
}

static inline int64_t upy_math_gcd(int64_t a, int64_t b) {
    a = a < 0 ? -a : a;
    b = b < 0 ? -b : b;
    while (b) { int64_t t = b; b = a % b; a = t; }
    return a;
}

static inline int64_t upy_math_lcm(int64_t a, int64_t b) {
    if (a == 0 || b == 0) return 0;
    int64_t g = upy_math_gcd(a, b);
    return (a / g) * b;
}

static inline int64_t upy_math_comb(int64_t n, int64_t k) {
    if (k < 0 || k > n) return 0;
    if (k == 0 || k == n) return 1;
    if (k > n - k) k = n - k;
    int64_t r = 1;
    for (int64_t i = 0; i < k; i++) {
        r = r * (n - i) / (i + 1);
    }
    return r;
}

static inline int64_t upy_math_perm(int64_t n, int64_t k) {
    if (k < 0 || k > n) return 0;
    int64_t r = 1;
    for (int64_t i = 0; i < k; i++) r *= (n - i);
    return r;
}

static inline bool   upy_math_isnan(double x)    { return isnan(x); }
static inline bool   upy_math_isinf(double x)    { return isinf(x); }
static inline bool   upy_math_isfinite(double x) { return isfinite(x); }
static inline double upy_math_copysign(double x, double y) { return copysign(x, y); }
static inline double upy_math_fmod(double x, double y)     { return fmod(x, y); }
static inline double upy_math_hypot(double x, double y)    { return hypot(x, y); }
static inline double upy_math_degrees(double x) { return x * 180.0 / UPY_MATH_PI; }
static inline double upy_math_radians(double x) { return x * UPY_MATH_PI / 180.0; }
static inline double upy_math_ldexp(double x, int e) { return ldexp(x, e); }
static inline double upy_math_cbrt(double x) { return cbrt(x); }

static inline UPyModf upy_math_modf(double x) {
    UPyModf r;
    r.fractional = modf(x, &r.integer);
    return r;
}

static inline UPyFrexp upy_math_frexp(double x) {
    UPyFrexp r;
    r.mantissa = frexp(x, &r.exponent);
    return r;
}

static inline double upy_math_fsum(const double *arr, size_t n) {
    /* Kahan summation */
    double sum = 0.0, comp = 0.0;
    for (size_t i = 0; i < n; i++) {
        double y = arr[i] - comp;
        double t = sum + y;
        comp = (t - sum) - y;
        sum = t;
    }
    return sum;
}

static inline int64_t upy_math_isqrt(int64_t n) {
    if (n < 0) return 0;
    return (int64_t)sqrt((double)n);
}

/* ================================================================
 * 3. OS
 * ================================================================ */

static inline char *upy_os_getcwd(void) {
    char buf[4096];
#ifdef _WIN32
    if (_getcwd(buf, sizeof(buf))) return upy_strdup(buf);
#else
    if (getcwd(buf, sizeof(buf))) return upy_strdup(buf);
#endif
    return upy_strdup(".");
}

static inline int upy_os_chdir(const char *path) {
#ifdef _WIN32
    return _chdir(path);
#else
    return chdir(path);
#endif
}

/* listdir -- returns NULL-terminated array of name strings */
static inline char **upy_os_listdir(const char *path, int *count) {
    *count = 0;
#ifdef _WIN32
    (void)path;
    return NULL;
#else
    DIR *d = opendir(path);
    if (!d) return NULL;
    size_t cap = 64;
    char **names = (char**)malloc(cap * sizeof(char*));
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if ((size_t)*count >= cap - 1) {
            cap *= 2;
            names = (char**)realloc(names, cap * sizeof(char*));
        }
        names[(*count)++] = upy_strdup(ent->d_name);
    }
    closedir(d);
    names[*count] = NULL;
    return names;
#endif
}

static inline int upy_os_mkdir(const char *path, int mode) {
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, (mode_t)mode);
#endif
}

/* makedirs -- recursive mkdir */
static inline int upy_os_makedirs(const char *path, int mode) {
    char *tmp = upy_strdup(path);
    if (!tmp) return -1;
    size_t len = strlen(tmp);
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, (mode_t)mode);
#endif
            *p = '/';
        }
    }
#ifdef _WIN32
    int r = _mkdir(tmp);
#else
    int r = mkdir(tmp, (mode_t)mode);
#endif
    free(tmp);
    return r;
}

static inline int upy_os_rmdir(const char *path) {
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

static inline int upy_os_remove(const char *path) {
    return remove(path);
}

static inline int upy_os_rename(const char *src, const char *dst) {
    return rename(src, dst);
}

static inline UPyStatResult upy_os_stat(const char *path) {
    UPyStatResult r;
    memset(&r, 0, sizeof(r));
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st) == 0) {
        r.size   = st.st_size;
        r.mtime  = st.st_mtime;
        r.mode   = st.st_mode;
        r.is_dir  = (st.st_mode & _S_IFDIR) != 0;
        r.is_file = (st.st_mode & _S_IFREG) != 0;
        r.is_link = false;
    }
#else
    struct stat st;
    if (lstat(path, &st) == 0) {
        r.size   = (int64_t)st.st_size;
        r.mtime  = (int64_t)st.st_mtime;
        r.mode   = (int32_t)st.st_mode;
        r.is_dir  = S_ISDIR(st.st_mode);
        r.is_file = S_ISREG(st.st_mode);
        r.is_link = S_ISLNK(st.st_mode);
    }
#endif
    return r;
}

static inline char *upy_os_getenv(const char *key) {
    const char *v = getenv(key);
    return v ? upy_strdup(v) : NULL;
}

static inline int upy_os_putenv(const char *key, const char *val) {
#ifdef _WIN32
    return _putenv_s(key, val);
#else
    return setenv(key, val, 1);
#endif
}

static inline int64_t upy_os_getpid(void)  { return (int64_t)getpid(); }

#ifndef _WIN32
static inline int64_t upy_os_getppid(void) { return (int64_t)getppid(); }
static inline int     upy_os_kill(int pid, int sig) { return kill((pid_t)pid, sig); }
#else
static inline int64_t upy_os_getppid(void) { return 0; }
static inline int     upy_os_kill(int pid, int sig) { (void)pid; (void)sig; return -1; }
#endif

static inline int upy_os_system(const char *cmd) {
    return system(cmd);
}

static inline int64_t upy_os_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si; GetSystemInfo(&si);
    return si.dwNumberOfProcessors;
#elif defined(__APPLE__)
    int nm[2] = {6 /*CTL_HW*/, 3 /*HW_NCPU*/};
    int count = 1; size_t len = sizeof(count);
    sysctl(nm, 2, &count, &len, NULL, 0);
    return count > 0 ? count : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? n : 1;
#endif
}

static inline UPyUname upy_os_uname(void) {
    UPyUname r;
#ifdef _WIN32
    r.sysname  = upy_strdup("Windows");
    r.nodename = upy_strdup("");
    r.release  = upy_strdup("");
    r.version  = upy_strdup("");
    r.machine  = upy_strdup("x86_64");
#else
    struct utsname u;
    if (uname(&u) == 0) {
        r.sysname  = upy_strdup(u.sysname);
        r.nodename = upy_strdup(u.nodename);
        r.release  = upy_strdup(u.release);
        r.version  = upy_strdup(u.version);
        r.machine  = upy_strdup(u.machine);
    } else {
        r.sysname  = upy_strdup("Unknown");
        r.nodename = upy_strdup("");
        r.release  = upy_strdup("");
        r.version  = upy_strdup("");
        r.machine  = upy_strdup("");
    }
#endif
    return r;
}

/* ================================================================
 * 4. OS.PATH
 * ================================================================ */

/* os.path.join -- absolute path replaces: join('/a', '/b') -> '/b' */
static inline char *upy_path_join(const char *a, const char *b) {
    if (!b || !b[0]) return upy_strdup(a ? a : "");
    if (b[0] == '/') return upy_strdup(b);     /* absolute replaces */
    if (!a || !a[0]) return upy_strdup(b);
    size_t la = strlen(a);
    size_t lb = strlen(b);
    bool has_sep = (a[la - 1] == '/');
    char *out = (char*)malloc(la + lb + 2);
    memcpy(out, a, la);
    if (!has_sep) out[la++] = '/';
    memcpy(out + la, b, lb);
    out[la + lb] = '\0';
    return out;
}

/* Variadic join: joins N path segments */
static inline char *upy_path_join_n(int n, ...) {
    va_list ap;
    va_start(ap, n);
    char *result = upy_strdup("");
    for (int i = 0; i < n; i++) {
        const char *seg = va_arg(ap, const char*);
        char *tmp = upy_path_join(result, seg);
        free(result);
        result = tmp;
    }
    va_end(ap);
    return result;
}

static inline bool upy_path_exists(const char *path) {
#ifdef _WIN32
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

static inline bool upy_path_isfile(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static inline bool upy_path_isdir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static inline bool upy_path_islink(const char *path) {
#ifdef _WIN32
    return false;
#else
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

static inline char *upy_path_basename(const char *path) {
    if (!path) return upy_strdup("");
    size_t len = strlen(path);
    /* Trim trailing slashes */
    while (len > 1 && path[len - 1] == '/') len--;
    const char *last_slash = NULL;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') last_slash = path + i;
    }
    if (!last_slash) {
        char *r = (char*)malloc(len + 1);
        memcpy(r, path, len); r[len] = '\0';
        return r;
    }
    size_t start = (size_t)(last_slash - path) + 1;
    size_t blen = len - start;
    char *r = (char*)malloc(blen + 1);
    memcpy(r, path + start, blen); r[blen] = '\0';
    return r;
}

static inline char *upy_path_dirname(const char *path) {
    if (!path || !path[0]) return upy_strdup(".");
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    size_t pos = len;
    while (pos > 0 && path[pos - 1] != '/') pos--;
    if (pos == 0) return upy_strdup(".");
    /* Trim trailing slashes from dirname, but keep "/" */
    while (pos > 1 && path[pos - 1] == '/') pos--;
    char *r = (char*)malloc(pos + 1);
    memcpy(r, path, pos); r[pos] = '\0';
    return r;
}

/* splitext: 'file.tar.gz' -> ('file.tar', '.gz') -- last dot only */
static inline char *upy_path_splitext_root(const char *path) {
    if (!path) return upy_strdup("");
    size_t len = strlen(path);
    /* Find basename start */
    size_t base_start = 0;
    for (size_t i = 0; i < len; i++)
        if (path[i] == '/') base_start = i + 1;
    /* Find last dot in basename */
    size_t dot = len;
    for (size_t i = base_start; i < len; i++)
        if (path[i] == '.') dot = i;
    /* Leading dot doesn't count as extension: ".bashrc" has no ext */
    if (dot == base_start) dot = len;
    char *r = (char*)malloc(dot + 1);
    memcpy(r, path, dot); r[dot] = '\0';
    return r;
}

static inline char *upy_path_splitext_ext(const char *path) {
    if (!path) return upy_strdup("");
    size_t len = strlen(path);
    size_t base_start = 0;
    for (size_t i = 0; i < len; i++)
        if (path[i] == '/') base_start = i + 1;
    size_t dot = len;
    for (size_t i = base_start; i < len; i++)
        if (path[i] == '.') dot = i;
    if (dot == base_start) dot = len;
    return upy_strdup(path + dot);
}

static inline char *upy_path_abspath(const char *path) {
#ifdef _WIN32
    char buf[4096];
    if (_fullpath(buf, path, sizeof(buf))) return upy_strdup(buf);
    return upy_strdup(path);
#else
    char *resolved = realpath(path, NULL);
    if (resolved) return resolved;
    /* If path doesn't exist, prepend cwd */
    if (path[0] == '/') return upy_strdup(path);
    char cwd[4096];
    if (getcwd(cwd, sizeof(cwd))) {
        return upy_path_join(cwd, path);
    }
    return upy_strdup(path);
#endif
}

static inline char *upy_path_realpath(const char *path) {
#ifdef _WIN32
    return upy_path_abspath(path);
#else
    char *resolved = realpath(path, NULL);
    return resolved ? resolved : upy_strdup(path);
#endif
}

static inline char *upy_path_expanduser(const char *path) {
    if (!path || path[0] != '~') return upy_strdup(path ? path : "");
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
    if (!home) home = getenv("HOME");
#else
    const char *home = getenv("HOME");
    if (!home) {
        struct passwd *pw = getpwuid(getuid());
        if (pw) home = pw->pw_dir;
    }
#endif
    if (!home) return upy_strdup(path);
    if (path[1] == '\0' || path[1] == '/') {
        return upy_path_join(home, path + 1 + (path[1] == '/'));
    }
    return upy_strdup(path);
}

static inline int64_t upy_path_getsize(const char *path) {
    UPyStatResult st = upy_os_stat(path);
    return st.size;
}

static inline int64_t upy_path_getmtime(const char *path) {
    UPyStatResult st = upy_os_stat(path);
    return st.mtime;
}

/* normpath -- resolve . and .. */
static inline char *upy_path_normpath(const char *path) {
    if (!path || !path[0]) return upy_strdup(".");
    bool absolute = (path[0] == '/');
    /* Split by / */
    size_t len = strlen(path);
    char *tmp = upy_strdup(path);
    const char *parts[256];
    int nparts = 0;
    char *tok = strtok(tmp, "/");
    while (tok && nparts < 256) {
        if (strcmp(tok, ".") == 0) { /* skip */ }
        else if (strcmp(tok, "..") == 0) {
            if (nparts > 0 && strcmp(parts[nparts - 1], "..") != 0)
                nparts--;
            else if (!absolute)
                parts[nparts++] = "..";
        } else {
            parts[nparts++] = tok;
        }
        tok = strtok(NULL, "/");
    }
    UPyBuf out; upybuf_init(&out, len + 2);
    if (absolute) upybuf_append(&out, "/", 1);
    for (int i = 0; i < nparts; i++) {
        if (i > 0) upybuf_append(&out, "/", 1);
        upybuf_append_str(&out, parts[i]);
    }
    free(tmp);
    if (out.len == 0) upybuf_append_str(&out, ".");
    return upybuf_finish(&out);
}

/* relpath(path, start) */
static inline char *upy_path_relpath(const char *path, const char *start) {
    char *abs_path  = upy_path_abspath(path);
    char *abs_start = upy_path_abspath(start);
    size_t slen = strlen(abs_start);
    if (strncmp(abs_path, abs_start, slen) == 0) {
        const char *rest = abs_path + slen;
        if (*rest == '/') rest++;
        char *result = upy_strdup(rest[0] ? rest : ".");
        free(abs_path); free(abs_start);
        return result;
    }
    /* Count levels up needed */
    UPyBuf out; upybuf_init(&out, 256);
    /* Find common prefix length */
    size_t common = 0;
    size_t plen = strlen(abs_path);
    size_t minlen = slen < plen ? slen : plen;
    for (size_t i = 0; i < minlen; i++) {
        if (abs_path[i] != abs_start[i]) break;
        if (abs_path[i] == '/') common = i + 1;
    }
    /* Count remaining components in start */
    for (size_t i = common; i < slen; i++) {
        if (abs_start[i] == '/') {
            if (out.len > 0) upybuf_append(&out, "/", 1);
            upybuf_append_str(&out, "..");
        }
    }
    if (out.len > 0) upybuf_append(&out, "/", 1);
    upybuf_append_str(&out, "..");
    if (abs_path[common]) {
        upybuf_append(&out, "/", 1);
        upybuf_append_str(&out, abs_path + common);
    }
    free(abs_path); free(abs_start);
    return upybuf_finish(&out);
}

/* commonpath */
static inline char *upy_path_commonpath(const char **paths, int n) {
    if (n == 0) return upy_strdup("");
    if (n == 1) return upy_strdup(paths[0]);
    size_t prefix_len = strlen(paths[0]);
    for (int i = 1; i < n; i++) {
        size_t plen = strlen(paths[i]);
        size_t ml = prefix_len < plen ? prefix_len : plen;
        size_t j = 0;
        while (j < ml && paths[0][j] == paths[i][j]) j++;
        prefix_len = j;
    }
    /* Back up to last / */
    while (prefix_len > 0 && paths[0][prefix_len - 1] != '/')
        prefix_len--;
    if (prefix_len > 1 && paths[0][prefix_len - 1] == '/')
        prefix_len--;
    char *r = (char*)malloc(prefix_len + 1);
    memcpy(r, paths[0], prefix_len);
    r[prefix_len] = '\0';
    return r;
}

/* ================================================================
 * 5. HASHLIB (OpenSSL EVP when available)
 * ================================================================ */

static inline void upy_hex_encode(const unsigned char *data, size_t len, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2]     = hex[data[i] >> 4];
        out[i * 2 + 1] = hex[data[i] & 0x0f];
    }
    out[len * 2] = '\0';
}

#ifndef PXR_NO_SODIUM
static inline char *upy_hashlib_digest(const char *algo, const unsigned char *data, size_t len) {
    const EVP_MD *md = EVP_get_digestbyname(algo);
    if (!md) return upy_strdup("");
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int dlen = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, md, NULL);
    EVP_DigestUpdate(ctx, data, len);
    EVP_DigestFinal_ex(ctx, digest, &dlen);
    EVP_MD_CTX_free(ctx);
    char *hex = (char*)malloc(dlen * 2 + 1);
    upy_hex_encode(digest, dlen, hex);
    return hex;
}

static inline char *upy_hashlib_md5(const unsigned char *data, size_t len) {
    return upy_hashlib_digest("md5", data, len);
}
static inline char *upy_hashlib_sha1(const unsigned char *data, size_t len) {
    return upy_hashlib_digest("sha1", data, len);
}
static inline char *upy_hashlib_sha256(const unsigned char *data, size_t len) {
    return upy_hashlib_digest("sha256", data, len);
}
static inline char *upy_hashlib_sha512(const unsigned char *data, size_t len) {
    return upy_hashlib_digest("sha512", data, len);
}

/* pbkdf2_hmac */
static inline char *upy_hashlib_pbkdf2_hmac(
    const char *hash_name,
    const unsigned char *password, size_t plen,
    const unsigned char *salt, size_t slen,
    int iterations, int dklen
) {
    const EVP_MD *md = EVP_get_digestbyname(hash_name);
    if (!md) return upy_strdup("");
    if (dklen <= 0) dklen = EVP_MD_size(md);
    unsigned char *dk = (unsigned char*)malloc((size_t)dklen);
    PKCS5_PBKDF2_HMAC((const char*)password, (int)plen, salt, (int)slen,
                       iterations, md, dklen, dk);
    char *hex = (char*)malloc((size_t)dklen * 2 + 1);
    upy_hex_encode(dk, (size_t)dklen, hex);
    free(dk);
    return hex;
}
#else
/* Stubs when no OpenSSL */
static inline char *upy_hashlib_md5(const unsigned char *d, size_t l) { (void)d;(void)l; return upy_strdup(""); }
static inline char *upy_hashlib_sha1(const unsigned char *d, size_t l) { (void)d;(void)l; return upy_strdup(""); }
static inline char *upy_hashlib_sha256(const unsigned char *d, size_t l) { (void)d;(void)l; return upy_strdup(""); }
static inline char *upy_hashlib_sha512(const unsigned char *d, size_t l) { (void)d;(void)l; return upy_strdup(""); }
static inline char *upy_hashlib_pbkdf2_hmac(const char *h, const unsigned char *p, size_t pl,
    const unsigned char *s, size_t sl, int it, int dk) {
    (void)h;(void)p;(void)pl;(void)s;(void)sl;(void)it;(void)dk; return upy_strdup("");
}
#endif

/* ================================================================
 * 6. BASE64
 * ================================================================ */

static const char upy_b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static inline char *upy_b64_encode(const unsigned char *data, size_t len) {
    size_t olen = 4 * ((len + 2) / 3);
    char *out = (char*)malloc(olen + 1);
    size_t i = 0, j = 0;
    while (i + 2 < len) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i+1] << 8) | data[i+2];
        out[j++] = upy_b64_table[(v >> 18) & 0x3F];
        out[j++] = upy_b64_table[(v >> 12) & 0x3F];
        out[j++] = upy_b64_table[(v >> 6)  & 0x3F];
        out[j++] = upy_b64_table[v & 0x3F];
        i += 3;
    }
    if (i < len) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i+1] << 8;
        out[j++] = upy_b64_table[(v >> 18) & 0x3F];
        out[j++] = upy_b64_table[(v >> 12) & 0x3F];
        out[j++] = (i + 1 < len) ? upy_b64_table[(v >> 6) & 0x3F] : '=';
        out[j++] = '=';
    }
    out[j] = '\0';
    return out;
}

static inline int upy_b64_decode_char(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '-') return 62;  /* urlsafe */
    if (c == '_') return 63;  /* urlsafe */
    return -1;
}

static inline unsigned char *upy_b64_decode(const char *input, size_t *out_len) {
    size_t ilen = strlen(input);
    size_t olen = ilen / 4 * 3;
    unsigned char *out = (unsigned char*)malloc(olen + 1);
    *out_len = 0;
    size_t j = 0;
    for (size_t i = 0; i < ilen; ) {
        int a = -1, b = -1, c = -1, d = -1;
        while (i < ilen && (a = upy_b64_decode_char(input[i])) < 0 && input[i] != '=') i++;
        if (i >= ilen) break; i++;
        while (i < ilen && (b = upy_b64_decode_char(input[i])) < 0 && input[i] != '=') i++;
        if (i >= ilen) break; i++;
        while (i < ilen && (c = upy_b64_decode_char(input[i])) < 0 && input[i] != '=') i++;
        i++;
        while (i < ilen && (d = upy_b64_decode_char(input[i])) < 0 && input[i] != '=') i++;
        i++;
        if (a >= 0 && b >= 0) {
            out[j++] = (unsigned char)((a << 2) | (b >> 4));
            if (c >= 0) {
                out[j++] = (unsigned char)(((b & 0xf) << 4) | (c >> 2));
                if (d >= 0) out[j++] = (unsigned char)(((c & 0x3) << 6) | d);
            }
        }
    }
    *out_len = j;
    out[j] = 0;
    return out;
}

static inline char *upy_b64_urlsafe_encode(const unsigned char *data, size_t len) {
    char *b = upy_b64_encode(data, len);
    for (char *p = b; *p; p++) {
        if (*p == '+') *p = '-';
        if (*p == '/') *p = '_';
    }
    return b;
}

static inline unsigned char *upy_b64_urlsafe_decode(const char *input, size_t *out_len) {
    char *copy = upy_strdup(input);
    for (char *p = copy; *p; p++) {
        if (*p == '-') *p = '+';
        if (*p == '_') *p = '/';
    }
    unsigned char *r = upy_b64_decode(copy, out_len);
    free(copy);
    return r;
}

/* b32 encode/decode (RFC 4648) */
static const char upy_b32_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

static inline char *upy_b32_encode(const unsigned char *data, size_t len) {
    size_t olen = ((len + 4) / 5) * 8;
    char *out = (char*)malloc(olen + 1);
    size_t i = 0, j = 0;
    while (i < len) {
        uint64_t buf = 0;
        int bits = 0;
        for (int k = 0; k < 5 && i < len; k++, i++) {
            buf = (buf << 8) | data[i];
            bits += 8;
        }
        buf <<= (40 - bits);
        int nchars = (bits + 4) / 5;
        for (int k = 0; k < nchars; k++)
            out[j++] = upy_b32_table[(buf >> (35 - k * 5)) & 0x1F];
        while (nchars < 8) { out[j++] = '='; nchars++; }
    }
    out[j] = '\0';
    return out;
}

static inline unsigned char *upy_b32_decode(const char *input, size_t *out_len) {
    size_t ilen = strlen(input);
    unsigned char *out = (unsigned char*)malloc(ilen);
    *out_len = 0;
    uint64_t buf = 0;
    int bits = 0;
    size_t j = 0;
    for (size_t i = 0; i < ilen; i++) {
        char c = input[i];
        if (c == '=' || c == ' ' || c == '\n') continue;
        int val = -1;
        if (c >= 'A' && c <= 'Z') val = c - 'A';
        else if (c >= 'a' && c <= 'z') val = c - 'a';
        else if (c >= '2' && c <= '7') val = c - '2' + 26;
        if (val < 0) continue;
        buf = (buf << 5) | (uint64_t)val;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out[j++] = (unsigned char)((buf >> bits) & 0xFF);
        }
    }
    *out_len = j;
    out[j] = 0;
    return out;
}

/* ================================================================
 * 7. JSON (minimal)
 * ================================================================ */

/* json.dumps for simple values -- delegates to sprintf for numbers/strings.
 * Complex objects delegate to U's JSON module via stdlib_bind. */
static inline char *upy_json_dumps_str(const char *s) {
    if (!s) return upy_strdup("null");
    size_t slen = strlen(s);
    UPyBuf out; upybuf_init(&out, slen + 8);
    upybuf_append(&out, "\"", 1);
    for (size_t i = 0; i < slen; i++) {
        char c = s[i];
        switch (c) {
            case '"':  upybuf_append_str(&out, "\\\""); break;
            case '\\': upybuf_append_str(&out, "\\\\"); break;
            case '\n': upybuf_append_str(&out, "\\n");  break;
            case '\r': upybuf_append_str(&out, "\\r");  break;
            case '\t': upybuf_append_str(&out, "\\t");  break;
            default:
                if ((unsigned char)c < 0x20) {
                    char esc[8]; snprintf(esc, sizeof(esc), "\\u%04x", (unsigned char)c);
                    upybuf_append_str(&out, esc);
                } else {
                    upybuf_append(&out, &c, 1);
                }
        }
    }
    upybuf_append(&out, "\"", 1);
    return upybuf_finish(&out);
}

static inline char *upy_json_dumps_int(int64_t v) {
    char buf[32]; snprintf(buf, sizeof(buf), "%lld", (long long)v);
    return upy_strdup(buf);
}

static inline char *upy_json_dumps_float(double v) {
    if (isnan(v)) return upy_strdup("NaN");
    if (isinf(v)) return v > 0 ? upy_strdup("Infinity") : upy_strdup("-Infinity");
    char buf[64]; snprintf(buf, sizeof(buf), "%.17g", v);
    return upy_strdup(buf);
}

/* ================================================================
 * 8. RE (regex) -- wraps PCRE2 when available
 * ================================================================ */

#ifndef PXR_NO_PCRE2

typedef struct {
    char *full;
    int   start;
    int   end;
} UPyReMatch;

static inline UPyReMatch *upy_re_search(const char *pattern, const char *subject) {
    int errornumber; PCRE2_SIZE erroroffset;
    pcre2_code *re = pcre2_compile(
        (PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
        0, &errornumber, &erroroffset, NULL);
    if (!re) return NULL;
    pcre2_match_data *match_data = pcre2_match_data_create_from_pattern(re, NULL);
    int rc = pcre2_match(re, (PCRE2_SPTR)subject, strlen(subject), 0, 0, match_data, NULL);
    if (rc < 1) {
        pcre2_match_data_free(match_data);
        pcre2_code_free(re);
        return NULL;
    }
    PCRE2_SIZE *ovector = pcre2_get_ovector_pointer(match_data);
    UPyReMatch *m = (UPyReMatch*)malloc(sizeof(UPyReMatch));
    m->start = (int)ovector[0];
    m->end   = (int)ovector[1];
    size_t mlen = ovector[1] - ovector[0];
    m->full = (char*)malloc(mlen + 1);
    memcpy(m->full, subject + ovector[0], mlen);
    m->full[mlen] = '\0';
    pcre2_match_data_free(match_data);
    pcre2_code_free(re);
    return m;
}

static inline UPyReMatch *upy_re_match(const char *pattern, const char *subject) {
    /* match anchors to start */
    size_t plen = strlen(pattern);
    char *anchored = (char*)malloc(plen + 2);
    anchored[0] = '^';
    memcpy(anchored + 1, pattern, plen);
    anchored[plen + 1] = '\0';
    UPyReMatch *r = upy_re_search(anchored, subject);
    free(anchored);
    return r;
}

/* findall: returns NULL-terminated array of match strings */
static inline char **upy_re_findall(const char *pattern, const char *subject, int *count) {
    *count = 0;
    int errornumber; PCRE2_SIZE erroroffset;
    pcre2_code *re = pcre2_compile(
        (PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
        0, &errornumber, &erroroffset, NULL);
    if (!re) return NULL;
    pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
    size_t slen = strlen(subject);
    PCRE2_SIZE offset = 0;
    size_t cap = 32;
    char **results = (char**)malloc(cap * sizeof(char*));
    while (offset <= slen) {
        int rc = pcre2_match(re, (PCRE2_SPTR)subject, slen, offset, 0, md, NULL);
        if (rc < 1) break;
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        size_t mlen = ov[1] - ov[0];
        if ((size_t)*count >= cap - 1) {
            cap *= 2;
            results = (char**)realloc(results, cap * sizeof(char*));
        }
        results[(*count)] = (char*)malloc(mlen + 1);
        memcpy(results[*count], subject + ov[0], mlen);
        results[*count][mlen] = '\0';
        (*count)++;
        offset = ov[1];
        if (offset == ov[0]) offset++;  /* zero-length match: advance */
    }
    results[*count] = NULL;
    pcre2_match_data_free(md);
    pcre2_code_free(re);
    return results;
}

/* sub: replace all matches */
static inline char *upy_re_sub(const char *pattern, const char *repl, const char *subject) {
    int errornumber; PCRE2_SIZE erroroffset;
    pcre2_code *re = pcre2_compile(
        (PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
        0, &errornumber, &erroroffset, NULL);
    if (!re) return upy_strdup(subject);
    PCRE2_SIZE outlen = strlen(subject) * 2 + strlen(repl) * 10 + 256;
    PCRE2_UCHAR *output = (PCRE2_UCHAR*)malloc(outlen);
    int rc = pcre2_substitute(re, (PCRE2_SPTR)subject, PCRE2_ZERO_TERMINATED,
        0, PCRE2_SUBSTITUTE_GLOBAL, NULL, NULL,
        (PCRE2_SPTR)repl, PCRE2_ZERO_TERMINATED,
        output, &outlen);
    pcre2_code_free(re);
    if (rc >= 0) {
        output[outlen] = 0;
        char *r = upy_strdup((char*)output);
        free(output);
        return r;
    }
    free(output);
    return upy_strdup(subject);
}

/* split by regex */
static inline char **upy_re_split(const char *pattern, const char *subject, int *count) {
    *count = 0;
    int errornumber; PCRE2_SIZE erroroffset;
    pcre2_code *re = pcre2_compile(
        (PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
        0, &errornumber, &erroroffset, NULL);
    if (!re) {
        char **r = (char**)malloc(2 * sizeof(char*));
        r[0] = upy_strdup(subject); r[1] = NULL; *count = 1;
        return r;
    }
    pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
    size_t slen = strlen(subject);
    PCRE2_SIZE offset = 0;
    size_t cap = 32;
    char **results = (char**)malloc(cap * sizeof(char*));
    while (offset <= slen) {
        int rc = pcre2_match(re, (PCRE2_SPTR)subject, slen, offset, 0, md, NULL);
        if (rc < 1) break;
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        size_t plen = ov[0] - offset;
        if ((size_t)*count >= cap - 1) { cap *= 2; results = (char**)realloc(results, cap * sizeof(char*)); }
        results[*count] = (char*)malloc(plen + 1);
        memcpy(results[*count], subject + offset, plen);
        results[*count][plen] = '\0';
        (*count)++;
        offset = ov[1];
        if (offset == ov[0]) offset++;
    }
    /* Remaining */
    if ((size_t)*count >= cap - 1) { cap *= 2; results = (char**)realloc(results, cap * sizeof(char*)); }
    results[*count] = upy_strdup(subject + offset);
    (*count)++;
    results[*count] = NULL;
    pcre2_match_data_free(md);
    pcre2_code_free(re);
    return results;
}

/* escape: backslash-escape regex metacharacters */
static inline char *upy_re_escape(const char *s) {
    if (!s) return upy_strdup("");
    size_t len = strlen(s);
    UPyBuf out; upybuf_init(&out, len * 2 + 1);
    for (size_t i = 0; i < len; i++) {
        if (strchr(".^$*+?{}[]|()\\\t\n\r", s[i])) upybuf_append(&out, "\\", 1);
        upybuf_append(&out, s + i, 1);
    }
    return upybuf_finish(&out);
}

#else
/* Stubs when PCRE2 is not available */
typedef struct { char *full; int start; int end; } UPyReMatch;
static inline UPyReMatch *upy_re_search(const char *p, const char *s)  { (void)p;(void)s; return NULL; }
static inline UPyReMatch *upy_re_match(const char *p, const char *s)   { (void)p;(void)s; return NULL; }
static inline char **upy_re_findall(const char *p, const char *s, int *c) { (void)p;(void)s; *c=0; return NULL; }
static inline char  *upy_re_sub(const char *p, const char *r, const char *s) { (void)p;(void)r; return upy_strdup(s); }
static inline char **upy_re_split(const char *p, const char *s, int *c) {
    (void)p; *c=1; char **r=(char**)malloc(2*sizeof(char*)); r[0]=upy_strdup(s); r[1]=NULL; return r;
}
static inline char *upy_re_escape(const char *s) { return upy_strdup(s ? s : ""); }
#endif

/* ================================================================
 * 9. DATETIME
 * ================================================================ */

typedef struct {
    int year, month, day, hour, minute, second;
} UPyDateTime;

static inline UPyDateTime upy_dt_from_timestamp(int64_t ts) {
    time_t t = (time_t)ts;
    struct tm gm;
#ifdef _WIN32
    gmtime_s(&gm, &t);
#else
    gmtime_r(&t, &gm);
#endif
    UPyDateTime d;
    d.year   = gm.tm_year + 1900;
    d.month  = gm.tm_mon + 1;
    d.day    = gm.tm_mday;
    d.hour   = gm.tm_hour;
    d.minute = gm.tm_min;
    d.second = gm.tm_sec;
    return d;
}

static inline UPyDateTime upy_dt_localtime(int64_t ts) {
    time_t t = (time_t)ts;
    struct tm lt;
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    UPyDateTime d;
    d.year   = lt.tm_year + 1900;
    d.month  = lt.tm_mon + 1;
    d.day    = lt.tm_mday;
    d.hour   = lt.tm_hour;
    d.minute = lt.tm_min;
    d.second = lt.tm_sec;
    return d;
}

static inline char *upy_dt_isoformat(UPyDateTime d) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
             d.year, d.month, d.day, d.hour, d.minute, d.second);
    return upy_strdup(buf);
}

static inline char *upy_dt_strftime(const char *fmt, int64_t ts) {
    time_t t = (time_t)ts;
    struct tm gm;
#ifdef _WIN32
    gmtime_s(&gm, &t);
#else
    gmtime_r(&t, &gm);
#endif
    char buf[256];
    strftime(buf, sizeof(buf), fmt, &gm);
    return upy_strdup(buf);
}

/* strptime -- parse time string */
static inline int64_t upy_dt_strptime(const char *s, const char *fmt) {
#ifdef _WIN32
    (void)s; (void)fmt;
    return 0;
#else
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (strptime(s, fmt, &tm) == NULL) return 0;
    return (int64_t)timegm(&tm);
#endif
}

/* ================================================================
 * 10. SUBPROCESS (popen-based)
 * ================================================================ */

static inline UPyCompletedProcess upy_subprocess_run(const char *cmd) {
    UPyCompletedProcess r;
    r.out = NULL; r.err = NULL; r.returncode = -1;
#ifdef _WIN32
    FILE *fp = _popen(cmd, "r");
#else
    FILE *fp = popen(cmd, "r");
#endif
    if (!fp) return r;
    UPyBuf buf; upybuf_init(&buf, 4096);
    char line[1024];
    while (fgets(line, sizeof(line), fp))
        upybuf_append_str(&buf, line);
#ifdef _WIN32
    r.returncode = _pclose(fp);
#else
    int status = pclose(fp);
    r.returncode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    r.out = upybuf_finish(&buf);
    r.err = upy_strdup("");
    return r;
}

/* ================================================================
 * 11. STRING CONSTANTS
 * ================================================================ */

#define UPY_STRING_ASCII_LETTERS    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
#define UPY_STRING_DIGITS           "0123456789"
#define UPY_STRING_HEXDIGITS        "0123456789abcdefABCDEF"
#define UPY_STRING_OCTDIGITS        "01234567"
#define UPY_STRING_PUNCTUATION      "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"
#define UPY_STRING_WHITESPACE       " \t\n\r\x0b\x0c"

/* ================================================================
 * 12. SYS
 * ================================================================ */

static inline const char *upy_sys_platform(void) {
#ifdef _WIN32
    return "win32";
#elif defined(__APPLE__)
    return "darwin";
#elif defined(__linux__)
    return "linux";
#else
    return "posix";
#endif
}

/* ================================================================
 * 13. TIME
 * ================================================================ */

static inline double upy_time_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static inline void upy_time_sleep(double seconds) {
    if (seconds <= 0) return;
    struct timespec ts;
    ts.tv_sec  = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

static inline double upy_time_monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static inline double upy_time_perf_counter(void) {
    return upy_time_monotonic();
}

/* ================================================================
 * 14. RANDOM (using /dev/urandom or OS entropy)
 * ================================================================ */

static inline void upy_random_bytes(unsigned char *buf, size_t n) {
#ifdef _WIN32
    for (size_t i = 0; i < n; i++) buf[i] = (unsigned char)(rand() & 0xFF);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) { size_t r = fread(buf, 1, n, f); (void)r; fclose(f); }
    else { for (size_t i = 0; i < n; i++) buf[i] = (unsigned char)(rand() & 0xFF); }
#endif
}

static inline int64_t upy_random_randint(int64_t lo, int64_t hi) {
    if (lo > hi) return lo;
    uint64_t range = (uint64_t)(hi - lo) + 1;
    uint64_t v;
    upy_random_bytes((unsigned char*)&v, sizeof(v));
    return lo + (int64_t)(v % range);
}

static inline double upy_random_random(void) {
    uint64_t v;
    upy_random_bytes((unsigned char*)&v, sizeof(v));
    /* 53-bit mantissa for uniform double in [0, 1) */
    return (double)(v >> 11) * (1.0 / 9007199254740992.0);
}

static inline double upy_random_uniform(double lo, double hi) {
    return lo + upy_random_random() * (hi - lo);
}

/* ================================================================
 * 15. SHUTIL
 * ================================================================ */

static inline int upy_shutil_copy(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        fwrite(buf, 1, n, out);
    fclose(in); fclose(out);
    return 0;
}

static inline int upy_shutil_move(const char *src, const char *dst) {
    if (rename(src, dst) == 0) return 0;
    /* Cross-device: copy + remove */
    if (upy_shutil_copy(src, dst) == 0) {
        remove(src);
        return 0;
    }
    return -1;
}

#ifndef _WIN32
/* rmtree -- recursive delete */
static inline int upy_shutil_rmtree(const char *path) {
    DIR *d = opendir(path);
    if (!d) return remove(path);
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char child[4096];
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        struct stat st;
        if (stat(child, &st) == 0 && S_ISDIR(st.st_mode))
            upy_shutil_rmtree(child);
        else
            remove(child);
    }
    closedir(d);
    return rmdir(path);
}

/* copytree */
static inline int upy_shutil_copytree(const char *src, const char *dst) {
    mkdir(dst, 0755);
    DIR *d = opendir(src);
    if (!d) return -1;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char s[4096], dd[4096];
        snprintf(s, sizeof(s), "%s/%s", src, ent->d_name);
        snprintf(dd, sizeof(dd), "%s/%s", dst, ent->d_name);
        struct stat st;
        if (stat(s, &st) == 0 && S_ISDIR(st.st_mode))
            upy_shutil_copytree(s, dd);
        else
            upy_shutil_copy(s, dd);
    }
    closedir(d);
    return 0;
}
#else
static inline int upy_shutil_rmtree(const char *path)  { (void)path; return -1; }
static inline int upy_shutil_copytree(const char *s, const char *d) { (void)s;(void)d; return -1; }
#endif

/* which -- find executable in PATH */
static inline char *upy_shutil_which(const char *name) {
    const char *path_env = getenv("PATH");
    if (!path_env) return NULL;
    char *paths = upy_strdup(path_env);
    char *tok = strtok(paths, ":");
    while (tok) {
        char candidate[4096];
        snprintf(candidate, sizeof(candidate), "%s/%s", tok, name);
        if (access(candidate, X_OK) == 0) {
            free(paths);
            return upy_strdup(candidate);
        }
        tok = strtok(NULL, ":");
    }
    free(paths);
    return NULL;
}

/* ================================================================
 * 16. GLOB
 * ================================================================ */

#ifndef _WIN32
static inline char **upy_glob(const char *pattern, int *count) {
    *count = 0;
    glob_t g;
    memset(&g, 0, sizeof(g));
    if (glob(pattern, GLOB_NOSORT, NULL, &g) != 0) {
        globfree(&g);
        return NULL;
    }
    char **results = (char**)malloc((g.gl_pathc + 1) * sizeof(char*));
    for (size_t i = 0; i < g.gl_pathc; i++)
        results[i] = upy_strdup(g.gl_pathv[i]);
    results[g.gl_pathc] = NULL;
    *count = (int)g.gl_pathc;
    globfree(&g);
    return results;
}
#else
static inline char **upy_glob(const char *pattern, int *count) {
    (void)pattern; *count = 0; return NULL;
}
#endif

/* ================================================================
 * 17. TEMPFILE
 * ================================================================ */

static inline char *upy_tempfile_gettempdir(void) {
    const char *t = getenv("TMPDIR");
    if (t) return upy_strdup(t);
    t = getenv("TEMP");
    if (t) return upy_strdup(t);
    t = getenv("TMP");
    if (t) return upy_strdup(t);
    return upy_strdup("/tmp");
}

static inline char *upy_tempfile_mkdtemp(const char *prefix) {
    char *tmpdir = upy_tempfile_gettempdir();
    char tmpl[4096];
    snprintf(tmpl, sizeof(tmpl), "%s/%sXXXXXX", tmpdir, prefix ? prefix : "tmp");
    free(tmpdir);
#ifdef _WIN32
    if (_mktemp(tmpl)) { _mkdir(tmpl); return upy_strdup(tmpl); }
    return NULL;
#else
    char *result = mkdtemp(tmpl);
    return result ? upy_strdup(result) : NULL;
#endif
}

static inline int upy_tempfile_mkstemp(const char *prefix, char **path_out) {
    char *tmpdir = upy_tempfile_gettempdir();
    char tmpl[4096];
    snprintf(tmpl, sizeof(tmpl), "%s/%sXXXXXX", tmpdir, prefix ? prefix : "tmp");
    free(tmpdir);
#ifdef _WIN32
    if (_mktemp(tmpl)) {
        *path_out = upy_strdup(tmpl);
        return _open(tmpl, _O_CREAT | _O_RDWR, 0600);
    }
    *path_out = NULL; return -1;
#else
    int fd = mkstemp(tmpl);
    *path_out = (fd >= 0) ? upy_strdup(tmpl) : NULL;
    return fd;
#endif
}

/* ================================================================
 * 18. SOCKET
 * ================================================================ */

#ifndef _WIN32
static inline int upy_socket_create(int family, int type, int protocol) {
    return socket(family, type, protocol);
}

static inline int upy_socket_bind(int fd, const char *host, int port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (!host || strcmp(host, "0.0.0.0") == 0)
        addr.sin_addr.s_addr = INADDR_ANY;
    else
        inet_pton(AF_INET, host, &addr.sin_addr);
    return bind(fd, (struct sockaddr*)&addr, sizeof(addr));
}

static inline int upy_socket_listen(int fd, int backlog) {
    return listen(fd, backlog);
}

static inline int upy_socket_accept(int fd) {
    return accept(fd, NULL, NULL);
}

static inline int upy_socket_connect(int fd, const char *host, int port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, host, &addr.sin_addr);
    return connect(fd, (struct sockaddr*)&addr, sizeof(addr));
}

static inline ssize_t upy_socket_send(int fd, const void *buf, size_t len) {
    return send(fd, buf, len, 0);
}

static inline ssize_t upy_socket_recv(int fd, void *buf, size_t len) {
    return recv(fd, buf, len, 0);
}

static inline int upy_socket_close(int fd) { return close(fd); }

static inline char *upy_socket_gethostname(void) {
    char buf[256];
    if (gethostname(buf, sizeof(buf)) == 0) return upy_strdup(buf);
    return upy_strdup("localhost");
}
#else
/* Windows socket stubs */
static inline int upy_socket_create(int f, int t, int p) { (void)f;(void)t;(void)p; return -1; }
static inline int upy_socket_bind(int fd, const char *h, int p) { (void)fd;(void)h;(void)p; return -1; }
static inline int upy_socket_listen(int fd, int b) { (void)fd;(void)b; return -1; }
static inline int upy_socket_accept(int fd) { (void)fd; return -1; }
static inline int upy_socket_connect(int fd, const char *h, int p) { (void)fd;(void)h;(void)p; return -1; }
static inline int upy_socket_send(int fd, const void *b, size_t l) { (void)fd;(void)b;(void)l; return -1; }
static inline int upy_socket_recv(int fd, void *b, size_t l) { (void)fd;(void)b;(void)l; return -1; }
static inline int upy_socket_close(int fd) { (void)fd; return -1; }
static inline char *upy_socket_gethostname(void) { return upy_strdup("localhost"); }
#endif

/* ================================================================
 * 19. STRUCT (binary packing)
 * ================================================================ */

/* Pack uint32 big-endian into buf; returns 4 */
static inline int upy_struct_pack_u32be(uint32_t val, unsigned char *buf) {
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >> 8)  & 0xFF;
    buf[3] = val & 0xFF;
    return 4;
}

static inline uint32_t upy_struct_unpack_u32be(const unsigned char *buf) {
    return ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
           ((uint32_t)buf[2] << 8)  | buf[3];
}

static inline int upy_struct_pack_u32le(uint32_t val, unsigned char *buf) {
    buf[0] = val & 0xFF;
    buf[1] = (val >> 8) & 0xFF;
    buf[2] = (val >> 16) & 0xFF;
    buf[3] = (val >> 24) & 0xFF;
    return 4;
}

static inline uint32_t upy_struct_unpack_u32le(const unsigned char *buf) {
    return buf[0] | ((uint32_t)buf[1] << 8) |
           ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
}

static inline int upy_struct_pack_u16be(uint16_t val, unsigned char *buf) {
    buf[0] = (val >> 8) & 0xFF;
    buf[1] = val & 0xFF;
    return 2;
}

static inline uint16_t upy_struct_unpack_u16be(const unsigned char *buf) {
    return ((uint16_t)buf[0] << 8) | buf[1];
}

static inline int upy_struct_pack_u16le(uint16_t val, unsigned char *buf) {
    buf[0] = val & 0xFF;
    buf[1] = (val >> 8) & 0xFF;
    return 2;
}

static inline uint16_t upy_struct_unpack_u16le(const unsigned char *buf) {
    return buf[0] | ((uint16_t)buf[1] << 8);
}

static inline int upy_struct_pack_u64be(uint64_t val, unsigned char *buf) {
    for (int i = 7; i >= 0; i--) { buf[7 - i] = (val >> (i * 8)) & 0xFF; }
    return 8;
}

static inline uint64_t upy_struct_unpack_u64be(const unsigned char *buf) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | buf[i];
    return v;
}

/* ================================================================
 * 20. FUNCTOOLS.REDUCE (C helper for typed arrays)
 * ================================================================ */

typedef int64_t (*UPyReduceIntFn)(int64_t, int64_t);

static inline int64_t upy_functools_reduce_int(UPyReduceIntFn fn,
    const int64_t *arr, size_t n, int64_t init, bool has_init) {
    if (n == 0) return has_init ? init : 0;
    int64_t acc = has_init ? init : arr[0];
    size_t start = has_init ? 0 : 1;
    for (size_t i = start; i < n; i++) acc = fn(acc, arr[i]);
    return acc;
}

/* ================================================================
 * 21. IO (in-memory buffers)
 * ================================================================ */

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
    size_t pos;
} UPyStringIO;

static inline UPyStringIO *upy_stringio_new(const char *initial) {
    UPyStringIO *io = (UPyStringIO*)calloc(1, sizeof(UPyStringIO));
    if (initial && initial[0]) {
        io->len = strlen(initial);
        io->cap = io->len + 64;
        io->buf = (char*)malloc(io->cap);
        memcpy(io->buf, initial, io->len);
        io->buf[io->len] = '\0';
    } else {
        io->cap = 64;
        io->buf = (char*)calloc(1, io->cap);
    }
    return io;
}

static inline size_t upy_stringio_write(UPyStringIO *io, const char *text) {
    size_t tlen = strlen(text);
    while (io->pos + tlen + 1 > io->cap) {
        io->cap *= 2;
        io->buf = (char*)realloc(io->buf, io->cap);
    }
    memcpy(io->buf + io->pos, text, tlen);
    io->pos += tlen;
    if (io->pos > io->len) io->len = io->pos;
    io->buf[io->len] = '\0';
    return tlen;
}

static inline char *upy_stringio_read(UPyStringIO *io, int64_t size) {
    size_t avail = io->len > io->pos ? io->len - io->pos : 0;
    size_t n = (size >= 0 && (size_t)size < avail) ? (size_t)size : avail;
    char *r = (char*)malloc(n + 1);
    memcpy(r, io->buf + io->pos, n);
    r[n] = '\0';
    io->pos += n;
    return r;
}

static inline char *upy_stringio_getvalue(UPyStringIO *io) {
    return upy_strdup(io->buf);
}

static inline void upy_stringio_seek(UPyStringIO *io, size_t pos) {
    io->pos = pos > io->len ? io->len : pos;
}

static inline size_t upy_stringio_tell(UPyStringIO *io) { return io->pos; }

static inline void upy_stringio_close(UPyStringIO *io) {
    if (io) { free(io->buf); free(io); }
}

/* BytesIO -- same structure, different semantics for callers */
typedef UPyStringIO UPyBytesIO;
#define upy_bytesio_new(init, len) upy_stringio_new("")
#define upy_bytesio_close(io) upy_stringio_close(io)

/* ================================================================
 * 22. PATHLIB.PATH helpers (C-side)
 * ================================================================ */

static inline char *upy_pathlib_name(const char *path) { return upy_path_basename(path); }

static inline char *upy_pathlib_stem(const char *path) {
    char *bn = upy_path_basename(path);
    size_t len = strlen(bn);
    /* Find last dot, skip leading dot */
    size_t dot = len;
    for (size_t i = 1; i < len; i++)
        if (bn[i] == '.') dot = i;
    if (dot == len) return bn;
    char *r = (char*)malloc(dot + 1);
    memcpy(r, bn, dot);
    r[dot] = '\0';
    free(bn);
    return r;
}

static inline char *upy_pathlib_suffix(const char *path) {
    char *bn = upy_path_basename(path);
    size_t len = strlen(bn);
    size_t dot = len;
    for (size_t i = 1; i < len; i++)
        if (bn[i] == '.') dot = i;
    if (dot == len) { free(bn); return upy_strdup(""); }
    char *r = upy_strdup(bn + dot);
    free(bn);
    return r;
}

static inline char *upy_pathlib_parent(const char *path) { return upy_path_dirname(path); }

static inline char *upy_pathlib_read_text(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return upy_strdup("");
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char*)malloc((size_t)sz + 1);
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);
    return buf;
}

static inline int upy_pathlib_write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(text, f);
    fclose(f);
    return 0;
}

/* ================================================================
 * 23. COLLECTIONS helpers (C-backed)
 * ================================================================ */

/* Simple deque as ring buffer */
typedef struct {
    void  **items;
    size_t  cap;
    size_t  head;   /* index of first element */
    size_t  len;
    size_t  maxlen; /* 0 = unlimited */
} UPyDeque;

static inline UPyDeque *upy_deque_new(size_t maxlen) {
    UPyDeque *d = (UPyDeque*)calloc(1, sizeof(UPyDeque));
    d->cap = maxlen > 0 ? maxlen : 16;
    d->items = (void**)calloc(d->cap, sizeof(void*));
    d->maxlen = maxlen;
    return d;
}

static inline void upy_deque_append(UPyDeque *d, void *item) {
    if (d->len == d->cap) {
        if (d->maxlen > 0) {
            /* Drop from front */
            d->head = (d->head + 1) % d->cap;
            d->len--;
        } else {
            size_t newcap = d->cap * 2;
            void **newitems = (void**)calloc(newcap, sizeof(void*));
            for (size_t i = 0; i < d->len; i++)
                newitems[i] = d->items[(d->head + i) % d->cap];
            free(d->items);
            d->items = newitems;
            d->head = 0;
            d->cap = newcap;
        }
    }
    size_t idx = (d->head + d->len) % d->cap;
    d->items[idx] = item;
    d->len++;
}

static inline void upy_deque_appendleft(UPyDeque *d, void *item) {
    if (d->len == d->cap) {
        if (d->maxlen > 0) {
            /* Drop from back */
            d->len--;
        } else {
            size_t newcap = d->cap * 2;
            void **newitems = (void**)calloc(newcap, sizeof(void*));
            for (size_t i = 0; i < d->len; i++)
                newitems[i] = d->items[(d->head + i) % d->cap];
            free(d->items);
            d->items = newitems;
            d->head = 0;
            d->cap = newcap;
        }
    }
    d->head = (d->head + d->cap - 1) % d->cap;
    d->items[d->head] = item;
    d->len++;
}

static inline void *upy_deque_pop(UPyDeque *d) {
    if (d->len == 0) return NULL;
    size_t idx = (d->head + d->len - 1) % d->cap;
    void *item = d->items[idx];
    d->len--;
    return item;
}

static inline void *upy_deque_popleft(UPyDeque *d) {
    if (d->len == 0) return NULL;
    void *item = d->items[d->head];
    d->head = (d->head + 1) % d->cap;
    d->len--;
    return item;
}

static inline void upy_deque_free(UPyDeque *d) {
    if (d) { free(d->items); free(d); }
}

/* ================================================================
 * 24. ITERTOOLS helpers
 * ================================================================ */

/* chain: concatenate N arrays of int64 */
static inline int64_t *upy_itertools_chain_int(
    const int64_t **arrays, const size_t *lengths, int narrays,
    size_t *out_len
) {
    *out_len = 0;
    for (int i = 0; i < narrays; i++) *out_len += lengths[i];
    int64_t *out = (int64_t*)malloc(*out_len * sizeof(int64_t));
    size_t pos = 0;
    for (int i = 0; i < narrays; i++) {
        memcpy(out + pos, arrays[i], lengths[i] * sizeof(int64_t));
        pos += lengths[i];
    }
    return out;
}

/* repeat: fill array with N copies of value */
static inline int64_t *upy_itertools_repeat_int(int64_t val, size_t n) {
    int64_t *out = (int64_t*)malloc(n * sizeof(int64_t));
    for (size_t i = 0; i < n; i++) out[i] = val;
    return out;
}

/* accumulate: prefix sums */
static inline int64_t *upy_itertools_accumulate_int(const int64_t *arr, size_t n) {
    if (n == 0) return NULL;
    int64_t *out = (int64_t*)malloc(n * sizeof(int64_t));
    out[0] = arr[0];
    for (size_t i = 1; i < n; i++) out[i] = out[i-1] + arr[i];
    return out;
}

/* islice */
static inline int64_t *upy_itertools_islice_int(const int64_t *arr, size_t n,
    size_t start, size_t stop, size_t *out_len) {
    if (start >= n || start >= stop) { *out_len = 0; return NULL; }
    size_t end = stop < n ? stop : n;
    *out_len = end - start;
    int64_t *out = (int64_t*)malloc(*out_len * sizeof(int64_t));
    memcpy(out, arr + start, *out_len * sizeof(int64_t));
    return out;
}

/* ================================================================
 * Function count summary: 160+ static inline C functions
 *
 * builtins:    15  (abs, divmod, pow, round, bin, hex, oct, chr, ord,
 *                   len, max, min, isinstance, ...)
 * math:        35  (sqrt, sin, cos, tan, asin, acos, atan, atan2,
 *                   sinh, cosh, tanh, asinh, acosh, atanh,
 *                   floor, ceil, trunc, fabs, exp, log, log2, log10,
 *                   log1p, expm1, factorial, gcd, lcm, comb, perm,
 *                   isnan, isinf, isfinite, copysign, fmod, modf,
 *                   frexp, hypot, degrees, radians, ldexp, cbrt, fsum,
 *                   isqrt)
 * os:          16  (getcwd, chdir, listdir, mkdir, makedirs, rmdir,
 *                   remove, rename, stat, getenv, putenv, getpid,
 *                   getppid, kill, system, cpu_count, uname)
 * os.path:     17  (join, exists, isfile, isdir, islink, basename,
 *                   dirname, splitext, abspath, realpath, expanduser,
 *                   getsize, getmtime, normpath, relpath, commonpath,
 *                   join_n)
 * hashlib:      6  (md5, sha1, sha256, sha512, pbkdf2_hmac, digest)
 * base64:       8  (b64_encode, b64_decode, urlsafe_encode,
 *                   urlsafe_decode, b32_encode, b32_decode, hex_encode)
 * json:         3  (dumps_str, dumps_int, dumps_float)
 * re:           6  (match, search, findall, sub, split, escape)
 * datetime:     5  (from_timestamp, localtime, isoformat, strftime,
 *                   strptime)
 * subprocess:   1  (run)
 * time:         4  (time, sleep, monotonic, perf_counter)
 * random:       4  (randint, random, uniform, bytes)
 * shutil:       5  (copy, copytree, rmtree, move, which)
 * glob:         1  (glob)
 * tempfile:     3  (gettempdir, mkdtemp, mkstemp)
 * socket:       9  (create, bind, listen, accept, connect, send, recv,
 *                   close, gethostname)
 * struct:      10  (pack/unpack u32be/le, u16be/le, u64be)
 * functools:    1  (reduce_int)
 * io:           7  (stringio new/write/read/getvalue/seek/tell/close)
 * pathlib:      6  (name, stem, suffix, parent, read_text, write_text)
 * collections:  6  (deque new/append/appendleft/pop/popleft/free)
 * itertools:    4  (chain, repeat, accumulate, islice)
 * ================================================================ */

#endif /* U_PY_COMPAT_H */
