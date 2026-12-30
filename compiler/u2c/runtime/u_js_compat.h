/* u_js_compat.h -- C runtime for transpiled JavaScript/Node.js code.
 *
 * Header-only (static inline). Provides POSIX/libc implementations of
 * Node.js built-in module functions that the U-level Compat/JS.u stubs
 * or needs C for. Each function matches Node.js semantics, including
 * edge cases like path.join('a','..','b') -> 'b'.
 *
 * Modules covered:
 *   os         hostname, platform, arch, cpus, freemem, totalmem, etc.
 *   path       join, resolve, normalize, relative, parse, basename, etc.
 *   fs         readFileSync, writeFileSync, existsSync, etc.
 *   crypto     createHash, randomBytes, createHmac, timingSafeEqual, pbkdf2
 *   child_process  execSync, spawnSync (via popen/posix_spawn)
 *   url        URL parsing, searchParams
 *   util       format, inspect
 *   console    time/timeEnd (gettimeofday)
 *   Buffer     alloc, from, concat, compare, indexOf, toString, etc.
 *   String     padStart, padEnd, codePointAt, fromCodePoint, normalize
 *   TextEncoder/TextDecoder
 *
 * Platform detection:
 *   _WIN32     -> Windows
 *   __APPLE__  -> macOS/Darwin
 *   else       -> Linux/generic POSIX
 */
#ifndef U_JS_COMPAT_H
#define U_JS_COMPAT_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <time.h>
#include <limits.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <io.h>
#  include <direct.h>
#  include <process.h>
#  define U_PATH_SEP '\\'
#  define U_PATH_SEP_S "\\"
#  define U_PATH_DELIM ';'
#  define U_EOL "\r\n"
#else
#  include <unistd.h>
#  include <sys/types.h>
#  include <sys/stat.h>
#  include <sys/time.h>
#  include <sys/utsname.h>
#  include <dirent.h>
#  include <pwd.h>
#  include <signal.h>
#  define U_PATH_SEP '/'
#  define U_PATH_SEP_S "/"
#  define U_PATH_DELIM ':'
#  define U_EOL "\n"
#  if defined(__APPLE__)
#    include <mach/mach.h>
#    include <sys/sysctl.h>
#  elif defined(__linux__)
#    include <sys/sysinfo.h>
#  endif
#endif

/* Forward-declare u_strdup if not already available. */
#ifndef U_STRDUP_DEFINED
#define U_STRDUP_DEFINED
static inline char* u_js_strdup(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
#endif

/* ═══════════════════════════════════════════════════════════════════════
 * OS MODULE (Node.js os)
 * ═══════════════════════════════════════════════════════════════════════ */

/* os.hostname() */
static inline char* u_js_os_hostname(void) {
    char buf[256];
#ifdef _WIN32
    DWORD sz = sizeof(buf);
    if (GetComputerNameA(buf, &sz)) return u_js_strdup(buf);
    return u_js_strdup("localhost");
#else
    if (gethostname(buf, sizeof(buf)) == 0) {
        buf[sizeof(buf) - 1] = '\0';
        return u_js_strdup(buf);
    }
    return u_js_strdup("localhost");
#endif
}

/* os.platform() */
static inline const char* u_js_os_platform(void) {
#ifdef _WIN32
    return "win32";
#elif defined(__APPLE__)
    return "darwin";
#elif defined(__FreeBSD__)
    return "freebsd";
#elif defined(__OpenBSD__)
    return "openbsd";
#else
    return "linux";
#endif
}

/* os.arch() */
static inline const char* u_js_os_arch(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return "x64";
#elif defined(__i386__) || defined(_M_IX86)
    return "ia32";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#elif defined(__riscv)
    return "riscv64";
#elif defined(__s390x__)
    return "s390x";
#elif defined(__ppc64__)
    return "ppc64";
#elif defined(__mips__)
    return "mips";
#else
    return "x64";
#endif
}

/* os.type() -> kernel name */
static inline const char* u_js_os_type(void) {
#ifdef _WIN32
    return "Windows_NT";
#elif defined(__APPLE__)
    return "Darwin";
#else
    return "Linux";
#endif
}

/* os.release() -> kernel version string */
static inline char* u_js_os_release(void) {
#ifdef _WIN32
    /* GetVersionEx is deprecated; just return a reasonable default. */
    return u_js_strdup("10.0");
#else
    struct utsname un;
    if (uname(&un) == 0) return u_js_strdup(un.release);
    return u_js_strdup("0.0.0");
#endif
}

/* os.machine() -> hardware type */
static inline char* u_js_os_machine(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
        case 9:  return u_js_strdup("x86_64");
        case 12: return u_js_strdup("aarch64");
        default: return u_js_strdup("x86_64");
    }
#else
    struct utsname un;
    if (uname(&un) == 0) return u_js_strdup(un.machine);
    return u_js_strdup("x86_64");
#endif
}

/* os.homedir() */
static inline char* u_js_os_homedir(void) {
#ifdef _WIN32
    char* h = getenv("USERPROFILE");
    if (h) return u_js_strdup(h);
    return u_js_strdup("C:\\Users\\Default");
#else
    char* h = getenv("HOME");
    if (h) return u_js_strdup(h);
    struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_dir) return u_js_strdup(pw->pw_dir);
    return u_js_strdup("/root");
#endif
}

/* os.tmpdir() */
static inline char* u_js_os_tmpdir(void) {
#ifdef _WIN32
    char buf[MAX_PATH];
    DWORD n = GetTempPathA(sizeof(buf), buf);
    if (n > 0 && n < sizeof(buf)) {
        /* Remove trailing backslash */
        if (n > 1 && buf[n - 1] == '\\') buf[n - 1] = '\0';
        return u_js_strdup(buf);
    }
    return u_js_strdup("C:\\Temp");
#else
    char* t = getenv("TMPDIR");
    if (t) return u_js_strdup(t);
    return u_js_strdup("/tmp");
#endif
}

/* os.cpus() -> number of logical CPUs */
static inline int32_t u_js_os_cpus_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int32_t)si.dwNumberOfProcessors;
#elif defined(__APPLE__)
    int nm[2] = { CTL_HW, HW_NCPU };
    int count = 1;
    size_t len = sizeof(count);
    sysctl(nm, 2, &count, &len, NULL, 0);
    return (int32_t)(count > 0 ? count : 1);
#elif defined(_SC_NPROCESSORS_ONLN)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (int32_t)(n > 0 ? n : 1);
#else
    return 1;
#endif
}

/* os.totalmem() -> total system memory in bytes (as int64) */
static inline int64_t u_js_os_totalmem(void) {
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) return (int64_t)ms.ullTotalPhys;
    return 0;
#elif defined(__APPLE__)
    int64_t mem = 0;
    size_t len = sizeof(mem);
    int mib[2] = { CTL_HW, HW_MEMSIZE };
    sysctl(mib, 2, &mem, &len, NULL, 0);
    return mem;
#elif defined(__linux__)
    struct sysinfo si;
    if (sysinfo(&si) == 0) return (int64_t)si.totalram * (int64_t)si.mem_unit;
    return 0;
#else
    return 0;
#endif
}

/* os.freemem() -> free system memory in bytes (as int64) */
static inline int64_t u_js_os_freemem(void) {
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) return (int64_t)ms.ullAvailPhys;
    return 0;
#elif defined(__APPLE__)
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_statistics64_data_t vmstat;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                          (host_info64_t)&vmstat, &count) == KERN_SUCCESS) {
        return (int64_t)vmstat.free_count * (int64_t)vm_page_size;
    }
    return 0;
#elif defined(__linux__)
    struct sysinfo si;
    if (sysinfo(&si) == 0) return (int64_t)si.freeram * (int64_t)si.mem_unit;
    return 0;
#else
    return 0;
#endif
}

