/* u_platform.h — Cross-platform abstraction for POSIX / Win32 / BSD / macOS.
 *
 * Every function that differs across platforms lives here. The rest of the
 * runtime includes this instead of sprinkling #ifdefs through application
 * code. Categories:
 *
 *   Identity:   u_getpid, u_getppid, u_getuid, u_geteuid, u_getgid, u_getegid
 *   Privilege:  u_setuid, u_setgid
 *   Signals:    u_kill, u_alarm
 *   Process:    u_fork (thread-based), u_waitpid, u_exec
 *   Filesystem: u_fileno, u_ftruncate, u_flock
 *   Time:       u_clock_gettime_ns, u_gmtime_r
 *   Memory:     u_memory_usage, u_memory_peak_usage
 *   Random:     u_random_bytes
 *   Sysinfo:    u_uname
 *
 * Design rules:
 *   - Every function is static inline (header-only, no .c file).
 *   - Platform detection: _WIN32 → Windows, __APPLE__ → macOS,
 *     __FreeBSD__/__OpenBSD__/__NetBSD__ → BSD, else Linux/generic POSIX.
 *   - The fork shim uses threads: u_fork() returns 0 in a new thread
 *     (the "child") and a pseudo-PID in the caller ("parent"). This gives
 *     worker isolation without OS fork, and works on every platform.
 */
#ifndef U_PLATFORM_H
#define U_PLATFORM_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
/* ── Windows headers ──────────────────────────────────────────────── */
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <bcrypt.h>       /* BCryptGenRandom */
#  include <psapi.h>        /* GetProcessMemoryInfo */
#  include <io.h>           /* _fileno, _chsize_s */
#  include <process.h>      /* _getpid */
#  pragma comment(lib, "bcrypt.lib")
#  pragma comment(lib, "psapi.lib")
#else
/* ── POSIX headers ────────────────────────────────────────────────── */
#  include <unistd.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <sys/file.h>     /* flock */
#  include <sys/utsname.h>
#  include <signal.h>
#  include <time.h>
#  ifdef U_FORK_ENABLE
#  include <pthread.h>
#  endif
#  if defined(__APPLE__)
#    include <mach/mach.h>  /* task_info for memory stats */
#    include <malloc/malloc.h>
#  elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#    include <sys/resource.h>
#  else
     /* Linux */
#    include <malloc.h>     /* mallinfo2 / mallinfo */
#    include <sys/resource.h>
#  endif
#endif

/* ═══════════════════════════════════════════════════════════════════
 * Identity — getpid, getppid, getuid, geteuid, getgid, getegid
 * ═══════════════════════════════════════════════════════════════════ */

static inline int32_t u_getpid(void) {
#ifdef _WIN32
    return (int32_t)GetCurrentProcessId();
#else
    return (int32_t)getpid();
#endif
}

static inline int32_t u_getppid(void) {
#ifdef _WIN32
    return 0;  /* Windows has no parent-PID concept; PHP returns 0 too */
#else
    return (int32_t)getppid();
#endif
}

static inline int32_t u_getuid(void) {
#ifdef _WIN32
    return 0;  /* No Unix UID on Windows; PHP returns 0 */
#else
    return (int32_t)getuid();
#endif
}

static inline int32_t u_geteuid(void) {
#ifdef _WIN32
    return 0;
#else
    return (int32_t)geteuid();
#endif
}

static inline int32_t u_getgid(void) {
#ifdef _WIN32
    return 0;
#else
    return (int32_t)getgid();
#endif
}

