#pragma once
#include "types.h"
#include <cuda_runtime.h>

// =============================================================================
// secp256k1 constants
// =============================================================================
// p = FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F
// n = FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
// G.x = 79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798
// G.y = 483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8

__constant__ Point_Affine d_G = {
    // G.x
    { 0x59F2815B16F81798ULL, 0x029BFCDB2DCE28D9ULL,
      0x55A06295CE870B07ULL, 0x79BE667EF9DCBBACULL },
    // G.y
    { 0x9C47D08FFB10D4B8ULL, 0xFD17B448A6855419ULL,
      0x5DA4FBFC0E1108A8ULL, 0x483ADA7726A3C465ULL }
};

// secp256k1 order n
__constant__ uint256_t d_secp256k1_n = {
    0xBFD25E8CD0364141ULL, 0xBAAEDCE6AF48A03BULL,
    0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL
};

// p = 2^256 - C  where C = 0x1000003D1
#define SECP256K1_C 0x1000003D1ULL

// =============================================================================
// 256-bit basic ops (device)
// =============================================================================

__device__ __forceinline__ bool uint256_is_zero(const uint256_t& a) {
    return (a.limbs[0] | a.limbs[1] | a.limbs[2] | a.limbs[3]) == 0;
}

// =============================================================================
// PTX-optimized field arithmetic (mod p)
// =============================================================================

__device__ __forceinline__ uint256_t field_reduce(const uint256_t& a) {
    uint256_t r;
    uint64_t borrow;
    asm("sub.cc.u64  %0, %5, %9;\n\t"
        "subc.cc.u64 %1, %6, %10;\n\t"
        "subc.cc.u64 %2, %7, %11;\n\t"
        "subc.cc.u64 %3, %8, %12;\n\t"
        "subc.u64    %4, 0, 0;\n\t"
        : "=l"(r.limbs[0]), "=l"(r.limbs[1]), "=l"(r.limbs[2]), "=l"(r.limbs[3]), "=l"(borrow)
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]),
          "l"(0xFFFFFFFEFFFFFC2FULL), "l"(0xFFFFFFFFFFFFFFFFULL),
          "l"(0xFFFFFFFFFFFFFFFFULL), "l"(0xFFFFFFFFFFFFFFFFULL));
    if (borrow) return a;
    return r;
}

__device__ __forceinline__ uint256_t field_add(const uint256_t& a, const uint256_t& b) {
    uint256_t r;
    uint64_t carry;
    asm("add.cc.u64  %0, %5, %9;\n\t"
        "addc.cc.u64 %1, %6, %10;\n\t"
        "addc.cc.u64 %2, %7, %11;\n\t"
        "addc.cc.u64 %3, %8, %12;\n\t"
        "addc.u64    %4, 0, 0;\n\t"
        : "=l"(r.limbs[0]), "=l"(r.limbs[1]), "=l"(r.limbs[2]), "=l"(r.limbs[3]), "=l"(carry)
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]),
          "l"(b.limbs[0]), "l"(b.limbs[1]), "l"(b.limbs[2]), "l"(b.limbs[3]));
    if (carry) {
        asm("add.cc.u64  %0, %0, %4;\n\t"
            "addc.cc.u64 %1, %1, 0;\n\t"
            "addc.cc.u64 %2, %2, 0;\n\t"
            "addc.u64    %3, %3, 0;\n\t"
            : "+l"(r.limbs[0]), "+l"(r.limbs[1]), "+l"(r.limbs[2]), "+l"(r.limbs[3])
            : "l"(SECP256K1_C));
    }
    return field_reduce(r);
}

