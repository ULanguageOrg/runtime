/*
 * u_workers.h — Thread-pool worker model for the U webserver runtime.
 *
 * Provides a pre-spawned pool of worker threads that accept dispatched
 * client fds from a single accept-loop thread, via a bounded
 * producer-consumer queue. Supports graceful shutdown, per-worker
 * watchdog timeouts, octane mode (persistent worker state), and
 * aggregate stats.
 *
 * Requires U_FORK_ENABLE (for pthread support) and the declarations
 * from u_platform.h (u_request_begin/end, u_fork primitives).
 */

#ifndef U_WORKERS_H
#define U_WORKERS_H

#ifdef U_FORK_ENABLE

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* --------------------------------------------------------------------------
 * Configuration defaults
 * -------------------------------------------------------------------------- */

#ifndef U_WORKERS_MAX_QUEUE
#define U_WORKERS_MAX_QUEUE 1024
#endif

#ifndef U_WORKERS_DEFAULT_TIMEOUT
#define U_WORKERS_DEFAULT_TIMEOUT 30  /* seconds */
#endif

#ifndef U_WORKERS_BACKOFF_INIT_MS
#define U_WORKERS_BACKOFF_INIT_MS 100
#endif

#ifndef U_WORKERS_BACKOFF_CAP_MS
#define U_WORKERS_BACKOFF_CAP_MS 10000
#endif

/* --------------------------------------------------------------------------
 * Global shutdown flag — set by the signal handler, checked everywhere.
 * -------------------------------------------------------------------------- */

static volatile sig_atomic_t u_shutdown = 0;

/* --------------------------------------------------------------------------
 * Per-worker statistics
 * -------------------------------------------------------------------------- */

typedef struct UWorkerStats {
    uint64_t requests_handled;
    uint64_t total_time_us;
    struct timespec last_active_time;
    atomic_int busy;              /* 1 while handling a request */
} UWorkerStats;

/* --------------------------------------------------------------------------
 * Connection queue — bounded circular buffer, mutex + condvar
 * -------------------------------------------------------------------------- */

typedef struct UConnQueue {
    int            *buf;
    int             capacity;
    int             head;         /* next slot to read  */
    int             tail;         /* next slot to write */
    int             count;
    pthread_mutex_t mtx;
    pthread_cond_t  not_empty;
    pthread_cond_t  not_full;
} UConnQueue;

static int u_connqueue_init(UConnQueue *q, int capacity) {
    q->buf = (int *)calloc((size_t)capacity, sizeof(int));
    if (!q->buf) return -1;
    q->capacity = capacity;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    pthread_mutex_init(&q->mtx, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
    return 0;
}

static void u_connqueue_destroy(UConnQueue *q) {
    if (q->buf) {
        free(q->buf);
        q->buf = NULL;
    }
    pthread_mutex_destroy(&q->mtx);
    pthread_cond_destroy(&q->not_empty);
    pthread_cond_destroy(&q->not_full);
}

/* Push a client fd into the queue.  Blocks if the queue is full.
 * Returns 0 on success, -1 if the pool is shutting down. */
static int u_connqueue_push(UConnQueue *q, int fd) {
    pthread_mutex_lock(&q->mtx);
    while (q->count == q->capacity && !u_shutdown)
        pthread_cond_wait(&q->not_full, &q->mtx);

    if (u_shutdown) {
        pthread_mutex_unlock(&q->mtx);
        return -1;
    }

    q->buf[q->tail] = fd;
    q->tail = (q->tail + 1) % q->capacity;
    q->count++;

    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mtx);
    return 0;
}

/* Pop a client fd from the queue.  Blocks until one is available.
 * Returns the fd, or -1 on shutdown. */
static int u_connqueue_pop(UConnQueue *q) {
    int fd;
    pthread_mutex_lock(&q->mtx);
    while (q->count == 0 && !u_shutdown)
        pthread_cond_wait(&q->not_empty, &q->mtx);

    if (q->count == 0 && u_shutdown) {
        pthread_mutex_unlock(&q->mtx);
        return -1;
    }

    fd = q->buf[q->head];
    q->head = (q->head + 1) % q->capacity;
    q->count--;

    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->mtx);
    return fd;
}

