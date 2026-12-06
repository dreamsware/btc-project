/**
 * modular_arithmetic_64bit.cuh - 64-bit limb modular arithmetic for secp256k1
 *
 * 256-bit unsigned integers as uint64_t[4] (little-endian limbs).
 * Implements: mod add/sub/mul/sqr/inv, batch Montgomery inversion.
 */

#ifndef MODULAR_ARITHMETIC_64BIT_CUH
#define MODULAR_ARITHMETIC_64BIT_CUH

#include <cstdint>

/* ── PTX assembly macros ── */

// Multiply-Add-High with carry out
#define MADDO(r,a,b,c) asm volatile ("mad.hi.cc.u64 %0, %1, %2, %3;" : "=l"(r) : "l"(a), "l"(b), "l"(c) : "memory")

// Multiply-Add-High with carry in and out
#define MADDC(r,a,b,c) asm volatile ("madc.hi.cc.u64 %0, %1, %2, %3;" : "=l"(r) : "l"(a), "l"(b), "l"(c) : "memory")

// Multiply-Add-High with carry in (final)
#define MADD(r,a,b,c) asm volatile ("madc.hi.u64 %0, %1, %2, %3;" : "=l"(r) : "l"(a), "l"(b), "l"(c))

// Multiply Low
#define UMULLO(lo,a,b) asm volatile ("mul.lo.u64 %0, %1, %2;" : "=l"(lo) : "l"(a), "l"(b))

// Add with carry out
#define UADDO1(c,a) asm volatile ("add.cc.u64 %0, %0, %1;" : "+l"(c) : "l"(a) : "memory")

// Add with carry in and out
#define UADDC1(c,a) asm volatile ("addc.cc.u64 %0, %0, %1;" : "+l"(c) : "l"(a) : "memory")

// Add with carry in (final)
#define UADD1(c,a) asm volatile ("addc.u64 %0, %0, %1;" : "+l"(c) : "l"(a))

/* ── UMult: multiply u256[4] by scalar using MAD instructions ── */

#define UMult(r, a, b) { \
  UMULLO(r[0], a[0], b); \
  UMULLO(r[1], a[1], b); \
  MADDO(r[1], a[0], b, r[1]); \
  UMULLO(r[2], a[2], b); \
  MADDC(r[2], a[1], b, r[2]); \
  UMULLO(r[3], a[3], b); \
  MADDC(r[3], a[2], b, r[3]); \
  MADD(r[4], a[3], b, 0ULL); \
}

/* ── 256-bit unsigned integer type (64-bit limbs) ── */

typedef uint64_t u256_64[4];

/* secp256k1 prime p = 2^256 - 2^32 - 977
 * In 64-bit limbs (little-endian):
 * p[0] = 0xFFFFFFFEFFFFFC2F  (low  64 bits)
 * p[1] = 0xFFFFFFFFFFFFFFFF  (bits 64-127)
 * p[2] = 0xFFFFFFFFFFFFFFFF  (bits 128-191)
 * p[3] = 0xFFFFFFFFFFFFFFFF  (high 64 bits)
 */
__constant__ u256_64 P_64 = {
    0xFFFFFFFEFFFFFC2FULL,
    0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL
};

/* secp256k1 generator point G (x, y coordinates)
 * In 64-bit limbs (little-endian):
 * Gx = 0x79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798
 * Gy = 0x483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8
 */
__constant__ u256_64 GX_64 = {
    0x59F2815B16F81798ULL,  // Low 64 bits
    0x029BFCDB2DCE28D9ULL,
    0x55A06295CE870B07ULL,
    0x79BE667EF9DCBBACULL   // High 64 bits
};

__constant__ u256_64 GY_64 = {
    0x9C47D08FFB10D4B8ULL,  // Low 64 bits
    0xFD17B448A6855419ULL,
    0x5DA4FBFC0E1108A8ULL,
    0x483ADA7726A3C465ULL   // High 64 bits
};

/* GLV endomorphism constant BETA
 * BETA is a cube root of 1 modulo p: BETA³ ≡ 1 (mod p)
 * φ(x, y) = (BETA * x mod p, y)
 * BETA = 0x7AE96A2B657C07106E64479EAC3434E99CF0497512F58995C1396C28719501EE
 */
__constant__ u256_64 BETA_64 = {
    0xC1396C28719501EEULL,  // Low 64 bits
    0x9CF0497512F58995ULL,
    0x6E64479EAC3434E9ULL,
    0x7AE96A2B657C0710ULL   // High 64 bits
};