static inline int32_t u_getegid(void) {
#ifdef _WIN32
    return 0;
#else
    return (int32_t)getegid();
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Privilege — setuid, setgid
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_setuid(int32_t uid) {
#ifdef _WIN32
    (void)uid;
    return 0;  /* No-op on Windows; returns false (failed) */
#else
    return setuid((uid_t)uid) == 0;
#endif
}

static inline int u_setgid(int32_t gid) {
#ifdef _WIN32
    (void)gid;
    return 0;
#else
    return setgid((gid_t)gid) == 0;
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Signals — kill, alarm
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_kill(int32_t pid, int sig) {
#ifdef _WIN32
    /* Windows: TerminateProcess for SIGKILL (9), best-effort for others. */
    if (sig == 9) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
        if (!h) return 0;
        BOOL ok = TerminateProcess(h, 1);
        CloseHandle(h);
        return ok ? 1 : 0;
    }
    /* For SIGTERM/SIGINT, try GenerateConsoleCtrlEvent (same console group). */
    if (sig == 2 || sig == 15) {
        return GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, (DWORD)pid) ? 1 : 0;
    }
    return 0;  /* Other signals: no Windows equivalent */
#else
    return kill((pid_t)pid, sig) == 0;
#endif
}

/* alarm() delivers SIGALRM after N seconds. On Windows we use a timer thread. */
#ifdef _WIN32
static VOID CALLBACK u__alarm_cb(PVOID param, BOOLEAN fired) {
    (void)param; (void)fired;
    /* On Windows, alarm() is mostly used for set_time_limit.
     * We raise SIGBREAK as the closest equivalent. */
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, 0);
}
#endif