/* Wake every thread blocking on the queue (used during shutdown). */
static void u_connqueue_wake_all(UConnQueue *q) {
    pthread_mutex_lock(&q->mtx);
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mtx);
}

/* --------------------------------------------------------------------------
 * Worker handle
 * -------------------------------------------------------------------------- */

typedef void (*u_request_handler_fn)(int client_fd);

typedef struct UWorker {
    pthread_t       thread;
    int             id;
    int             alive;        /* set by the worker thread itself    */
    int             replaced;     /* set by the watchdog on cancel      */
    UWorkerStats    stats;
} UWorker;

/* --------------------------------------------------------------------------
 * Worker pool
 * -------------------------------------------------------------------------- */

typedef struct UWorkerPool {
    /* Configuration */
    int                   num_workers;
    int                   max_queue;
    int                   octane;          /* persistent worker state     */
    int                   timeout_secs;    /* watchdog timeout; 0 = off   */
    u_request_handler_fn  handler;

    /* Runtime state */
    UWorker              *workers;
    UConnQueue            queue;
    int                   listen_fd;
    pthread_t             accept_thread;
    pthread_t             watchdog_thread;
    int                   watchdog_running;

    /* Replacement bookkeeping (watchdog) */
    pthread_mutex_t       pool_mtx;        /* guards workers array        */
    int                   consecutive_failures;
} UWorkerPool;

/* The single global pool instance. */
static UWorkerPool u_pool;

/* Thread-local worker id (-1 for non-worker threads). */
static __thread int u_worker_id = -1;

/* --------------------------------------------------------------------------
 * Forward declarations
 * -------------------------------------------------------------------------- */

static void *u_worker_main(void *arg);
static void *u_accept_main(void *arg);
static void *u_watchdog_main(void *arg);
static void  u_install_signal_handlers(void);
static int   u_detect_cpu_count(void);
static void  u_worker_pool_stop(void);

/* --------------------------------------------------------------------------
 * CPU count detection
 * -------------------------------------------------------------------------- */

static int u_detect_cpu_count(void) {
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
#elif defined(_SC_NPROCESSORS_ONLN)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int)n : 1;
#else
    return 1;
#endif
}

/* --------------------------------------------------------------------------
 * Timespec helpers
 * -------------------------------------------------------------------------- */

static inline void u_clock_now(struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
}

static inline int64_t u_timespec_diff_us(const struct timespec *a,
                                         const struct timespec *b) {
    return (int64_t)(a->tv_sec - b->tv_sec) * 1000000
         + (int64_t)(a->tv_nsec - b->tv_nsec) / 1000;
}

/* --------------------------------------------------------------------------
 * Signal handling
 * -------------------------------------------------------------------------- */

static void u_shutdown_handler(int sig) {
    (void)sig;
    u_shutdown = 1;
}

static void u_install_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = u_shutdown_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);
}

/* --------------------------------------------------------------------------
 * Worker thread entry point
 * -------------------------------------------------------------------------- */

static void *u_worker_main(void *arg) {
    UWorker *w = (UWorker *)arg;
    u_worker_id = w->id;
    w->alive = 1;

    /* Allow cancellation for the watchdog to kill stuck workers. */
    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, NULL);

    /* Octane mode: one slab for the entire lifetime of the worker. */
    if (u_pool.octane)
        u_request_begin();

    while (!u_shutdown) {
        int fd = u_connqueue_pop(&u_pool.queue);
        if (fd < 0) break;   /* shutdown or error */

        struct timespec t0;
        u_clock_now(&t0);
        w->stats.last_active_time = t0;
        atomic_store_explicit(&w->stats.busy, 1, memory_order_release);

        if (!u_pool.octane)
            u_request_begin();

        u_pool.handler(fd);

        if (!u_pool.octane)
            u_request_end();

        close(fd);

        atomic_store_explicit(&w->stats.busy, 0, memory_order_release);

        struct timespec t1;
        u_clock_now(&t1);
        w->stats.requests_handled++;
        w->stats.total_time_us += (uint64_t)u_timespec_diff_us(&t1, &t0);
    }

    if (u_pool.octane)
        u_request_end();

    w->alive = 0;
    return NULL;
}

