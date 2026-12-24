/* test_arena.c — Arena allocator tests + benchmarks
 *
 * gcc -O2 -I. test_arena.c -o test_arena -lm -pthread
 */

#include "u_arena.h"
#include <stdio.h>
#include <assert.h>
#include <time.h>

static inline double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Simulate a PHP request handler */
static void simulate_request(UArena* arena) {
    /* Typical request: parse headers, look up route, build response */
    char* method = u_arena_strdup(arena, "GET");
    char* uri = u_arena_strdup(arena, "/api/users?page=2&limit=10");
    char* host = u_arena_strdup(arena, "example.com");

    /* Build headers map */
    UArenaMap* headers = u_arena_map_new(arena, 16);
    u_arena_map_set(headers, "Host", u_arena_strdup(arena, "example.com"));
    u_arena_map_set(headers, "Accept", u_arena_strdup(arena, "application/json"));
    u_arena_map_set(headers, "Authorization", u_arena_strdup(arena, "Bearer eyJhbGciOiJIUzI1NiJ9"));
    u_arena_map_set(headers, "User-Agent", u_arena_strdup(arena, "Mozilla/5.0"));
    u_arena_map_set(headers, "Cookie", u_arena_strdup(arena, "session=abc123; theme=dark"));

    /* Parse query string → map */
    UArenaMap* query = u_arena_map_new(arena, 8);
    u_arena_map_set(query, "page", u_arena_strdup(arena, "2"));
    u_arena_map_set(query, "limit", u_arena_strdup(arena, "10"));

    /* "Database query" → build result set */
    UArenaMap* users[10];
    for (int i = 0; i < 10; i++) {
        users[i] = u_arena_map_new(arena, 8);
        char buf[64];
        snprintf(buf, sizeof(buf), "User %d", i);
        u_arena_map_set(users[i], "name", u_arena_strdup(arena, buf));
        snprintf(buf, sizeof(buf), "user%d@example.com", i);
        u_arena_map_set(users[i], "email", u_arena_strdup(arena, buf));
        snprintf(buf, sizeof(buf), "%d", 1000 + i);
        u_arena_map_set(users[i], "id", u_arena_strdup(arena, buf));
    }

    /* "Build JSON response" */
    char* response = (char*)u_arena_alloc(arena, 4096);
    int pos = 0;
    pos += snprintf(response + pos, 4096 - pos, "[");
    for (int i = 0; i < 10; i++) {
        if (i > 0) pos += snprintf(response + pos, 4096 - pos, ",");
        pos += snprintf(response + pos, 4096 - pos,
            "{\"id\":%s,\"name\":\"%s\",\"email\":\"%s\"}",
            (char*)u_arena_map_get(users[i], "id"),
            (char*)u_arena_map_get(users[i], "name"),
            (char*)u_arena_map_get(users[i], "email"));
    }
    pos += snprintf(response + pos, 4096 - pos, "]");

    /* Response headers */
    UArenaMap* resp_headers = u_arena_map_new(arena, 8);
    u_arena_map_set(resp_headers, "Content-Type", "application/json");
    snprintf(response + 4090, 6, "%d", pos);  /* content-length */

    (void)method; (void)uri; (void)host;
}

/* Same simulation but with malloc */
static void simulate_request_malloc(void) {
    char* method = strdup("GET");
    char* uri = strdup("/api/users?page=2&limit=10");
    char* host = strdup("example.com");

    /* Headers — manual allocation */
    char* h_host = strdup("example.com");
    char* h_accept = strdup("application/json");
    char* h_auth = strdup("Bearer eyJhbGciOiJIUzI1NiJ9");
    char* h_ua = strdup("Mozilla/5.0");
    char* h_cookie = strdup("session=abc123; theme=dark");

    char* q_page = strdup("2");
    char* q_limit = strdup("10");

    /* Users */
    char* names[10]; char* emails[10]; char* ids[10];
    for (int i = 0; i < 10; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "User %d", i);
        names[i] = strdup(buf);
        snprintf(buf, sizeof(buf), "user%d@example.com", i);
        emails[i] = strdup(buf);
        snprintf(buf, sizeof(buf), "%d", 1000 + i);
        ids[i] = strdup(buf);
    }

    char* response = (char*)malloc(4096);
    int pos = 0;
    pos += snprintf(response + pos, 4096 - pos, "[");
    for (int i = 0; i < 10; i++) {
        if (i > 0) pos += snprintf(response + pos, 4096 - pos, ",");
        pos += snprintf(response + pos, 4096 - pos,
            "{\"id\":%s,\"name\":\"%s\",\"email\":\"%s\"}",
            ids[i], names[i], emails[i]);
    }
    pos += snprintf(response + pos, 4096 - pos, "]");

    /* Free everything manually — 37 individual frees */
    free(method); free(uri); free(host);
    free(h_host); free(h_accept); free(h_auth); free(h_ua); free(h_cookie);
    free(q_page); free(q_limit);
    for (int i = 0; i < 10; i++) { free(names[i]); free(emails[i]); free(ids[i]); }
    free(response);
}

