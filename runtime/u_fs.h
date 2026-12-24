/* u_fs.h — filesystem access.
 *
 * The interface is POSIX-shaped because that is what every backend can express:
 *   native  -> libc directly
 *   WASI    -> wasi-libc, with the caveat that the host must PRE-OPEN the
 *              directories the module may touch (capability-based: there is no
 *              ambient authority to reach the whole disk)
 *   browser  -> Emscripten's virtual FS (MEMFS/NODEFS); paths are virtual
 * One API, backend swaps per target.
 */
#ifndef U_FS_H
#define U_FS_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>

typedef enum { U_FS_OK = 0, U_FS_ENOENT, U_FS_EACCES, U_FS_EIO, U_FS_ETOOBIG } UFsStatus;

/* ── Whole-file convenience (the 90% case) ──────────────────────── */
/* Reads an entire file into a fresh heap buffer. Caller owns it. `*len`
   receives the byte count. Returns NULL on failure. A size cap keeps a
   surprise 10GB file from taking the process down. */
#ifndef U_FS_MAX_READ
#define U_FS_MAX_READ (256u * 1024u * 1024u)
#endif
static inline char* u_fs_read_all(const char* path, size_t* len, UFsStatus* st) {
    if (len) *len = 0;
    FILE* f = fopen(path, "rb");
    if (!f) { if (st) *st = U_FS_ENOENT; return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); if (st) *st = U_FS_EIO; return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); if (st) *st = U_FS_EIO; return NULL; }
    if ((unsigned long)n > U_FS_MAX_READ) { fclose(f); if (st) *st = U_FS_ETOOBIG; return NULL; }
    rewind(f);
    char* buf = (char*)malloc((size_t)n + 1);
    if (!buf) { fclose(f); if (st) *st = U_FS_EIO; return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;                      /* NUL-terminate so text use is safe */
    if (len) *len = got;
    if (st) *st = U_FS_OK;
    return buf;
}
static inline int u_fs_write_all(const char* path, const char* data, size_t len) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    size_t put = fwrite(data, 1, len, f);
    int rc = fclose(f);
    return (put == len && rc == 0) ? 0 : -1;
}
static inline int u_fs_append(const char* path, const char* data, size_t len) {
    FILE* f = fopen(path, "ab");
    if (!f) return -1;
    size_t put = fwrite(data, 1, len, f);
    int rc = fclose(f);
    return (put == len && rc == 0) ? 0 : -1;
}

/* ── Metadata ───────────────────────────────────────────────────── */
typedef struct {
    int64_t size;
    int64_t modified;     /* unix seconds */
    int     is_dir;
    int     is_file;
} UFsInfo;

static inline int u_fs_stat(const char* path, UFsInfo* out) {
    struct stat sb;
    if (stat(path, &sb) != 0) return -1;
    out->size = (int64_t)sb.st_size;
    out->modified = (int64_t)sb.st_mtime;
    out->is_dir = S_ISDIR(sb.st_mode) ? 1 : 0;
    out->is_file = S_ISREG(sb.st_mode) ? 1 : 0;
    return 0;
}
/* Also defined in u_runtime.h. A translation unit that pulls in both -- any
   program using Files.exists() -- failed to compile on the redefinition. */
#ifndef U_FS_EXISTS_DEFINED
#define U_FS_EXISTS_DEFINED
static inline int u_fs_exists(const char* path) {
    struct stat sb; return stat(path, &sb) == 0;
}
#endif
static inline int64_t u_fs_size(const char* path) {
    UFsInfo i; return u_fs_stat(path, &i) == 0 ? i.size : -1;
}

/* ── Directories ────────────────────────────────────────────────── */
static inline int u_fs_mkdir(const char* path) {
    return mkdir(path, 0755);
}
/* mkdir -p: creates every missing parent. */
static inline int u_fs_mkdirs(const char* path) {
    char tmp[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            mkdir(tmp, 0755);          /* ignore EEXIST */
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0) {
        UFsInfo inf;
        if (u_fs_stat(path, &inf) == 0 && inf.is_dir) return 0;
        return -1;
    }
    return 0;
}
static inline int u_fs_remove(const char* path) { return remove(path); }
static inline int u_fs_rename(const char* from, const char* to) {
    return rename(from, to);
}

/* Directory listing. Fills `names` with up to `cap` entries (skipping . and ..);
   returns how many were written, or -1. Caller frees each name. */
static inline int u_fs_list(const char* path, char** names, int cap) {
    DIR* d = opendir(path);
    if (!d) return -1;
    int n = 0;
    struct dirent* e;
    while (n < cap && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        size_t len = strlen(e->d_name);
        char* copy = (char*)malloc(len + 1);
        if (!copy) break;
        memcpy(copy, e->d_name, len + 1);
        names[n++] = copy;
    }
    closedir(d);
    return n;
}

/* ── Paths ──────────────────────────────────────────────────────── */
static inline const char* u_fs_basename(const char* path) {
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}
static inline const char* u_fs_extension(const char* path) {
    const char* b = u_fs_basename(path);
    const char* d = strrchr(b, '.');
    return (d && d != b) ? d + 1 : "";
}
static inline int u_fs_join(char* out, size_t cap, const char* a, const char* b) {
    if (!a || !*a) return snprintf(out, cap, "%s", b);
    int trailing = a[strlen(a) - 1] == '/';
    return snprintf(out, cap, trailing ? "%s%s" : "%s/%s", a, b);
}
/* Symlink operations used by the branch runtime. Reject truncation. */
static inline int u_fs_symlink(const char* target, const char* path) {
    return symlink(target, path);
}
static inline int u_fs_readlink(const char* path, char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    ssize_t n = readlink(path, out, cap);
    if (n < 0 || (size_t)n >= cap || n > INT32_MAX) {
        out[0] = '\0';
        return -1;
    }
    out[n] = '\0';
    return (int)n;
}
#endif /* U_FS_H */
