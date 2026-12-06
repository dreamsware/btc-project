#ifndef DEVICE_MATH_H
#define DEVICE_MATH_H

#include "unified_types.h"
#include "secp256k1_params.h"

// =============================================================================
// SECP256K1 Curve Constants (Device-side)
// =============================================================================

extern __constant__ uint256_t d_SECP256K1_P;        // Prime field modulus
extern __constant__ uint256_t d_SECP256K1_N;        // Curve order

// =============================================================================
// uint256_t Basic Operations
// =============================================================================

__device__ __forceinline__ bool device_uint256_lt(const uint256_t& a, const uint256_t& b) {
    if (a.limbs[3] != b.limbs[3]) return a.limbs[3] < b.limbs[3];
    if (a.limbs[2] != b.limbs[2]) return a.limbs[2] < b.limbs[2];
    if (a.limbs[1] != b.limbs[1]) return a.limbs[1] < b.limbs[1];
    return a.limbs[0] < b.limbs[0];
}

__device__ __forceinline__ bool device_uint256_gte(const uint256_t& a, const uint256_t& b) {
    return !device_uint256_lt(a, b);
}

__device__ __forceinline__ bool device_uint256_equals(const uint256_t& a, const uint256_t& b) {
    return (a.limbs[0] == b.limbs[0] && a.limbs[1] == b.limbs[1] &&
            a.limbs[2] == b.limbs[2] && a.limbs[3] == b.limbs[3]);
}

// Addition with carry detection
__device__ __forceinline__ uint256_t device_uint256_add(const uint256_t& a, const uint256_t& b) {
    uint256_t result;
    unsigned __int128 carry = 0;

    #pragma unroll
    for (int i = 0; i < 4; i++) {
        carry += (unsigned __int128)a.limbs[i] + b.limbs[i];
        result.limbs[i] = (uint64_t)carry;
        carry >>= 64;
    }

    return result;
}

// Addition returning carry
__device__ __forceinline__ uint256_t device_uint256_add_carry(const uint256_t& a, const uint256_t& b, uint64_t* carry_out) {
    uint256_t result;
    unsigned __int128 carry = 0;

    #pragma unroll
    for (int i = 0; i < 4; i++) {
        carry += (unsigned __int128)a.limbs[i] + b.limbs[i];
        result.limbs[i] = (uint64_t)carry;
        carry >>= 64;
    }

    *carry_out = (uint64_t)carry;
    return result;
}

__device__ __forceinline__ uint256_t device_uint256_sub(const uint256_t& a, const uint256_t& b) {
    uint256_t result;
    unsigned __int128 borrow = 0;

    #pragma unroll
    for (int i = 0; i < 4; i++) {
        unsigned __int128 temp = (unsigned __int128)a.limbs[i] - b.limbs[i] - borrow;
        result.limbs[i] = (uint64_t)temp;
        borrow = (temp >> 127) ? 1 : 0;
    }

    return result;
}

__device__ __forceinline__ uint256_t device_uint256_shr(const uint256_t& a, int shift) {
    if (shift != 1) return a;
    uint256_t res;
    res.limbs[0] = (a.limbs[0] >> 1) | (a.limbs[1] << 63);
    res.limbs[1] = (a.limbs[1] >> 1) | (a.limbs[2] << 63);
    res.limbs[2] = (a.limbs[2] >> 1) | (a.limbs[3] << 63);
    res.limbs[3] = (a.limbs[3] >> 1);
    return res;
}

__device__ __forceinline__ bool device_uint256_is_zero(const uint256_t& a) {
    return (a.limbs[0] == 0 && a.limbs[1] == 0 &&
            a.limbs[2] == 0 && a.limbs[3] == 0);
}

__device__ __forceinline__ bool device_uint256_is_odd(const uint256_t& a) {
    return (a.limbs[0] & 1ULL) != 0ULL;
}

__device__ __forceinline__ uint64_t device_uint256_mod_u64(const uint256_t& a, uint64_t mod) {
    uint64_t res = 0;
    for (int i = 3; i >= 0; i--) {
        unsigned __int128 temp = ((unsigned __int128)res << 64) | a.limbs[i];
        res = (uint64_t)(temp % mod);
    }
    return res;
}

// =============================================================================
// Modular Arithmetic (generic modulus — used for mod-N distance arithmetic)
// =============================================================================

__device__ __forceinline__ uint256_t device_mod_add(const uint256_t& a,
                                                    const uint256_t& b,
                                                    const uint256_t& mod) {
    uint256_t sum = device_uint256_add(a, b);

    if (device_uint256_gte(sum, mod) || device_uint256_lt(sum, a)) {
        sum = device_uint256_sub(sum, mod);
    }
    return sum;
}

__device__ __forceinline__ uint256_t device_mod_sub(const uint256_t& a,
                                                    const uint256_t& b,
                                                    const uint256_t& mod) {
    if (device_uint256_lt(a, b)) {
        uint256_t temp = device_uint256_sub(mod, b);
        return device_uint256_add(temp, a);
    }
    return device_uint256_sub(a, b);
}

// =============================================================================
// 192-bit Signed Distance Arithmetic (RCKangaroo-style)
// Replaces device_mod_add/device_mod_sub for per-hop distance accumulation.
// Only at DP events do we convert to full mod-N using dist192_to_mod_n.
// 3 PTX instructions vs ~16 for device_mod_add → ~13 instructions saved per hop.
// Safe for puzzles up to ~190 bits.
// =============================================================================

__device__ __forceinline__ void dist192_add(uint64_t* d, const uint256_t& val) {
    asm("add.cc.u64  %0, %3, %6;\n\t"
        "addc.cc.u64 %1, %4, %7;\n\t"
        "addc.u64    %2, %5, %8;\n\t"
        : "=l"(d[0]), "=l"(d[1]), "=l"(d[2])
        : "l"(d[0]), "l"(d[1]), "l"(d[2]),
          "l"(val.limbs[0]), "l"(val.limbs[1]), "l"(val.limbs[2]));
}

__device__ __forceinline__ void dist192_sub(uint64_t* d, const uint256_t& val) {
    asm("sub.cc.u64  %0, %3, %6;\n\t"
        "subc.cc.u64 %1, %4, %7;\n\t"
        "subc.u64    %2, %5, %8;\n\t"
        : "=l"(d[0]), "=l"(d[1]), "=l"(d[2])
        : "l"(d[0]), "l"(d[1]), "l"(d[2]),
          "l"(val.limbs[0]), "l"(val.limbs[1]), "l"(val.limbs[2]));
}

// 128-bit compact versions: jump distances stored as (lo, hi) instead of uint256_t.
// Saves 8KB shared memory per block (s_jdist: 16KB → 8KB) → more L1 data cache.
// Safe for puzzles up to 128 bits (jump distances ≤ 2^67 for puzzle 135).
__device__ __forceinline__ void dist192_add_128(uint64_t* d, uint64_t lo, uint64_t hi) {
    asm("add.cc.u64  %0, %3, %6;\n\t"
        "addc.cc.u64 %1, %4, %7;\n\t"
        "addc.u64    %2, %5, 0;\n\t"
        : "=l"(d[0]), "=l"(d[1]), "=l"(d[2])
        : "l"(d[0]), "l"(d[1]), "l"(d[2]),
          "l"(lo), "l"(hi));
}

__device__ __forceinline__ void dist192_sub_128(uint64_t* d, uint64_t lo, uint64_t hi) {
    asm("sub.cc.u64  %0, %3, %6;\n\t"
        "subc.cc.u64 %1, %4, %7;\n\t"
        "subc.u64    %2, %5, 0;\n\t"
        : "=l"(d[0]), "=l"(d[1]), "=l"(d[2])
        : "l"(d[0]), "l"(d[1]), "l"(d[2]),
          "l"(lo), "l"(hi));
}

// Convert 192-bit signed distance → 256-bit mod-N (only at DP events)
__device__ __forceinline__ uint256_t dist192_to_mod_n(const uint64_t* d,
                                                      const uint256_t& n) {
    uint256_t result;
    result.limbs[0] = d[0];
    result.limbs[1] = d[1];
    result.limbs[2] = d[2];
    if ((int64_t)d[2] < 0) {
        // Negative: sign-extend to 256-bit, add N
        result.limbs[3] = 0xFFFFFFFFFFFFFFFFULL;
        result = device_uint256_add(result, n);
    } else {
        result.limbs[3] = 0;
    }
    return result;
}

