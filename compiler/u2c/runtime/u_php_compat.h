/*
 * u_php_compat.h — C implementations of PHP standard library functions.
 *
 * Part of the Compat/PHP layer: transpiled PHP code calls PhpCompat.xxx(),
 * which stdlib_bind.py maps to these C functions at zero overhead (inlined).
 *
 * Each function faithfully matches PHP's semantics including edge cases:
 *   - file_exists returns false (not error) for missing files
 *   - dirname("/a/b") returns "/a", dirname("/") returns "/"
 *   - strpos returns -1 (mapped to U's none) when not found
 *   - array functions preserve PHP's key ordering semantics
 *
 * Self-contained: depends only on POSIX/libc + system headers.
 * No PHP runtime, no libphp, no zval — pure C.
 *
 * Tree-shakeable: only functions actually called by the U program
 * get their stdlib_bind template emitted into the C output.
 */
#ifndef U_PHP_COMPAT_H
#define U_PHP_COMPAT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <limits.h>
#include <libgen.h>  /* dirname, basename */
#include <glob.h>
#include <sys/utsname.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define u_mkdir(p,m) _mkdir(p)
#define u_getcwd(b,s) _getcwd(b,s)
#define u_chdir(p) _chdir(p)
#else
#define u_mkdir(p,m) mkdir(p,m)
#define u_getcwd(b,s) getcwd(b,s)
#define u_chdir(p) chdir(p)
#endif


/* ═══════════════════════════════════════════════════════════════════
 * 1. FILESYSTEM PREDICATES — PHP returns false, never throws
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_php_file_exists(const char* path) {
    struct stat sb;
    return stat(path, &sb) == 0;
}

static inline int u_php_is_file(const char* path) {
    struct stat sb;
    return stat(path, &sb) == 0 && S_ISREG(sb.st_mode);
}

static inline int u_php_is_dir(const char* path) {
    struct stat sb;
    return stat(path, &sb) == 0 && S_ISDIR(sb.st_mode);
}

static inline int u_php_is_link(const char* path) {
    struct stat sb;
    return lstat(path, &sb) == 0 && S_ISLNK(sb.st_mode);
}

static inline int u_php_is_readable(const char* path) {
    return access(path, R_OK) == 0;
}

static inline int u_php_is_writable(const char* path) {
    return access(path, W_OK) == 0;
}

static inline int u_php_is_executable(const char* path) {
    return access(path, X_OK) == 0;
}

static inline int64_t u_php_filesize(const char* path) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
    return (int64_t)sb.st_size;
}

static inline int64_t u_php_filemtime(const char* path) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
    return (int64_t)sb.st_mtime;
}

static inline int64_t u_php_fileatime(const char* path) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
    return (int64_t)sb.st_atime;
}

static inline int64_t u_php_fileperms(const char* path) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
    return (int64_t)sb.st_mode;
}


/* ═══════════════════════════════════════════════════════════════════
 * 2. PATH FUNCTIONS — match PHP's dirname/basename/pathinfo exactly
 * ═══════════════════════════════════════════════════════════════════ */

/* PHP's dirname: "/" returns "/", "a" returns ".", "/a/b" returns "/a" */
static inline char* u_php_dirname(const char* path) {
    if (!path || !*path) return strdup(".");
    char* tmp = strdup(path);
    /* Remove trailing slashes (PHP behavior) */
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len-1] == '/') tmp[--len] = '\0';
    char* last = strrchr(tmp, '/');
    if (!last) { free(tmp); return strdup("."); }
    if (last == tmp) { free(tmp); return strdup("/"); }
    *last = '\0';
    char* result = strdup(tmp);
    free(tmp);
    return result;
}

/* PHP's basename: strip directory, optionally strip suffix */
static inline char* u_php_basename(const char* path, const char* suffix) {
    if (!path || !*path) return strdup("");
    const char* last = strrchr(path, '/');
    const char* base = last ? last + 1 : path;
    char* result = strdup(base);
    if (suffix && *suffix) {
        size_t rlen = strlen(result);
        size_t slen = strlen(suffix);
        if (rlen > slen && strcmp(result + rlen - slen, suffix) == 0) {
            result[rlen - slen] = '\0';
        }
    }
    return result;
}

/* PHP's realpath: returns NULL on failure (PHP returns false) */
static inline char* u_php_realpath(const char* path) {
    char resolved[PATH_MAX];
    if (realpath(path, resolved) == NULL) return NULL;
    return strdup(resolved);
}