/*
 * BETA2 = β² mod p = p - β - 1
 * Second cube root of 1 mod p for secp256k1 endomorphism
 * φ²(x, y) = (BETA2 * x mod p, y)
 * BETA2 = 0x851695D49A83F8EF919BB86153CBCB16630FB68AED0A766A3EC693D68E6AFA40
 */
__constant__ u256_64 BETA2_64 = {
    0x3EC693D68E6AFA40ULL,  // Low 64 bits
    0x630FB68AED0A766AULL,
    0x919BB86153CBCB16ULL,
    0x851695D49A83F8EFULL   // High 64 bits
};

/* ── Basic 256-bit operations ── */

__device__ __forceinline__ int u256_64_is_zero(const u256_64 a) {
    return (a[0] | a[1] | a[2] | a[3]) == 0;
}

__device__ __forceinline__ void u256_64_copy(u256_64 dst, const u256_64 src) {
    dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
}

__device__ __forceinline__ void u256_64_set_zero(u256_64 a) {
    a[0] = 0; a[1] = 0; a[2] = 0; a[3] = 0;
}

__device__ __forceinline__ void u256_64_set_one(u256_64 a) {
    a[0] = 1;
    a[1] = a[2] = a[3] = 0;
}

__device__ int u256_64_cmp(const u256_64 a, const u256_64 b) {
    if (a[3] < b[3]) return -1; if (a[3] > b[3]) return 1;
    if (a[2] < b[2]) return -1; if (a[2] > b[2]) return 1;
    if (a[1] < b[1]) return -1; if (a[1] > b[1]) return 1;
    if (a[0] < b[0]) return -1; if (a[0] > b[0]) return 1;
    return 0;
}

/* 64-bit addition with carry; returns carry (0 or 1) */
__device__ uint32_t u256_64_add(u256_64 r, const u256_64 a, const u256_64 b) {
    // Use __add_cc and __addc_cc for optimal carry handling
    uint32_t carry;

    #if __CUDA_ARCH__ >= 700
    // Use PTX carry instructions for Volta+ architectures.
    // volatile + "memory" are REQUIRED to prevent NVCC from reordering
    // carry-chain instructions across calls when inlined into ec_double etc.
    asm volatile("add.cc.u64 %0, %1, %2;" : "=l"(r[0]) : "l"(a[0]), "l"(b[0]) : "memory");
    asm volatile("addc.cc.u64 %0, %1, %2;" : "=l"(r[1]) : "l"(a[1]), "l"(b[1]) : "memory");
    asm volatile("addc.cc.u64 %0, %1, %2;" : "=l"(r[2]) : "l"(a[2]), "l"(b[2]) : "memory");
    asm volatile("addc.cc.u64 %0, %1, %2;" : "=l"(r[3]) : "l"(a[3]), "l"(b[3]) : "memory");
    asm volatile("addc.u32 %0, 0, 0;" : "=r"(carry));
    #else
    // Fallback for older architectures
    unsigned long long c = 0;
    #pragma unroll
    for (int i = 0; i < 4; i++) {
        unsigned long long sum = (unsigned long long)a[i] + b[i] + c;
        r[i] = (uint64_t)sum;
        c = (sum < (unsigned long long)a[i]) || (c && sum == (unsigned long long)a[i]);
    }
    carry = (uint32_t)c;
    #endif

    return carry;
}

/* 64-bit subtraction with borrow; returns borrow (0 or 1) */
__device__ uint32_t u256_64_sub(u256_64 r, const u256_64 a, const u256_64 b) {
    uint32_t borrow;

    #if __CUDA_ARCH__ >= 700
    // Use PTX subtract with borrow for Volta+.
    // volatile + "memory" required to prevent carry-chain interleaving.
    asm volatile("sub.cc.u64 %0, %1, %2;" : "=l"(r[0]) : "l"(a[0]), "l"(b[0]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[1]) : "l"(a[1]), "l"(b[1]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[2]) : "l"(a[2]), "l"(b[2]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[3]) : "l"(a[3]), "l"(b[3]) : "memory");
    asm volatile("subc.u32 %0, 0, 0;" : "=r"(borrow));
    #else
    // Fallback for older architectures
    uint64_t c = 0;
    #pragma unroll
    for (int i = 0; i < 4; i++) {
        uint64_t diff = a[i] - b[i] - c;
        c = (a[i] < b[i]) || (c && a[i] == b[i]);
        r[i] = diff;
    }
    borrow = (uint32_t)c;
    #endif

    return borrow;
}