__device__ __forceinline__ uint256_t device_mod_div2(const uint256_t& a,
                                                     const uint256_t& mod) {
    uint256_t x = a;
    if (device_uint256_is_odd(x)) {
        x = device_mod_add(x, mod, mod);
    }
    return device_uint256_shr(x, 1);
}

// =============================================================================
// Schoolbook Modular Multiplication (a * b) mod M — for general modulus (e.g. N)
// Uses secp256k1 fast reduction: P = 2^256 - 2^32 - 977
// =============================================================================

static __device__ __noinline__ uint256_t device_mod_mul_schoolbook(const uint256_t& a,
                                                    const uint256_t& b,
                                                    const uint256_t& mod) {
    // 1) Full 512-bit product using schoolbook multiplication
    uint64_t t[8] = {0, 0, 0, 0, 0, 0, 0, 0};

    #pragma unroll
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 carry = 0;
        #pragma unroll
        for (int j = 0; j < 4; ++j) {
            unsigned __int128 prod = (unsigned __int128)a.limbs[i] * b.limbs[j];
            prod += t[i + j];
            prod += carry;
            t[i + j] = (uint64_t)prod;
            carry = prod >> 64;
        }
        t[i + 4] += (uint64_t)carry;
    }

    // Split into low (256 bits) and high (256 bits)
    uint256_t low  = {{t[0], t[1], t[2], t[3]}};
    uint256_t high = {{t[4], t[5], t[6], t[7]}};

    // 2) secp256k1 reduction: if x = low + high * 2^256
    //    then x mod P = low + high * (2^32 + 977) mod P
    //
    //    We do this iteratively until result < P

    const uint64_t C_LO = 977ULL;

    // Iterate reduction (usually 1-2 iterations suffice)
    for (int iter = 0; iter < 3; ++iter) {
        if (device_uint256_is_zero(high)) break;

        // Compute high * 977
        uint256_t h_mul_977;
        unsigned __int128 carry = 0;
        #pragma unroll
        for (int i = 0; i < 4; ++i) {
            carry += (unsigned __int128)high.limbs[i] * C_LO;
            h_mul_977.limbs[i] = (uint64_t)carry;
            carry >>= 64;
        }
        uint64_t carry_977 = (uint64_t)carry;

        // Compute high * 2^32 = (high << 32)
        // This produces 288 bits: 256 bits in h_shift + 32 bits overflow
        uint256_t h_shift;
        h_shift.limbs[0] = (high.limbs[0] << 32);
        h_shift.limbs[1] = (high.limbs[1] << 32) | (high.limbs[0] >> 32);
        h_shift.limbs[2] = (high.limbs[2] << 32) | (high.limbs[1] >> 32);
        h_shift.limbs[3] = (high.limbs[3] << 32) | (high.limbs[2] >> 32);
        uint64_t overflow_32 = high.limbs[3] >> 32;

        // Sum: low + h_shift + h_mul_977
        uint64_t c1 = 0, c2 = 0;
        low = device_uint256_add_carry(low, h_shift, &c1);
        low = device_uint256_add_carry(low, h_mul_977, &c2);

        // Total carry into high part
        uint64_t total_carry = c1 + c2 + overflow_32 + carry_977;

        // The new "high" is just the carry (much smaller now)
        high = {{total_carry, 0, 0, 0}};
    }

    // 3) Final reduction: subtract P while result >= P
    while (device_uint256_gte(low, mod)) {
        low = device_uint256_sub(low, mod);
    }

    return low;
}

// =============================================================================
// PTX-optimized field arithmetic (mod p) for secp256k1
// p = 2^256 - C, where C = 0x1000003D1
// Ported from brute/include/ecc.cuh — SOTA direct field arithmetic
// =============================================================================

#define SECP256K1_C 0x1000003D1ULL

// Reduce: if a >= p, return a - p (branchless via PTX sub + select)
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
    // borrow = 0xFFFF...F if a < p (underflow), 0 if a >= p
    if (borrow) return a;
    return r;
}

// Field addition: (a + b) mod p — PTX carry chain + overflow reduction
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
        // 2^256 + r ≡ r + C (mod p), where C = 0x1000003D1
        asm("add.cc.u64  %0, %0, %4;\n\t"
            "addc.cc.u64 %1, %1, 0;\n\t"
            "addc.cc.u64 %2, %2, 0;\n\t"
            "addc.u64    %3, %3, 0;\n\t"
            : "+l"(r.limbs[0]), "+l"(r.limbs[1]), "+l"(r.limbs[2]), "+l"(r.limbs[3])
            : "l"(SECP256K1_C));
    }

    return field_reduce(r);
}

// Field subtraction: (a - b) mod p — PTX sub + conditional p-add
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
        // a < b: add p to get (a - b + p)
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
// PTX 256x256 → 512 multiplication (4x4 64-bit schoolbook, 16 mul64)
// =============================================================================

__device__ __forceinline__ void mul256_full(const uint256_t& a, const uint256_t& b, uint64_t r[8]) {
    asm("{\n\t"
        ".reg .u64 a0, a1, a2, a3, b0, b1, b2, b3;\n\t"
        ".reg .u64 r0, r1, r2, r3, r4, r5, r6, r7;\n\t"
        ".reg .u64 t0, t1, t2, t3, t4;\n\t"

        // Load inputs
        "mov.u64 a0, %8;\n\t"
        "mov.u64 a1, %9;\n\t"
        "mov.u64 a2, %10;\n\t"
        "mov.u64 a3, %11;\n\t"
        "mov.u64 b0, %12;\n\t"
        "mov.u64 b1, %13;\n\t"
        "mov.u64 b2, %14;\n\t"
        "mov.u64 b3, %15;\n\t"

        // Row 0: r[0..4] = a0 * b[0..3]
        "mul.lo.u64     r0, a0, b0;\n\t"
        "mul.hi.u64     r1, a0, b0;\n\t"
        "mad.lo.cc.u64  r1, a0, b1, r1;\n\t"
        "madc.hi.cc.u64 r2, a0, b1, 0;\n\t"
        "mad.lo.cc.u64  r2, a0, b2, r2;\n\t"
        "madc.hi.cc.u64 r3, a0, b2, 0;\n\t"
        "mad.lo.cc.u64  r3, a0, b3, r3;\n\t"
        "madc.hi.u64    r4, a0, b3, 0;\n\t"

        // Row 1: compute a1*b[0..3] → t[0..4], add to r[1..5]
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

        // Row 2: compute a2*b[0..3] → t[0..4], add to r[2..6]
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

        // Row 3: compute a3*b[0..3] → t[0..4], add to r[3..7]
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

        // Store outputs
        "mov.u64 %0, r0;\n\t"
        "mov.u64 %1, r1;\n\t"
        "mov.u64 %2, r2;\n\t"
        "mov.u64 %3, r3;\n\t"
        "mov.u64 %4, r4;\n\t"
        "mov.u64 %5, r5;\n\t"
        "mov.u64 %6, r6;\n\t"
        "mov.u64 %7, r7;\n\t"
        "}\n\t"
        : "=l"(r[0]), "=l"(r[1]), "=l"(r[2]), "=l"(r[3]),
          "=l"(r[4]), "=l"(r[5]), "=l"(r[6]), "=l"(r[7])
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]),
          "l"(b.limbs[0]), "l"(b.limbs[1]), "l"(b.limbs[2]), "l"(b.limbs[3]));
}