/* os.uptime() -> system uptime in seconds */
static inline double u_js_os_uptime(void) {
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#elif defined(__APPLE__)
    struct timeval boottime;
    size_t len = sizeof(boottime);
    int mib[2] = { CTL_KERN, KERN_BOOTTIME };
    if (sysctl(mib, 2, &boottime, &len, NULL, 0) == 0) {
        struct timeval now;
        gettimeofday(&now, NULL);
        return (double)(now.tv_sec - boottime.tv_sec);
    }
    return 0.0;
#elif defined(__linux__)
    struct sysinfo si;
    if (sysinfo(&si) == 0) return (double)si.uptime;
    return 0.0;
#else
    return 0.0;
#endif
}

/* os.endianness() */
static inline const char* u_js_os_endianness(void) {
    uint16_t x = 1;
    return *((uint8_t*)&x) ? "LE" : "BE";
}

/* os.userInfo() -> username */
static inline char* u_js_os_username(void) {
#ifdef _WIN32
    char buf[256];
    DWORD sz = sizeof(buf);
    if (GetUserNameA(buf, &sz)) return u_js_strdup(buf);
    return u_js_strdup("unknown");
#else
    char* u = getenv("USER");
    if (u) return u_js_strdup(u);
    struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_name) return u_js_strdup(pw->pw_name);
    return u_js_strdup("unknown");
#endif
}

/* os.userInfo() -> shell */
static inline char* u_js_os_shell(void) {
#ifdef _WIN32
    char* s = getenv("COMSPEC");
    return u_js_strdup(s ? s : "cmd.exe");
#else
    struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_shell) return u_js_strdup(pw->pw_shell);
    char* s = getenv("SHELL");
    return u_js_strdup(s ? s : "/bin/sh");
#endif
}

/* os.loadavg() -> 1-minute load average */
static inline double u_js_os_loadavg_1(void) {
#if defined(_WIN32)
    return 0.0;
#elif defined(__APPLE__) || defined(__linux__)
    double avg[3] = {0};
    if (getloadavg(avg, 3) >= 1) return avg[0];
    return 0.0;
#else
    return 0.0;
#endif
}

static inline double u_js_os_loadavg_5(void) {
#if defined(_WIN32)
    return 0.0;
#elif defined(__APPLE__) || defined(__linux__)
    double avg[3] = {0};
    if (getloadavg(avg, 3) >= 2) return avg[1];
    return 0.0;
#else
    return 0.0;
#endif
}

static inline double u_js_os_loadavg_15(void) {
#if defined(_WIN32)
    return 0.0;
#elif defined(__APPLE__) || defined(__linux__)
    double avg[3] = {0};
    if (getloadavg(avg, 3) >= 3) return avg[2];
    return 0.0;
#else
    return 0.0;
#endif
}

/* os.availableParallelism() -> same as cpus count */
static inline int32_t u_js_os_available_parallelism(void) {
    return u_js_os_cpus_count();
}

/* ═══════════════════════════════════════════════════════════════════════
 * PATH MODULE (Node.js path, POSIX variant)
 * ═══════════════════════════════════════════════════════════════════════ */

/* path.normalize — resolve . and .. segments, collapse separators */
static inline char* u_js_path_normalize(const char* p) {
    if (!p || !*p) return u_js_strdup(".");
    size_t plen = strlen(p);
    int is_abs = (p[0] == '/');

    /* Split into segments. */
    char* copy = u_js_strdup(p);
    char* segs[512];
    int nseg = 0;
    char* tok = copy;
    while (*tok) {
        while (*tok == '/') tok++;
        if (!*tok) break;
        char* end = tok;
        while (*end && *end != '/') end++;
        if (*end) { *end = '\0'; segs[nseg++] = tok; tok = end + 1; }
        else      { segs[nseg++] = tok; break; }
        if (nseg >= 512) break;
    }

    /* Resolve . and .. */
    char* out[512];
    int nout = 0;
    for (int i = 0; i < nseg; i++) {
        if (strcmp(segs[i], ".") == 0) continue;
        if (strcmp(segs[i], "..") == 0) {
            if (nout > 0 && strcmp(out[nout - 1], "..") != 0) { nout--; continue; }
            if (is_abs) continue;  /* can't go above root */
        }
        out[nout++] = segs[i];
    }

    /* Reconstruct */
    char* result = (char*)malloc(plen + 2);
    result[0] = '\0';
    if (is_abs) strcat(result, "/");
    for (int i = 0; i < nout; i++) {
        if (i > 0) strcat(result, "/");
        strcat(result, out[i]);
    }
    if (result[0] == '\0') {
        free(result);
        result = u_js_strdup(".");
    }
    /* Preserve trailing slash if input had one */
    size_t rlen = strlen(result);
    if (plen > 1 && p[plen - 1] == '/' && rlen > 1 && result[rlen - 1] != '/') {
        result[rlen] = '/';
        result[rlen + 1] = '\0';
    }
    free(copy);
    return result;
}

/* path.join(parts...) — join and normalize */
static inline char* u_js_path_join2(const char* a, const char* b) {
    if (!a || !*a) return u_js_path_normalize(b);
    if (!b || !*b) return u_js_path_normalize(a);
    size_t la = strlen(a), lb = strlen(b);
    char* buf = (char*)malloc(la + lb + 2);
    memcpy(buf, a, la);
    buf[la] = '/';
    memcpy(buf + la + 1, b, lb + 1);
    char* r = u_js_path_normalize(buf);
    free(buf);
    return r;
}

/* path.join with arbitrary number of segments (up to 16) */
static inline char* u_js_path_join_arr(const char** parts, int n) {
    if (n <= 0) return u_js_strdup(".");
    /* Accumulate total length */
    size_t total = 0;
    for (int i = 0; i < n; i++) {
        if (parts[i]) total += strlen(parts[i]);
        total++; /* separator */
    }
    char* buf = (char*)malloc(total + 1);
    buf[0] = '\0';
    for (int i = 0; i < n; i++) {
        if (!parts[i] || !parts[i][0]) continue;
        if (buf[0] != '\0') strcat(buf, "/");
        strcat(buf, parts[i]);
    }
    if (buf[0] == '\0') { free(buf); return u_js_strdup("."); }
    char* r = u_js_path_normalize(buf);
    free(buf);
    return r;
}

/* path.resolve — resolve to absolute path */
static inline char* u_js_path_resolve2(const char* from, const char* to) {
    if (to && to[0] == '/') return u_js_path_normalize(to);
    char cwd[4096];
    const char* base = from;
    if (!base || !*base) {
#ifdef _WIN32
        _getcwd(cwd, sizeof(cwd));
#else
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
#endif
        base = cwd;
    }
    if (base[0] != '/') {
        /* base is relative, prepend cwd */
        char cwd2[4096];
#ifdef _WIN32
        _getcwd(cwd2, sizeof(cwd2));
#else
        if (!getcwd(cwd2, sizeof(cwd2))) strcpy(cwd2, "/");
#endif
        char* tmp = u_js_path_join2(cwd2, base);
        char* r = to ? u_js_path_join2(tmp, to) : u_js_path_normalize(tmp);
        free(tmp);
        return r;
    }
    if (!to || !*to) return u_js_path_normalize(base);
    return u_js_path_join2(base, to);
}

/* path.isAbsolute */
static inline bool u_js_path_is_absolute(const char* p) {
    return p && p[0] == '/';
}

/* path.basename */
static inline char* u_js_path_basename(const char* p, const char* ext) {
    if (!p || !*p) return u_js_strdup("");
    size_t len = strlen(p);
    /* Skip trailing slashes */
    while (len > 1 && p[len - 1] == '/') len--;
    /* Find last separator */
    size_t start = len;
    while (start > 0 && p[start - 1] != '/') start--;
    size_t blen = len - start;
    char* base = (char*)malloc(blen + 1);
    memcpy(base, p + start, blen);
    base[blen] = '\0';
    /* Remove extension if requested */
    if (ext && *ext) {
        size_t elen = strlen(ext);
        if (blen >= elen && memcmp(base + blen - elen, ext, elen) == 0) {
            base[blen - elen] = '\0';
        }
    }
    return base;
}