__device__ __forceinline__ uint256_t field_sub(const uint256_t& a, const uint256_t& b) {
    uint256_t r;
    uint64_t borrow;
    asm("sub.cc.u64  %0, %5, %9;\n\t"
        "subc.cc.u64 %1, %6, %10;\n\t"
        "subc.cc.u64 %2, %7, %11;\n\t"
        "subc.cc.u64 %3, %8, %12;\n\t"
        "subc.u64    %4, 0, 0;\n\t"
        : "=l"(r.limbs[0]), "=l"(r.limbs[1]), "=l"(r.limbs[2]), "=l"(r.limbs[3]), "=l"(borrow)
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]),
          "l"(b.limbs[0]), "l"(b.limbs[1]), "l"(b.limbs[2]), "l"(b.limbs[3]));
    if (borrow) {
        asm("add.cc.u64  %0, %0, %4;\n\t"
            "addc.cc.u64 %1, %1, %5;\n\t"
            "addc.cc.u64 %2, %2, %6;\n\t"
            "addc.u64    %3, %3, %7;\n\t"
            : "+l"(r.limbs[0]), "+l"(r.limbs[1]), "+l"(r.limbs[2]), "+l"(r.limbs[3])
            : "l"(0xFFFFFFFEFFFFFC2FULL), "l"(0xFFFFFFFFFFFFFFFFULL),
              "l"(0xFFFFFFFFFFFFFFFFULL), "l"(0xFFFFFFFFFFFFFFFFULL));
    }
    return r;
}

// =============================================================================
// PTX 256x256 -> 512 multiplication (4x4 64-bit schoolbook)
// =============================================================================
__device__ __forceinline__ void mul256_full(const uint256_t& a, const uint256_t& b, uint64_t r[8]) {
    asm("{\n\t"
        ".reg .u64 a0, a1, a2, a3, b0, b1, b2, b3;\n\t"
        ".reg .u64 r0, r1, r2, r3, r4, r5, r6, r7;\n\t"
        ".reg .u64 t0, t1, t2, t3, t4;\n\t"
        "mov.u64 a0, %8;\n\t"  "mov.u64 a1, %9;\n\t"
        "mov.u64 a2, %10;\n\t" "mov.u64 a3, %11;\n\t"
        "mov.u64 b0, %12;\n\t" "mov.u64 b1, %13;\n\t"
        "mov.u64 b2, %14;\n\t" "mov.u64 b3, %15;\n\t"
        // Row 0
        "mul.lo.u64     r0, a0, b0;\n\t"
        "mul.hi.u64     r1, a0, b0;\n\t"
        "mad.lo.cc.u64  r1, a0, b1, r1;\n\t"
        "madc.hi.cc.u64 r2, a0, b1, 0;\n\t"
        "mad.lo.cc.u64  r2, a0, b2, r2;\n\t"
        "madc.hi.cc.u64 r3, a0, b2, 0;\n\t"
        "mad.lo.cc.u64  r3, a0, b3, r3;\n\t"
        "madc.hi.u64    r4, a0, b3, 0;\n\t"
        // Row 1
        "mul.lo.u64     t0, a1, b0;\n\t"
        "mul.hi.u64     t1, a1, b0;\n\t"
        "mad.lo.cc.u64  t1, a1, b1, t1;\n\t"
        "madc.hi.cc.u64 t2, a1, b1, 0;\n\t"
        "mad.lo.cc.u64  t2, a1, b2, t2;\n\t"
        "madc.hi.cc.u64 t3, a1, b2, 0;\n\t"
        "mad.lo.cc.u64  t3, a1, b3, t3;\n\t"
        "madc.hi.u64    t4, a1, b3, 0;\n\t"
        "add.cc.u64     r1, r1, t0;\n\t"
        "addc.cc.u64    r2, r2, t1;\n\t"
        "addc.cc.u64    r3, r3, t2;\n\t"
        "addc.cc.u64    r4, r4, t3;\n\t"
        "addc.u64       r5, t4, 0;\n\t"
        // Row 2
        "mul.lo.u64     t0, a2, b0;\n\t"
        "mul.hi.u64     t1, a2, b0;\n\t"
        "mad.lo.cc.u64  t1, a2, b1, t1;\n\t"
        "madc.hi.cc.u64 t2, a2, b1, 0;\n\t"
        "mad.lo.cc.u64  t2, a2, b2, t2;\n\t"
        "madc.hi.cc.u64 t3, a2, b2, 0;\n\t"
        "mad.lo.cc.u64  t3, a2, b3, t3;\n\t"
        "madc.hi.u64    t4, a2, b3, 0;\n\t"
        "add.cc.u64     r2, r2, t0;\n\t"
        "addc.cc.u64    r3, r3, t1;\n\t"
        "addc.cc.u64    r4, r4, t2;\n\t"
        "addc.cc.u64    r5, r5, t3;\n\t"
        "addc.u64       r6, t4, 0;\n\t"
        // Row 3
        "mul.lo.u64     t0, a3, b0;\n\t"
        "mul.hi.u64     t1, a3, b0;\n\t"
        "mad.lo.cc.u64  t1, a3, b1, t1;\n\t"
        "madc.hi.cc.u64 t2, a3, b1, 0;\n\t"
        "mad.lo.cc.u64  t2, a3, b2, t2;\n\t"
        "madc.hi.cc.u64 t3, a3, b2, 0;\n\t"
        "mad.lo.cc.u64  t3, a3, b3, t3;\n\t"
        "madc.hi.u64    t4, a3, b3, 0;\n\t"
        "add.cc.u64     r3, r3, t0;\n\t"
        "addc.cc.u64    r4, r4, t1;\n\t"
        "addc.cc.u64    r5, r5, t2;\n\t"
        "addc.cc.u64    r6, r6, t3;\n\t"
        "addc.u64       r7, t4, 0;\n\t"
        // Store
        "mov.u64 %0, r0;\n\t" "mov.u64 %1, r1;\n\t"
        "mov.u64 %2, r2;\n\t" "mov.u64 %3, r3;\n\t"
        "mov.u64 %4, r4;\n\t" "mov.u64 %5, r5;\n\t"
        "mov.u64 %6, r6;\n\t" "mov.u64 %7, r7;\n\t"
        "}\n\t"
        : "=l"(r[0]), "=l"(r[1]), "=l"(r[2]), "=l"(r[3]),
          "=l"(r[4]), "=l"(r[5]), "=l"(r[6]), "=l"(r[7])
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]),
          "l"(b.limbs[0]), "l"(b.limbs[1]), "l"(b.limbs[2]), "l"(b.limbs[3]));
}