// Fast reduction mod p = 2^256 - C for secp256k1
// Input: 512-bit number in r[0..7]
// Output: 256-bit result mod p
__device__ __forceinline__ uint256_t field_reduce_512(const uint64_t r[8]) {
    // result = lo + hi * C (mod p), where C = 0x1000003D1 (33 bits)
    // hi * C fits in 5 limbs (max ~289 bits)
    uint64_t hc0, hc1, hc2, hc3, hc4;
    asm("{\n\t"
        ".reg .u64 c;\n\t"
        "mul.lo.u64     %0, %5, %9;\n\t"       // hc0 = lo(r4*C)
        "mul.hi.u64     c,  %5, %9;\n\t"       // c   = hi(r4*C)
        "mad.lo.cc.u64  %1, %6, %9, c;\n\t"    // hc1 = lo(r5*C) + c
        "madc.hi.cc.u64 c,  %6, %9, 0;\n\t"    // c   = hi(r5*C) + carry
        "mad.lo.cc.u64  %2, %7, %9, c;\n\t"    // hc2 = lo(r6*C) + c
        "madc.hi.cc.u64 c,  %7, %9, 0;\n\t"    // c   = hi(r6*C) + carry
        "mad.lo.cc.u64  %3, %8, %9, c;\n\t"    // hc3 = lo(r7*C) + c
        "madc.hi.u64    %4, %8, %9, 0;\n\t"    // hc4 = hi(r7*C) + carry
        "}\n\t"
        : "=l"(hc0), "=l"(hc1), "=l"(hc2), "=l"(hc3), "=l"(hc4)
        : "l"(r[4]), "l"(r[5]), "l"(r[6]), "l"(r[7]), "l"(SECP256K1_C));

    // result = lo[0..3] + hc[0..4] (may be up to 289 bits)
    uint64_t res0, res1, res2, res3, res4;
    asm("add.cc.u64  %0, %5, %9;\n\t"
        "addc.cc.u64 %1, %6, %10;\n\t"
        "addc.cc.u64 %2, %7, %11;\n\t"
        "addc.cc.u64 %3, %8, %12;\n\t"
        "addc.u64    %4, 0, %13;\n\t"
        : "=l"(res0), "=l"(res1), "=l"(res2), "=l"(res3), "=l"(res4)
        : "l"(r[0]), "l"(r[1]), "l"(r[2]), "l"(r[3]),
          "l"(hc0), "l"(hc1), "l"(hc2), "l"(hc3), "l"(hc4));

    // Second reduction: if res4 > 0, fold again: res += res4 * C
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
// __noinline__ keeps register pressure low in callers (critical for occupancy)
static __device__ __noinline__ uint256_t field_mul(const uint256_t& a, const uint256_t& b) {
    uint64_t r[8];
    mul256_full(a, b, r);
    return field_reduce_512(r);
}

// =============================================================================
// u32-based Field Arithmetic Primitives (RC-style)
// mul.wide.u32 is a native 1-cycle instruction on Ampere consumer GPUs (SM 8.x)
// vs mul.lo/hi.u64 which are emulated as 3-5 INT32 ops each.
// Reference: RCKangaroo (RetiredCoder, GPLv3)
// =============================================================================

#define FM_MUL_WIDE_32(res, a, b)  asm volatile("mul.wide.u32 %0, %1, %2;" : "=l"(res) : "r"(a), "r"(b))
#define FM_ADD_CC_32(res, a, b)    asm volatile("add.cc.u32 %0, %1, %2;"   : "=r"(res) : "r"(a), "r"(b))
#define FM_ADDC_CC_32(res, a, b)   asm volatile("addc.cc.u32 %0, %1, %2;"  : "=r"(res) : "r"(a), "r"(b))
#define FM_ADDC_32(res, a, b)      asm volatile("addc.u32 %0, %1, %2;"     : "=r"(res) : "r"(a), "r"(b))
#define FM_ADD_CC_64(res, a, b)    asm volatile("add.cc.u64 %0, %1, %2;"   : "=l"(res) : "l"(a), "l"(b))
#define FM_ADDC_CC_64(res, a, b)   asm volatile("addc.cc.u64 %0, %1, %2;"  : "=l"(res) : "l"(a), "l"(b))
#define FM_ADDC_64(res, a, b)      asm volatile("addc.u64 %0, %1, %2;"     : "=l"(res) : "l"(a), "l"(b))
#define FM_P_INV32 0x000003D1u

// Multiply 256-bit value by secp256k1 reduction constant 0x1000003D1
// Input: val[0..7] (u32), Output: res[0..9] (u32, 320 bits)
static __device__ __forceinline__ void fm_mul_256_by_P0inv(uint32_t* res, const uint32_t* val) {
    uint64_t tmp64[7];
    uint32_t* tmp = (uint32_t*)tmp64;
    FM_MUL_WIDE_32(*(uint64_t*)res, val[0], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[0], val[1], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[1], val[2], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[2], val[3], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[3], val[4], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[4], val[5], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[5], val[6], FM_P_INV32);
    FM_MUL_WIDE_32(tmp64[6], val[7], FM_P_INV32);

    FM_ADD_CC_32 (res[1], res[1], tmp[0]);
    FM_ADDC_CC_32(res[2], tmp[1], tmp[2]);
    FM_ADDC_CC_32(res[3], tmp[3], tmp[4]);
    FM_ADDC_CC_32(res[4], tmp[5], tmp[6]);
    FM_ADDC_CC_32(res[5], tmp[7], tmp[8]);
    FM_ADDC_CC_32(res[6], tmp[9], tmp[10]);
    FM_ADDC_CC_32(res[7], tmp[11], tmp[12]);
    FM_ADDC_32   (res[8], tmp[13], 0);

    FM_ADD_CC_32 (res[1], res[1], val[0]);
    FM_ADDC_CC_32(res[2], res[2], val[1]);
    FM_ADDC_CC_32(res[3], res[3], val[2]);
    FM_ADDC_CC_32(res[4], res[4], val[3]);
    FM_ADDC_CC_32(res[5], res[5], val[4]);
    FM_ADDC_CC_32(res[6], res[6], val[5]);
    FM_ADDC_CC_32(res[7], res[7], val[6]);
    FM_ADDC_CC_32(res[8], res[8], val[7]);
    FM_ADDC_32   (res[9], 0, 0);
}

// Multiply 256-bit by 64-bit → 320-bit result
// Input: val256[0..3] (u64), val64 (u64), Output: res[0..4] (u64)
static __device__ __forceinline__ void fm_mul_256_by_64(uint64_t* res, const uint64_t* val256, uint64_t val64) {
    uint64_t tmp64[7];
    uint32_t* tmp = (uint32_t*)tmp64;
    uint32_t* rs = (uint32_t*)res;
    const uint32_t* a = (const uint32_t*)val256;
    const uint32_t* b = (const uint32_t*)&val64;

    FM_MUL_WIDE_32(res[0], a[0], b[0]);
    FM_MUL_WIDE_32(tmp64[0], a[1], b[0]);
    FM_MUL_WIDE_32(tmp64[1], a[2], b[0]);
    FM_MUL_WIDE_32(tmp64[2], a[3], b[0]);
    FM_MUL_WIDE_32(tmp64[3], a[4], b[0]);
    FM_MUL_WIDE_32(tmp64[4], a[5], b[0]);
    FM_MUL_WIDE_32(tmp64[5], a[6], b[0]);
    FM_MUL_WIDE_32(tmp64[6], a[7], b[0]);

    FM_ADD_CC_32 (rs[1], rs[1], tmp[0]);
    FM_ADDC_CC_32(rs[2], tmp[1], tmp[2]);
    FM_ADDC_CC_32(rs[3], tmp[3], tmp[4]);
    FM_ADDC_CC_32(rs[4], tmp[5], tmp[6]);
    FM_ADDC_CC_32(rs[5], tmp[7], tmp[8]);
    FM_ADDC_CC_32(rs[6], tmp[9], tmp[10]);
    FM_ADDC_CC_32(rs[7], tmp[11], tmp[12]);
    FM_ADDC_32   (rs[8], tmp[13], 0);

    uint64_t kk[7];
    uint32_t* k = (uint32_t*)kk;
    FM_MUL_WIDE_32(kk[0], a[0], b[1]);
    FM_MUL_WIDE_32(tmp64[0], a[1], b[1]);
    FM_MUL_WIDE_32(tmp64[1], a[2], b[1]);
    FM_MUL_WIDE_32(tmp64[2], a[3], b[1]);
    FM_MUL_WIDE_32(tmp64[3], a[4], b[1]);
    FM_MUL_WIDE_32(tmp64[4], a[5], b[1]);
    FM_MUL_WIDE_32(tmp64[5], a[6], b[1]);
    FM_MUL_WIDE_32(tmp64[6], a[7], b[1]);

    FM_ADD_CC_32 (k[1], k[1], tmp[0]);
    FM_ADDC_CC_32(k[2], tmp[1], tmp[2]);
    FM_ADDC_CC_32(k[3], tmp[3], tmp[4]);
    FM_ADDC_CC_32(k[4], tmp[5], tmp[6]);
    FM_ADDC_CC_32(k[5], tmp[7], tmp[8]);
    FM_ADDC_CC_32(k[6], tmp[9], tmp[10]);
    FM_ADDC_CC_32(k[7], tmp[11], tmp[12]);
    FM_ADDC_32   (k[8], tmp[13], 0);

    FM_ADD_CC_32 (rs[1], rs[1], k[0]);
    FM_ADDC_CC_32(rs[2], rs[2], k[1]);
    FM_ADDC_CC_32(rs[3], rs[3], k[2]);
    FM_ADDC_CC_32(rs[4], rs[4], k[3]);
    FM_ADDC_CC_32(rs[5], rs[5], k[4]);
    FM_ADDC_CC_32(rs[6], rs[6], k[5]);
    FM_ADDC_CC_32(rs[7], rs[7], k[6]);
    FM_ADDC_CC_32(rs[8], rs[8], k[7]);
    FM_ADDC_32   (rs[9], k[8], 0);
}

// Add 320-bit value to 256-bit accumulator (with carry into 5th limb)
static __device__ __forceinline__ void fm_add_320_to_256(uint64_t* res, const uint64_t* val) {
    FM_ADD_CC_64 (res[0], res[0], val[0]);
    FM_ADDC_CC_64(res[1], res[1], val[1]);
    FM_ADDC_CC_64(res[2], res[2], val[2]);
    FM_ADDC_CC_64(res[3], res[3], val[3]);
    FM_ADDC_64   (res[4], val[4], 0ULL);
}

// Inline field multiplication: (a × b) mod p using u32-based arithmetic
// Uses 74 mul.wide.u32 (1-cycle native) vs old 32 mul.lo/hi.u64 (3-5 cycles emulated)
static __device__ __forceinline__ uint256_t field_mul_i(const uint256_t& a, const uint256_t& b) {
    uint64_t buff[8], tmp[5], tmp2[2], tmp3;
    const uint64_t* val1 = a.limbs;
    const uint64_t* val2 = b.limbs;

    // Compute 512-bit product via 4× mul_256_by_64
    fm_mul_256_by_64(tmp, val1, val2[1]);
    fm_mul_256_by_64(buff, val1, val2[0]);
    fm_add_320_to_256(buff + 1, tmp);
    fm_mul_256_by_64(tmp, val1, val2[2]);
    fm_add_320_to_256(buff + 2, tmp);
    fm_mul_256_by_64(tmp, val1, val2[3]);
    fm_add_320_to_256(buff + 3, tmp);

    // Fast reduction mod p: multiply high 256 bits by 0x1000003D1
    fm_mul_256_by_P0inv((uint32_t*)tmp, (uint32_t*)(buff + 4));
    FM_ADD_CC_64 (buff[0], buff[0], tmp[0]);
    FM_ADDC_CC_64(buff[1], buff[1], tmp[1]);
    FM_ADDC_CC_64(buff[2], buff[2], tmp[2]);
    FM_ADDC_CC_64(buff[3], buff[3], tmp[3]);
    FM_ADDC_64   (tmp[4], tmp[4], 0ULL);

    // Second reduction pass for remaining carry (at most ~34 bits)
    uint32_t* t32 = (uint32_t*)tmp;
    uint32_t* a32 = (uint32_t*)tmp2;
    uint32_t* k32 = (uint32_t*)&tmp3;
    FM_MUL_WIDE_32(tmp2[0], t32[8], FM_P_INV32);
    FM_MUL_WIDE_32(tmp3, t32[9], FM_P_INV32);
    FM_ADD_CC_32 (a32[1], a32[1], k32[0]);
    FM_ADDC_32   (a32[2], k32[1], 0);
    FM_ADD_CC_32 (a32[1], a32[1], t32[8]);
    FM_ADDC_CC_32(a32[2], a32[2], t32[9]);
    FM_ADDC_32   (a32[3], 0, 0);

    uint256_t result;
    FM_ADD_CC_64 (result.limbs[0], buff[0], tmp2[0]);
    FM_ADDC_CC_64(result.limbs[1], buff[1], tmp2[1]);
    FM_ADDC_CC_64(result.limbs[2], buff[2], 0ULL);
    FM_ADDC_64   (result.limbs[3], buff[3], 0ULL);

    return field_reduce(result);
}

// PTX-optimized field multiplication: NOINLINE to control register pressure
// Identical to field_mul_i but marked __noinline__ for use in batch inversion
// where inlining would cause 255 regs + 1.7KB spill (kills performance).
// RCKangaroo-style: mul.wide.u32 (1-cycle native) vs mul.lo/hi.u64 (3-5 cycles)
static __device__ __noinline__ uint256_t field_mul_ptx(const uint256_t& a, const uint256_t& b) {
    uint64_t buff[8], tmp[5], tmp2[2], tmp3;
    const uint64_t* val1 = a.limbs;
    const uint64_t* val2 = b.limbs;

    // Compute 512-bit product via 4× mul_256_by_64
    fm_mul_256_by_64(tmp, val1, val2[1]);
    fm_mul_256_by_64(buff, val1, val2[0]);
    fm_add_320_to_256(buff + 1, tmp);
    fm_mul_256_by_64(tmp, val1, val2[2]);
    fm_add_320_to_256(buff + 2, tmp);
    fm_mul_256_by_64(tmp, val1, val2[3]);
    fm_add_320_to_256(buff + 3, tmp);

    // Fast reduction mod p: multiply high 256 bits by 0x1000003D1
    fm_mul_256_by_P0inv((uint32_t*)tmp, (uint32_t*)(buff + 4));
    FM_ADD_CC_64 (buff[0], buff[0], tmp[0]);
    FM_ADDC_CC_64(buff[1], buff[1], tmp[1]);
    FM_ADDC_CC_64(buff[2], buff[2], tmp[2]);
    FM_ADDC_CC_64(buff[3], buff[3], tmp[3]);
    FM_ADDC_64   (tmp[4], tmp[4], 0ULL);

    // Second reduction pass for remaining carry (at most ~34 bits)
    uint32_t* t32 = (uint32_t*)tmp;
    uint32_t* a32 = (uint32_t*)tmp2;
    uint32_t* k32 = (uint32_t*)&tmp3;
    FM_MUL_WIDE_32(tmp2[0], t32[8], FM_P_INV32);
    FM_MUL_WIDE_32(tmp3, t32[9], FM_P_INV32);
    FM_ADD_CC_32 (a32[1], a32[1], k32[0]);
    FM_ADDC_32   (a32[2], k32[1], 0);
    FM_ADD_CC_32 (a32[1], a32[1], t32[8]);
    FM_ADDC_CC_32(a32[2], a32[2], t32[9]);
    FM_ADDC_32   (a32[3], 0, 0);

    uint256_t result;
    FM_ADD_CC_64 (result.limbs[0], buff[0], tmp2[0]);
    FM_ADDC_CC_64(result.limbs[1], buff[1], tmp2[1]);
    FM_ADDC_CC_64(result.limbs[2], buff[2], 0ULL);
    FM_ADDC_64   (result.limbs[3], buff[3], 0ULL);

    return field_reduce(result);
}

// Dedicated field squaring: exploits a×a symmetry (10 mul64 vs 16)
// __noinline__ keeps register pressure low in callers (critical for occupancy)
static __device__ __noinline__ uint256_t field_sqr(const uint256_t& a) {
    uint64_t r[8];
    asm("{\n\t"
        ".reg .u64 a0, a1, a2, a3;\n\t"
        ".reg .u64 r0, r1, r2, r3, r4, r5, r6, r7;\n\t"
        ".reg .u64 ca0, ca1, ca2, ca3;\n\t"  // chain A cross-products
        ".reg .u64 cb0, cb1, cb2, cb3;\n\t"  // chain B cross-products
        ".reg .u64 ov;\n\t"                   // overflow bit

        "mov.u64 a0, %8;\n\t"
        "mov.u64 a1, %9;\n\t"
        "mov.u64 a2, %10;\n\t"
        "mov.u64 a3, %11;\n\t"

        // --- Square terms (4 mul64): a0^2, a1^2, a2^2, a3^2 ---
        "mul.lo.u64  r0, a0, a0;\n\t"
        "mul.hi.u64  r1, a0, a0;\n\t"
        "mul.lo.u64  r2, a1, a1;\n\t"
        "mul.hi.u64  r3, a1, a1;\n\t"
        "mul.lo.u64  r4, a2, a2;\n\t"
        "mul.hi.u64  r5, a2, a2;\n\t"
        "mul.lo.u64  r6, a3, a3;\n\t"
        "mul.hi.u64  r7, a3, a3;\n\t"

        // --- Chain A: a0*{a1,a2,a3} → positions [1,2,3,4] ---
        "mul.lo.u64      ca0, a0, a1;\n\t"
        "mul.hi.u64      ca1, a0, a1;\n\t"
        "mad.lo.cc.u64   ca1, a0, a2, ca1;\n\t"
        "madc.hi.cc.u64  ca2, a0, a2, 0;\n\t"
        "mad.lo.cc.u64   ca2, a0, a3, ca2;\n\t"
        "madc.hi.u64     ca3, a0, a3, 0;\n\t"

        // --- Chain B: a1*{a2,a3}, a2*a3 → positions [3,4,5,6] ---
        "mul.lo.u64      cb0, a1, a2;\n\t"
        "mul.hi.u64      cb1, a1, a2;\n\t"
        "mad.lo.cc.u64   cb1, a1, a3, cb1;\n\t"
        "madc.hi.cc.u64  cb2, a1, a3, 0;\n\t"
        "mad.lo.cc.u64   cb2, a2, a3, cb2;\n\t"
        "madc.hi.u64     cb3, a2, a3, 0;\n\t"

        // --- Merge chains: add B into A at overlapping positions [3,4] ---
        "add.cc.u64  ca2, ca2, cb0;\n\t"
        "addc.cc.u64 ca3, ca3, cb1;\n\t"
        "addc.cc.u64 cb2, cb2, 0;\n\t"
        "addc.u64    cb3, cb3, 0;\n\t"

        // --- Double the cross-products (left shift 1 bit) ---
        "add.cc.u64  ca0, ca0, ca0;\n\t"
        "addc.cc.u64 ca1, ca1, ca1;\n\t"
        "addc.cc.u64 ca2, ca2, ca2;\n\t"
        "addc.cc.u64 ca3, ca3, ca3;\n\t"
        "addc.cc.u64 cb2, cb2, cb2;\n\t"
        "addc.cc.u64 cb3, cb3, cb3;\n\t"
        "addc.u64    ov,  0,   0;\n\t"

        // --- Add doubled cross-products to square terms ---
        "add.cc.u64  r1, r1, ca0;\n\t"
        "addc.cc.u64 r2, r2, ca1;\n\t"
        "addc.cc.u64 r3, r3, ca2;\n\t"
        "addc.cc.u64 r4, r4, ca3;\n\t"
        "addc.cc.u64 r5, r5, cb2;\n\t"
        "addc.cc.u64 r6, r6, cb3;\n\t"
        "addc.u64    r7, r7, ov;\n\t"

        "mov.u64 %0, r0;\n\t"
        "mov.u64 %1, r1;\n\t"
        "mov.u64 %2, r2;\n\t"
        "mov.u64 %3, r3;\n\t"
        "mov.u64 %4, r4;\n\t"
        "mov.u64 %5, r5;\n\t"
        "mov.u64 %6, r6;\n\t"
        "mov.u64 %7, r7;\n\t"
        "}\n\t"
        : "=l"(r[0]), "=l"(r[1]), "=l"(r[2]), "=l"(r[3]),
          "=l"(r[4]), "=l"(r[5]), "=l"(r[6]), "=l"(r[7])
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]));
    return field_reduce_512(r);
}