/* --------------------------------------------------------------------------
 * Spawn a single worker at the given slot index.
 * Pool mutex must be held by the caller.
 * -------------------------------------------------------------------------- */

static int u_spawn_worker_locked(int slot) {
    UWorker *w = &u_pool.workers[slot];
    memset(w, 0, sizeof(*w));
    w->id = slot;
    w->replaced = 0;
    atomic_init(&w->stats.busy, 0);

    int rc = pthread_create(&w->thread, NULL, u_worker_main, w);
    if (rc != 0) {
        fprintf(stderr, "u_workers: pthread_create for worker %d failed: %s\n",
                slot, strerror(rc));
        return -1;
    }
    return 0;
}

/* --------------------------------------------------------------------------
 * Accept loop — runs in its own thread
 * -------------------------------------------------------------------------- */

static void *u_accept_main(void *arg) {
    (void)arg;

    while (!u_shutdown) {
        struct sockaddr_in addr;
        socklen_t addrlen = sizeof(addr);
        int fd = accept(u_pool.listen_fd, (struct sockaddr *)&addr, &addrlen);

        if (fd < 0) {
            if (u_shutdown) break;
            if (errno == EINTR) continue;
            perror("u_workers: accept");
            continue;
        }

        if (u_connqueue_push(&u_pool.queue, fd) < 0) {
            close(fd);  /* shutting down */
            break;
        }
    }

    return NULL;
}

/* --------------------------------------------------------------------------
 * Watchdog thread — monitors worker health
 * -------------------------------------------------------------------------- */

static void *u_watchdog_main(void *arg) {
    (void)arg;

    unsigned int backoff_ms = U_WORKERS_BACKOFF_INIT_MS;

    while (!u_shutdown) {
        /* Sleep in small increments so we notice shutdown quickly. */
        for (int i = 0; i < 10 && !u_shutdown; i++) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 100000000L }; /* 100ms */
            nanosleep(&ts, NULL);
        }
        if (u_shutdown) break;

        struct timespec now;
        u_clock_now(&now);

        int had_failure = 0;

        pthread_mutex_lock(&u_pool.pool_mtx);
        for (int i = 0; i < u_pool.num_workers; i++) {
            UWorker *w = &u_pool.workers[i];

            if (!w->alive) continue;
            if (!atomic_load_explicit(&w->stats.busy, memory_order_acquire))
                continue;

            int64_t elapsed_us = u_timespec_diff_us(&now, &w->stats.last_active_time);
            int64_t limit_us = (int64_t)u_pool.timeout_secs * 1000000;

            if (elapsed_us > limit_us) {
                fprintf(stderr, "u_workers: worker %d stuck for %lld us, cancelling\n",
                        i, (long long)elapsed_us);

                pthread_cancel(w->thread);
                pthread_join(w->thread, NULL);
                w->alive = 0;
                w->replaced = 1;
                had_failure = 1;

                /* Exponential backoff before respawning. */
                struct timespec delay = {
                    .tv_sec  = backoff_ms / 1000,
                    .tv_nsec = (long)(backoff_ms % 1000) * 1000000L
                };
                pthread_mutex_unlock(&u_pool.pool_mtx);
                nanosleep(&delay, NULL);
                pthread_mutex_lock(&u_pool.pool_mtx);

                if (u_shutdown) break;

                if (u_spawn_worker_locked(i) == 0) {
                    fprintf(stderr, "u_workers: respawned worker %d\n", i);
                }
            }
        }
        pthread_mutex_unlock(&u_pool.pool_mtx);

        if (had_failure) {
            u_pool.consecutive_failures++;
            backoff_ms *= 2;
            if (backoff_ms > U_WORKERS_BACKOFF_CAP_MS)
                backoff_ms = U_WORKERS_BACKOFF_CAP_MS;
        } else {
            u_pool.consecutive_failures = 0;
            backoff_ms = U_WORKERS_BACKOFF_INIT_MS;
        }
    }

    return NULL;
}