// Fast reduction mod p = 2^256 - C for secp256k1
__device__ __forceinline__ uint256_t field_reduce_512(const uint64_t r[8]) {
    uint64_t hc0, hc1, hc2, hc3, hc4;
    asm("{\n\t"
        ".reg .u64 c;\n\t"
        "mul.lo.u64     %0, %5, %9;\n\t"
        "mul.hi.u64     c,  %5, %9;\n\t"
        "mad.lo.cc.u64  %1, %6, %9, c;\n\t"
        "madc.hi.cc.u64 c,  %6, %9, 0;\n\t"
        "mad.lo.cc.u64  %2, %7, %9, c;\n\t"
        "madc.hi.cc.u64 c,  %7, %9, 0;\n\t"
        "mad.lo.cc.u64  %3, %8, %9, c;\n\t"
        "madc.hi.u64    %4, %8, %9, 0;\n\t"
        "}\n\t"
        : "=l"(hc0), "=l"(hc1), "=l"(hc2), "=l"(hc3), "=l"(hc4)
        : "l"(r[4]), "l"(r[5]), "l"(r[6]), "l"(r[7]), "l"(SECP256K1_C));

    uint64_t res0, res1, res2, res3, res4;
    asm("add.cc.u64  %0, %5, %9;\n\t"
        "addc.cc.u64 %1, %6, %10;\n\t"
        "addc.cc.u64 %2, %7, %11;\n\t"
        "addc.cc.u64 %3, %8, %12;\n\t"
        "addc.u64    %4, 0, %13;\n\t"
        : "=l"(res0), "=l"(res1), "=l"(res2), "=l"(res3), "=l"(res4)
        : "l"(r[0]), "l"(r[1]), "l"(r[2]), "l"(r[3]),
          "l"(hc0), "l"(hc1), "l"(hc2), "l"(hc3), "l"(hc4));

    if (res4 > 0) {
        uint64_t extra_lo = res4 * SECP256K1_C;
        uint64_t extra_hi = __umul64hi(res4, SECP256K1_C);
        asm("add.cc.u64  %0, %0, %4;\n\t"
            "addc.cc.u64 %1, %1, %5;\n\t"
            "addc.cc.u64 %2, %2, 0;\n\t"
            "addc.u64    %3, %3, 0;\n\t"
            : "+l"(res0), "+l"(res1), "+l"(res2), "+l"(res3)
            : "l"(extra_lo), "l"(extra_hi));
    }

    uint256_t result = {res0, res1, res2, res3};
    return field_reduce(result);
}