// Inline field squaring: a² mod p — uses u32-based multiply (a×a)
static __device__ __forceinline__ uint256_t field_sqr_i(const uint256_t& a) {
    return field_mul_i(a, a);
}

// Dedicated inline field squaring: exploits a×a symmetry (10 mul64 vs 16) + inline
// Combines the symmetry optimization of field_sqr with inline to avoid call overhead.
// 10 mul64 products (4 square + 6 cross, doubled) vs field_mul_i's 64 mul.wide.u32.
// Note: 64-bit sqr with symmetry (10 mul64) beats 32-bit approaches on SM86:
//   - RC-style 36 × mul.wide.u32 + add_320_to_256s: -4% (add overhead dominates)
//   - field_mul_i(a,a) 64 × mul.wide.u32: -9% (no symmetry exploitation)
static __device__ __forceinline__ uint256_t field_sqr_ptx(const uint256_t& a) {
    uint64_t r[8];
    asm("{\n\t"
        ".reg .u64 a0, a1, a2, a3;\n\t"
        ".reg .u64 r0, r1, r2, r3, r4, r5, r6, r7;\n\t"
        ".reg .u64 ca0, ca1, ca2, ca3;\n\t"
        ".reg .u64 cb0, cb1, cb2, cb3;\n\t"
        ".reg .u64 ov;\n\t"

        "mov.u64 a0, %8;\n\t"
        "mov.u64 a1, %9;\n\t"
        "mov.u64 a2, %10;\n\t"
        "mov.u64 a3, %11;\n\t"

        // Square terms (4 mul64): a0^2, a1^2, a2^2, a3^2
        "mul.lo.u64  r0, a0, a0;\n\t"
        "mul.hi.u64  r1, a0, a0;\n\t"
        "mul.lo.u64  r2, a1, a1;\n\t"
        "mul.hi.u64  r3, a1, a1;\n\t"
        "mul.lo.u64  r4, a2, a2;\n\t"
        "mul.hi.u64  r5, a2, a2;\n\t"
        "mul.lo.u64  r6, a3, a3;\n\t"
        "mul.hi.u64  r7, a3, a3;\n\t"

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

        "mov.u64 %0, r0;\n\t"
        "mov.u64 %1, r1;\n\t"
        "mov.u64 %2, r2;\n\t"
        "mov.u64 %3, r3;\n\t"
        "mov.u64 %4, r4;\n\t"
        "mov.u64 %5, r5;\n\t"
        "mov.u64 %6, r6;\n\t"
        "mov.u64 %7, r7;\n\t"
        "}\n\t"
        : "=l"(r[0]), "=l"(r[1]), "=l"(r[2]), "=l"(r[3]),
          "=l"(r[4]), "=l"(r[5]), "=l"(r[6]), "=l"(r[7])
        : "l"(a.limbs[0]), "l"(a.limbs[1]), "l"(a.limbs[2]), "l"(a.limbs[3]));
    return field_reduce_512(r);
}