/* ── Branch-free reduction: r = r mod p (assumes r < 2p) ── */
__device__ __forceinline__ void u256_64_reduce_p(u256_64 r) {
    u256_64 t;
    uint32_t borrow = u256_64_sub(t, r, P_64);
    // borrow=0 → r >= P → use t (reduced); borrow=1 → r < P → keep r
    r[0] = borrow ? r[0] : t[0];
    r[1] = borrow ? r[1] : t[1];
    r[2] = borrow ? r[2] : t[2];
    r[3] = borrow ? r[3] : t[3];
}

/* ── Branch-free reduction after add: handles carry from u256_64_add ── */
__device__ __forceinline__ void u256_64_reduce_p_carry(u256_64 r, uint32_t carry) {
    u256_64 t;
    uint32_t borrow = u256_64_sub(t, r, P_64);
    // Need to subtract if: carry set OR no borrow (r >= P)
    uint32_t do_sub = carry | (borrow ^ 1);
    r[0] = do_sub ? t[0] : r[0];
    r[1] = do_sub ? t[1] : r[1];
    r[2] = do_sub ? t[2] : r[2];
    r[3] = do_sub ? t[3] : r[3];
}

/* ── Modular arithmetic ── */

__device__ void mod_add_64(u256_64 r, const u256_64 a, const u256_64 b) {
    uint32_t carry = u256_64_add(r, a, b);
    u256_64_reduce_p_carry(r, carry);
}

__device__ void mod_sub_64(u256_64 r, const u256_64 a, const u256_64 b) {
    // Branch-free: sub with carry chain, then conditional add p via borrow mask
    uint64_t borrow_mask;
    asm volatile("sub.cc.u64 %0, %1, %2;" : "=l"(r[0]) : "l"(a[0]), "l"(b[0]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[1]) : "l"(a[1]), "l"(b[1]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[2]) : "l"(a[2]), "l"(b[2]) : "memory");
    asm volatile("subc.cc.u64 %0, %1, %2;" : "=l"(r[3]) : "l"(a[3]), "l"(b[3]) : "memory");
    // borrow_mask = 0xFFFFFFFFFFFFFFFF if borrow, 0 otherwise
    asm volatile("subc.u64 %0, 0, 0;" : "=l"(borrow_mask));
    // Conditional add p: p_masked = P & borrow_mask
    u256_64 p_masked;
    p_masked[0] = P_64[0] & borrow_mask;
    p_masked[1] = P_64[1] & borrow_mask;
    p_masked[2] = P_64[2] & borrow_mask;
    p_masked[3] = P_64[3] & borrow_mask;
    u256_64_add(r, r, p_masked);
}