// Field multiplication: a * b mod p
__device__ __forceinline__ uint256_t field_mul(const uint256_t& a, const uint256_t& b) {
    uint64_t r[8];
    mul256_full(a, b, r);
    return field_reduce_512(r);
}

// Dedicated field squaring: exploits a*a symmetry
__device__ __forceinline__ uint256_t field_sqr(const uint256_t& a) {
    uint64_t r[8];
    asm("{\n\t"
        ".reg .u64 a0, a1, a2, a3;\n\t"
        ".reg .u64 r0, r1, r2, r3, r4, r5, r6, r7;\n\t"
        ".reg .u64 ca0, ca1, ca2, ca3;\n\t"
        ".reg .u64 cb0, cb1, cb2, cb3;\n\t"
        ".reg .u64 ov;\n\t"
        "mov.u64 a0, %8;\n\t"  "mov.u64 a1, %9;\n\t"
        "mov.u64 a2, %10;\n\t" "mov.u64 a3, %11;\n\t"
        // Square terms
        "mul.lo.u64  r0, a0, a0;\n\t" "mul.hi.u64  r1, a0, a0;\n\t"
        "mul.lo.u64  r2, a1, a1;\n\t" "mul.hi.u64  r3, a1, a1;\n\t"
        "mul.lo.u64  r4, a2, a2;\n\t" "mul.hi.u64  r5, a2, a2;\n\t"
        "mul.lo.u64  r6, a3, a3;\n\t" "mul.hi.u64  r7, a3, a3;\n\t"
        // Chain A: a0*{a1,a2,a3}
        "mul.lo.u64      ca0, a0, a1;\n\t"
        "mul.hi.u64      ca1, a0, a1;\n\t"
        "mad.lo.cc.u64   ca1, a0, a2, ca1;\n\t"
        "madc.hi.cc.u64  ca2, a0, a2, 0;\n\t"
        "mad.lo.cc.u64   ca2, a0, a3, ca2;\n\t"
        "madc.hi.u64     ca3, a0, a3, 0;\n\t"
        // Chain B: a1*{a2,a3}, a2*a3
        "mul.lo.u64      cb0, a1, a2;\n\t"
        "mul.hi.u64      cb1, a1, a2;\n\t"
        "mad.lo.cc.u64   cb1, a1, a3, cb1;\n\t"
        "madc.hi.cc.u64  cb2, a1, a3, 0;\n\t"
        "mad.lo.cc.u64   cb2, a2, a3, cb2;\n\t"
        "madc.hi.u64     cb3, a2, a3, 0;\n\t"
        // Merge chains
        "add.cc.u64  ca2, ca2, cb0;\n\t"
        "addc.cc.u64 ca3, ca3, cb1;\n\t"
        "addc.cc.u64 cb2, cb2, 0;\n\t"
        "addc.u64    cb3, cb3, 0;\n\t"
        // Double cross-products
        "add.cc.u64  ca0, ca0, ca0;\n\t"
        "addc.cc.u64 ca1, ca1, ca1;\n\t"
        "addc.cc.u64 ca2, ca2, ca2;\n\t"
        "addc.cc.u64 ca3, ca3, ca3;\n\t"
        "addc.cc.u64 cb2, cb2, cb2;\n\t"
        "addc.cc.u64 cb3, cb3, cb3;\n\t"
        "addc.u64    ov,  0,   0;\n\t"
        // Add to square terms
        "add.cc.u64  r1, r1, ca0;\n\t"
        "addc.cc.u64 r2, r2, ca1;\n\t"
        "addc.cc.u64 r3, r3, ca2;\n\t"
        "addc.cc.u64 r4, r4, ca3;\n\t"
        "addc.cc.u64 r5, r5, cb2;\n\t"
        "addc.cc.u64 r6, r6, cb3;\n\t"
        "addc.u64    r7, r7, ov;\n\t"
        "mov.u64 %0, r0;\n\t" "mov.u64 %1, r1;\n\t"
        "mov.u64 %2, r2;\n\t" "mov.u64 %3, r3;\n\t"
        "mov.u64 %4, r4;\n\t" "mov.u64 %5, r5;\n\t"
        "mov.u64 %6, r6;\n\t" "mov.u64 %7, r7;\n\t"
        "}\n\t"
        : "=l"(r[0]), "=l"(r[1]), "=l"(r[2]), "=l"(r[3]),
          "=l"(r[4]), "=l"(r[5]), "=l"(r[6]), "=l"(r[7])
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]));
    return field_reduce_512(r);
}