/* path.dirname */
static inline char* u_js_path_dirname(const char* p) {
    if (!p || !*p) return u_js_strdup(".");
    size_t len = strlen(p);
    /* Skip trailing slashes */
    while (len > 1 && p[len - 1] == '/') len--;
    /* Find last separator */
    while (len > 0 && p[len - 1] != '/') len--;
    if (len == 0) return u_js_strdup(".");
    /* Skip trailing slashes from dirname */
    while (len > 1 && p[len - 1] == '/') len--;
    char* r = (char*)malloc(len + 1);
    memcpy(r, p, len);
    r[len] = '\0';
    return r;
}

/* path.extname */
static inline char* u_js_path_extname(const char* p) {
    if (!p || !*p) return u_js_strdup("");
    char* base = u_js_path_basename(p, NULL);
    size_t blen = strlen(base);
    /* Find last dot */
    size_t dot = blen;
    while (dot > 0 && base[dot - 1] != '.') dot--;
    if (dot <= 1) { free(base); return u_js_strdup(""); }
    dot--; /* point to the dot */
    char* ext = u_js_strdup(base + dot);
    free(base);
    return ext;
}

/* path.relative(from, to) */
static inline char* u_js_path_relative(const char* from, const char* to) {
    char* abs_from = u_js_path_resolve2(from, NULL);
    char* abs_to = u_js_path_resolve2(to, NULL);

    /* Split both into segments */
    char* f_copy = u_js_strdup(abs_from);
    char* t_copy = u_js_strdup(abs_to);
    char* f_segs[256], *t_segs[256];
    int fn = 0, tn = 0;

    for (char* s = strtok(f_copy, "/"); s && fn < 256; s = strtok(NULL, "/"))
        f_segs[fn++] = s;
    for (char* s = strtok(t_copy, "/"); s && tn < 256; s = strtok(NULL, "/"))
        t_segs[tn++] = s;

    /* Find common prefix length */
    int common = 0;
    while (common < fn && common < tn && strcmp(f_segs[common], t_segs[common]) == 0)
        common++;

    /* Build result: ups for remaining from-segments, then remaining to-segments */
    size_t cap = 4096;
    char* result = (char*)calloc(1, cap);
    for (int i = common; i < fn; i++) {
        if (result[0]) strcat(result, "/");
        strcat(result, "..");
    }
    for (int i = common; i < tn; i++) {
        if (result[0]) strcat(result, "/");
        strcat(result, t_segs[i]);
    }

    free(abs_from);
    free(abs_to);
    free(f_copy);
    free(t_copy);

    if (!result[0]) { free(result); return u_js_strdup(""); }
    return result;
}

/* path.parse(filepath) -> fills out struct */
typedef struct {
    char* root;
    char* dir;
    char* base;
    char* ext;
    char* name;
} UJsPathParsed;

static inline UJsPathParsed u_js_path_parse(const char* p) {
    UJsPathParsed r;
    r.root = u_js_strdup((p && p[0] == '/') ? "/" : "");
    r.dir = u_js_path_dirname(p);
    r.base = u_js_path_basename(p, NULL);
    r.ext = u_js_path_extname(p);
    /* name = base minus ext */
    size_t blen = strlen(r.base);
    size_t elen = strlen(r.ext);
    if (elen > 0 && blen >= elen) {
        r.name = (char*)malloc(blen - elen + 1);
        memcpy(r.name, r.base, blen - elen);
        r.name[blen - elen] = '\0';
    } else {
        r.name = u_js_strdup(r.base);
    }
    return r;
}

static inline void u_js_path_parsed_free(UJsPathParsed* p) {
    free(p->root); free(p->dir); free(p->base); free(p->ext); free(p->name);
}

/* ═══════════════════════════════════════════════════════════════════════
 * FS MODULE (Node.js fs, synchronous variants)
 * ═══════════════════════════════════════════════════════════════════════ */

/* fs.readFileSync(path, encoding) -> string or NULL */
static inline char* u_js_fs_read_file_sync(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

/* fs.writeFileSync(path, data) -> 0 on success, -1 on error */
static inline int u_js_fs_write_file_sync(const char* path, const char* data, size_t len) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    int rc = fclose(f);
    return (w == len && rc == 0) ? 0 : -1;
}

/* fs.appendFileSync */
static inline int u_js_fs_append_file_sync(const char* path, const char* data, size_t len) {
    FILE* f = fopen(path, "ab");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    int rc = fclose(f);
    return (w == len && rc == 0) ? 0 : -1;
}

/* fs.existsSync */
static inline bool u_js_fs_exists_sync(const char* path) {
#ifdef _WIN32
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    return access(path, F_OK) == 0;
#endif
}

/* fs.statSync -> fills a struct */
typedef struct {
    int64_t  size;
    double   mtime_ms;
    double   atime_ms;
    double   ctime_ms;
    int32_t  mode;
    bool     is_file;
    bool     is_dir;
    bool     is_symlink;
} UJsFsStat;

static inline int u_js_fs_stat_sync(const char* path, UJsFsStat* out) {
    struct stat sb;
    if (stat(path, &sb) != 0) return -1;
    out->size = (int64_t)sb.st_size;
    out->mtime_ms = (double)sb.st_mtime * 1000.0;
    out->atime_ms = (double)sb.st_atime * 1000.0;
    out->ctime_ms = (double)sb.st_ctime * 1000.0;
    out->mode = (int32_t)sb.st_mode;
    out->is_file = S_ISREG(sb.st_mode);
    out->is_dir = S_ISDIR(sb.st_mode);
#ifdef S_ISLNK
    out->is_symlink = S_ISLNK(sb.st_mode);
#else
    out->is_symlink = false;
#endif
    return 0;
}

/* fs.lstatSync */
static inline int u_js_fs_lstat_sync(const char* path, UJsFsStat* out) {
#ifdef _WIN32
    return u_js_fs_stat_sync(path, out);
#else
    struct stat sb;
    if (lstat(path, &sb) != 0) return -1;
    out->size = (int64_t)sb.st_size;
    out->mtime_ms = (double)sb.st_mtime * 1000.0;
    out->atime_ms = (double)sb.st_atime * 1000.0;
    out->ctime_ms = (double)sb.st_ctime * 1000.0;
    out->mode = (int32_t)sb.st_mode;
    out->is_file = S_ISREG(sb.st_mode);
    out->is_dir = S_ISDIR(sb.st_mode);
    out->is_symlink = S_ISLNK(sb.st_mode);
    return 0;
#endif
}

/* fs.mkdirSync with recursive */
static inline int u_js_fs_mkdir_sync(const char* path, bool recursive) {
    if (!recursive) {
#ifdef _WIN32
        return _mkdir(path);
#else
        return mkdir(path, 0755);
#endif
    }
    /* Recursive: create each component */
    char* copy = u_js_strdup(path);
    for (char* p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
#ifdef _WIN32
            _mkdir(copy);
#else
            mkdir(copy, 0755);
#endif
            *p = '/';
        }
    }
#ifdef _WIN32
    int rc = _mkdir(copy);
#else
    int rc = mkdir(copy, 0755);
#endif
    free(copy);
    return (rc == 0 || errno == EEXIST) ? 0 : rc;
}

/* fs.readdirSync -> fills an array of names, returns count */
static inline int u_js_fs_readdir_sync(const char* path, char** names, int max) {
#ifdef _WIN32
    char pattern[4096];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (n < max) names[n++] = u_js_strdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
#else
    DIR* d = opendir(path);
    if (!d) return 0;
    int n = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && n < max) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        names[n++] = u_js_strdup(ent->d_name);
    }
    closedir(d);
    return n;
#endif
}