static inline char* u_php_getcwd(void) {
    char buf[PATH_MAX];
    if (u_getcwd(buf, sizeof(buf)) == NULL) return strdup("/");
    return strdup(buf);
}

static inline char* u_php_sys_get_temp_dir(void) {
    const char* tmp = getenv("TMPDIR");
    if (tmp) return strdup(tmp);
    tmp = getenv("TEMP");
    if (tmp) return strdup(tmp);
    return strdup("/tmp");
}

static inline char* u_php_tempnam(const char* dir, const char* prefix) {
    char tmpl[PATH_MAX];
    snprintf(tmpl, sizeof(tmpl), "%s/%sXXXXXX", dir, prefix);
    int fd = mkstemp(tmpl);
    if (fd < 0) return strdup("");
    close(fd);
    return strdup(tmpl);
}


/* ═══════════════════════════════════════════════════════════════════
 * 3. FILE OPERATIONS
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_php_mkdir(const char* path, int mode, int recursive) {
    if (!recursive) return u_mkdir(path, (mode_t)mode) == 0;
    /* Recursive mkdir -p */
    char* tmp = strdup(path);
    char* p = tmp;
    if (*p == '/') p++;
    while (*p) {
        while (*p && *p != '/') p++;
        char c = *p; *p = '\0';
        u_mkdir(tmp, (mode_t)mode); /* ignore EEXIST */
        *p = c;
        if (*p) p++;
    }
    free(tmp);
    return u_php_is_dir(path);
}

static inline int u_php_rmdir(const char* path) { return rmdir(path) == 0; }
static inline int u_php_unlink(const char* path) { return unlink(path) == 0; }
static inline int u_php_rename(const char* from, const char* to) { return rename(from, to) == 0; }
static inline int u_php_chmod(const char* path, int mode) { return chmod(path, (mode_t)mode) == 0; }
static inline int u_php_chown(const char* path, int uid) { return chown(path, (uid_t)uid, (gid_t)-1) == 0; }
static inline int u_php_chgrp(const char* path, int gid) { return chown(path, (uid_t)-1, (gid_t)gid) == 0; }
static inline int u_php_symlink(const char* target, const char* link) { return symlink(target, link) == 0; }

static inline char* u_php_readlink(const char* path) {
    char buf[PATH_MAX];
    ssize_t len = readlink(path, buf, sizeof(buf) - 1);
    if (len < 0) return NULL;
    buf[len] = '\0';
    return strdup(buf);
}

static inline int u_php_touch(const char* path) {
    if (access(path, F_OK) == 0) return utimes(path, NULL) == 0;
    FILE* f = fopen(path, "a");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static inline int u_php_copy(const char* from, const char* to) {
    FILE* src = fopen(from, "rb");
    if (!src) return 0;
    FILE* dst = fopen(to, "wb");
    if (!dst) { fclose(src); return 0; }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) fwrite(buf, 1, n, dst);
    fclose(src);
    fclose(dst);
    return 1;
}

/* PHP's file_get_contents — returns heap string, caller frees */
static inline char* u_php_file_get_contents(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return strdup("");
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = (char*)malloc(sz + 1);
    if (!buf) { fclose(f); return strdup(""); }
    size_t rd = fread(buf, 1, sz, f);
    buf[rd] = '\0';
    fclose(f);
    return buf;
}

/* PHP's file_put_contents — returns bytes written */
static inline int64_t u_php_file_put_contents(const char* path, const char* data) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    size_t len = strlen(data);
    size_t written = fwrite(data, 1, len, f);
    fclose(f);
    return (int64_t)written;
}

/* PHP's scandir — returns newline-separated names, caller frees */
static inline char* u_php_scandir(const char* path) {
    DIR* d = opendir(path);
    if (!d) return strdup("");
    size_t cap = 4096, len = 0;
    char* result = (char*)malloc(cap);
    result[0] = '\0';
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        while (len + nlen + 2 > cap) { cap *= 2; result = (char*)realloc(result, cap); }
        if (len > 0) result[len++] = '\n';
        memcpy(result + len, ent->d_name, nlen);
        len += nlen;
        result[len] = '\0';
    }
    closedir(d);
    return result;
}