// Field inversion: a^(p-2) mod p (Fermat's little theorem)
__device__ uint256_t field_inv(const uint256_t& a) {
    uint256_t x2, x3, x6, x9, x11, x22, x44, x88, x176, x220, x223;
    uint256_t t;

    x2 = field_sqr(a);
    x2 = field_mul(x2, a);

    x3 = field_sqr(x2);
    x3 = field_mul(x3, a);

    x6 = x3;
    for (int i = 0; i < 3; i++) x6 = field_sqr(x6);
    x6 = field_mul(x6, x3);

    x9 = x6;
    for (int i = 0; i < 3; i++) x9 = field_sqr(x9);
    x9 = field_mul(x9, x3);

    x11 = x9;
    for (int i = 0; i < 2; i++) x11 = field_sqr(x11);
    x11 = field_mul(x11, x2);

    x22 = x11;
    for (int i = 0; i < 11; i++) x22 = field_sqr(x22);
    x22 = field_mul(x22, x11);

    x44 = x22;
    for (int i = 0; i < 22; i++) x44 = field_sqr(x44);
    x44 = field_mul(x44, x22);

    x88 = x44;
    for (int i = 0; i < 44; i++) x88 = field_sqr(x88);
    x88 = field_mul(x88, x44);

    x176 = x88;
    for (int i = 0; i < 88; i++) x176 = field_sqr(x176);
    x176 = field_mul(x176, x88);

    x220 = x176;
    for (int i = 0; i < 44; i++) x220 = field_sqr(x220);
    x220 = field_mul(x220, x44);

    x223 = x220;
    for (int i = 0; i < 3; i++) x223 = field_sqr(x223);
    x223 = field_mul(x223, x3);

    t = x223;
    for (int i = 0; i < 23; i++) t = field_sqr(t);
    t = field_mul(t, x22);
    for (int i = 0; i < 5; i++) t = field_sqr(t);
    t = field_mul(t, a);
    for (int i = 0; i < 3; i++) t = field_sqr(t);
    t = field_mul(t, x2);
    for (int i = 0; i < 2; i++) t = field_sqr(t);
    t = field_mul(t, a);

    return t;
}

// =============================================================================
// Point operations (Jacobian coordinates)
// =============================================================================

__device__ Point_Jacobian point_double(const Point_Jacobian& P) {
    if (uint256_is_zero(P.Y)) {
        return { {0,0,0,0}, {0,0,0,0}, {0,0,0,0} };
    }

    uint256_t YY = field_sqr(P.Y);
    uint256_t S  = field_mul(P.X, YY);
    S = field_add(S, S);
    S = field_add(S, S);

    uint256_t M = field_sqr(P.X);
    uint256_t tmp = M;
    M = field_add(M, tmp);
    M = field_add(M, tmp);

    uint256_t X3 = field_sqr(M);
    X3 = field_sub(X3, S);
    X3 = field_sub(X3, S);

    uint256_t YYYY = field_sqr(YY);
    uint256_t Y3 = field_sub(S, X3);
    Y3 = field_mul(M, Y3);
    tmp = field_add(YYYY, YYYY);
    tmp = field_add(tmp, tmp);
    tmp = field_add(tmp, tmp);
    Y3 = field_sub(Y3, tmp);

    uint256_t Z3 = field_mul(P.Y, P.Z);
    Z3 = field_add(Z3, Z3);

    return { X3, Y3, Z3 };
}