/* --------------------------------------------------------------------------
 * Create a listening socket on `port`.
 * -------------------------------------------------------------------------- */

static int u_create_listen_socket(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("u_workers: socket"); return -1; }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("u_workers: bind");
        close(fd);
        return -1;
    }

    if (listen(fd, SOMAXCONN) < 0) {
        perror("u_workers: listen");
        close(fd);
        return -1;
    }

    return fd;
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

typedef struct UWorkerPoolConfig {
    int                   port;
    int                   num_workers;     /* 0 = CPU count            */
    int                   max_queue;       /* 0 = U_WORKERS_MAX_QUEUE  */
    int                   octane;          /* persistent worker state  */
    int                   timeout_secs;    /* 0 = no watchdog          */
    u_request_handler_fn  handler;
} UWorkerPoolConfig;

/*
 * Start the worker pool: create the listen socket, pre-spawn workers,
 * launch the accept loop and (optionally) the watchdog.
 *
 * This function blocks in the accept loop.  Call u_worker_pool_stop()
 * from a signal handler or another thread to shut it down.
 *
 * Returns 0 on clean shutdown, -1 on error.
 */
static int u_worker_pool_start(const UWorkerPoolConfig *cfg) {
    if (!cfg || !cfg->handler) {
        fprintf(stderr, "u_workers: handler is required\n");
        return -1;
    }

    u_install_signal_handlers();

    memset(&u_pool, 0, sizeof(u_pool));
    u_pool.num_workers   = cfg->num_workers  > 0 ? cfg->num_workers  : u_detect_cpu_count();
    u_pool.max_queue     = cfg->max_queue    > 0 ? cfg->max_queue    : U_WORKERS_MAX_QUEUE;
    u_pool.octane        = cfg->octane;
    u_pool.timeout_secs  = cfg->timeout_secs > 0 ? cfg->timeout_secs : 0;
    u_pool.handler       = cfg->handler;
    pthread_mutex_init(&u_pool.pool_mtx, NULL);

    /* Connection queue. */
    if (u_connqueue_init(&u_pool.queue, u_pool.max_queue) < 0) {
        fprintf(stderr, "u_workers: failed to allocate connection queue\n");
        return -1;
    }

    /* Workers array. */
    u_pool.workers = (UWorker *)calloc((size_t)u_pool.num_workers, sizeof(UWorker));
    if (!u_pool.workers) {
        fprintf(stderr, "u_workers: failed to allocate workers array\n");
        u_connqueue_destroy(&u_pool.queue);
        return -1;
    }

    /* Listen socket. */
    u_pool.listen_fd = u_create_listen_socket(cfg->port);
    if (u_pool.listen_fd < 0) {
        free(u_pool.workers);
        u_connqueue_destroy(&u_pool.queue);
        return -1;
    }

    fprintf(stderr, "u_workers: listening on port %d, %d workers, queue %d%s\n",
            cfg->port, u_pool.num_workers, u_pool.max_queue,
            u_pool.octane ? " [octane]" : "");

    /* Spawn worker threads. */
    pthread_mutex_lock(&u_pool.pool_mtx);
    for (int i = 0; i < u_pool.num_workers; i++) {
        if (u_spawn_worker_locked(i) < 0) {
            /* Partial failure: shut down what we started. */
            pthread_mutex_unlock(&u_pool.pool_mtx);
            u_shutdown = 1;
            u_connqueue_wake_all(&u_pool.queue);
            for (int j = 0; j < i; j++) {
                pthread_join(u_pool.workers[j].thread, NULL);
            }
            close(u_pool.listen_fd);
            free(u_pool.workers);
            u_connqueue_destroy(&u_pool.queue);
            return -1;
        }
    }
    pthread_mutex_unlock(&u_pool.pool_mtx);

    /* Start watchdog if configured. */
    if (u_pool.timeout_secs > 0) {
        u_pool.watchdog_running = 1;
        pthread_create(&u_pool.watchdog_thread, NULL, u_watchdog_main, NULL);
    }

    /* Run the accept loop on this thread (blocks until shutdown). */
    u_accept_main(NULL);

    /* Accept loop returned — begin teardown. */
    u_worker_pool_stop();
    return 0;
}