// Cleanup u32 field arithmetic macros
#undef FM_MUL_WIDE_32
#undef FM_ADD_CC_32
#undef FM_ADDC_CC_32
#undef FM_ADDC_32
#undef FM_ADD_CC_64
#undef FM_ADDC_CC_64
#undef FM_ADDC_64
#undef FM_P_INV32

// =============================================================================
// Bernstein-Yang divsteps Field Inversion: a^{-1} mod p
// ~22 field_mul equivalents vs ~286 for Fermat's Little Theorem (13x faster)
// Reference: https://tches.iacr.org/index.php/TCHES/article/download/8298/7648/4494
// Ported from RCKangaroo (RetiredCoder, GPLv3)
// =============================================================================

// --- PTX 32-bit carry-chain macros for divsteps 288-bit arithmetic ---
#define DS_ADD_CC_32(res, a, b)    asm volatile("add.cc.u32 %0, %1, %2;"  : "=r"(res) : "r"(a), "r"(b))
#define DS_ADDC_CC_32(res, a, b)   asm volatile("addc.cc.u32 %0, %1, %2;" : "=r"(res) : "r"(a), "r"(b))
#define DS_ADDC_32(res, a, b)      asm volatile("addc.u32 %0, %1, %2;"    : "=r"(res) : "r"(a), "r"(b))
#define DS_SUB_CC_32(res, a, b)    asm volatile("sub.cc.u32 %0, %1, %2;"  : "=r"(res) : "r"(a), "r"(b))
#define DS_SUBC_CC_32(res, a, b)   asm volatile("subc.cc.u32 %0, %1, %2;" : "=r"(res) : "r"(a), "r"(b))
#define DS_SUBC_32(res, a, b)      asm volatile("subc.u32 %0, %1, %2;"    : "=r"(res) : "r"(a), "r"(b))
#define DS_MADC_LO_32(res,a,b,c)   asm volatile("madc.lo.u32 %0, %1, %2, %3;" : "=r"(res) : "r"(a), "r"(b), "r"(c))
#define DS_MUL_WIDE_32(res, a, b)  asm volatile("mul.wide.u32 %0, %1, %2;" : "=l"(res) : "r"(a), "r"(b))