__device__ Point_Jacobian point_add_mixed(const Point_Jacobian& P, const Point_Affine& Q) {
    if (uint256_is_zero(P.Z)) {
        uint256_t one = { 1, 0, 0, 0 };
        return { Q.x, Q.y, one };
    }

    uint256_t Z2 = field_sqr(P.Z);
    uint256_t Z3 = field_mul(Z2, P.Z);
    uint256_t U2 = field_mul(Q.x, Z2);
    uint256_t S2 = field_mul(Q.y, Z3);
    uint256_t H = field_sub(U2, P.X);
    uint256_t R = field_sub(S2, P.Y);

    if (uint256_is_zero(H)) {
        if (uint256_is_zero(R)) return point_double(P);
        return { {0,0,0,0}, {0,0,0,0}, {0,0,0,0} };
    }

    uint256_t HH  = field_sqr(H);
    uint256_t HHH = field_mul(HH, H);
    uint256_t V   = field_mul(P.X, HH);
    uint256_t X3 = field_sqr(R);
    X3 = field_sub(X3, HHH);
    X3 = field_sub(X3, V);
    X3 = field_sub(X3, V);
    uint256_t Y3 = field_sub(V, X3);
    Y3 = field_mul(R, Y3);
    uint256_t tmp = field_mul(P.Y, HHH);
    Y3 = field_sub(Y3, tmp);
    uint256_t Z3_val = field_mul(P.Z, H);

    return { X3, Y3, Z3_val };
}

__device__ Point_Affine point_to_affine(const Point_Jacobian& P) {
    uint256_t z_inv  = field_inv(P.Z);
    uint256_t z_inv2 = field_sqr(z_inv);
    uint256_t z_inv3 = field_mul(z_inv2, z_inv);
    Point_Affine r;
    r.x = field_mul(P.X, z_inv2);
    r.y = field_mul(P.Y, z_inv3);
    return r;
}

__device__ Point_Jacobian scalar_mult(const uint256_t& k, const Point_Affine& G) {
    Point_Jacobian R = { {0,0,0,0}, {0,0,0,0}, {0,0,0,0} };

    bool started = false;
    for (int word = 3; word >= 0; word--) {
        for (int bit = 63; bit >= 0; bit--) {
            if (started) R = point_double(R);
            if ((k.limbs[word] >> bit) & 1) {
                R = point_add_mixed(R, G);
                started = true;
            }
        }
    }
    return R;
}

// =============================================================================
// Serialization
// =============================================================================

__device__ __forceinline__ void uint256_to_be32(const uint256_t& v, uint8_t out[32]) {
    for (int i = 0; i < 4; i++) {
        uint64_t limb = v.limbs[3 - i];
        out[i*8 + 0] = (uint8_t)(limb >> 56);
        out[i*8 + 1] = (uint8_t)(limb >> 48);
        out[i*8 + 2] = (uint8_t)(limb >> 40);
        out[i*8 + 3] = (uint8_t)(limb >> 32);
        out[i*8 + 4] = (uint8_t)(limb >> 24);
        out[i*8 + 5] = (uint8_t)(limb >> 16);
        out[i*8 + 6] = (uint8_t)(limb >> 8);
        out[i*8 + 7] = (uint8_t)(limb);
    }
}

__device__ __forceinline__ void serialize_compressed_pubkey(const Point_Affine& pt, uint8_t out[33]) {
    out[0] = (pt.y.limbs[0] & 1) ? 0x03 : 0x02;
    uint256_to_be32(pt.x, out + 1);
}

__device__ __forceinline__ void serialize_uncompressed_pubkey(const Point_Affine& pt, uint8_t out[65]) {
    out[0] = 0x04;
    uint256_to_be32(pt.x, out + 1);
    uint256_to_be32(pt.y, out + 33);
}