/*
 * Signal the pool to shut down, drain the queue, and join all threads.
 * Safe to call from a signal context or from any thread.
 */
static void u_worker_pool_stop(void) {
    u_shutdown = 1;

    /* Close the listen socket so accept() unblocks. */
    if (u_pool.listen_fd >= 0) {
        close(u_pool.listen_fd);
        u_pool.listen_fd = -1;
    }

    /* Wake every worker blocking on the queue. */
    u_connqueue_wake_all(&u_pool.queue);

    /* Join workers. */
    if (u_pool.workers) {
        for (int i = 0; i < u_pool.num_workers; i++) {
            if (u_pool.workers[i].alive || u_pool.workers[i].thread) {
                pthread_join(u_pool.workers[i].thread, NULL);
            }
        }
    }

    /* Join watchdog. */
    if (u_pool.watchdog_running) {
        pthread_join(u_pool.watchdog_thread, NULL);
        u_pool.watchdog_running = 0;
    }

    /* Close any fds still sitting in the queue. */
    while (u_pool.queue.count > 0) {
        int fd = u_pool.queue.buf[u_pool.queue.head];
        u_pool.queue.head = (u_pool.queue.head + 1) % u_pool.queue.capacity;
        u_pool.queue.count--;
        if (fd >= 0) close(fd);
    }

    /* Clean up. */
    if (u_pool.workers) {
        free(u_pool.workers);
        u_pool.workers = NULL;
    }
    u_connqueue_destroy(&u_pool.queue);
    pthread_mutex_destroy(&u_pool.pool_mtx);
}

/* --------------------------------------------------------------------------
 * Aggregate stats
 * -------------------------------------------------------------------------- */

typedef struct UWorkerPoolStats {
    int      num_workers;
    uint64_t total_requests;
    uint64_t total_time_us;
    int      active_workers;      /* currently handling a request */
    int      queue_depth;
} UWorkerPoolStats;

static UWorkerPoolStats u_worker_pool_stats(void) {
    UWorkerPoolStats s;
    memset(&s, 0, sizeof(s));
    s.num_workers = u_pool.num_workers;

    if (u_pool.workers) {
        for (int i = 0; i < u_pool.num_workers; i++) {
            s.total_requests += u_pool.workers[i].stats.requests_handled;
            s.total_time_us  += u_pool.workers[i].stats.total_time_us;
            if (atomic_load_explicit(&u_pool.workers[i].stats.busy,
                                     memory_order_acquire))
                s.active_workers++;
        }
    }

    pthread_mutex_lock(&u_pool.queue.mtx);
    s.queue_depth = u_pool.queue.count;
    pthread_mutex_unlock(&u_pool.queue.mtx);

    return s;
}

/* --------------------------------------------------------------------------
 * Convenience: one-call start with positional args (legacy-friendly)
 * -------------------------------------------------------------------------- */

static int u_worker_pool_start_simple(int port, int num_workers,
                                      u_request_handler_fn handler) {
    UWorkerPoolConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.port        = port;
    cfg.num_workers = num_workers;
    cfg.handler     = handler;
    return u_worker_pool_start(&cfg);
}

#endif /* U_FORK_ENABLE */
#endif /* U_WORKERS_H */
