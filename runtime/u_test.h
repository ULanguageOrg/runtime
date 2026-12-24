/* u_test.h — a minimal test framework.
 * Deliberately small: assertions that report WHAT differed (not just "failed"),
 * a runner, and a summary with an exit code CI can read. A framework that only
 * says "assertion failed" makes you add printfs, which is the thing a test
 * framework exists to prevent. */
#ifndef U_TEST_H
#define U_TEST_H
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <stdarg.h>

typedef struct {
    int passed, failed, skipped;
    const char* current;
    int current_failed;
} UTestRun;

static UTestRun u_test_run = {0, 0, 0, "", 0};

static inline void u_test_begin(const char* name) {
    u_test_run.current = name;
    u_test_run.current_failed = 0;
}
static inline void u_test_end(void) {
    if (u_test_run.current_failed) { u_test_run.failed++; printf("  FAIL  %s\n", u_test_run.current); }
    else                           { u_test_run.passed++; printf("  PASS  %s\n", u_test_run.current); }
}
static inline void u_test_skip(const char* name, const char* why) {
    u_test_run.skipped++;
    printf("  SKIP  %s (%s)\n", name, why ? why : "");
}
static inline void _u_test_fail(const char* file, int line, const char* fmt, ...) {
    u_test_run.current_failed = 1;
    va_list ap; va_start(ap, fmt);
    printf("        %s:%d  ", file, line);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

#define U_ASSERT(cond) \
    do { if (!(cond)) _u_test_fail(__FILE__, __LINE__, "expected: %s", #cond); } while (0)

#define U_ASSERT_EQ_INT(got, want) \
    do { long long _g=(long long)(got), _w=(long long)(want); \
         if (_g != _w) _u_test_fail(__FILE__, __LINE__, \
             "%s: got %lld, want %lld", #got, _g, _w); } while (0)

#define U_ASSERT_EQ_STR(got, want) \
    do { const char* _g=(got); const char* _w=(want); \
         if (!_g || !_w || strcmp(_g,_w)) _u_test_fail(__FILE__, __LINE__, \
             "%s: got \"%s\", want \"%s\"", #got, _g?_g:"(null)", _w?_w:"(null)"); } while (0)

#define U_ASSERT_NEAR(got, want, tol) \
    do { double _g=(got), _w=(want); \
         if (fabs(_g-_w) > (tol)) _u_test_fail(__FILE__, __LINE__, \
             "%s: got %g, want %g (+-%g)", #got, _g, _w, (double)(tol)); } while (0)

#define U_TEST(name) \
    for (int _once = (u_test_begin(name), 1); _once; _once = (u_test_end(), 0))

static inline int u_test_summary(void) {
    printf("\n%d passed, %d failed, %d skipped\n",
           u_test_run.passed, u_test_run.failed, u_test_run.skipped);
    return u_test_run.failed ? 1 : 0;
}
#endif /* U_TEST_H */
