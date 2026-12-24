/*
 * u_branch.h — durable copy-on-write branches over an ordinary filesystem
 * (NEXT_STEPS Task 11). Ported from Q_Branch in the Qbix PHP platform with
 * the six changes that design note asks for.
 *
 * Layout under a root directory:
 *     ROOT/.store/ab/abcdef...   content-addressed files (SHA-256 of the bytes)
 *     ROOT/<branch>/<rel>        a symlink into .store, or a real file
 *     ROOT/.pins/<pid>           store names a live process is using
 *     ROOT/.gc.lock              held exclusively while gc runs
 * A branch is a slash-separated name; it is a directory under ROOT.
 *
 *   fork(a, b)   every file of a becomes a link into the store (real files
 *                are moved in; files already links are resolved first, so
 *                links never chain) and b gets links to the same store
 *                files. A fork is a directory of symlinks: no data copied.
 *   put_blob     store bytes content-addressed and link them into a branch.
 *                Identical bytes from any branch land on the same store
 *                file -- dedup is free, and diff is a name comparison.
 *   write        full-file write: temp file + rename() over the path, which
 *                replaces a link with a real file and never touches the
 *                store file other branches still point at (that IS the
 *                copy-on-write, with no copy, for whole-file writes).
 *   gc           two-pass reachability: every link under every branch plus
 *                every live process's pins are roots; unreferenced store
 *                files are removed. Pins of dead processes are ignored.
 *
 * The six changes from the PHP:
 *   1. u_fs_symlink / u_fs_readlink added to u_fs.h.
 *   2. Link targets are RELATIVE to the link's directory, so a tree can be
 *      tarred, moved and mounted elsewhere.
 *   3. Every write is temp + rename (atomic on POSIX). No reader ever sees
 *      a half-written or missing file; concurrent writers do not interleave.
 *   4. Store names are content hashes, so diff never reads file bodies.
 *   5. Chunking is the caller's choice of what one blob is; the prefix-cache
 *      tier below (u_prefix_cache_save/_load in u_prefix_cache.h) uses
 *      128-token chunks per layer.
 *   6. gc takes .gc.lock and honours .pins/<pid>, ignoring dead pids.
 *
 * POSIX only in practice. The Windows branches compile-guard the calls but
 * are untested; an unprivileged Windows process cannot create symlinks, and
 * u_branch_fork then fails rather than silently copying.
 *
 * Tested by tests/runtime/test_u_branch.c.
 */
#ifndef U_BRANCH_H
#define U_BRANCH_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/file.h>
#include <signal.h>
#endif

#define U_BRANCH_PATH 4096

/* ── small path helpers ──────────────────────────────────────────────── */