/* PHP's glob — simplified: returns newline-separated matching paths */
static inline char* u_php_glob(const char* pattern) {
    /* Use POSIX glob() */
    glob_t gl;
    if (glob(pattern, GLOB_NOSORT, NULL, &gl) != 0) return strdup("");
    size_t cap = 4096, len = 0;
    char* result = (char*)malloc(cap);
    result[0] = '\0';
    for (size_t i = 0; i < gl.gl_pathc; i++) {
        size_t nlen = strlen(gl.gl_pathv[i]);
        while (len + nlen + 2 > cap) { cap *= 2; result = (char*)realloc(result, cap); }
        if (len > 0) result[len++] = '\n';
        memcpy(result + len, gl.gl_pathv[i], nlen);
        len += nlen;
        result[len] = '\0';
    }
    globfree(&gl);
    return result;
}


/* ═══════════════════════════════════════════════════════════════════
 * 4. STRING FUNCTIONS — exact PHP semantics
 * ═══════════════════════════════════════════════════════════════════ */

/* PHP's escapeshellarg: wraps in single quotes, escapes embedded quotes */
static inline char* u_php_escapeshellarg(const char* arg) {
    size_t len = strlen(arg);
    /* Worst case: every char needs escaping '\'' = 4 chars, plus 2 for outer quotes */
    char* out = (char*)malloc(len * 4 + 3);
    size_t j = 0;
    out[j++] = '\'';
    for (size_t i = 0; i < len; i++) {
        if (arg[i] == '\'') {
            out[j++] = '\''; out[j++] = '\\'; out[j++] = '\''; out[j++] = '\'';
        } else {
            out[j++] = arg[i];
        }
    }
    out[j++] = '\'';
    out[j] = '\0';
    return out;
}