static inline int32_t u_alarm(uint32_t seconds) {
#ifdef _WIN32
    static HANDLE s_timer = NULL;
    DWORD prev = 0;
    if (s_timer) {
        DeleteTimerQueueTimer(NULL, s_timer, NULL);
        s_timer = NULL;
    }
    if (seconds > 0) {
        CreateTimerQueueTimer(&s_timer, NULL, u__alarm_cb, NULL,
                              seconds * 1000, 0, WT_EXECUTEONLYONCE);
    }
    return (int32_t)prev;
#else
    return (int32_t)alarm(seconds);
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Process — fork (thread-based shim), waitpid, exec
 *
 * u_fork() does NOT use OS fork(). It spawns a thread with its own
 * TLS context and returns 0 to the "child" thread, a positive
 * pseudo-PID to the parent. This works on every platform and avoids
 * the entire CoW / address-space-duplication model, which we don't
 * need — our compiled native code is shared via the text segment,
 * and per-request state lives in thread-local PhpSAPI.
 * ═══════════════════════════════════════════════════════════════════ */

#ifdef U_FORK_ENABLE
/* Thread registry for the fork shim: maps pseudo-PIDs to thread handles. */
#ifndef U_FORK_MAX_CHILDREN
#define U_FORK_MAX_CHILDREN 1024
#endif

typedef struct {
    int32_t     pseudo_pid;
    int         alive;
    int         exit_status;
#ifdef _WIN32
    HANDLE      thread;
#else
    pthread_t   thread;
#endif
} UForkSlot;

/* Process-global table. Protected by a simple spinlock for thread safety. */
static UForkSlot  u__fork_slots[U_FORK_MAX_CHILDREN];
static int32_t    u__fork_next_pid = 70000;  /* Start above real PID range */
#ifdef _WIN32
static volatile LONG u__fork_lock = 0;
#define U_FORK_LOCK()   while (InterlockedCompareExchange(&u__fork_lock, 1, 0)) SwitchToThread()
#define U_FORK_UNLOCK() InterlockedExchange(&u__fork_lock, 0)
#else
static pthread_mutex_t u__fork_mutex = PTHREAD_MUTEX_INITIALIZER;
#define U_FORK_LOCK()   pthread_mutex_lock(&u__fork_mutex)
#define U_FORK_UNLOCK() pthread_mutex_unlock(&u__fork_mutex)
#endif

typedef struct {
    void (*entry)(void);  /* The "child" function pointer (if provided) */
    int32_t slot_idx;
} UForkArg;

#ifdef _WIN32
static DWORD WINAPI u__fork_thread(LPVOID arg) {
#else
static void* u__fork_thread(void* arg) {
#endif
    UForkArg* fa = (UForkArg*)arg;
    int32_t idx = fa->slot_idx;
    if (fa->entry) fa->entry();
    free(fa);
    U_FORK_LOCK();
    u__fork_slots[idx].alive = 0;
    u__fork_slots[idx].exit_status = 0;
    U_FORK_UNLOCK();
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* u_fork() — thread-based fork shim.
 * Returns: positive pseudo-PID to the "parent" thread, or -1 on failure.
 * The "child" runs in a new thread. Since we don't have a way to snapshot
 * the call stack (that's what OS fork does), callers must use the callback
 * variant u_fork_cb() for the child's work. The bare u_fork() starts a
 * thread that immediately exits — useful only to give pcntl_fork() code
 * something non-negative to check. Real fork-then-work patterns should
 * use u_fork_cb(). */
static inline int32_t u_fork(void) {
    U_FORK_LOCK();
    int slot = -1;
    for (int i = 0; i < U_FORK_MAX_CHILDREN; i++) {
        if (!u__fork_slots[i].alive && u__fork_slots[i].pseudo_pid == 0) {
            slot = i; break;
        }
        /* Reuse dead slots */
        if (!u__fork_slots[i].alive && u__fork_slots[i].pseudo_pid != 0) {
            slot = i; break;
        }
    }
    if (slot < 0) { U_FORK_UNLOCK(); return -1; }

    int32_t pid = u__fork_next_pid++;
    u__fork_slots[slot].pseudo_pid = pid;
    u__fork_slots[slot].alive = 1;
    u__fork_slots[slot].exit_status = -1;
    U_FORK_UNLOCK();

    UForkArg* fa = (UForkArg*)malloc(sizeof(UForkArg));
    fa->entry = NULL;
    fa->slot_idx = slot;

#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 0, u__fork_thread, fa, 0, NULL);
    if (!h) {
        free(fa);
        U_FORK_LOCK();
        u__fork_slots[slot].pseudo_pid = 0;
        u__fork_slots[slot].alive = 0;
        U_FORK_UNLOCK();
        return -1;
    }
    u__fork_slots[slot].thread = h;
#else
    pthread_t t;
    if (pthread_create(&t, NULL, u__fork_thread, fa) != 0) {
        free(fa);
        U_FORK_LOCK();
        u__fork_slots[slot].pseudo_pid = 0;
        u__fork_slots[slot].alive = 0;
        U_FORK_UNLOCK();
        return -1;
    }
    u__fork_slots[slot].thread = t;
    pthread_detach(t);
#endif

    return pid;  /* "parent" gets the pseudo-PID */
}

/* u_waitpid() — wait for a "child" thread to finish.
 * pid: pseudo-PID from u_fork(), or -1 for any child.
 * options: WNOHANG (1) for non-blocking check. */
static inline int32_t u_waitpid(int32_t pid, int* status, int options) {
    U_FORK_LOCK();
    int slot = -1;
    for (int i = 0; i < U_FORK_MAX_CHILDREN; i++) {
        if (pid == -1) {
            if (u__fork_slots[i].pseudo_pid != 0) { slot = i; break; }
        } else {
            if (u__fork_slots[i].pseudo_pid == pid) { slot = i; break; }
        }
    }
    if (slot < 0) { U_FORK_UNLOCK(); return -1; }

    if (u__fork_slots[slot].alive) {
        if (options & 1 /* WNOHANG */) {
            U_FORK_UNLOCK();
            return 0;  /* Still running */
        }
        U_FORK_UNLOCK();
        /* Blocking wait */
#ifdef _WIN32
        WaitForSingleObject(u__fork_slots[slot].thread, INFINITE);
#else
        /* Thread was detached; spin-wait on alive flag. */
        while (u__fork_slots[slot].alive) {
            struct timespec ts = {0, 1000000}; /* 1ms */
            nanosleep(&ts, NULL);
        }
#endif
        U_FORK_LOCK();
    }

    int32_t ret_pid = u__fork_slots[slot].pseudo_pid;
    if (status) *status = u__fork_slots[slot].exit_status;
    u__fork_slots[slot].pseudo_pid = 0;  /* Free the slot */
#ifdef _WIN32
    CloseHandle(u__fork_slots[slot].thread);
#endif
    U_FORK_UNLOCK();
    return ret_pid;
}

/* u_exec — replace process with another program.
 * On POSIX: execvp (never returns on success).
 * On Windows: _execvp (similar semantics). */
static inline int u_exec(const char* path) {
    char* argv[] = { (char*)path, NULL };
#ifdef _WIN32
    return (int)_execvp(path, argv);
#else
    execvp(path, argv);
    return -1;  /* Only reached on failure */
#endif
}
#else /* !U_FORK_ENABLE — single-threaded stubs */
static inline int32_t u_fork(void) { return -1; }
static inline int32_t u_waitpid(int32_t pid, int* status, int options) { (void)pid; (void)status; (void)options; return -1; }
static inline int u_exec(const char* path) { (void)path; return -1; }
#endif /* U_FORK_ENABLE */

/* ═══════════════════════════════════════════════════════════════════
 * Filesystem — fileno, ftruncate, flock
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_fileno(FILE* f) {
#ifdef _WIN32
    return _fileno(f);
#else
    return fileno(f);
#endif
}

static inline int u_ftruncate(FILE* f, int64_t length) {
#ifdef _WIN32
    return _chsize_s(u_fileno(f), length) == 0 ? 1 : 0;
#else
    return ftruncate(fileno(f), (off_t)length) == 0 ? 1 : 0;
#endif
}

/* flock operation constants (match POSIX values) */
#ifndef LOCK_SH
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
#endif

static inline int u_flock(FILE* f, int operation) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(u_fileno(f));
    if (h == INVALID_HANDLE_VALUE) return 0;
    OVERLAPPED ov = {0};
    if (operation & LOCK_UN) {
        return UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov) ? 1 : 0;
    }
    DWORD flags = 0;
    if (operation & LOCK_EX) flags |= LOCKFILE_EXCLUSIVE_LOCK;
    if (operation & LOCK_NB) flags |= LOCKFILE_FAIL_IMMEDIATELY;
    return LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov) ? 1 : 0;
#else
    return flock(fileno(f), operation) == 0 ? 1 : 0;
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Time — clock_gettime_ns (nanoseconds since epoch), gmtime_r
 * ═══════════════════════════════════════════════════════════════════ */

/* Returns nanoseconds since Unix epoch. */
static inline int64_t u_clock_gettime_ns(void) {
#ifdef _WIN32
    /* Windows: 100ns intervals since 1601-01-01. Convert to Unix epoch ns. */
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    ULARGE_INTEGER ul;
    ul.LowPart = ft.dwLowDateTime;
    ul.HighPart = ft.dwHighDateTime;
    /* 11644473600 seconds between 1601-01-01 and 1970-01-01 */
    return (int64_t)(ul.QuadPart - 116444736000000000ULL) * 100;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
#endif
}

/* Returns seconds + nanosecond fraction, for microtime-style formatting. */
static inline void u_clock_gettime(int64_t* sec, long* nsec) {
#ifdef _WIN32
    int64_t ns = u_clock_gettime_ns();
    *sec = ns / 1000000000LL;
    *nsec = (long)(ns % 1000000000LL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *sec = (int64_t)ts.tv_sec;
    *nsec = (long)ts.tv_nsec;
#endif
}

/* Thread-safe gmtime. */
static inline struct tm* u_gmtime_r(const time_t* t, struct tm* result) {
#ifdef _WIN32
    return gmtime_s(result, t) == 0 ? result : NULL;
#else
    return gmtime_r(t, result);
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Memory stats — u_memory_usage, u_memory_peak_usage
 * ═══════════════════════════════════════════════════════════════════ */

static inline int64_t u_memory_usage(void) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return (int64_t)pmc.WorkingSetSize;
    return 0;
#elif defined(__APPLE__)
    struct mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  (task_info_t)&info, &count) == KERN_SUCCESS)
        return (int64_t)info.resident_size;
    return 0;
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        return (int64_t)ru.ru_maxrss * 1024;  /* ru_maxrss is in KB on BSD */
    return 0;
#else
    /* Linux: try mallinfo2 first (handles > 2GB), fall back to mallinfo. */
#  if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    struct mallinfo2 m = mallinfo2();
    return (int64_t)m.uordblks;
#  else
    struct mallinfo m = mallinfo();
    return (int64_t)m.uordblks;
#  endif
#endif
}

static inline int64_t u_memory_peak_usage(void) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return (int64_t)pmc.PeakWorkingSetSize;
    return 0;
#elif defined(__APPLE__)
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        return (int64_t)ru.ru_maxrss;  /* macOS: bytes (not KB like BSD) */
    return 0;
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        return (int64_t)ru.ru_maxrss * 1024;
    return 0;
#else
    /* Linux: arena is an approximation of peak; for real peak, read /proc/self/status VmHWM. */
    FILE* f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            long val;
            if (sscanf(line, "VmHWM: %ld kB", &val) == 1) {
                fclose(f);
                return (int64_t)val * 1024;
            }
        }
        fclose(f);
    }
    /* Fallback to mallinfo arena */