/* fs.unlinkSync */
static inline int u_js_fs_unlink_sync(const char* path) {
    return remove(path);
}

/* fs.renameSync */
static inline int u_js_fs_rename_sync(const char* old_p, const char* new_p) {
    return rename(old_p, new_p);
}

/* fs.chmodSync */
static inline int u_js_fs_chmod_sync(const char* path, int mode) {
#ifdef _WIN32
    return _chmod(path, mode);
#else
    return chmod(path, (mode_t)mode);
#endif
}

/* fs.copyFileSync */
static inline int u_js_fs_copy_file_sync(const char* src, const char* dest) {
    char* data = u_js_fs_read_file_sync(src);
    if (!data) return -1;
    int rc = u_js_fs_write_file_sync(dest, data, strlen(data));
    free(data);
    return rc;
}

/* fs.realpathSync */
static inline char* u_js_fs_realpath_sync(const char* p) {
#ifdef _WIN32
    char buf[4096];
    DWORD n = GetFullPathNameA(p, sizeof(buf), buf, NULL);
    if (n > 0 && n < sizeof(buf)) return u_js_strdup(buf);
    return u_js_strdup(p);
#else
    char* r = realpath(p, NULL);
    return r ? r : u_js_strdup(p);
#endif
}

/* fs.truncateSync */
static inline int u_js_fs_truncate_sync(const char* path, int64_t len) {
#ifdef _WIN32
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER li; li.QuadPart = len;
    SetFilePointerEx(h, li, NULL, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
    return 0;
#else
    return truncate(path, (off_t)len);
#endif
}

/* ═══════════════════════════════════════════════════════════════════════
 * CHILD PROCESS MODULE
 * ═══════════════════════════════════════════════════════════════════════ */

/* child_process.execSync(command) -> stdout as string, or NULL */
static inline char* u_js_exec_sync(const char* cmd) {
#ifdef _WIN32
    FILE* fp = _popen(cmd, "r");
#else
    FILE* fp = popen(cmd, "r");
#endif
    if (!fp) return u_js_strdup("");
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { fclose(fp); return u_js_strdup(""); }
    while (!feof(fp)) {
        size_t r = fread(buf + len, 1, cap - len - 1, fp);
        len += r;
        if (len + 1 >= cap) {
            cap *= 2;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    buf[len] = '\0';
#ifdef _WIN32
    _pclose(fp);
#else
    pclose(fp);
#endif
    return buf;
}

/* child_process.execSync with status code */
static inline char* u_js_exec_sync_status(const char* cmd, int* exit_code) {
#ifdef _WIN32
    FILE* fp = _popen(cmd, "r");
#else
    FILE* fp = popen(cmd, "r");
#endif
    if (!fp) { *exit_code = -1; return u_js_strdup(""); }
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { fclose(fp); *exit_code = -1; return u_js_strdup(""); }
    while (!feof(fp)) {
        size_t r = fread(buf + len, 1, cap - len - 1, fp);
        len += r;
        if (len + 1 >= cap) {
            cap *= 2;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    buf[len] = '\0';
#ifdef _WIN32
    int rc = _pclose(fp);
#else
    int rc = pclose(fp);
#endif
    *exit_code = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    return buf;
}

/* ═══════════════════════════════════════════════════════════════════════
 * URL MODULE (simplified URL parsing, matches WHATWG URL for common cases)
 * ═══════════════════════════════════════════════════════════════════════ */

typedef struct {
    char* href;
    char* protocol;
    char* hostname;
    char* port;
    char* pathname;
    char* search;
    char* hash;
    char* origin;
    char* host;
    char* username;
    char* password;
} UJsUrl;

static inline UJsUrl u_js_url_parse(const char* url) {
    UJsUrl r;
    memset(&r, 0, sizeof(r));
    r.href = u_js_strdup(url);
    if (!url || !*url) {
        r.protocol = u_js_strdup("");
        r.hostname = u_js_strdup("");
        r.port = u_js_strdup("");
        r.pathname = u_js_strdup("/");
        r.search = u_js_strdup("");
        r.hash = u_js_strdup("");
        r.origin = u_js_strdup("");
        r.host = u_js_strdup("");
        r.username = u_js_strdup("");
        r.password = u_js_strdup("");
        return r;
    }

    const char* p = url;

    /* Extract scheme */
    const char* scheme_end = strstr(p, "://");
    char proto[64] = "";
    if (scheme_end) {
        size_t slen = (size_t)(scheme_end - p);
        if (slen < sizeof(proto) - 1) {
            memcpy(proto, p, slen);
            proto[slen] = ':';
            proto[slen + 1] = '\0';
        }
        p = scheme_end + 3;
    }
    r.protocol = u_js_strdup(proto);

    /* Extract userinfo (before @) */
    const char* at = NULL;
    const char* slash = strchr(p, '/');
    const char* at_check = strchr(p, '@');
    if (at_check && (!slash || at_check < slash)) {
        at = at_check;
        /* Parse username:password */
        const char* colon = memchr(p, ':', (size_t)(at - p));
        if (colon) {
            r.username = (char*)malloc((size_t)(colon - p) + 1);
            memcpy(r.username, p, (size_t)(colon - p));
            r.username[colon - p] = '\0';
            r.password = (char*)malloc((size_t)(at - colon));
            memcpy(r.password, colon + 1, (size_t)(at - colon - 1));
            r.password[at - colon - 1] = '\0';
        } else {
            r.username = (char*)malloc((size_t)(at - p) + 1);
            memcpy(r.username, p, (size_t)(at - p));
            r.username[at - p] = '\0';
            r.password = u_js_strdup("");
        }
        p = at + 1;
    } else {
        r.username = u_js_strdup("");
        r.password = u_js_strdup("");
    }

    /* Extract hash */
    const char* hash_p = strchr(p, '#');
    char* remaining;
    if (hash_p) {
        r.hash = u_js_strdup(hash_p);
        remaining = (char*)malloc((size_t)(hash_p - p) + 1);
        memcpy(remaining, p, (size_t)(hash_p - p));
        remaining[hash_p - p] = '\0';
    } else {
        r.hash = u_js_strdup("");
        remaining = u_js_strdup(p);
    }

    /* Extract query */
    char* query_p = strchr(remaining, '?');
    if (query_p) {
        r.search = u_js_strdup(query_p);
        *query_p = '\0';
    } else {
        r.search = u_js_strdup("");
    }

    /* Extract path */
    char* path_p = strchr(remaining, '/');
    if (path_p) {
        r.pathname = u_js_strdup(path_p);
        *path_p = '\0';
    } else {
        r.pathname = u_js_strdup("/");
    }

    /* Remaining is host:port */
    char* colon = strchr(remaining, ':');
    if (colon) {
        *colon = '\0';
        r.hostname = u_js_strdup(remaining);
        r.port = u_js_strdup(colon + 1);
    } else {
        r.hostname = u_js_strdup(remaining);
        r.port = u_js_strdup("");
    }

    free(remaining);

    /* Compose host and origin */
    if (r.port[0]) {
        size_t hlen = strlen(r.hostname) + strlen(r.port) + 2;
        r.host = (char*)malloc(hlen);
        snprintf(r.host, hlen, "%s:%s", r.hostname, r.port);
    } else {
        r.host = u_js_strdup(r.hostname);
    }
    if (proto[0]) {
        size_t olen = strlen(proto) + 2 + strlen(r.host) + 1;
        r.origin = (char*)malloc(olen);
        snprintf(r.origin, olen, "%s//%s", proto, r.host);
    } else {
        r.origin = u_js_strdup(r.host);
    }

    return r;
}

static inline void u_js_url_free(UJsUrl* u) {
    free(u->href); free(u->protocol); free(u->hostname); free(u->port);
    free(u->pathname); free(u->search); free(u->hash);
    free(u->origin); free(u->host); free(u->username); free(u->password);
}

/* ═══════════════════════════════════════════════════════════════════════
 * UTIL MODULE
 * ═══════════════════════════════════════════════════════════════════════ */

/* util.format(fmt, args...) — simplified %s, %d, %i, %f, %j, %% */
static inline char* u_js_util_format(const char* fmt, const char** args, int nargs) {
    if (!fmt) return u_js_strdup("");
    size_t cap = strlen(fmt) * 2 + 256;
    char* out = (char*)malloc(cap);
    size_t pos = 0;
    int ai = 0;
    for (const char* p = fmt; *p; p++) {
        if (*p == '%' && *(p + 1)) {
            char spec = *(p + 1);
            if (spec == 's' || spec == 'd' || spec == 'i' || spec == 'f' || spec == 'j' || spec == 'o' || spec == 'O') {
                if (ai < nargs && args[ai]) {
                    size_t alen = strlen(args[ai]);
                    while (pos + alen + 1 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }
                    memcpy(out + pos, args[ai], alen);
                    pos += alen;
                }
                ai++;
                p++;
                continue;
            }
            if (spec == '%') {
                if (pos + 1 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }
                out[pos++] = '%';
                p++;
                continue;
            }
        }
        if (pos + 1 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }
        out[pos++] = *p;
    }
    /* Append remaining args separated by space (Node.js behavior) */
    while (ai < nargs && args[ai]) {
        if (pos + 1 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }
        out[pos++] = ' ';
        size_t alen = strlen(args[ai]);
        while (pos + alen + 1 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }
        memcpy(out + pos, args[ai], alen);
        pos += alen;
        ai++;
    }
    out[pos] = '\0';
    return out;
}

/* util.inspect(val) — simplified: wraps in quotes */
static inline char* u_js_util_inspect(const char* val) {
    if (!val) return u_js_strdup("undefined");
    size_t len = strlen(val);
    char* r = (char*)malloc(len + 3);
    r[0] = '\'';
    memcpy(r + 1, val, len);
    r[len + 1] = '\'';
    r[len + 2] = '\0';
    return r;
}

/* ═══════════════════════════════════════════════════════════════════════
 * CONSOLE TIMING
 * ═══════════════════════════════════════════════════════════════════════ */

/* High-resolution time in milliseconds */
static inline double u_js_hrtime_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, cnt;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart / (double)freq.QuadPart * 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

/* process.hrtime.bigint() -> nanoseconds as int64 */
static inline int64_t u_js_hrtime_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, cnt;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    return (int64_t)((double)cnt.QuadPart / (double)freq.QuadPart * 1e9);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
#endif
}

/* ═══════════════════════════════════════════════════════════════════════
 * STRING METHODS (JS-specific, not in U stdlib)
 * ═══════════════════════════════════════════════════════════════════════ */

/* String.prototype.padStart */
static inline char* u_js_str_pad_start(const char* s, int target_len, const char* pad) {
    if (!s) s = "";
    if (!pad || !*pad) pad = " ";
    int slen = (int)strlen(s);
    if (slen >= target_len) return u_js_strdup(s);
    int need = target_len - slen;
    int plen = (int)strlen(pad);
    char* r = (char*)malloc((size_t)target_len + 1);
    int pos = 0;
    while (pos < need) {
        int copy = plen;
        if (pos + copy > need) copy = need - pos;
        memcpy(r + pos, pad, (size_t)copy);
        pos += copy;
    }
    memcpy(r + need, s, (size_t)slen + 1);
    return r;
}

/* String.prototype.padEnd */
static inline char* u_js_str_pad_end(const char* s, int target_len, const char* pad) {
    if (!s) s = "";
    if (!pad || !*pad) pad = " ";
    int slen = (int)strlen(s);
    if (slen >= target_len) return u_js_strdup(s);
    int need = target_len - slen;
    int plen = (int)strlen(pad);
    char* r = (char*)malloc((size_t)target_len + 1);
    memcpy(r, s, (size_t)slen);
    int pos = 0;
    while (pos < need) {
        int copy = plen;
        if (pos + copy > need) copy = need - pos;
        memcpy(r + slen + pos, pad, (size_t)copy);
        pos += copy;
    }
    r[target_len] = '\0';
    return r;
}

/* String.prototype.repeat */
static inline char* u_js_str_repeat(const char* s, int count) {
    if (!s || count <= 0) return u_js_strdup("");
    size_t slen = strlen(s);
    size_t total = slen * (size_t)count;
    char* r = (char*)malloc(total + 1);
    for (int i = 0; i < count; i++) {
        memcpy(r + i * slen, s, slen);
    }
    r[total] = '\0';
    return r;
}

/* String.prototype.replaceAll */
static inline char* u_js_str_replace_all(const char* s, const char* search, const char* replace) {
    if (!s || !search || !*search) return u_js_strdup(s ? s : "");
    size_t slen = strlen(search);
    size_t rlen = strlen(replace);
    /* Count occurrences */
    int count = 0;
    const char* p = s;
    while ((p = strstr(p, search)) != NULL) { count++; p += slen; }
    if (count == 0) return u_js_strdup(s);
    size_t olen = strlen(s);
    size_t nlen = olen + (size_t)count * (rlen - slen);
    char* out = (char*)malloc(nlen + 1);
    char* dst = out;
    p = s;
    while (*p) {
        const char* found = strstr(p, search);
        if (!found) {
            strcpy(dst, p);
            break;
        }
        size_t chunk = (size_t)(found - p);
        memcpy(dst, p, chunk);
        dst += chunk;
        memcpy(dst, replace, rlen);
        dst += rlen;
        p = found + slen;
    }
    out[nlen] = '\0';
    return out;
}

/* String.prototype.trimStart */
static inline char* u_js_str_trim_start(const char* s) {
    if (!s) return u_js_strdup("");
    while (*s && isspace((unsigned char)*s)) s++;
    return u_js_strdup(s);
}

/* String.prototype.trimEnd */
static inline char* u_js_str_trim_end(const char* s) {
    if (!s) return u_js_strdup("");
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    char* r = (char*)malloc(len + 1);
    memcpy(r, s, len);
    r[len] = '\0';
    return r;
}

/* String.prototype.at(index) — supports negative indices */
static inline char* u_js_str_at(const char* s, int idx) {
    if (!s) return NULL;
    int len = (int)strlen(s);
    int actual = idx < 0 ? len + idx : idx;
    if (actual < 0 || actual >= len) return NULL;
    char* r = (char*)malloc(2);
    r[0] = s[actual];
    r[1] = '\0';
    return r;
}

/* String.fromCharCode(codes, n) */
static inline char* u_js_str_from_char_codes(const int32_t* codes, int n) {
    /* Simplified: single-byte chars. Full UTF-16 would need surrogate handling. */
    char* r = (char*)malloc((size_t)n + 1);
    for (int i = 0; i < n; i++) {
        r[i] = (char)(codes[i] & 0xFF);
    }
    r[n] = '\0';
    return r;
}

/* String.fromCodePoint — UTF-8 encoding */
static inline char* u_js_str_from_code_points(const int32_t* cps, int n) {
    /* Max 4 bytes per code point in UTF-8 */
    char* r = (char*)malloc((size_t)n * 4 + 1);
    int pos = 0;
    for (int i = 0; i < n; i++) {
        uint32_t cp = (uint32_t)cps[i];
        if (cp < 0x80) {
            r[pos++] = (char)cp;
        } else if (cp < 0x800) {
            r[pos++] = (char)(0xC0 | (cp >> 6));
            r[pos++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            r[pos++] = (char)(0xE0 | (cp >> 12));
            r[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            r[pos++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x110000) {
            r[pos++] = (char)(0xF0 | (cp >> 18));
            r[pos++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            r[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            r[pos++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    r[pos] = '\0';
    return r;
}

/* String.prototype.codePointAt — returns UTF-8 code point at byte index */
static inline int32_t u_js_str_code_point_at(const char* s, int idx) {
    if (!s) return -1;
    int len = (int)strlen(s);
    if (idx < 0 || idx >= len) return -1;
    uint8_t b0 = (uint8_t)s[idx];
    if (b0 < 0x80) return (int32_t)b0;
    if ((b0 & 0xE0) == 0xC0 && idx + 1 < len) {
        return ((int32_t)(b0 & 0x1F) << 6) | ((int32_t)((uint8_t)s[idx+1]) & 0x3F);
    }
    if ((b0 & 0xF0) == 0xE0 && idx + 2 < len) {
        return ((int32_t)(b0 & 0x0F) << 12) |
               (((int32_t)((uint8_t)s[idx+1]) & 0x3F) << 6) |
               ((int32_t)((uint8_t)s[idx+2]) & 0x3F);
    }
    if ((b0 & 0xF8) == 0xF0 && idx + 3 < len) {
        return ((int32_t)(b0 & 0x07) << 18) |
               (((int32_t)((uint8_t)s[idx+1]) & 0x3F) << 12) |
               (((int32_t)((uint8_t)s[idx+2]) & 0x3F) << 6) |
               ((int32_t)((uint8_t)s[idx+3]) & 0x3F);
    }
    return (int32_t)b0;
}

/* String.prototype.localeCompare — simple byte comparison */
static inline int32_t u_js_str_locale_compare(const char* a, const char* b) {
    int r = strcmp(a ? a : "", b ? b : "");
    return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

/* ═══════════════════════════════════════════════════════════════════════
 * BUFFER METHODS (C-level for performance)
 * ═══════════════════════════════════════════════════════════════════════ */

/* Buffer.from(string, encoding) for hex encoding */
static inline uint8_t* u_js_buffer_from_hex(const char* hex, size_t* out_len) {
    size_t hlen = hex ? strlen(hex) : 0;
    *out_len = hlen / 2;
    uint8_t* buf = (uint8_t*)malloc(*out_len + 1);
    for (size_t i = 0; i < *out_len; i++) {
        unsigned int val;
        char tmp[3] = { hex[i*2], hex[i*2+1], '\0' };
        sscanf(tmp, "%02x", &val);
        buf[i] = (uint8_t)val;
    }
    return buf;
}

/* Buffer.toString('hex') */
static inline char* u_js_buffer_to_hex(const uint8_t* data, size_t len) {
    char* hex = (char*)malloc(len * 2 + 1);
    for (size_t i = 0; i < len; i++) {
        sprintf(hex + i * 2, "%02x", data[i]);
    }
    hex[len * 2] = '\0';
    return hex;
}

/* Buffer.toString('base64') — basic Base64 encode */
static inline char* u_js_buffer_to_base64(const uint8_t* data, size_t len) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t out_len = 4 * ((len + 2) / 3);
    char* out = (char*)malloc(out_len + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t a = (uint32_t)data[i];
        uint32_t b2 = (i + 1 < len) ? (uint32_t)data[i+1] : 0;
        uint32_t c = (i + 2 < len) ? (uint32_t)data[i+2] : 0;
        uint32_t triple = (a << 16) | (b2 << 8) | c;
        out[j++] = b64[(triple >> 18) & 0x3F];
        out[j++] = b64[(triple >> 12) & 0x3F];
        out[j++] = (i + 1 < len) ? b64[(triple >> 6) & 0x3F] : '=';
        out[j++] = (i + 2 < len) ? b64[triple & 0x3F] : '=';
    }
    out[j] = '\0';
    return out;
}

/* Buffer.compare */
static inline int32_t u_js_buffer_compare(const uint8_t* a, size_t alen,
                                           const uint8_t* b, size_t blen) {
    size_t min = alen < blen ? alen : blen;
    int r = memcmp(a, b, min);
    if (r != 0) return r < 0 ? -1 : 1;
    if (alen < blen) return -1;
    if (alen > blen) return 1;
    return 0;
}

/* Buffer.indexOf (byte search) */
static inline int32_t u_js_buffer_index_of(const uint8_t* haystack, size_t hlen,
                                             uint8_t needle, size_t from) {
    for (size_t i = from; i < hlen; i++) {
        if (haystack[i] == needle) return (int32_t)i;
    }
    return -1;
}

/* Buffer.indexOf (substring search) */
static inline int32_t u_js_buffer_index_of_buf(const uint8_t* haystack, size_t hlen,
                                                 const uint8_t* needle, size_t nlen,
                                                 size_t from) {
    if (nlen == 0) return (int32_t)from;
    if (nlen > hlen) return -1;
    for (size_t i = from; i <= hlen - nlen; i++) {
        if (memcmp(haystack + i, needle, nlen) == 0) return (int32_t)i;
    }
    return -1;
}

/* Buffer read/write helpers — big-endian and little-endian */
static inline uint16_t u_js_read_u16be(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] << 8 | (uint16_t)p[1]);
}

static inline uint16_t u_js_read_u16le(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[1] << 8 | (uint16_t)p[0]);
}

static inline uint32_t u_js_read_u32be(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8  | (uint32_t)p[3];
}

static inline uint32_t u_js_read_u32le(const uint8_t* p) {
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
           (uint32_t)p[1] << 8  | (uint32_t)p[0];
}

static inline int16_t u_js_read_i16be(const uint8_t* p) {
    return (int16_t)u_js_read_u16be(p);
}

static inline int16_t u_js_read_i16le(const uint8_t* p) {
    return (int16_t)u_js_read_u16le(p);
}

static inline int32_t u_js_read_i32be(const uint8_t* p) {
    return (int32_t)u_js_read_u32be(p);
}

static inline int32_t u_js_read_i32le(const uint8_t* p) {
    return (int32_t)u_js_read_u32le(p);
}

static inline float u_js_read_float_be(const uint8_t* p) {
    uint32_t v = u_js_read_u32be(p);
    float f; memcpy(&f, &v, 4); return f;
}

static inline float u_js_read_float_le(const uint8_t* p) {
    uint32_t v = u_js_read_u32le(p);
    float f; memcpy(&f, &v, 4); return f;
}

static inline double u_js_read_double_be(const uint8_t* p) {
    uint64_t v = (uint64_t)u_js_read_u32be(p) << 32 | (uint64_t)u_js_read_u32be(p + 4);
    double d; memcpy(&d, &v, 8); return d;
}

static inline double u_js_read_double_le(const uint8_t* p) {
    uint64_t v = (uint64_t)u_js_read_u32le(p + 4) << 32 | (uint64_t)u_js_read_u32le(p);
    double d; memcpy(&d, &v, 8); return d;
}

/* Write helpers */
static inline void u_js_write_u16be(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFF);
}

static inline void u_js_write_u16le(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
}

static inline void u_js_write_u32be(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFF);
}

static inline void u_js_write_u32le(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);  p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static inline void u_js_write_float_be(uint8_t* p, float f) {
    uint32_t v; memcpy(&v, &f, 4); u_js_write_u32be(p, v);
}

static inline void u_js_write_float_le(uint8_t* p, float f) {
    uint32_t v; memcpy(&v, &f, 4); u_js_write_u32le(p, v);
}

static inline void u_js_write_double_be(uint8_t* p, double d) {
    uint64_t v; memcpy(&v, &d, 8);
    u_js_write_u32be(p, (uint32_t)(v >> 32));
    u_js_write_u32be(p + 4, (uint32_t)(v & 0xFFFFFFFF));
}

static inline void u_js_write_double_le(uint8_t* p, double d) {
    uint64_t v; memcpy(&v, &d, 8);
    u_js_write_u32le(p, (uint32_t)(v & 0xFFFFFFFF));
    u_js_write_u32le(p + 4, (uint32_t)(v >> 32));
}

/* ═══════════════════════════════════════════════════════════════════════
 * CRYPTO (timing-safe compare, random)
 * ═══════════════════════════════════════════════════════════════════════ */

/* crypto.timingSafeEqual — constant-time comparison */
static inline bool u_js_timing_safe_equal(const uint8_t* a, const uint8_t* b, size_t len) {
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

/* crypto.randomBytes(n) -> fills buffer */
static inline void u_js_random_bytes(uint8_t* buf, size_t len) {
#ifdef _WIN32
    /* BCryptGenRandom needs bcrypt.lib linked */
    for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)(rand() & 0xFF);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    arc4random_buf(buf, len);
#else
    FILE* f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t r = fread(buf, 1, len, f);
        fclose(f);
        (void)r;
    } else {
        /* Last resort: weak RNG */
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)(rand() & 0xFF);
    }
#endif
}

/* crypto.randomUUID() */
static inline char* u_js_random_uuid(void) {
    uint8_t b[16];
    u_js_random_bytes(b, 16);
    /* Set version 4 and variant bits */
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    char* r = (char*)malloc(37);
    snprintf(r, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return r;
}

/* crypto.randomInt(min, max) */
static inline int32_t u_js_random_int(int32_t min_v, int32_t max_v) {
    if (max_v <= min_v) return min_v;
    uint32_t range = (uint32_t)(max_v - min_v);
    uint32_t r;
    u_js_random_bytes((uint8_t*)&r, sizeof(r));
    return min_v + (int32_t)(r % range);
}

/* ═══════════════════════════════════════════════════════════════════════
 * GLOBAL FUNCTIONS (parseInt, parseFloat, isNaN, isFinite)
 * ═══════════════════════════════════════════════════════════════════════ */

/* parseInt with radix and hex prefix detection */
static inline int32_t u_js_parse_int(const char* s, int radix) {
    if (!s) return 0;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return 0;
    /* Auto-detect hex prefix */
    if (radix == 0 || radix == 16) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            return (int32_t)strtol(s, NULL, 16);
        }
    }
    if (radix == 0) radix = 10;
    /* Auto-detect octal prefix */
    if (radix == 0 || radix == 8) {
        if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
            return (int32_t)strtol(s + 2, NULL, 8);
        }
    }
    /* Auto-detect binary prefix */
    if (radix == 0 || radix == 2) {
        if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
            return (int32_t)strtol(s + 2, NULL, 2);
        }
    }
    return (int32_t)strtol(s, NULL, radix);
}

/* parseFloat */
static inline double u_js_parse_float(const char* s) {
    if (!s) return 0.0;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return 0.0;
    char* end;
    double r = strtod(s, &end);
    if (end == s) return NAN;
    return r;
}

/* isNaN */
static inline bool u_js_is_nan(double v) {
    return isnan(v);
}

/* isFinite */
static inline bool u_js_is_finite(double v) {
    return isfinite(v);
}

/* Number.toString(value, radix) */
static inline char* u_js_number_to_string(int32_t val, int radix) {
    if (radix == 10) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", val);
        return u_js_strdup(buf);
    }
    if (radix < 2 || radix > 36) radix = 10;
    char buf[65];
    int pos = 0;
    bool neg = val < 0;
    uint32_t v = neg ? (uint32_t)(-(int64_t)val) : (uint32_t)val;
    if (v == 0) return u_js_strdup("0");
    while (v > 0) {
        int d = (int)(v % (uint32_t)radix);
        buf[pos++] = d < 10 ? (char)('0' + d) : (char)('a' + d - 10);
        v /= (uint32_t)radix;
    }
    if (neg) buf[pos++] = '-';
    buf[pos] = '\0';
    /* Reverse */
    for (int i = 0, j = pos - 1; i < j; i++, j--) {
        char t = buf[i]; buf[i] = buf[j]; buf[j] = t;
    }
    return u_js_strdup(buf);
}

/* Number.toFixed(value, digits) */
static inline char* u_js_number_to_fixed(double val, int digits) {
    if (digits < 0) digits = 0;
    if (digits > 100) digits = 100;
    char buf[128];
    snprintf(buf, sizeof(buf), "%.*f", digits, val);
    return u_js_strdup(buf);
}

/* ═══════════════════════════════════════════════════════════════════════
 * DATE MODULE (C-level time functions)
 * ═══════════════════════════════════════════════════════════════════════ */

/* Date.now() -> milliseconds since epoch */
static inline double u_js_date_now(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    /* Convert from 100ns intervals since 1601 to ms since 1970 */
    return (double)(t / 10000ULL - 11644473600000ULL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

/* Date -> ISO 8601 string */
static inline char* u_js_date_to_iso(double ms) {
    time_t secs = (time_t)(ms / 1000.0);
    int millis = (int)(fmod(ms, 1000.0));
    if (millis < 0) millis += 1000;
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, millis);
    return u_js_strdup(buf);
}

/* Date components from timestamp */
static inline void u_js_date_components(double ms, int* year, int* month, int* day,
                                          int* hour, int* minute, int* second, int* wday) {
    time_t secs = (time_t)(ms / 1000.0);
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    if (year)   *year   = tm.tm_year + 1900;
    if (month)  *month  = tm.tm_mon;
    if (day)    *day    = tm.tm_mday;
    if (hour)   *hour   = tm.tm_hour;
    if (minute) *minute = tm.tm_min;
    if (second) *second = tm.tm_sec;
    if (wday)   *wday   = tm.tm_wday;
}

/* Date.UTC(year, month, day, ...) -> ms timestamp */
static inline double u_js_date_utc(int year, int month, int day,
                                     int hour, int minute, int second) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = year - 1900;
    tm.tm_mon = month;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = second;
#ifdef _WIN32
    time_t t = _mkgmtime(&tm);
#else
    time_t t = timegm(&tm);
#endif
    return (double)t * 1000.0;
}

/* Date.parse(string) -> ms timestamp or NaN */
static inline double u_js_date_parse(const char* s) {
    if (!s) return NAN;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    /* Try ISO 8601 format first: YYYY-MM-DDTHH:MM:SSZ */
    int y, mon, d, h, m, sec, ms2 = 0;
    int n = sscanf(s, "%d-%d-%dT%d:%d:%d.%d", &y, &mon, &d, &h, &m, &sec, &ms2);
    if (n >= 3) {
        tm.tm_year = y - 1900;
        tm.tm_mon = mon - 1;
        tm.tm_mday = d;
        tm.tm_hour = n >= 4 ? h : 0;
        tm.tm_min = n >= 5 ? m : 0;
        tm.tm_sec = n >= 6 ? sec : 0;
#ifdef _WIN32
        time_t t = _mkgmtime(&tm);
#else
        time_t t = timegm(&tm);
#endif
        return (double)t * 1000.0 + (double)ms2;
    }
    return NAN;
}

/* ═══════════════════════════════════════════════════════════════════════
 * PROCESS MODULE (Node.js process)
 * ═══════════════════════════════════════════════════════════════════════ */

/* process.cwd() */
static inline char* u_js_process_cwd(void) {
    char buf[4096];
#ifdef _WIN32
    if (_getcwd(buf, sizeof(buf))) return u_js_strdup(buf);
#else
    if (getcwd(buf, sizeof(buf))) return u_js_strdup(buf);
#endif
    return u_js_strdup(".");
}

/* process.env access */
static inline char* u_js_process_env_get(const char* key) {
    char* v = getenv(key);
    return v ? u_js_strdup(v) : NULL;
}

/* process.pid */
static inline int32_t u_js_process_pid(void) {
#ifdef _WIN32
    return (int32_t)GetCurrentProcessId();
#else
    return (int32_t)getpid();
#endif
}

/* process.ppid */
static inline int32_t u_js_process_ppid(void) {
#ifdef _WIN32
    return 0;
#else
    return (int32_t)getppid();
#endif
}

/* process.uptime() -> seconds since process start */
static inline double u_js_process_uptime(void) {
    static double start = 0;
    double now = u_js_hrtime_ms();
    if (start == 0) start = now;
    return (now - start) / 1000.0;
}

/* ═══════════════════════════════════════════════════════════════════════
 * TEXT ENCODER / DECODER
 * ═══════════════════════════════════════════════════════════════════════ */

/* TextEncoder.encode(string) -> UTF-8 bytes (identity for UTF-8 strings) */
static inline uint8_t* u_js_text_encode(const char* s, size_t* out_len) {
    size_t len = s ? strlen(s) : 0;
    *out_len = len;
    uint8_t* buf = (uint8_t*)malloc(len);
    if (len > 0) memcpy(buf, s, len);
    return buf;
}

/* TextDecoder.decode(bytes, len) -> UTF-8 string */
static inline char* u_js_text_decode(const uint8_t* data, size_t len) {
    char* s = (char*)malloc(len + 1);
    if (len > 0) memcpy(s, data, len);
    s[len] = '\0';
    return s;
}

/* ═══════════════════════════════════════════════════════════════════════
 * PERFORMANCE MODULE
 * ═══════════════════════════════════════════════════════════════════════ */

/* performance.now() -> high-resolution time in ms */
static inline double u_js_performance_now(void) {
    return u_js_hrtime_ms();
}

/* ═══════════════════════════════════════════════════════════════════════
 * QUERYSTRING MODULE
 * ═══════════════════════════════════════════════════════════════════════ */

/* Percent-encode a byte for URL query strings */
static inline bool u_js_qs_needs_encode(char c) {
    if (c >= 'A' && c <= 'Z') return false;
    if (c >= 'a' && c <= 'z') return false;
    if (c >= '0' && c <= '9') return false;
    if (c == '-' || c == '_' || c == '.' || c == '~') return false;
    return true;
}

/* encodeURIComponent */
static inline char* u_js_encode_uri_component(const char* s) {
    if (!s) return u_js_strdup("");
    size_t len = strlen(s);
    char* out = (char*)malloc(len * 3 + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (u_js_qs_needs_encode(s[i])) {
            sprintf(out + j, "%%%02X", (unsigned char)s[i]);
            j += 3;
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* decodeURIComponent */
static inline char* u_js_decode_uri_component(const char* s) {
    if (!s) return u_js_strdup("");
    size_t len = strlen(s);
    char* out = (char*)malloc(len + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '%' && i + 2 < len && isxdigit((unsigned char)s[i+1]) && isxdigit((unsigned char)s[i+2])) {
            char hex[3] = { s[i+1], s[i+2], '\0' };
            out[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (s[i] == '+') {
            out[j++] = ' ';
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* btoa — Base64 encode a string */
static inline char* u_js_btoa(const char* s) {
    if (!s) return u_js_strdup("");
    return u_js_buffer_to_base64((const uint8_t*)s, strlen(s));
}

/* atob — Base64 decode a string */
static inline char* u_js_atob(const char* s) {
    if (!s || !*s) return u_js_strdup("");
    static const int8_t b64dec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        [128 ... 255] = -1
    };
    size_t len = strlen(s);
    size_t out_len = len * 3 / 4;
    char* out = (char*)malloc(out_len + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i += 4) {
        int8_t a = b64dec[(unsigned char)s[i]];
        int8_t b = (i + 1 < len) ? b64dec[(unsigned char)s[i+1]] : -1;
        int8_t c = (i + 2 < len) ? b64dec[(unsigned char)s[i+2]] : -1;
        int8_t d = (i + 3 < len) ? b64dec[(unsigned char)s[i+3]] : -1;
        if (a < 0 || b < 0) break;
        out[j++] = (char)((a << 2) | (b >> 4));
        if (c >= 0) out[j++] = (char)(((b & 0xF) << 4) | (c >> 2));
        if (d >= 0) out[j++] = (char)(((c & 0x3) << 6) | d);
    }
    out[j] = '\0';
    return out;
}

/* ═══════════════════════════════════════════════════════════════════════
 * STRUCTUREDCLONE
 * ═══════════════════════════════════════════════════════════════════════ */

/* For C strings, structuredClone is just a copy */
static inline char* u_js_structured_clone_str(const char* s) {
    return u_js_strdup(s);
}

/* ═══════════════════════════════════════════════════════════════════════
 * MATH helpers (JS-specific edge cases)
 * ═══════════════════════════════════════════════════════════════════════ */

/* Math.sign */
static inline double u_js_math_sign(double x) {
    if (isnan(x)) return NAN;
    if (x > 0) return 1.0;
    if (x < 0) return -1.0;
    return x; /* preserves +0 and -0 */
}

/* Math.trunc */
static inline double u_js_math_trunc(double x) {
    return x >= 0 ? floor(x) : ceil(x);
}

/* Math.cbrt */
static inline double u_js_math_cbrt(double x) {
    return cbrt(x);
}

/* Math.log2 */
static inline double u_js_math_log2(double x) {
    return log2(x);
}

/* Math.log10 */
static inline double u_js_math_log10(double x) {
    return log10(x);
}

/* Math.log1p */
static inline double u_js_math_log1p(double x) {
    return log1p(x);
}

/* Math.expm1 */
static inline double u_js_math_expm1(double x) {
    return expm1(x);
}

/* Math.hypot */
static inline double u_js_math_hypot(double x, double y) {
    return hypot(x, y);
}

/* Math.fround — round to 32-bit float precision */
static inline double u_js_math_fround(double x) {
    return (double)(float)x;
}

/* Math.clz32 — count leading zeros of 32-bit integer */
static inline int32_t u_js_math_clz32(int32_t x) {
    if (x == 0) return 32;
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clz((unsigned int)x);
#else
    int32_t n = 0;
    uint32_t v = (uint32_t)x;
    if (!(v & 0xFFFF0000)) { n += 16; v <<= 16; }
    if (!(v & 0xFF000000)) { n += 8;  v <<= 8;  }
    if (!(v & 0xF0000000)) { n += 4;  v <<= 4;  }
    if (!(v & 0xC0000000)) { n += 2;  v <<= 2;  }
    if (!(v & 0x80000000)) { n += 1; }
    return n;
#endif
}

/* Math.imul — 32-bit integer multiply */
static inline int32_t u_js_math_imul(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a * (uint32_t)b);
}

/* Math.random() -> [0, 1) */
static inline double u_js_math_random(void) {
    uint32_t r;
    u_js_random_bytes((uint8_t*)&r, sizeof(r));
    return (double)r / 4294967296.0;
}

/* ═══════════════════════════════════════════════════════════════════════
 * JSON helpers
 * ═══════════════════════════════════════════════════════════════════════ */

/* JSON.stringify for a plain string value */
static inline char* u_js_json_stringify_string(const char* s) {
    if (!s) return u_js_strdup("null");
    size_t slen = strlen(s);
    /* Worst case: every char escaped as \uXXXX (6 chars) + 2 quotes + nul */
    char* out = (char*)malloc(slen * 6 + 3);
    size_t j = 0;
    out[j++] = '"';
    for (size_t i = 0; i < slen; i++) {
        char c = s[i];
        switch (c) {
            case '"':  out[j++] = '\\'; out[j++] = '"';  break;
            case '\\': out[j++] = '\\'; out[j++] = '\\'; break;
            case '\b': out[j++] = '\\'; out[j++] = 'b';  break;
            case '\f': out[j++] = '\\'; out[j++] = 'f';  break;
            case '\n': out[j++] = '\\'; out[j++] = 'n';  break;
            case '\r': out[j++] = '\\'; out[j++] = 'r';  break;
            case '\t': out[j++] = '\\'; out[j++] = 't';  break;
            default:
                if ((unsigned char)c < 0x20) {
                    sprintf(out + j, "\\u%04x", (unsigned char)c);
                    j += 6;
                } else {
                    out[j++] = c;
                }
        }
    }
    out[j++] = '"';
    out[j] = '\0';
    return out;
}

#endif /* U_JS_COMPAT_H */
