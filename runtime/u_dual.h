/*
 * u_dual.h — forward-mode automatic differentiation with dual numbers.
 *
 * UD  = dual of R: (value, derivative) in doubles.
 * UQD = dual of Q: (value, derivative) as exact rationals. Every step of
 *       the product and quotient rules is exact while the rationals fit
 *       (see UQ in u_runtime.h, which flags any result that does not).
 * To differentiate f at x0, evaluate f on u_d_var(x0) / u_qd_var(x0);
 * the .dv of the result is f'(x0).
 *
 * Extracted from _recovered/webserver-build-2026-09-17/u_runtime-15057.h (the release_25
 * runtime, Sep 18) with tools/extract_archive_runtime.py on 2026-10-05; changes from
 * the archive text are marked CHANGED.
 * Tested by tests/runtime/test_u_extras.c.
 */
#ifndef U_DUAL_H
#define U_DUAL_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { double val; double dv; } UD;   /* dual of R */

static inline UD u_d_new(double v, double d)  { return (UD){ v, d }; }
static inline UD u_d_var(double v)            { return (UD){ v, 1.0 }; }  /* the "x" variable */
static inline UD u_d_const(double v)          { return (UD){ v, 0.0 }; }  /* a constant */
static inline UD u_d_from_int(int32_t n)      { return (UD){ (double)n, 0.0 }; }
static inline UD u_d_add(UD a, UD b) {
    return (UD){ a.val + b.val, a.dv + b.dv };
}
static inline UD u_d_sub(UD a, UD b) {
    return (UD){ a.val - b.val, a.dv - b.dv };
}
static inline UD u_d_mul(UD a, UD b) {
    /* product rule: (fg)' = f'g + fg' */
    return (UD){ a.val * b.val, a.dv * b.val + a.val * b.dv };
}
static inline UD u_d_div(UD a, UD b) {
    /* quotient rule: (f/g)' = (f'g - fg') / g² */
    double g2 = b.val * b.val;
    return (UD){ a.val / b.val, (a.dv * b.val - a.val * b.dv) / g2 };
}
static inline UD u_d_neg(UD a) { return (UD){ -a.val, -a.dv }; }
static inline int u_d_eq(UD a, UD b) { return a.val == b.val; }
static inline int u_d_ne(UD a, UD b) { return a.val != b.val; }
static inline int u_d_lt(UD a, UD b) { return a.val <  b.val; }
static inline int u_d_le(UD a, UD b) { return a.val <= b.val; }
static inline int u_d_gt(UD a, UD b) { return a.val >  b.val; }
static inline int u_d_ge(UD a, UD b) { return a.val >= b.val; }
static inline UD u_d_sin(UD a) { return (UD){ sin(a.val), a.dv * cos(a.val) }; }
static inline UD u_d_cos(UD a) { return (UD){ cos(a.val), -a.dv * sin(a.val) }; }
static inline UD u_d_exp(UD a) { double e = exp(a.val); return (UD){ e, a.dv * e }; }
static inline UD u_d_log(UD a) { return (UD){ log(a.val), a.dv / a.val }; }
static inline UD u_d_sqrt(UD a) { double s = sqrt(a.val); return (UD){ s, a.dv / (2.0 * s) }; }
static inline UD u_d_pow(UD a, UD b) {
    /* d/dx a^b = a^b * (b' * ln(a) + b * a'/a) */
    double pv = pow(a.val, b.val);
    return (UD){ pv, pv * (b.dv * log(a.val) + b.val * a.dv / a.val) };
}
static inline UD u_d_abs(UD a) {
    return (UD){ fabs(a.val), a.val >= 0 ? a.dv : -a.dv };
}

/* UQ helpers the dual-Q code and callers use; absent from the current u_runtime.h */
static inline UQ u_q_neg(UQ a) { return (UQ){ -a.num, a.den }; }
static inline UQ u_q_abs(UQ a) { return (UQ){ a.num < 0 ? -a.num : a.num, a.den }; }
static inline UQ u_q_min(UQ a, UQ b) { return u_q_lt(a, b) ? a : b; }
static inline UQ u_q_max(UQ a, UQ b) { return u_q_gt(a, b) ? a : b; }
static inline UQ u_q_from_int(int64_t v) { return (UQ){ (double)v, 1.0 }; }
static inline double u_q_materialize(UQ q) { return q.num / q.den; }

typedef struct { UQ val; UQ dv; } UQD;          /* dual of Q */

static inline UQD u_qd_new(UQ v, UQ d) { return (UQD){ v, d }; }
static inline UQD u_qd_var(UQ v) { return (UQD){ v, u_q_new(1.0, 1.0) }; }
static inline UQD u_qd_const(UQ v) { return (UQD){ v, u_q_new(0.0, 1.0) }; }
static inline UQD u_qd_add(UQD a, UQD b) {
    UQ addv = u_q_add(a.val, b.val); UQ addd = u_q_add(a.dv, b.dv); UQD addr; addr.val = addv; addr.dv = addd; return addr;
}
static inline UQD u_qd_sub(UQD a, UQD b) {
    UQ subv = u_q_sub(a.val, b.val); UQ subd = u_q_sub(a.dv, b.dv); UQD subr; subr.val = subv; subr.dv = subd; return subr;
}
static inline UQD u_qd_mul(UQD a, UQD b) {
    /* product rule, exact: no rounding at any step */
    UQ mv = u_q_mul(a.val, b.val);
    UQ md = u_q_add(u_q_mul(a.dv, b.val), u_q_mul(a.val, b.dv));
    UQD mr; mr.val = mv; mr.dv = md; return mr;
}
static inline UQD u_qd_div(UQD a, UQD b) {
    /* quotient rule, exact */
    UQ g2 = u_q_mul(b.val, b.val);
    UQ v = u_q_div(a.val, b.val);
    UQ d = u_q_div(u_q_sub(u_q_mul(a.dv, b.val), u_q_mul(a.val, b.dv)), g2);
    UQD r; r.val = v; r.dv = d; return r;
}

#endif /* U_DUAL_H */
