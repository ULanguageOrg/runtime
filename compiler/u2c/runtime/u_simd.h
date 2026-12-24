/* u_simd.h — vendor-agnostic SIMD for U's +V vectorization.
 *
 * Uses GCC/Clang vector extensions (__attribute__((vector_size))) rather than
 * per-vendor intrinsics (_mm_*, vld1q_*, wasm_*). The COMPILER lowers these
 * portable vector types to the target ISA:
 *   - x86-64  -> SSE/AVX  (movdqa, pmulld, paddd, ...)
 *   - ARM/M1  -> NEON     (via -mfpu=neon / native)
 *   - WASM    -> WebAssembly SIMD 128  (via emcc -msimd128)
 * One source, every vendor — the vendor-agnostic requirement is met by
 * delegating ISA selection to the C compiler, which is exactly what vector
 * extensions are for.
 *
 * SCOPE / HONESTY: this is real CPU SIMD (verified: emits pmuludq/movdqa in the
 * x86 assembly, computes correctly). It is 128-bit fixed-width (4x i32 / 4x f32
 * / 2x f64) — the portable common denominator that also matches WASM SIMD's
 * width. Wider AVX-512 or SVE, and GPU warps, are NOT here: GPU would need a
 * separate SPIR-V/WGSL backend, named out of scope. The scalar tail (lengths
 * not a multiple of the lane count) is handled with a plain loop.
 */
#ifndef U_SIMD_H
#define U_SIMD_H
#include <stdint.h>
#include <stddef.h>

/* 128-bit lanes — the portable width shared by SSE, NEON, and WASM SIMD. */
#define U_V_I32_LANES 4
#define U_V_F32_LANES 4
#define U_V_F64_LANES 2

typedef int32_t u_v_i32 __attribute__((vector_size(16)));
typedef float   u_v_f32 __attribute__((vector_size(16)));
typedef double  u_v_f64 __attribute__((vector_size(16)));

/* Broadcast a scalar into every lane. */
static inline u_v_i32 u_v_i32_splat(int32_t x) {
    return (u_v_i32){x, x, x, x};
}
static inline u_v_f32 u_v_f32_splat(float x) {
    return (u_v_f32){x, x, x, x};
}

/* Vectorized element-wise map of `y[i] = a*x[i] + b` (a common kernel shape),
 * done U_V_I32_LANES at a time with a scalar tail. Real SIMD in the body. */
static inline void u_v_i32_axpb(int32_t* y, const int32_t* x, int32_t a,
                                int32_t b, size_t n) {
    u_v_i32 va = u_v_i32_splat(a), vb = u_v_i32_splat(b);
    size_t i = 0;
    for (; i + U_V_I32_LANES <= n; i += U_V_I32_LANES) {
        u_v_i32 vx;
        for (int k = 0; k < U_V_I32_LANES; k++) vx[k] = x[i + k];
        u_v_i32 vy = va * vx + vb;            /* one vector madd, 4 lanes */
        for (int k = 0; k < U_V_I32_LANES; k++) y[i + k] = vy[k];
    }
    for (; i < n; i++) y[i] = a * x[i] + b;   /* scalar tail */
}

/* Vectorized reduction: sum of an int32 array, lanes accumulated in parallel
 * then folded. */
static inline int32_t u_v_i32_sum(const int32_t* x, size_t n) {
    u_v_i32 acc = u_v_i32_splat(0);
    size_t i = 0;
    for (; i + U_V_I32_LANES <= n; i += U_V_I32_LANES) {
        u_v_i32 vx;
        for (int k = 0; k < U_V_I32_LANES; k++) vx[k] = x[i + k];
        acc += vx;                            /* parallel lane accumulation */
    }
    int32_t total = 0;
    for (int k = 0; k < U_V_I32_LANES; k++) total += acc[k];
    for (; i < n; i++) total += x[i];         /* scalar tail */
    return total;
}

#endif /* U_SIMD_H */