/* Schoolbook 256×256→512 multiply + fast reduction mod p = 2^256 - 2^32 - 977 */
__device__ void mod_mul_64(u256_64 r, const u256_64 a, const u256_64 b) {
    // 512-bit intermediate result (8 x 64-bit limbs)
    uint64_t t[8] = {0};

    // Schoolbook multiplication with correct carry propagation
    // #pragma unroll lets NVCC fully unroll these 4-iteration loops
    #pragma unroll
    for (int i = 0; i < 4; i++) {
        uint64_t carry = 0;
        #pragma unroll
        for (int j = 0; j < 4; j++) {
            uint64_t hi  = __umul64hi(a[i], b[j]);
            uint64_t lo  = a[i] * b[j];
            uint64_t ot  = t[i+j];
            t[i+j]       = ot + lo;
            uint64_t c1  = (t[i+j] < ot)    ? 1ULL : 0ULL;  // carry from ot+lo
            ot           = t[i+j];
            t[i+j]      += carry;
            uint64_t c2  = (t[i+j] < ot)    ? 1ULL : 0ULL;  // carry from +=carry
            carry        = hi + c1 + c2;                      // always ≤ 2^64-1 in practice
        }
        t[i + 4] = carry;
    }

    // Fast reduction modulo p = 2^256 - 2^32 - 977
    // Split t into low 256 bits (lo) and high 256 bits (hi)
    uint64_t lo[4], hi[4];
    #pragma unroll
    for (int i = 0; i < 4; i++) {
        lo[i] = t[i];
        hi[i] = t[i + 4];
    }

    // Barrett reduction: compute (lo + hi*2^256) mod p
    // Since p = 2^256 - 2^32 - 977, we have 2^256 ≡ 2^32+977 (mod p)
    // So t ≡ lo + hi*(2^32+977) = lo + hi*977 + hi*2^32 (mod p)
    typedef unsigned __int128 u128;
    uint64_t tmp[5];

    // Step 1: tmp = lo + hi*977 with correct carry propagation
    {
        u128 acc = 0;
        #pragma unroll
        for (int i = 0; i < 4; i++) {
            acc = (u128)lo[i] + (u128)hi[i] * 977ULL + (acc >> 64);
            tmp[i] = (uint64_t)acc;
        }
        tmp[4] = (uint64_t)(acc >> 64);
    }

    // Step 2: tmp += hi*2^32 (shift hi left by 32 bits and add)
    {
        u128 acc = 0;
        acc = (u128)tmp[0] + (((uint64_t)(uint32_t)hi[0]) << 32);
        tmp[0] = (uint64_t)acc;
        acc = (u128)tmp[1] + ((hi[0] >> 32) | (((uint64_t)(uint32_t)hi[1]) << 32)) + (acc >> 64);
        tmp[1] = (uint64_t)acc;
        acc = (u128)tmp[2] + ((hi[1] >> 32) | (((uint64_t)(uint32_t)hi[2]) << 32)) + (acc >> 64);
        tmp[2] = (uint64_t)acc;
        acc = (u128)tmp[3] + ((hi[2] >> 32) | (((uint64_t)(uint32_t)hi[3]) << 32)) + (acc >> 64);
        tmp[3] = (uint64_t)acc;
        tmp[4] += (hi[3] >> 32) + (uint64_t)(acc >> 64);
    }

    // Reduce tmp[4] overflow: add tmp[4]*(2^32+977) = tmp[4]*0x1000003D1 back
    // Fixed 2 iterations (branch-free): tmp[4] is at most ~8 bits after first pass,
    // at most 1 after second pass, guaranteed 0 after.
    {
        uint64_t h = tmp[4]; tmp[4] = 0;
        u128 acc = (u128)tmp[0] + (u128)h * 0x1000003D1ULL;
        tmp[0] = (uint64_t)acc; acc >>= 64;
        acc += tmp[1]; tmp[1] = (uint64_t)acc; acc >>= 64;
        acc += tmp[2]; tmp[2] = (uint64_t)acc; acc >>= 64;
        acc += tmp[3]; tmp[3] = (uint64_t)acc;
        tmp[4] = (uint64_t)(acc >> 64);
    }
    {
        uint64_t h = tmp[4]; tmp[4] = 0;
        u128 acc = (u128)tmp[0] + (u128)h * 0x1000003D1ULL;
        tmp[0] = (uint64_t)acc; acc >>= 64;
        acc += tmp[1]; tmp[1] = (uint64_t)acc; acc >>= 64;
        acc += tmp[2]; tmp[2] = (uint64_t)acc; acc >>= 64;
        acc += tmp[3]; tmp[3] = (uint64_t)acc;
        // tmp[4] guaranteed 0 after second pass
    }

    // Branch-free final reduction
    u256_64_copy(r, (uint64_t*)tmp);
    u256_64_reduce_p(r);
}