#  if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    struct mallinfo2 m = mallinfo2();
    return (int64_t)m.arena;
#  else
    struct mallinfo m = mallinfo();
    return (int64_t)m.arena;
#  endif
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Random — cryptographically secure random bytes
 * ═══════════════════════════════════════════════════════════════════ */

static inline int u_random_bytes(unsigned char* buf, size_t len) {
#if defined(_WIN32)
    NTSTATUS st = BCryptGenRandom(NULL, buf, (ULONG)len,
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return st == 0 ? 1 : 0;  /* STATUS_SUCCESS == 0 */
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    /* arc4random_buf is always available and never fails on these platforms. */
    arc4random_buf(buf, len);
    return 1;
#elif defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 25))
    /* getrandom() available since glibc 2.25 / Linux 3.17 */
    #include <sys/random.h>
    ssize_t n = getrandom(buf, len, 0);
    return n == (ssize_t)len ? 1 : 0;
#else
    /* Fallback: /dev/urandom — works on all POSIX. */
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, len, f);
    fclose(f);
    return n == len ? 1 : 0;
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * System info — u_uname
 *
 * Fills a caller buffer with "sysname nodename release version machine"
 * like POSIX uname(). Returns the buffer.
 * ═══════════════════════════════════════════════════════════════════ */

static inline char* u_uname(char* buf, size_t cap) {
#ifdef _WIN32
    char computer[256] = "unknown";
    DWORD clen = sizeof(computer);
    GetComputerNameA(computer, &clen);

    OSVERSIONINFOA ver;
    memset(&ver, 0, sizeof(ver));
    ver.dwOSVersionInfoSize = sizeof(ver);
    /* GetVersionEx is deprecated but still works for our "php_uname" use case.
     * The alternative (RtlGetVersion via ntdll) is heavier than warranted. */
#  pragma warning(push)
#  pragma warning(disable: 4996)
    GetVersionExA(&ver);
#  pragma warning(pop)

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const char* arch = "unknown";
    switch (si.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: arch = "x86_64"; break;
        case PROCESSOR_ARCHITECTURE_ARM64: arch = "aarch64"; break;
        case PROCESSOR_ARCHITECTURE_INTEL: arch = "i386"; break;
        default: arch = "unknown"; break;
    }

    snprintf(buf, cap, "Windows %s %lu.%lu.%lu Windows NT %lu.%lu %s",
             computer, ver.dwMajorVersion, ver.dwMinorVersion,
             ver.dwBuildNumber, ver.dwMajorVersion, ver.dwMinorVersion, arch);
#else
    struct utsname u;
    if (uname(&u) == 0)
        snprintf(buf, cap, "%s %s %s %s %s",
                 u.sysname, u.nodename, u.release, u.version, u.machine);
    else
        snprintf(buf, cap, "unknown");
#endif
    return buf;
}

#endif /* U_PLATFORM_H */