// --- 288-bit arithmetic helpers (uint32_t[9], signed two's complement) ---

static __device__ __forceinline__ void ds_add_288(uint32_t* res, uint32_t* v1, uint32_t* v2) {
    DS_ADD_CC_32 (res[0], v1[0], v2[0]);
    DS_ADDC_CC_32(res[1], v1[1], v2[1]);
    DS_ADDC_CC_32(res[2], v1[2], v2[2]);
    DS_ADDC_CC_32(res[3], v1[3], v2[3]);
    DS_ADDC_CC_32(res[4], v1[4], v2[4]);
    DS_ADDC_CC_32(res[5], v1[5], v2[5]);
    DS_ADDC_CC_32(res[6], v1[6], v2[6]);
    DS_ADDC_CC_32(res[7], v1[7], v2[7]);
    DS_ADDC_32   (res[8], v1[8], v2[8]);
}

static __device__ __forceinline__ void ds_neg_288(uint32_t* res) {
    DS_SUB_CC_32 (res[0], 0u, res[0]);
    DS_SUBC_CC_32(res[1], 0u, res[1]);
    DS_SUBC_CC_32(res[2], 0u, res[2]);
    DS_SUBC_CC_32(res[3], 0u, res[3]);
    DS_SUBC_CC_32(res[4], 0u, res[4]);
    DS_SUBC_CC_32(res[5], 0u, res[5]);
    DS_SUBC_CC_32(res[6], 0u, res[6]);
    DS_SUBC_CC_32(res[7], 0u, res[7]);
    DS_SUBC_32   (res[8], 0u, res[8]);
}

// 288-bit × signed-32-bit multiply
static __device__ __forceinline__ void ds_mul_288_by_i32(uint32_t* res, uint32_t* val288, int ival32) {
    uint32_t val32 = (uint32_t)abs(ival32);
    uint64_t tmp64[4];
    uint32_t* tmp = (uint32_t*)tmp64;
    uint64_t* r64 = (uint64_t*)res;
    DS_MUL_WIDE_32(r64[0], val288[0], val32);
    DS_MUL_WIDE_32(r64[1], val288[2], val32);
    DS_MUL_WIDE_32(r64[2], val288[4], val32);
    DS_MUL_WIDE_32(r64[3], val288[6], val32);
    DS_MUL_WIDE_32(tmp64[0], val288[1], val32);
    DS_MUL_WIDE_32(tmp64[1], val288[3], val32);
    DS_MUL_WIDE_32(tmp64[2], val288[5], val32);
    DS_MUL_WIDE_32(tmp64[3], val288[7], val32);
    DS_ADD_CC_32 (res[1], res[1], tmp[0]);
    DS_ADDC_CC_32(res[2], res[2], tmp[1]);
    DS_ADDC_CC_32(res[3], res[3], tmp[2]);
    DS_ADDC_CC_32(res[4], res[4], tmp[3]);
    DS_ADDC_CC_32(res[5], res[5], tmp[4]);
    DS_ADDC_CC_32(res[6], res[6], tmp[5]);
    DS_ADDC_CC_32(res[7], res[7], tmp[6]);
    DS_MADC_LO_32(res[8], val288[8], val32, tmp[7]);
    if (ival32 < 0) ds_neg_288(res);
}

// Sign-extend int32 to 288-bit
static __device__ __forceinline__ void ds_set_288_i32(uint32_t* res, int val) {
    res[0] = (uint32_t)val;
    uint32_t sign = (val < 0) ? 0xFFFFFFFFu : 0u;
    res[1] = sign; res[2] = sign; res[3] = sign;
    res[4] = sign; res[5] = sign; res[6] = sign;
    res[7] = sign; res[8] = sign;
}

// Multiply P by uint32 → 288-bit result: val * P = val * 2^256 - val * (2^32 + 977)
#define DS_P_INV32 0x000003D1u
static __device__ __forceinline__ void ds_mul_P_by_32(uint32_t* res, uint32_t val) {
    __align__(8) uint32_t tmp[3];
    DS_MUL_WIDE_32(*(uint64_t*)tmp, val, DS_P_INV32);
    DS_ADD_CC_32(tmp[1], tmp[1], val);
    DS_ADDC_32(tmp[2], 0u, 0u);
    DS_SUB_CC_32 (res[0], 0u, tmp[0]);
    DS_SUBC_CC_32(res[1], 0u, tmp[1]);
    DS_SUBC_CC_32(res[2], 0u, tmp[2]);
    DS_SUBC_CC_32(res[3], 0u, 0u);
    DS_SUBC_CC_32(res[4], 0u, 0u);
    DS_SUBC_CC_32(res[5], 0u, 0u);
    DS_SUBC_CC_32(res[6], 0u, 0u);
    DS_SUBC_CC_32(res[7], 0u, 0u);
    DS_SUBC_32   (res[8], val, 0u);
}

// Arithmetic right shift 288-bit by 30
static __device__ __forceinline__ void ds_shiftR_288_by_30(uint32_t* res) {
    res[0] = __funnelshift_r(res[0], res[1], 30);
    res[1] = __funnelshift_r(res[1], res[2], 30);
    res[2] = __funnelshift_r(res[2], res[3], 30);
    res[3] = __funnelshift_r(res[3], res[4], 30);
    res[4] = __funnelshift_r(res[4], res[5], 30);
    res[5] = __funnelshift_r(res[5], res[6], 30);
    res[6] = __funnelshift_r(res[6], res[7], 30);
    res[7] = __funnelshift_r(res[7], res[8], 30);
    res[8] = ((int)res[8]) >> 30;  // arithmetic shift preserves sign
}

// Add/subtract P from 288-bit value (for final normalization)
static __device__ __forceinline__ void ds_add_288_P(uint32_t* res) {
    DS_ADD_CC_32 (res[0], res[0], 0xFFFFFC2Fu);
    DS_ADDC_CC_32(res[1], res[1], 0xFFFFFFFEu);
    DS_ADDC_CC_32(res[2], res[2], 0xFFFFFFFFu);
    DS_ADDC_CC_32(res[3], res[3], 0xFFFFFFFFu);
    DS_ADDC_CC_32(res[4], res[4], 0xFFFFFFFFu);
    DS_ADDC_CC_32(res[5], res[5], 0xFFFFFFFFu);
    DS_ADDC_CC_32(res[6], res[6], 0xFFFFFFFFu);
    DS_ADDC_CC_32(res[7], res[7], 0xFFFFFFFFu);
    DS_ADDC_32   (res[8], res[8], 0u);
}

static __device__ __forceinline__ void ds_sub_288_P(uint32_t* res) {
    DS_SUB_CC_32 (res[0], res[0], 0xFFFFFC2Fu);
    DS_SUBC_CC_32(res[1], res[1], 0xFFFFFFFEu);
    DS_SUBC_CC_32(res[2], res[2], 0xFFFFFFFFu);
    DS_SUBC_CC_32(res[3], res[3], 0xFFFFFFFFu);
    DS_SUBC_CC_32(res[4], res[4], 0xFFFFFFFFu);
    DS_SUBC_CC_32(res[5], res[5], 0xFFFFFFFFu);
    DS_SUBC_CC_32(res[6], res[6], 0xFFFFFFFFu);
    DS_SUBC_CC_32(res[7], res[7], 0xFFFFFFFFu);
    DS_SUBC_32   (res[8], res[8], 0u);
}

// Montgomery reduction constant: -P^{-1} mod 2^30 (masked in use)
#define DS_MONT_CONST 0xD2253531u

// Inner-loop macros
#define DS_APPLY_DIV_SHIFT() { matrix[0] <<= index; matrix[1] <<= index; kbnt -= index; _val >>= index; }
#define DS_DO_INV_STEP() { kbnt = -kbnt; int _tmp = -_modp; _modp = _val; _val = _tmp; \
    _tmp = -matrix[0]; matrix[0] = matrix[2]; matrix[2] = _tmp; \
    _tmp = -matrix[1]; matrix[1] = matrix[3]; matrix[3] = _tmp; }