__device__ void mod_sqr_64(u256_64 r, const u256_64 a) {
    // Dedicated squaring: exploits symmetry → 20 muls vs 32 in general mul.
    // For a = [a0,a1,a2,a3]:
    //   t[k] = Σ_{i+j=k, i<j} 2*a[i]*a[j]  +  (a[k/2]^2 if k even)
    // u128 accumulators handle all carries cleanly.
    typedef unsigned __int128 u128;
    uint64_t t[8];
    u128 acc;
    uint64_t carry;

    // t[0] = a0^2 lo
    t[0] = a[0] * a[0];

    // t[1] = a0^2 hi + 2*a0*a1 lo
    acc  = (u128)__umul64hi(a[0], a[0])
         + 2*(u128)(a[0] * a[1]);
    t[1] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[2] = 2*a0*a1 hi + 2*a0*a2 lo + a1^2 lo + carry
    acc  = (u128)carry
         + 2*(u128)__umul64hi(a[0], a[1])
         + 2*(u128)(a[0] * a[2])
         + (u128)(a[1] * a[1]);
    t[2] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[3] = 2*a0*a2 hi + 2*a1*a2 lo + 2*a0*a3 lo + a1^2 hi + carry
    acc  = (u128)carry
         + 2*(u128)__umul64hi(a[0], a[2])
         + 2*(u128)(a[1] * a[2])
         + 2*(u128)(a[0] * a[3])
         + (u128)__umul64hi(a[1], a[1]);
    t[3] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[4] = 2*a1*a2 hi + 2*a0*a3 hi + 2*a1*a3 lo + a2^2 lo + carry
    acc  = (u128)carry
         + 2*(u128)__umul64hi(a[1], a[2])
         + 2*(u128)__umul64hi(a[0], a[3])
         + 2*(u128)(a[1] * a[3])
         + (u128)(a[2] * a[2]);
    t[4] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[5] = 2*a1*a3 hi + 2*a2*a3 lo + a2^2 hi + carry
    acc  = (u128)carry
         + 2*(u128)__umul64hi(a[1], a[3])
         + 2*(u128)(a[2] * a[3])
         + (u128)__umul64hi(a[2], a[2]);
    t[5] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[6] = 2*a2*a3 hi + a3^2 lo + carry
    acc  = (u128)carry
         + 2*(u128)__umul64hi(a[2], a[3])
         + (u128)(a[3] * a[3]);
    t[6] = (uint64_t)acc;
    carry = (uint64_t)(acc >> 64);

    // t[7] = a3^2 hi + carry
    t[7] = __umul64hi(a[3], a[3]) + carry;

    // ── Barrett reduction mod p = 2^256 - 2^32 - 977 (same as mod_mul_64) ──
    uint64_t lo[4], hi[4];
    #pragma unroll
    for (int i = 0; i < 4; i++) { lo[i] = t[i]; hi[i] = t[i + 4]; }

    typedef unsigned __int128 u128;
    uint64_t tmp[5];

    // Step 1: tmp = lo + hi*977 with correct carry propagation
    {
        u128 acc = 0;
        #pragma unroll
        for (int i = 0; i < 4; i++) {
            acc = (u128)lo[i] + (u128)hi[i] * 977ULL + (acc >> 64);
            tmp[i] = (uint64_t)acc;
        }
        tmp[4] = (uint64_t)(acc >> 64);
    }

    // Step 2: tmp += hi*2^32 (shift hi left by 32 bits and add)
    {
        u128 acc = 0;
        acc = (u128)tmp[0] + (((uint64_t)(uint32_t)hi[0]) << 32);
        tmp[0] = (uint64_t)acc;
        acc = (u128)tmp[1] + ((hi[0] >> 32) | (((uint64_t)(uint32_t)hi[1]) << 32)) + (acc >> 64);
        tmp[1] = (uint64_t)acc;
        acc = (u128)tmp[2] + ((hi[1] >> 32) | (((uint64_t)(uint32_t)hi[2]) << 32)) + (acc >> 64);
        tmp[2] = (uint64_t)acc;
        acc = (u128)tmp[3] + ((hi[2] >> 32) | (((uint64_t)(uint32_t)hi[3]) << 32)) + (acc >> 64);
        tmp[3] = (uint64_t)acc;
        tmp[4] += (hi[3] >> 32) + (uint64_t)(acc >> 64);
    }

    // Reduce tmp[4] overflow: fixed 2 iterations (branch-free, no warp divergence)
    {
        uint64_t h = tmp[4]; tmp[4] = 0;
        u128 acc2 = (u128)tmp[0] + (u128)h * 0x1000003D1ULL;
        tmp[0] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[1]; tmp[1] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[2]; tmp[2] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[3]; tmp[3] = (uint64_t)acc2;
        tmp[4] = (uint64_t)(acc2 >> 64);
    }
    {
        uint64_t h = tmp[4]; tmp[4] = 0;
        u128 acc2 = (u128)tmp[0] + (u128)h * 0x1000003D1ULL;
        tmp[0] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[1]; tmp[1] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[2]; tmp[2] = (uint64_t)acc2; acc2 >>= 64;
        acc2 += tmp[3]; tmp[3] = (uint64_t)acc2;
    }

    // Branch-free final reduction
    u256_64_copy(r, (uint64_t*)tmp);
    u256_64_reduce_p(r);
}

