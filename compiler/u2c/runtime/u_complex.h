/*
 * u_complex.h — C128 (UC, two doubles) and C64 (UC64, two floats), the
 * complex types the spec documents. Constructors, + - * /, negation,
 * conjugate, equality, |z| and arg z.
 *
 * Extracted from _recovered/webserver-build-2026-09-17/u_runtime-15057.h (the release_25
 * runtime, Sep 18) with tools/extract_archive_runtime.py on 2026-10-05; changes from
 * the archive text are marked CHANGED.
 * CHANGED: division uses Smith's algorithm. The archive's textbook form
 * divides by |b|^2, which overflows to inf once |b| passes ~1.3e154 and
 * underflows to 0 below ~1.5e-154, giving inf/nan or 0/0 for quotients
 * that are perfectly representable. |z| uses hypot for the same reason.
 * Tested by tests/runtime/test_u_extras.c against Python's complex.
 */
#ifndef U_COMPLEX_H
#define U_COMPLEX_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { double re; double im; } UC;
typedef struct { float  re; float  im; } UC64;

/* u_c_from_q needs u_q_materialize (u_dual.h) */
static inline UC u_c_new(double re, double im) { return (UC){ re, im }; }
static inline UC u_c_from_q(UQ q) { return u_c_new(u_q_materialize(q), 0.0); }
static inline UC u_c_from_real(double r)       { return (UC){ r, 0.0 }; }
static inline UC u_c_from_int(int32_t n)       { return (UC){ (double)n, 0.0 }; }
static inline UC u_c_add(UC a, UC b) { return (UC){ a.re+b.re, a.im+b.im }; }
static inline UC u_c_sub(UC a, UC b) { return (UC){ a.re-b.re, a.im-b.im }; }
static inline UC u_c_mul(UC a, UC b) {
    return (UC){ a.re*b.re - a.im*b.im,
                 a.re*b.im + a.im*b.re };
}
static inline UC u_c_div(UC a, UC b) {   /* CHANGED: Smith's algorithm */
    if (fabs(b.re) >= fabs(b.im)) {
        double r = b.im / b.re, den = b.re + b.im * r;
        return (UC){ (a.re + a.im * r) / den, (a.im - a.re * r) / den };
    }
    double r = b.re / b.im, den = b.re * r + b.im;
    return (UC){ (a.re * r + a.im) / den, (a.im * r - a.re) / den };
}
static inline UC u_c_neg(UC a)       { return (UC){ -a.re, -a.im }; }
static inline UC u_c_conj(UC a)      { return (UC){ a.re, -a.im }; }
static inline int u_c_eq(UC a, UC b) { return a.re == b.re && a.im == b.im; }
static inline int u_c_ne(UC a, UC b) { return a.re != b.re || a.im != b.im; }
static inline double u_c_abs(UC a) { return hypot(a.re, a.im); }   /* CHANGED: no overflow */
static inline double u_c_arg(UC a) { return atan2(a.im, a.re); }
static inline UC64 u_c64_new(float re, float im) { return (UC64){ re, im }; }
static inline UC64 u_c64_from_real(float r)       { return (UC64){ r, 0.0f }; }
static inline UC64 u_c64_add(UC64 a, UC64 b) { return (UC64){ a.re+b.re, a.im+b.im }; }
static inline UC64 u_c64_sub(UC64 a, UC64 b) { return (UC64){ a.re-b.re, a.im-b.im }; }
static inline UC64 u_c64_mul(UC64 a, UC64 b) {
    return (UC64){ a.re*b.re - a.im*b.im,
                   a.re*b.im + a.im*b.re };
}
static inline UC64 u_c64_div(UC64 a, UC64 b) {   /* CHANGED: Smith's algorithm */
    if (fabsf(b.re) >= fabsf(b.im)) {
        float r = b.im / b.re, den = b.re + b.im * r;
        return (UC64){ (a.re + a.im * r) / den, (a.im - a.re * r) / den };
    }
    float r = b.re / b.im, den = b.re * r + b.im;
    return (UC64){ (a.re * r + a.im) / den, (a.im * r - a.re) / den };
}
static inline UC64 u_c64_neg(UC64 a) { return (UC64){ -a.re, -a.im }; }
static inline int u_c64_eq(UC64 a, UC64 b) { return a.re == b.re && a.im == b.im; }
static inline int u_c64_ne(UC64 a, UC64 b) { return a.re != b.re || a.im != b.im; }

#endif /* U_COMPLEX_H */