static __device__ __noinline__ uint256_t field_inv(const uint256_t& x) {
    // Convert uint256_t (4×u64) → u32[9] (288-bit with sign word)
    __align__(8) uint32_t res[9];
    ((uint64_t*)res)[0] = x.limbs[0];
    ((uint64_t*)res)[1] = x.limbs[1];
    ((uint64_t*)res)[2] = x.limbs[2];
    ((uint64_t*)res)[3] = x.limbs[3];
    res[8] = 0;

    int matrix[4], _val, _modp, index, cnt, mx, kbnt;
    __align__(8) uint32_t modp[9];
    __align__(8) uint32_t val[9];
    __align__(8) uint32_t a[9];
    __align__(8) uint32_t tmp[4][10]; // [9]+1 padding for 64-bit alignment of rows

    // Initialize modp = P (secp256k1 prime)
    ((uint64_t*)modp)[0] = 0xFFFFFFFEFFFFFC2FULL;
    ((uint64_t*)modp)[1] = 0xFFFFFFFFFFFFFFFFULL;
    ((uint64_t*)modp)[2] = 0xFFFFFFFFFFFFFFFFULL;
    ((uint64_t*)modp)[3] = 0xFFFFFFFFFFFFFFFFULL;
    modp[8] = 0;

    // Initialize val = input
    val[0]=res[0]; val[1]=res[1]; val[2]=res[2]; val[3]=res[3];
    val[4]=res[4]; val[5]=res[5]; val[6]=res[6]; val[7]=res[7];
    val[8] = 0;

    // Identity matrix and initial state
    matrix[0] = matrix[3] = 1;
    matrix[1] = matrix[2] = 0;
    kbnt = -1;
    _val = (int)res[0];
    _modp = (int)0xFFFFFC2Fu;

    // --- First 30-bit iteration ---
    index = __ffs(_val | 0x40000000) - 1;
    DS_APPLY_DIV_SHIFT();
    cnt = 30 - index;
    while (cnt > 0) {
        if (kbnt < 0) DS_DO_INV_STEP();
        mx = (kbnt + 1 < cnt) ? 31 - kbnt : 32 - cnt;
        int mul = (-_modp * _val) & 7;
        mul &= (int)(0xFFFFFFFFu >> mx);
        _val += _modp * mul;
        matrix[2] += matrix[0] * mul;
        matrix[3] += matrix[1] * mul;
        index = __ffs(_val | (1 << cnt)) - 1;
        DS_APPLY_DIV_SHIFT();
        cnt -= index;
    }

    // Apply matrix to (modp, val)
    ds_mul_288_by_i32(tmp[0], modp, matrix[0]);
    ds_mul_288_by_i32(tmp[1], val, matrix[1]);
    ds_mul_288_by_i32(tmp[2], modp, matrix[2]);
    ds_mul_288_by_i32(tmp[3], val, matrix[3]);
    ds_add_288(modp, tmp[0], tmp[1]);
    ds_shiftR_288_by_30(modp);
    ds_add_288(val, tmp[2], tmp[3]);
    ds_shiftR_288_by_30(val);

    // Initialize Bezout coefficients from first iteration
    ds_set_288_i32(tmp[1], matrix[1]);
    ds_set_288_i32(tmp[3], matrix[3]);
    ds_mul_P_by_32(res, (tmp[1][0] * DS_MONT_CONST) & 0x3FFFFFFF);
    ds_add_288(res, res, tmp[1]);
    ds_shiftR_288_by_30(res);
    ds_mul_P_by_32(a, (tmp[3][0] * DS_MONT_CONST) & 0x3FFFFFFF);
    ds_add_288(a, a, tmp[3]);
    ds_shiftR_288_by_30(a);

    // --- Main loop: process 30-bit chunks until val == 0 ---
    while (1) {
        matrix[0] = matrix[3] = 1;
        matrix[1] = matrix[2] = 0;
        _val = (int)val[0];
        _modp = (int)modp[0];
        index = __ffs(_val | 0x40000000) - 1;
        DS_APPLY_DIV_SHIFT();
        cnt = 30 - index;
        while (cnt > 0) {
            if (kbnt < 0) DS_DO_INV_STEP();
            mx = (kbnt + 1 < cnt) ? 31 - kbnt : 32 - cnt;
            int mul = (-_modp * _val) & 7;
            mul &= (int)(0xFFFFFFFFu >> mx);
            _val += _modp * mul;
            matrix[2] += matrix[0] * mul;
            matrix[3] += matrix[1] * mul;
            index = __ffs(_val | (1 << cnt)) - 1;
            DS_APPLY_DIV_SHIFT();
            cnt -= index;
        }

        // Apply matrix to (modp, val)
        ds_mul_288_by_i32(tmp[0], modp, matrix[0]);
        ds_mul_288_by_i32(tmp[1], val, matrix[1]);
        ds_mul_288_by_i32(tmp[2], modp, matrix[2]);
        ds_mul_288_by_i32(tmp[3], val, matrix[3]);
        ds_add_288(modp, tmp[0], tmp[1]);
        ds_shiftR_288_by_30(modp);
        ds_add_288(val, tmp[2], tmp[3]);
        ds_shiftR_288_by_30(val);

        // Apply matrix to Bezout coefficients (res, a)
        ds_mul_288_by_i32(tmp[0], res, matrix[0]);
        ds_mul_288_by_i32(tmp[1], a, matrix[1]);

        // Check termination: val == 0 means gcd found
        if ((val[0] | val[1] | val[2] | val[3] | val[4] | val[5] | val[6] | val[7]) == 0)
            break;

        ds_mul_288_by_i32(tmp[2], res, matrix[2]);
        ds_mul_288_by_i32(tmp[3], a, matrix[3]);

        // Montgomery reduction for res
        ds_mul_P_by_32(res, ((tmp[0][0] + tmp[1][0]) * DS_MONT_CONST) & 0x3FFFFFFF);
        ds_add_288(res, res, tmp[0]);
        ds_add_288(res, res, tmp[1]);
        ds_shiftR_288_by_30(res);

        // Montgomery reduction for a
        ds_mul_P_by_32(a, ((tmp[2][0] + tmp[3][0]) * DS_MONT_CONST) & 0x3FFFFFFF);
        ds_add_288(a, a, tmp[2]);
        ds_add_288(a, a, tmp[3]);
        ds_shiftR_288_by_30(a);
    }

    // Final reduction
    ds_mul_P_by_32(res, ((tmp[0][0] + tmp[1][0]) * DS_MONT_CONST) & 0x3FFFFFFF);
    ds_add_288(res, res, tmp[0]);
    ds_add_288(res, res, tmp[1]);
    ds_shiftR_288_by_30(res);

    if ((int)modp[8] < 0) ds_neg_288(res);

    while ((int)res[8] < 0) ds_add_288_P(res);
    while ((int)res[8] > 0) ds_sub_288_P(res);

    // Convert u32[8] → uint256_t
    uint256_t result;
    result.limbs[0] = ((uint64_t*)res)[0];
    result.limbs[1] = ((uint64_t*)res)[1];
    result.limbs[2] = ((uint64_t*)res)[2];
    result.limbs[3] = ((uint64_t*)res)[3];
    return field_reduce(result);
}

// Cleanup divsteps macros
#undef DS_ADD_CC_32
#undef DS_ADDC_CC_32
#undef DS_ADDC_32
#undef DS_SUB_CC_32
#undef DS_SUBC_CC_32
#undef DS_SUBC_32
#undef DS_MADC_LO_32
#undef DS_MUL_WIDE_32
#undef DS_P_INV32
#undef DS_MONT_CONST
#undef DS_APPLY_DIV_SHIFT
#undef DS_DO_INV_STEP

// =============================================================================
// Jacobian to Affine Conversion (normal domain — no Montgomery)
// =============================================================================

static __device__ __noinline__ Point_Device_Affine
device_jacobian_to_affine(const Point_Device_Jacobian& point) {
    if (device_uint256_is_zero(point.z)) {
        Point_Device_Affine zero{};
        return zero;
    }

    uint256_t z_inv = field_inv(point.z);
    uint256_t z_inv_sq   = field_sqr(z_inv);
    uint256_t z_inv_cube = field_mul(z_inv_sq, z_inv);

    Point_Device_Affine result;
    result.x = field_mul(point.x, z_inv_sq);
    result.y = field_mul(point.y, z_inv_cube);

    return result;
}

// =============================================================================
// Point Doubling in Jacobian Coordinates (normal domain)
// =============================================================================