static int _child_ran = 0;
void* _test_child_fn(void* arg) {
    _child_ran = 1;
    UArena* my_arena = u_current_arena();
    if (my_arena) u_arena_strdup(my_arena, "child data");
    return NULL;
}

int main() {
    printf("=== Arena Allocator Test ===\n\n");

    /* ── Test 1: Basic allocation ── */
    printf("1. Basic allocation\n");
    {
        UArena* a = u_arena_new(4096);
        void* p1 = u_arena_alloc(a, 100);
        void* p2 = u_arena_alloc(a, 200);
        char* s = u_arena_strdup(a, "hello arena");
        assert(p1 && p2 && s);
        assert(strcmp(s, "hello arena") == 0);
        assert((char*)p2 > (char*)p1);  /* contiguous */

        size_t alloc, peak, blocks, count;
        u_arena_stats(a, &alloc, &peak, &blocks, &count);
        printf("   %zu bytes, %zu allocs, %zu blocks\n", alloc, count, blocks);
        assert(count == 3);
        assert(blocks == 1);
        u_arena_free(a);
    }
    printf("   PASS\n\n");

    /* ── Test 2: Arena map ── */
    printf("2. Arena map\n");
    {
        UArena* a = u_arena_new(4096);
        UArenaMap* m = u_arena_map_new(a, 8);
        u_arena_map_set(m, "name", u_arena_strdup(a, "Greg"));
        u_arena_map_set(m, "role", u_arena_strdup(a, "CEO"));
        assert(strcmp((char*)u_arena_map_get(m, "name"), "Greg") == 0);
        assert(strcmp((char*)u_arena_map_get(m, "role"), "CEO") == 0);
        assert(u_arena_map_get(m, "nope") == NULL);
        printf("   name=%s, role=%s\n",
               (char*)u_arena_map_get(m, "name"),
               (char*)u_arena_map_get(m, "role"));
        u_arena_free(a);
    }
    printf("   PASS\n\n");

    /* ── Test 3: Reset and reuse ── */
    printf("3. Reset + reuse\n");
    {
        UArena* a = u_arena_new(4096);
        for (int i = 0; i < 1000; i++) {
            u_arena_strdup(a, "temporary string that gets bulk-freed");
        }
        size_t alloc1, p1, b1, c1;
        u_arena_stats(a, &alloc1, &p1, &b1, &c1);

        u_arena_reset(a);

        size_t alloc2, p2, b2, c2;
        u_arena_stats(a, &alloc2, &p2, &b2, &c2);
        printf("   before reset: %zu bytes, %zu allocs\n", alloc1, c1);
        printf("   after reset:  %zu bytes, %zu allocs (blocks kept: %zu)\n", alloc2, c2, b2);
        assert(alloc2 == 0);
        assert(c2 == 0);
        assert(b2 > 0);  /* blocks are kept for reuse */
        u_arena_free(a);
    }
    printf("   PASS\n\n");

    /* ── Test 4: COW snapshot ── */
    printf("4. COW snapshot\n");
    {
        UArena* global = u_arena_new(4096);

        /* Preload some data */
        char* config_val = u_arena_strdup(global, "production");
        UCowVal config = u_cow_shared(config_val, strlen(config_val) + 1);

        /* Take snapshot */
        USnapshot* snap = u_arena_snapshot(global);

        /* Request arena */
        UArena* req = u_arena_new(4096);

        /* Read (no copy): */
        printf("   read (shared): %s\n", (char*)U_COW_READ(config));
        assert(config.flags == U_VAL_SHARED);

        /* Write (triggers copy): */
        char* writable = (char*)u_cow_write(req, &config);
        strcpy(writable, "staging");
        printf("   after write:   %s (flags=%d)\n", writable, config.flags);
        assert(config.flags == U_VAL_COW);
        assert(strcmp((char*)config.data, "staging") == 0);

        /* Original snapshot untouched */
        assert(strcmp(config_val, "production") == 0);
        printf("   snapshot untouched: %s\n", config_val);

        u_arena_free(req);
        free(snap);
        u_arena_free(global);
    }
    printf("   PASS\n\n");

    /* ── Test 5: Faux-fork ── */
    printf("5. Faux-fork\n");
    {
        UArena* parent = u_arena_new(4096);
        u_arena_strdup(parent, "parent data");

        extern void* _test_child_fn(void*);

        pthread_t tid = u_arena_fork(parent, _test_child_fn, NULL);
        pthread_join(tid, NULL);
        assert(_child_ran == 1);
        printf("   child thread ran: yes\n");
        u_arena_free(parent);
    }
    printf("   PASS\n\n");

    /* ── Test 6: Request lifecycle simulation ── */
    printf("6. Request simulation\n");
    {
        UArena* a = u_arena_new(64 * 1024);
        simulate_request(a);
        size_t alloc, peak, blocks, count;
        u_arena_stats(a, &alloc, &peak, &blocks, &count);
        printf("   %zu bytes, %zu allocs, %zu blocks\n", alloc, count, blocks);
        u_arena_free(a);
    }
    printf("   PASS\n\n");

    /* ── Benchmark: Arena vs malloc ── */
    printf("7. Benchmark: Arena vs malloc\n");
    {
        int N = 100000;

        /* Arena: create once, reset per "request" */
        UArena* a = u_arena_new(64 * 1024);
        double t0 = now_ms();
        for (int i = 0; i < N; i++) {
            simulate_request(a);
            u_arena_reset(a);
        }
        double arena_ms = now_ms() - t0;
        u_arena_free(a);

        /* Malloc: individual alloc+free per "request" */
        t0 = now_ms();
        for (int i = 0; i < N; i++) {
            simulate_request_malloc();
        }
        double malloc_ms = now_ms() - t0;

        printf("   Arena:  %d requests in %.0fms = %.0f req/s\n",
               N, arena_ms, N * 1000.0 / arena_ms);
        printf("   Malloc: %d requests in %.0fms = %.0f req/s\n",
               N, malloc_ms, N * 1000.0 / malloc_ms);
        printf("   Speedup: %.1fx\n", malloc_ms / arena_ms);
    }
    printf("   PASS\n\n");

    /* ── Benchmark: Arena alloc throughput ── */
    printf("8. Allocation throughput\n");
    {
        UArena* a = u_arena_new(16 * 1024 * 1024);
        int N = 10000000;
        double t0 = now_ms();
        for (int i = 0; i < N; i++) {
            u_arena_alloc(a, 64);
        }
        double ms = now_ms() - t0;
        printf("   Arena: %dM allocs in %.0fms = %.0fM allocs/s\n",
               N / 1000000, ms, N / ms / 1000.0);

        u_arena_free(a);

        /* Malloc with varied sizes to defeat tcache */
        void** ptrs2 = (void**)malloc(N * sizeof(void*));
        t0 = now_ms();
        for (int i = 0; i < N; i++) {
            ptrs2[i] = malloc(16 + (i % 17) * 8);  /* varied sizes: 16-152 */
        }
        for (int i = 0; i < N; i++) free(ptrs2[i]);
        free(ptrs2);
        ms = now_ms() - t0;
        printf("   Malloc: %dM allocs in %.0fms = %.0fM allocs/s\n",
               N / 1000000, ms, N / ms / 1000.0);
    }
    printf("   PASS\n\n");

    printf("=== All tests passed ===\n");
    return 0;
}