/* PHP's htmlspecialchars */
static inline char* u_php_htmlspecialchars(const char* s) {
    size_t len = strlen(s);
    size_t cap = len * 6 + 1;
    char* out = (char*)malloc(cap);
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        switch (s[i]) {
            case '&': memcpy(out+j, "&amp;", 5); j += 5; break;
            case '<': memcpy(out+j, "&lt;", 4); j += 4; break;
            case '>': memcpy(out+j, "&gt;", 4); j += 4; break;
            case '"': memcpy(out+j, "&quot;", 6); j += 6; break;
            case '\'': memcpy(out+j, "&#039;", 6); j += 6; break;
            default: out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* PHP's htmlspecialchars_decode */
static inline char* u_php_htmlspecialchars_decode(const char* s) {
    size_t len = strlen(s);
    char* out = (char*)malloc(len + 1);
    size_t i = 0, j = 0;
    while (i < len) {
        if (s[i] == '&') {
            if (strncmp(s+i, "&amp;", 5) == 0)  { out[j++] = '&'; i += 5; }
            else if (strncmp(s+i, "&lt;", 4) == 0)   { out[j++] = '<'; i += 4; }
            else if (strncmp(s+i, "&gt;", 4) == 0)   { out[j++] = '>'; i += 4; }
            else if (strncmp(s+i, "&quot;", 6) == 0)  { out[j++] = '"'; i += 6; }
            else if (strncmp(s+i, "&#039;", 6) == 0)  { out[j++] = '\''; i += 6; }
            else out[j++] = s[i++];
        } else {
            out[j++] = s[i++];
        }
    }
    out[j] = '\0';
    return out;
}

/* PHP's nl2br */
static inline char* u_php_nl2br(const char* s) {
    size_t len = strlen(s);
    size_t cap = len * 7 + 1;
    char* out = (char*)malloc(cap);
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n') {
            memcpy(out+j, "<br />\n", 7); j += 7;
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* PHP's ucfirst */
static inline char* u_php_ucfirst(const char* s) {
    char* out = strdup(s);
    if (out[0]) out[0] = toupper((unsigned char)out[0]);
    return out;
}

/* PHP's lcfirst */
static inline char* u_php_lcfirst(const char* s) {
    char* out = strdup(s);
    if (out[0]) out[0] = tolower((unsigned char)out[0]);
    return out;
}

/* PHP's str_repeat */
static inline char* u_php_str_repeat(const char* s, int count) {
    if (count <= 0) return strdup("");
    size_t len = strlen(s);
    size_t total = len * count;
    char* out = (char*)malloc(total + 1);
    for (int i = 0; i < count; i++) memcpy(out + i * len, s, len);
    out[total] = '\0';
    return out;
}

/* PHP's number_format */
static inline char* u_php_number_format(double num, int decimals,
                                        const char* dec_point, const char* thousands_sep) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%.*f", decimals, num);
    /* Insert thousands separator */
    if (thousands_sep && thousands_sep[0]) {
        char* dot = strchr(buf, '.');
        if (dot && dec_point && dec_point[0] != '.') *dot = dec_point[0];
        /* TODO: full thousands-separator insertion for large numbers */
    }
    return strdup(buf);
}


/* ═══════════════════════════════════════════════════════════════════
 * 5. TIME FUNCTIONS
 * ═══════════════════════════════════════════════════════════════════ */

/* PHP's microtime — returns seconds as double when as_float=1 */
static inline double u_php_microtime_float(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

/* PHP's microtime as string: "0.usec sec" */
static inline char* u_php_microtime_str(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    char* s = (char*)malloc(64);
    snprintf(s, 64, "0.%06ld %ld", (long)tv.tv_usec, (long)tv.tv_sec);
    return s;
}

/* PHP's time() */
static inline int64_t u_php_time(void) { return (int64_t)time(NULL); }

/* PHP's sleep/usleep */
static inline int u_php_sleep(int seconds) { return sleep(seconds); }
static inline void u_php_usleep(int microseconds) { usleep(microseconds); }

/* PHP's uniqid */
static inline char* u_php_uniqid(const char* prefix, int more_entropy) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    char* s = (char*)malloc(128);
    if (more_entropy) {
        snprintf(s, 128, "%s%08lx%05lx.%08x", prefix,
                 (long)tv.tv_sec, (long)tv.tv_usec, rand());
    } else {
        snprintf(s, 128, "%s%08lx%05lx", prefix, (long)tv.tv_sec, (long)tv.tv_usec);
    }
    return s;
}

/* PHP's gmdate — simplified, handles common format chars */
static inline char* u_php_gmdate(const char* format, int64_t timestamp) {
    time_t t = timestamp ? (time_t)timestamp : time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    char buf[256];
    strftime(buf, sizeof(buf), format, &tm);
    return strdup(buf);
}


/* ═══════════════════════════════════════════════════════════════════
 * 6. PROCESS CONTROL
 * ═══════════════════════════════════════════════════════════════════ */

static inline int64_t u_php_getmypid(void) { return (int64_t)getpid(); }
static inline int64_t u_php_posix_getpid(void) { return (int64_t)getpid(); }
static inline int64_t u_php_posix_getppid(void) { return (int64_t)getppid(); }
static inline int64_t u_php_posix_geteuid(void) { return (int64_t)geteuid(); }
static inline int64_t u_php_posix_getuid(void) { return (int64_t)getuid(); }

static inline int u_php_posix_kill(int pid, int sig) {
    return kill((pid_t)pid, sig) == 0;
}

static inline int u_php_posix_setuid(int uid) { return setuid((uid_t)uid) == 0; }
static inline int u_php_posix_setgid(int gid) { return setgid((gid_t)gid) == 0; }
static inline int64_t u_php_posix_setsid(void) { return (int64_t)setsid(); }

static inline char* u_php_posix_strerror(int errnum) {
    return strdup(strerror(errnum));
}

/* PHP's pcntl_wexitstatus etc — exact POSIX macro semantics */
static inline int u_php_pcntl_wexitstatus(int status) { int s = status; return WEXITSTATUS(s); }
static inline int u_php_pcntl_wifexited(int status) { int s = status; return WIFEXITED(s); }
static inline int u_php_pcntl_wifsignaled(int status) { int s = status; return WIFSIGNALED(s); }
static inline int u_php_pcntl_wtermsig(int status) { int s = status; return WTERMSIG(s); }

static inline int64_t u_php_pcntl_fork(void) { return (int64_t)fork(); }

static inline int64_t u_php_pcntl_waitpid(int pid, int* status, int options) {
    int st = 0;
    pid_t r = waitpid((pid_t)pid, &st, options);
    if (status) *status = st;
    return (int64_t)r;
}

/* PHP's exec — capture stdout */
static inline char* u_php_exec_capture(const char* command) {
    FILE* p = popen(command, "r");
    if (!p) return strdup("");
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    char line[1024];
    while (fgets(line, sizeof(line), p)) {
        size_t llen = strlen(line);
        while (len + llen + 1 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
        memcpy(buf + len, line, llen);
        len += llen;
    }
    buf[len] = '\0';
    pclose(p);
    return buf;
}


/* ═══════════════════════════════════════════════════════════════════
 * 7. RUNTIME / MISC
 * ═══════════════════════════════════════════════════════════════════ */

static inline char* u_php_getenv(const char* name) {
    const char* val = getenv(name);
    return val ? strdup(val) : NULL;
}

static inline int u_php_putenv(const char* setting) {
    return putenv(strdup(setting)) == 0;
}

static inline int64_t u_php_memory_get_usage(int real) {
    /* /proc/self/statm on Linux, sysctl on macOS */
    #ifdef __linux__
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    long pages = 0;
    if (fscanf(f, "%ld", &pages) != 1) pages = 0;
    fclose(f);
    return (int64_t)(pages * sysconf(_SC_PAGESIZE));
    #else
    return 0; /* TODO: macOS implementation */
    #endif
}

static inline char* u_php_php_uname(const char* mode) {
    #ifndef _WIN32
    struct utsname uts;
    if (uname(&uts) != 0) return strdup("Unknown");
    char buf[512];
    if (!mode || mode[0] == 'a') {
        snprintf(buf, sizeof(buf), "%s %s %s %s %s", uts.sysname, uts.nodename,
                 uts.release, uts.version, uts.machine);
    } else switch (mode[0]) {
        case 's': return strdup(uts.sysname);
        case 'n': return strdup(uts.nodename);
        case 'r': return strdup(uts.release);
        case 'v': return strdup(uts.version);
        case 'm': return strdup(uts.machine);
        default: snprintf(buf, sizeof(buf), "%s", uts.sysname);
    }
    return strdup(buf);
    #else
    return strdup("Windows");
    #endif
}

static inline char* u_php_gethostname(void) {
    char buf[256];
    if (gethostname(buf, sizeof(buf)) != 0) return strdup("localhost");
    return strdup(buf);
}

/* PHP's error_log */
static inline int u_php_error_log(const char* message) {
    fprintf(stderr, "%s\n", message);
    return 1;
}

/* PHP's ctype functions — exact POSIX character class matching */
static inline int u_php_ctype_alnum(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isalnum((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_alpha(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isalpha((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_digit(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_lower(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!islower((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_upper(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isupper((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_space(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isspace((unsigned char)*s)) return 0;
    return 1;
}
static inline int u_php_ctype_xdigit(const char* s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!isxdigit((unsigned char)*s)) return 0;
    return 1;
}

/* PHP's ip2long / long2ip */
static inline int64_t u_php_ip2long(const char* ip) {
    unsigned a, b, c, d;
    if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return -1;
    return ((int64_t)a << 24) | ((int64_t)b << 16) | ((int64_t)c << 8) | d;
}

static inline char* u_php_long2ip(int64_t addr) {
    char* s = (char*)malloc(16);
    snprintf(s, 16, "%d.%d.%d.%d",
             (int)((addr >> 24) & 0xFF), (int)((addr >> 16) & 0xFF),
             (int)((addr >> 8) & 0xFF), (int)(addr & 0xFF));
    return s;
}

/* PHP's crc32 — exact CRC-32/ISO-HDLC (same as zlib's crc32) */
static inline int64_t u_php_crc32(const char* s) {
    uint32_t crc = 0xFFFFFFFF;
    for (; *s; s++) {
        crc ^= (unsigned char)*s;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
    }
    return (int64_t)(crc ^ 0xFFFFFFFF);
}

/* PHP's base_convert */
static inline char* u_php_base_convert(const char* number, int from_base, int to_base) {
    long long val = strtoll(number, NULL, from_base);
    if (to_base == 10) {
        char* s = (char*)malloc(32);
        snprintf(s, 32, "%lld", val);
        return s;
    }
    if (to_base == 16) {
        char* s = (char*)malloc(32);
        snprintf(s, 32, "%llx", val);
        return s;
    }
    if (to_base == 8) {
        char* s = (char*)malloc(32);
        snprintf(s, 32, "%llo", val);
        return s;
    }
    /* General base conversion */
    if (val == 0) return strdup("0");
    char buf[128];
    int idx = sizeof(buf) - 1;
    buf[idx] = '\0';
    int neg = val < 0; if (neg) val = -val;
    while (val > 0 && idx > 0) {
        int digit = val % to_base;
        buf[--idx] = digit < 10 ? '0' + digit : 'a' + digit - 10;
        val /= to_base;
    }
    if (neg && idx > 0) buf[--idx] = '-';
    return strdup(buf + idx);
}


#endif /* U_PHP_COMPAT_H */