static __device__ __noinline__ Point_Device_Jacobian
device_point_double(const Point_Device_Jacobian& p) {
    Point_Device_Jacobian R{};

    if (p.is_infinity ||
        (p.y.limbs[0] == 0 && p.y.limbs[1] == 0 &&
         p.y.limbs[2] == 0 && p.y.limbs[3] == 0)) {
        R.is_infinity = 1;
        return R;
    }

    // S = 4*X*Y²
    uint256_t Ysq = field_sqr(p.y);
    uint256_t S   = field_mul(p.x, Ysq);           // X*Y²
    S = field_add(S, S);                             // 2*X*Y²
    S = field_add(S, S);                             // 4*X*Y²

    // M = 3*X² (secp256k1 a=0)
    uint256_t Xsq = field_sqr(p.x);
    uint256_t M   = field_add(Xsq, Xsq);           // 2*X²
    M = field_add(M, Xsq);                           // 3*X²

    // X' = M² - 2*S
    uint256_t Msq = field_sqr(M);
    uint256_t S2  = field_add(S, S);
    R.x = field_sub(Msq, S2);

    // Z' = 2*Y*Z
    R.z = field_add(p.y, p.y);                       // 2*Y
    R.z = field_mul(R.z, p.z);                       // 2*Y*Z

    // Y' = M*(S - X') - 8*Y⁴
    uint256_t T = field_sub(S, R.x);
    R.y = field_mul(M, T);
    uint256_t Ysq_sq = field_sqr(Ysq);               // Y⁴
    T = field_add(Ysq_sq, Ysq_sq);                   // 2*Y⁴
    T = field_add(T, T);                              // 4*Y⁴
    T = field_add(T, T);                              // 8*Y⁴
    R.y = field_sub(R.y, T);

    R.is_infinity = 0;
    return R;
}

// =============================================================================
// Point Addition in Jacobian Coordinates (normal domain)
// =============================================================================

static __device__ __noinline__ Point_Device_Jacobian
device_point_add(const Point_Device_Jacobian& p1,
                 const Point_Device_Jacobian& p2) {
    if (p1.is_infinity) return p2;
    if (p2.is_infinity) return p1;

    Point_Device_Jacobian R{};

    uint256_t Z1Z1 = field_sqr(p1.z);
    uint256_t Z2Z2 = field_sqr(p2.z);

    uint256_t U1   = field_mul(p1.x, Z2Z2);
    uint256_t U2   = field_mul(p2.x, Z1Z1);

    uint256_t S1   = field_mul(p1.y, p2.z);
    S1             = field_mul(S1, Z2Z2);
    uint256_t S2   = field_mul(p2.y, p1.z);
    S2             = field_mul(S2, Z1Z1);

    bool u_equal = device_uint256_equals(U1, U2);

    if (u_equal) {
        bool s_equal = device_uint256_equals(S1, S2);
        if (!s_equal) {
            R.is_infinity = 1;
            return R;
        }
        return device_point_double(p1);
    }

    uint256_t H    = field_sub(U2, U1);
    uint256_t R_   = field_sub(S2, S1);
    uint256_t H2   = field_sqr(H);
    uint256_t H3   = field_mul(H, H2);
    uint256_t U1H2 = field_mul(U1, H2);

    // X' = R^2 - H^3 - 2*U1*H^2
    uint256_t R2 = field_sqr(R_);
    uint256_t U1H2_2 = field_add(U1H2, U1H2);
    R.x = field_sub(R2, H3);
    R.x = field_sub(R.x, U1H2_2);

    // Y' = R*(U1*H^2 - X') - S1*H^3
    uint256_t Tv   = field_sub(U1H2, R.x);
    R.y            = field_mul(R_, Tv);
    uint256_t S1H3 = field_mul(S1, H3);
    R.y            = field_sub(R.y, S1H3);

    // Z' = Z1*Z2*H
    R.z = field_mul(p1.z, p2.z);
    R.z = field_mul(R.z, H);

    R.is_infinity = 0;
    return R;
}

// =============================================================================
// Mixed Point Addition: Jacobian + Affine(normal domain) → Jacobian
// p2 has Z=1 ({1,0,0,0}), saving 5 multiplications vs general add.
// p2_x, p2_y are affine coordinates in normal domain.
// =============================================================================

static __device__ __noinline__ Point_Device_Jacobian
device_point_add_mixed(const Point_Device_Jacobian& p1,
                       const uint256_t& p2_x, const uint256_t& p2_y) {
    // If p1 is infinity, return p2 as Jacobian with Z = 1 (normal domain)
    if (p1.is_infinity) {
        Point_Device_Jacobian R{};
        R.x = p2_x;
        R.y = p2_y;
        R.z = {{1, 0, 0, 0}};
        R.is_infinity = 0;
        return R;
    }

    Point_Device_Jacobian R{};

    // Z2=1, so Z2Z2=1, meaning:
    // U1 = X1, S1 = Y1
    uint256_t Z1Z1 = field_sqr(p1.z);

    uint256_t U1   = p1.x;
    uint256_t U2   = field_mul(p2_x, Z1Z1);

    uint256_t S1   = p1.y;
    uint256_t S2   = field_mul(p2_y, p1.z);
    S2             = field_mul(S2, Z1Z1);

    bool u_equal = device_uint256_equals(U1, U2);

    if (u_equal) {
        bool s_equal = device_uint256_equals(S1, S2);
        if (!s_equal) {
            R.is_infinity = 1;
            return R;
        }
        return device_point_double(p1);
    }

    uint256_t H    = field_sub(U2, U1);
    uint256_t R_   = field_sub(S2, S1);
    uint256_t H2   = field_sqr(H);
    uint256_t H3   = field_mul(H, H2);
    uint256_t U1H2 = field_mul(U1, H2);

    // X' = R^2 - H^3 - 2*U1*H^2
    uint256_t R2 = field_sqr(R_);
    uint256_t U1H2_2 = field_add(U1H2, U1H2);
    R.x = field_sub(R2, H3);
    R.x = field_sub(R.x, U1H2_2);

    // Y' = R*(U1*H^2 - X') - S1*H^3
    uint256_t Tv   = field_sub(U1H2, R.x);
    R.y            = field_mul(R_, Tv);
    uint256_t S1H3 = field_mul(S1, H3);
    R.y            = field_sub(R.y, S1H3);

    // Z' = Z1*H  (was: Z1*Z2*H, but Z2=1)
    R.z = field_mul(p1.z, H);

    R.is_infinity = 0;
    return R;
}

// =============================================================================
// Scalar Multiplication: k * Point
// =============================================================================

static __device__ __noinline__ Point_Device_Jacobian
device_point_mul(uint256_t scalar,
                 const Point_Device_Jacobian& point) {
    Point_Device_Jacobian res{};
    res.is_infinity = 1;

    Point_Device_Jacobian temp = point;
    uint256_t k = scalar;

    for (int i = 0; i < 256; ++i) {
        if (k.limbs[0] & 1ULL) {
            res = device_point_add(res, temp);
        }

        temp = device_point_double(temp);
        k = device_uint256_shr(k, 1);
    }

    return res;
}

// =============================================================================
// Warp Shuffle for uint256_t (8 x uint32_t)
// =============================================================================

static __device__ __forceinline__ uint256_t shfl_sync_uint256(
    uint32_t mask, const uint256_t& val, int src_lane)
{
    uint256_t r;
    const uint32_t* v = reinterpret_cast<const uint32_t*>(&val);
    uint32_t* o = reinterpret_cast<uint32_t*>(&r);
    #pragma unroll
    for (int i = 0; i < 8; i++)
        o[i] = __shfl_sync(mask, v[i], src_lane);
    return r;
}

static __device__ __forceinline__ uint256_t shfl_up_sync_uint256(
    uint32_t mask, const uint256_t& val, unsigned delta)
{
    uint256_t r;
    const uint32_t* v = reinterpret_cast<const uint32_t*>(&val);
    uint32_t* o = reinterpret_cast<uint32_t*>(&r);
    #pragma unroll
    for (int i = 0; i < 8; i++)
        o[i] = __shfl_up_sync(mask, v[i], delta);
    return r;
}

static __device__ __forceinline__ uint256_t shfl_down_sync_uint256(
    uint32_t mask, const uint256_t& val, unsigned delta)
{
    uint256_t r;
    const uint32_t* v = reinterpret_cast<const uint32_t*>(&val);
    uint32_t* o = reinterpret_cast<uint32_t*>(&r);
    #pragma unroll
    for (int i = 0; i < 8; i++)
        o[i] = __shfl_down_sync(mask, v[i], delta);
    return r;
}

#endif // DEVICE_MATH_H