static inline void _u_br_hex(const uint8_t h[32], char out[65]) {
    static const char* x = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2 * i] = x[h[i] >> 4]; out[2 * i + 1] = x[h[i] & 15]; }
    out[64] = 0;
}
static inline int _u_br_is_hex64(const char* s) {
    if (strlen(s) != 64) return 0;
    for (int i = 0; i < 64; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}
/* mkdir -p for the directory part of `path` */
static inline int _u_br_mkparents(const char* path) {
    char tmp[U_BRANCH_PATH];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char* p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return 0;
}
static inline int _u_br_mkdirs(const char* path) {
    char tmp[U_BRANCH_PATH];
    snprintf(tmp, sizeof tmp, "%s/", path);
    return _u_br_mkparents(tmp);
}
/* "../../.store/ab/<hex>" from a link at ROOT/<rel> (rel has k slashes) */
static inline void _u_br_rel_target(const char* rel, const char* hex, char* out, size_t cap) {
    size_t o = 0;
    for (const char* p = rel; *p; p++)
        if (*p == '/' && o + 3 < cap) { memcpy(out + o, "../", 3); o += 3; }
    snprintf(out + o, cap - o, ".store/%.2s/%s", hex, hex);
}
static inline void _u_br_store_path(const char* root, const char* hex, char* out, size_t cap) {
    snprintf(out, cap, "%s/.store/%.2s/%s", root, hex, hex);
}

/* Write bytes to `path` atomically: temp file in the same directory, then
   rename over. Works whether `path` is absent, a real file or a symlink
   (the link itself is replaced; its target is left alone). */
static inline int _u_br_atomic_write(const char* path, const void* data, size_t n) {
    char tmp[U_BRANCH_PATH];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (_u_br_mkparents(path) != 0) return -1;
    FILE* f = fopen(tmp, "wb");
    if (!f) return -1;
    if (n && fwrite(data, 1, n, f) != n) { fclose(f); unlink(tmp); return -1; }
    if (fflush(f) != 0 || fsync(fileno(f)) != 0) { fclose(f); unlink(tmp); return -1; }
    fclose(f);
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}
/* Make `link_path` a symlink to `target` atomically (temp link + rename). */
static inline int _u_br_atomic_link(const char* target, const char* link_path) {
    char tmp[U_BRANCH_PATH];
    snprintf(tmp, sizeof tmp, "%s.lnk.%ld", link_path, (long)getpid());
    if (_u_br_mkparents(link_path) != 0) return -1;
    unlink(tmp);
    if (u_fs_symlink(target, tmp) != 0) return -1;
    if (rename(tmp, link_path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* Writers that add store files and then link them hold .gc.lock SHARED for
   the duration; gc holds it EXCLUSIVE. Without this, gc running between
   "store the blob" and "link it" would sweep a blob that is about to be
   referenced. Returns an fd (or -1, in which case the caller proceeds
   unlocked: losing the lock file is no reason to refuse a write). */
static inline int _u_br_lock_shared(const char* root) {
    char lp[U_BRANCH_PATH];
    snprintf(lp, sizeof lp, "%s/.gc.lock", root);
    if (_u_br_mkparents(lp) != 0) return -1;
    int fd = open(lp, O_CREAT | O_RDWR, 0644);
#ifndef _WIN32
    if (fd >= 0 && flock(fd, LOCK_SH) != 0) { close(fd); fd = -1; }
#endif
    return fd;
}
static inline void _u_br_unlock(int fd) {
    if (fd < 0) return;
#ifndef _WIN32
    flock(fd, LOCK_UN);
#endif
    close(fd);
}

/* Put `n` bytes into the store (if absent) and return the hex name.
   On its own this leaves an unreferenced store file that the next gc may
   remove; use u_branch_put_blob, or pin the name first. */
static inline int u_branch_store(const char* root, const void* data, size_t n, char hex[65]) {
    uint8_t h[32];
    u_sha256((const uint8_t*)data, n, h);
    _u_br_hex(h, hex);
    char sp[U_BRANCH_PATH];
    _u_br_store_path(root, hex, sp, sizeof sp);
    struct stat st;
    if (stat(sp, &st) == 0) return 0;              /* already there: dedup */
    return _u_br_atomic_write(sp, data, n);
}

/* ── public API ──────────────────────────────────────────────────────── */

static inline int u_branch_create(const char* root, const char* branch) {
    char p[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/%s", root, branch);
    return _u_br_mkdirs(p);
}

/* Store bytes content-addressed and link ROOT/<branch>/<rel> to them. */
static inline int u_branch_put_blob(const char* root, const char* branch, const char* rel,
                                    const void* data, size_t n, char hex_out[65]) {
    char hex[65], lrel[U_BRANCH_PATH], target[U_BRANCH_PATH], lp[U_BRANCH_PATH];
    int lk = _u_br_lock_shared(root);
    if (u_branch_store(root, data, n, hex) != 0) { _u_br_unlock(lk); return -1; }
    if (hex_out) memcpy(hex_out, hex, 65);
    snprintf(lrel, sizeof lrel, "%s/%s", branch, rel);
    _u_br_rel_target(lrel, hex, target, sizeof target);
    snprintf(lp, sizeof lp, "%s/%s", root, lrel);
    int rc = _u_br_atomic_link(target, lp);
    _u_br_unlock(lk);
    return rc;
}

/* Whole-file write into a branch as a real file (breaks any link). */
static inline int u_branch_write(const char* root, const char* branch, const char* rel,
                                 const void* data, size_t n) {
    char p[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/%s/%s", root, branch, rel);
    return _u_br_atomic_write(p, data, n);
}

/* Read a branch file (through its link). Caller frees *data. */
static inline int u_branch_read(const char* root, const char* branch, const char* rel,
                                char** data, size_t* n) {
    char p[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/%s/%s", root, branch, rel);
    FILE* f = fopen(p, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return -1; }
    *data = (char*)malloc((size_t)sz + 1);
    if (fread(*data, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(*data); *data = NULL; return -1; }
    (*data)[sz] = 0; fclose(f);
    if (n) *n = (size_t)sz;
    return 0;
}

/* The store name a branch path links to ("" if it is a real file). */
static inline int u_branch_link_name(const char* root, const char* branch, const char* rel, char hex[65]) {
    char p[U_BRANCH_PATH], t[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/%s/%s", root, branch, rel);
    hex[0] = 0;
    if (u_fs_readlink(p, t, sizeof t) < 0) return -1;
    const char* b = strrchr(t, '/');
    b = b ? b + 1 : t;
    if (!_u_br_is_hex64(b)) return -1;
    memcpy(hex, b, 65);
    return 0;
}

/* Fork: recursive over ROOT/<from>; see the header comment. */
static inline int _u_br_fork_dir(const char* root, const char* from_rel, const char* to_rel) {
    char fp[U_BRANCH_PATH];
    snprintf(fp, sizeof fp, "%s/%s", root, from_rel);
    DIR* d = opendir(fp);
    if (!d) return -1;
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strstr(e->d_name, ".tmp.") || strstr(e->d_name, ".lnk.")) continue;   /* in-flight temp */
        char fr[U_BRANCH_PATH], tr[U_BRANCH_PATH], full[U_BRANCH_PATH];
        snprintf(fr, sizeof fr, "%s/%s", from_rel, e->d_name);
        snprintf(tr, sizeof tr, "%s/%s", to_rel, e->d_name);
        snprintf(full, sizeof full, "%s/%s", root, fr);
        struct stat lst;
        if (lstat(full, &lst) != 0) { rc = -1; break; }
        char hex[65], target[U_BRANCH_PATH], tp[U_BRANCH_PATH];
        if (S_ISDIR(lst.st_mode)) {
            snprintf(tp, sizeof tp, "%s/%s", root, tr);
            if (_u_br_mkdirs(tp) != 0) { rc = -1; break; }
            rc = _u_br_fork_dir(root, fr, tr);
            continue;
        }
        if (S_ISLNK(lst.st_mode)) {
            char t[U_BRANCH_PATH];
            if (u_fs_readlink(full, t, sizeof t) < 0) { rc = -1; break; }
            const char* b = strrchr(t, '/'); b = b ? b + 1 : t;
            if (!_u_br_is_hex64(b)) { rc = -1; break; }   /* not one of ours */
            memcpy(hex, b, 65);
        } else if (S_ISREG(lst.st_mode)) {
            /* move the real file into the store, leave a link behind */
            size_t n = 0; char* data = NULL;
            FILE* f = fopen(full, "rb");
            if (!f) { rc = -1; break; }
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            data = (char*)malloc((size_t)(sz > 0 ? sz : 1)); n = (size_t)sz;
            if (fread(data, 1, n, f) != n) { fclose(f); free(data); rc = -1; break; }
            fclose(f);
            rc = u_branch_store(root, data, n, hex);
            free(data);
            if (rc) break;
            _u_br_rel_target(fr, hex, target, sizeof target);
            if (_u_br_atomic_link(target, full) != 0) { rc = -1; break; }
        } else continue;
        _u_br_rel_target(tr, hex, target, sizeof target);
        snprintf(tp, sizeof tp, "%s/%s", root, tr);
        if (_u_br_atomic_link(target, tp) != 0) { rc = -1; break; }
    }
    closedir(d);
    return rc;
}
static inline int u_branch_fork(const char* root, const char* from, const char* to) {
    size_t fl = strlen(from);
    if (!strcmp(from, to) || (!strncmp(to, from, fl) && to[fl] == '/')) return -1;   /* would recurse into itself */
    if (u_branch_create(root, to) != 0) return -1;
    int lk = _u_br_lock_shared(root);
    int rc = _u_br_fork_dir(root, from, to);
    _u_br_unlock(lk);
    return rc;
}

/* ── pins and gc ─────────────────────────────────────────────────────── */

static inline int u_branch_pin(const char* root, const char* hex) {
    char p[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/.pins/%ld", root, (long)getpid());
    if (_u_br_mkparents(p) != 0) return -1;
    FILE* f = fopen(p, "a");
    if (!f) return -1;
    fprintf(f, "%s\n", hex);
    fclose(f);
    return 0;
}
static inline int u_branch_unpin_all(const char* root) {
    char p[U_BRANCH_PATH];
    snprintf(p, sizeof p, "%s/.pins/%ld", root, (long)getpid());
    return unlink(p) == 0 || errno == ENOENT ? 0 : -1;
}

typedef struct { char (*h)[65]; size_t n, cap; } _UBrSet;
static inline void _u_brset_add(_UBrSet* s, const char* hex) {
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 256; s->h = (char (*)[65])realloc(s->h, s->cap * 65); }
    memcpy(s->h[s->n++], hex, 65);
}
static inline int _u_brset_cmp(const void* a, const void* b) { return strcmp((const char*)a, (const char*)b); }

static inline void _u_br_collect(const char* dir, _UBrSet* s) {
    DIR* d = opendir(dir);
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[U_BRANCH_PATH];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat lst;
        if (lstat(p, &lst) != 0) continue;
        if (S_ISDIR(lst.st_mode)) _u_br_collect(p, s);
        else if (S_ISLNK(lst.st_mode)) {
            char t[U_BRANCH_PATH];
            if (u_fs_readlink(p, t, sizeof t) < 0) continue;
            const char* b = strrchr(t, '/'); b = b ? b + 1 : t;
            if (_u_br_is_hex64(b)) _u_brset_add(s, b);
        }
    }
    closedir(d);
}

/* Remove store files nothing references. Returns the count removed, -1 on error. */
static inline int u_branch_gc(const char* root) {
    char lp[U_BRANCH_PATH];
    snprintf(lp, sizeof lp, "%s/.gc.lock", root);
    int lfd = open(lp, O_CREAT | O_RDWR, 0644);
    if (lfd < 0) return -1;
#ifndef _WIN32
    if (flock(lfd, LOCK_EX) != 0) { close(lfd); return -1; }
#endif
    _UBrSet live = {0};
    /* pass 1a: links in every branch */
    DIR* d = opendir(root);
    struct dirent* e;
    while (d && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;          /* .store, .pins, .gc.lock */
        char p[U_BRANCH_PATH]; snprintf(p, sizeof p, "%s/%s", root, e->d_name);
        _u_br_collect(p, &live);
    }
    if (d) closedir(d);
    /* pass 1b: pins of live processes */
    char pd[U_BRANCH_PATH]; snprintf(pd, sizeof pd, "%s/.pins", root);
    d = opendir(pd);
    while (d && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        long pid = strtol(e->d_name, NULL, 10);
        char pf[U_BRANCH_PATH]; snprintf(pf, sizeof pf, "%s/%s", pd, e->d_name);
#ifndef _WIN32
        if (pid > 0 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) { unlink(pf); continue; }   /* dead */
#endif
        FILE* f = fopen(pf, "r");
        char line[128];
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (_u_br_is_hex64(line)) _u_brset_add(&live, line);
        }
        if (f) fclose(f);
    }
    if (d) closedir(d);
    if (live.n) qsort(live.h, live.n, 65, _u_brset_cmp);
    /* pass 2: sweep the store */
    int removed = 0;
    char sd[U_BRANCH_PATH]; snprintf(sd, sizeof sd, "%s/.store", root);
    DIR* s1 = opendir(sd);
    while (s1 && (e = readdir(s1)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char sub[U_BRANCH_PATH]; snprintf(sub, sizeof sub, "%s/%s", sd, e->d_name);
        DIR* s2 = opendir(sub);
        struct dirent* f2;
        while (s2 && (f2 = readdir(s2)) != NULL) {
            if (!_u_br_is_hex64(f2->d_name)) continue;
            if (live.n && bsearch(f2->d_name, live.h, live.n, 65, _u_brset_cmp)) continue;
            char fp[U_BRANCH_PATH]; snprintf(fp, sizeof fp, "%s/%s", sub, f2->d_name);
            if (unlink(fp) == 0) removed++;
        }
        if (s2) closedir(s2);
    }
    if (s1) closedir(s1);
    free(live.h);
#ifndef _WIN32
    flock(lfd, LOCK_UN);
#endif
    close(lfd);
    return removed;
}

/* Paths whose content differs between two branches, by store name only
   (no file bodies read). Calls cb for each differing relative path.
   Real (unlinked) files are compared by hashing them. */
static inline void _u_br_name_of(const char* p, char hex[65]) {
    char t[U_BRANCH_PATH];
    hex[0] = 0;
    if (u_fs_readlink(p, t, sizeof t) >= 0) {
        const char* b = strrchr(t, '/'); b = b ? b + 1 : t;
        if (_u_br_is_hex64(b)) memcpy(hex, b, 65);
        return;
    }
    FILE* f = fopen(p, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* buf = (uint8_t*)malloc((size_t)(sz > 0 ? sz : 1)), h[32];
    if (fread(buf, 1, (size_t)sz, f) == (size_t)sz) { u_sha256(buf, (size_t)sz, h); _u_br_hex(h, hex); }
    free(buf); fclose(f);
}
/* One direction: entries under a/rel; when `only_missing`, report just the
   ones absent from b (the reverse pass, so nothing is reported twice). */
static inline int _u_br_diff_dir(const char* root, const char* a, const char* b, const char* rel,
                                 int only_missing, void (*cb)(const char* rel, void* ud), void* ud) {
    char da[U_BRANCH_PATH];
    snprintf(da, sizeof da, "%s/%s%s%s", root, a, rel[0] ? "/" : "", rel);
    DIR* d = opendir(da);
    if (!d) return 0;
    struct dirent* e;
    int n = 0;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strstr(e->d_name, ".tmp.") || strstr(e->d_name, ".lnk.")) continue;
        char r[U_BRANCH_PATH], pa[U_BRANCH_PATH], pb[U_BRANCH_PATH];
        snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        snprintf(pa, sizeof pa, "%s/%s/%s", root, a, r);
        snprintf(pb, sizeof pb, "%s/%s/%s", root, b, r);
        struct stat st, stb;
        if (lstat(pa, &st) == 0 && S_ISDIR(st.st_mode)) {
            n += _u_br_diff_dir(root, a, b, r, only_missing, cb, ud);
            continue;
        }
        if (only_missing) {
            if (lstat(pb, &stb) != 0) { if (cb) cb(r, ud); n++; }
            continue;
        }
        char ha[65], hb[65];
        _u_br_name_of(pa, ha); _u_br_name_of(pb, hb);
        if (strcmp(ha, hb) || !hb[0]) { if (cb) cb(r, ud); n++; }
    }
    closedir(d);
    return n;
}
/* Paths (relative to the branch, under `rel`, "" for all) whose content
   differs between branches a and b, including paths present in only one.
   Linked files are compared by store name alone; real files are hashed.
   Returns the count, calling cb for each. */
static inline int u_branch_diff(const char* root, const char* a, const char* b, const char* rel,
                                void (*cb)(const char* rel, void* ud), void* ud) {
    return _u_br_diff_dir(root, a, b, rel, 0, cb, ud) + _u_br_diff_dir(root, b, a, rel, 1, cb, ud);
}

#endif /* U_BRANCH_H */