/* ── Fermat mod_inv: a^(p-2) mod p ── */
__device__ __noinline__ void mod_inv_fermat_64(u256_64 r, const u256_64 a) {
    u256_64 x2, x3, x6, x9, x11, x22, x44, x88, x176, x220, x223, t1;

    mod_sqr_64(x2, a);       mod_mul_64(x2, x2, a);
    mod_sqr_64(x3, x2);      mod_mul_64(x3, x3, a);
    mod_sqr_64(x6, x3);      mod_sqr_64(x6, x6);     mod_sqr_64(x6, x6);
    mod_mul_64(x6, x6, x3);
    mod_sqr_64(x9, x6);      mod_sqr_64(x9, x9);     mod_sqr_64(x9, x9);
    mod_mul_64(x9, x9, x3);
    mod_sqr_64(x11, x9);     mod_sqr_64(x11, x11);
    mod_mul_64(x11, x11, x2);
    mod_sqr_64(x22, x11);
    for (int j = 1; j < 11; j++) mod_sqr_64(x22, x22);
    mod_mul_64(x22, x22, x11);
    mod_sqr_64(x44, x22);
    for (int j = 1; j < 22; j++) mod_sqr_64(x44, x44);
    mod_mul_64(x44, x44, x22);
    mod_sqr_64(x88, x44);
    for (int j = 1; j < 44; j++) mod_sqr_64(x88, x88);
    mod_mul_64(x88, x88, x44);
    mod_sqr_64(x176, x88);
    for (int j = 1; j < 88; j++) mod_sqr_64(x176, x176);
    mod_mul_64(x176, x176, x88);
    mod_sqr_64(x220, x176);
    for (int j = 1; j < 44; j++) mod_sqr_64(x220, x220);
    mod_mul_64(x220, x220, x44);
    mod_sqr_64(x223, x220);  mod_sqr_64(x223, x223);  mod_sqr_64(x223, x223);
    mod_mul_64(x223, x223, x3);
    mod_sqr_64(t1, x223);
    for (int j = 1; j < 23; j++) mod_sqr_64(t1, t1);
    mod_mul_64(t1, t1, x22);
    mod_sqr_64(t1, t1); mod_sqr_64(t1, t1); mod_sqr_64(t1, t1);
    mod_sqr_64(t1, t1); mod_sqr_64(t1, t1);
    mod_mul_64(t1, t1, a);
    mod_sqr_64(t1, t1); mod_sqr_64(t1, t1); mod_sqr_64(t1, t1);
    mod_mul_64(t1, t1, x2);
    mod_sqr_64(t1, t1); mod_sqr_64(t1, t1);
    mod_mul_64(r,  t1, a);
}

/* Alias for backward compatibility */
#define mod_inv_64 mod_inv_fermat_64

/* ── Montgomery batch inversion ── */

#ifndef BATCH_SIZE
#define BATCH_SIZE 16
#endif

__device__ void batch_mod_inv_64(u256_64 *values, u256_64 *results, int count) {
    if (count == 0) return;
    if (count == 1) {
        mod_inv_fermat_64(results[0], values[0]);
        return;
    }

    // Allocate products array
    u256_64 products[BATCH_SIZE + 1];

    // Forward pass
    u256_64_set_one(products[0]);
    for (int i = 0; i < count; i++) {
        mod_mul_64(products[i + 1], products[i], values[i]);
    }

    // Single expensive inverse
    u256_64 inv;
    mod_inv_fermat_64(inv, products[count]);

    // Backward pass
    for (int i = count - 1; i >= 0; i--) {
        mod_mul_64(results[i], inv, products[i]);
        mod_mul_64(inv, inv, values[i]);
    }
}

/* Batch inversion for grouped kernel: 1 mod_inv + 3*(count-1) mod_mul */
__device__ void batch_mod_inv_large_64(u256_64 *values, u256_64 *results,
                                        u256_64 *products, int count) {
    if (count == 0) return;

    if (count == 1) {
        mod_inv_fermat_64(results[0], values[0]);
        return;
    }

    // Forward pass: cumulative products
    u256_64_set_one(products[0]);

    for (int i = 0; i < count; i++) {
        mod_mul_64(products[i + 1], products[i], values[i]);
    }

    // Single expensive inverse on the final product
    u256_64 inv;
    mod_inv_fermat_64(inv, products[count]);

    // Backward pass: extract individual inverses
    for (int i = count - 1; i >= 0; i--) {
        mod_mul_64(results[i], inv, products[i]);
        mod_mul_64(inv, inv, values[i]);
    }
}

#endif /* MODULAR_ARITHMETIC_64BIT_CUH */
