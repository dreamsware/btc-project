/**
 * modular_arithmetic.cuh - 256-bit modular arithmetic for secp256k1
 *
 * Extracted from vanity_btc_batch_complete.cu for modularity
 * Implements:
 *  - 256-bit unsigned integer operations
 *  - Modular addition, subtraction, multiplication, squaring
 *  - Modular inversion (Fermat's little theorem)
 *  - Montgomery batch modular inversion
 *
 * FASE 2: Dual implementation support
 *  - USE_64BIT_ARITHMETIC=0: 32-bit limbs (default, compatible)
 *  - USE_64BIT_ARITHMETIC=1: 64-bit limbs (2x faster!)
 */

#ifndef MODULAR_ARITHMETIC_CUH
#define MODULAR_ARITHMETIC_CUH

#include <cstdint>

/* ====================================================================
 *  FASE 2: Choose between 32-bit and 64-bit implementation
 * ==================================================================== */

#ifdef USE_64BIT_ARITHMETIC
  // Use 64-bit limb implementation for better performance
  #include "modular_arithmetic_64bit.cuh"

  // Type aliases for API compatibility
  typedef u256_64 u256;

  // Function aliases
  #define mod_add mod_add_64
  #define mod_sub mod_sub_64
  #define mod_mul mod_mul_64
  #define mod_sqr mod_sqr_64
  #define mod_inv mod_inv_64
  #define batch_mod_inv batch_mod_inv_64
  #define u256_copy u256_64_copy
  #define u256_is_zero u256_64_is_zero
  #define u256_set_zero u256_64_set_zero
  #define u256_set_one u256_64_set_one
  #define u256_cmp u256_64_cmp
  #define u256_add u256_64_add
  #define u256_sub u256_64_sub
  #define P P_64

  // Conversion utilities
  __device__ __host__ inline void u256_to_bytes(uint8_t *bytes, const u256 val) {
      for (int i = 0; i < 4; i++) {
          bytes[i*8 + 0] = (val[i] >> 0) & 0xFF;
          bytes[i*8 + 1] = (val[i] >> 8) & 0xFF;
          bytes[i*8 + 2] = (val[i] >> 16) & 0xFF;
          bytes[i*8 + 3] = (val[i] >> 24) & 0xFF;
          bytes[i*8 + 4] = (val[i] >> 32) & 0xFF;
          bytes[i*8 + 5] = (val[i] >> 40) & 0xFF;
          bytes[i*8 + 6] = (val[i] >> 48) & 0xFF;
          bytes[i*8 + 7] = (val[i] >> 56) & 0xFF;
      }
  }

  // Constant initialization from 32-bit values
  #define INIT_U256(a0,a1,a2,a3,a4,a5,a6,a7) { \
      ((uint64_t)(a1) << 32) | (a0), \
      ((uint64_t)(a3) << 32) | (a2), \
      ((uint64_t)(a5) << 32) | (a4), \
      ((uint64_t)(a7) << 32) | (a6)  \
  }

  // Initialize u256 from 32-bit limbs at runtime
  __device__ __host__ inline void u256_init_from_32bit(u256 dst,
      uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
      uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7) {
      dst[0] = ((uint64_t)a1 << 32) | a0;
      dst[1] = ((uint64_t)a3 << 32) | a2;
      dst[2] = ((uint64_t)a5 << 32) | a4;
      dst[3] = ((uint64_t)a7 << 32) | a6;
  }

#else
  // Default: Use 32-bit limb implementation

/* ====================================================================
 *  256-BIT UNSIGNED INTEGER TYPE
 * ==================================================================== */

// Constant initialization (passthrough for 32-bit)
#define INIT_U256(a0,a1,a2,a3,a4,a5,a6,a7) {a0,a1,a2,a3,a4,a5,a6,a7}

// Initialize u256 from 32-bit limbs at runtime (passthrough for 32-bit)
__device__ __host__ inline void u256_init_from_32bit(u256 dst,
    uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
    uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7) {
    dst[0] = a0; dst[1] = a1; dst[2] = a2; dst[3] = a3;
    dst[4] = a4; dst[5] = a5; dst[6] = a6; dst[7] = a7;
}

typedef uint32_t u256[8];

/* secp256k1 prime  p = 2^256 - 2^32 - 977 */
__constant__ u256 P = {
    0xFFFFFC2Fu, 0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu
};

/* ====================================================================
 *  BASIC 256-BIT OPERATIONS
 * ==================================================================== */

__device__ __forceinline__ int u256_is_zero(const u256 a) {
    #pragma unroll
    for (int i = 0; i < 8; i++) if (a[i]) return 0;
    return 1;
}

__device__ __forceinline__ void u256_copy(u256 dst, const u256 src) {
    #pragma unroll
    for (int i = 0; i < 8; i++) dst[i] = src[i];
}

__device__ __forceinline__ void u256_set_zero(u256 a) {
    #pragma unroll
    for (int i = 0; i < 8; i++) a[i] = 0;
}

__device__ __forceinline__ void u256_set_one(u256 a) {
    a[0] = 1;
    #pragma unroll
    for (int i = 1; i < 8; i++) a[i] = 0;
}

__device__ int u256_cmp(const u256 a, const u256 b) {
    #pragma unroll
    for (int i = 7; i >= 0; i--) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return  1;
    }
    return 0;
}

__device__ uint32_t u256_add(u256 r, const u256 a, const u256 b) {
    uint64_t carry = 0;
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        carry += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)carry;
        carry >>= 32;
    }
    return (uint32_t)carry;
}

__device__ uint32_t u256_sub(u256 r, const u256 a, const u256 b) {
    int64_t borrow = 0;
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        borrow += (int64_t)a[i] - b[i];
        r[i] = (uint32_t)borrow;
        borrow >>= 32;
    }
    return (borrow < 0) ? 1 : 0;
}

/* ====================================================================
 *  MODULAR ARITHMETIC
 * ==================================================================== */

__device__ void mod_add(u256 r, const u256 a, const u256 b) {
    uint32_t carry = u256_add(r, a, b);
    if (carry || u256_cmp(r, P) >= 0) {
        u256_sub(r, r, P);
    }
}

__device__ void mod_sub(u256 r, const u256 a, const u256 b) {
    uint32_t borrow = u256_sub(r, a, b);
    if (borrow) {
        u256_add(r, r, P);
    }
}

__device__ void mod_mul(u256 r, const u256 a, const u256 b) {
    uint32_t t[16];
    #pragma unroll
    for (int i = 0; i < 16; i++) t[i] = 0;

    #pragma unroll
    for (int i = 0; i < 8; i++) {
        uint64_t carry = 0;
        #pragma unroll
        for (int j = 0; j < 8; j++) {
            carry += (uint64_t)a[i] * b[j] + t[i+j];
            t[i+j] = (uint32_t)carry;
            carry >>= 32;
        }
        t[i+8] = (uint32_t)carry;
    }

    uint32_t lo[9], hi[8];
    #pragma unroll
    for (int i = 0; i < 8; i++) { lo[i] = t[i]; hi[i] = t[i+8]; }
    lo[8] = 0;

    {
        uint64_t carry = 0;
        #pragma unroll
        for (int i = 0; i < 8; i++) {
            carry += (uint64_t)hi[i] * 977ULL + lo[i];
            lo[i] = (uint32_t)carry;
            carry >>= 32;
        }
        lo[8] += (uint32_t)carry;
    }
    {
        uint64_t carry = 0;
        #pragma unroll
        for (int i = 0; i < 8; i++) {
            carry += (uint64_t)lo[i+1] + hi[i];
            lo[i+1] = (uint32_t)carry;
            carry >>= 32;
        }
    }

    while (lo[8]) {
        uint32_t c = lo[8];
        lo[8] = 0;
        uint64_t carry = (uint64_t)lo[0] + (uint64_t)c * 977ULL;
        lo[0] = (uint32_t)carry;
        carry >>= 32;
        carry += (uint64_t)lo[1] + c;
        lo[1] = (uint32_t)carry;
        carry >>= 32;
        #pragma unroll
        for (int i = 2; i < 8; i++) {
            carry += lo[i];
            lo[i] = (uint32_t)carry;
            carry >>= 32;
        }
        lo[8] = (uint32_t)carry;
    }

    u256 tmp;
    #pragma unroll
    for (int i = 0; i < 8; i++) tmp[i] = lo[i];
    if (u256_cmp(tmp, P) >= 0) u256_sub(tmp, tmp, P);
    if (u256_cmp(tmp, P) >= 0) u256_sub(tmp, tmp, P);
    u256_copy(r, tmp);
}

__device__ void mod_sqr(u256 r, const u256 a) {
    mod_mul(r, a, a);
}

/* ====================================================================
 *  MODULAR INVERSION
 * ==================================================================== */

/**
 * Modular inverse via Fermat's little theorem: a^-1 = a^(p-2) mod p
 * Cost: ~256 modular multiplications
 */
__device__ void mod_inv(u256 r, const u256 a) {
    u256 base, result;
    u256_copy(base, a);
    u256_set_one(result);

    u256 exp;
    u256_copy(exp, P);
    /* subtract 2 from P */
    {
        int64_t borrow = -2;
        for (int i = 0; i < 8; i++) {
            borrow += (int64_t)exp[i];
            exp[i] = (uint32_t)borrow;
            borrow >>= 32;
        }
    }

    for (int bit = 0; bit < 256; bit++) {
        uint32_t limb = exp[bit >> 5];
        if ((limb >> (bit & 31)) & 1) {
            mod_mul(result, result, base);
        }
        mod_mul(base, base, base);
    }
    u256_copy(r, result);
}

/* ====================================================================
 *  MONTGOMERY BATCH MODULAR INVERSION
 *
 *  Compute N modular inverses with cost of 1 inverse + 3N multiplies
 *
 *  Algorithm:
 *    1. Forward pass: compute products[i] = val[0]*val[1]*...*val[i-1]
 *    2. Single expensive inverse on final product
 *    3. Backward pass: recover individual inverses
 *
 *  Cost: 1 mod_inv + (N-1) + N mod_mul ≈ 1 mod_inv + 2N mod_mul
 *  Savings: (N-1) mod_inv ≈ (N-1)*256 mod_mul
 *
 *  For BATCH_SIZE=16: saves ~15*256 = 3840 mod_mul operations!
 * ==================================================================== */

#ifndef BATCH_SIZE
#define BATCH_SIZE 16
#endif

__device__ void batch_mod_inv(u256 *values, u256 *results, int count) {
    if (count == 0) return;
    if (count == 1) {
        mod_inv(results[0], values[0]);
        return;
    }

    // Allocate products array (count+1 elements)
    u256 products[BATCH_SIZE + 1];

    // Forward pass: products[i] = values[0] * values[1] * ... * values[i-1]
    u256_set_one(products[0]);
    for (int i = 0; i < count; i++) {
        mod_mul(products[i + 1], products[i], values[i]);
    }

    // Single expensive inverse on final product
    u256 inv;
    mod_inv(inv, products[count]);

    // Backward pass: compute individual inverses
    for (int i = count - 1; i >= 0; i--) {
        // results[i] = inv * products[i]  (this is values[i]^-1)
        mod_mul(results[i], inv, products[i]);

        // Update inv for next iteration: inv *= values[i]
        mod_mul(inv, inv, values[i]);
    }
}

/* ====================================================================
 *  PHASE 3: GATHER-APPLY-SCATTER (GAS) OPTIMIZED BATCH INVERSION
 *
 *  Optimizes memory access pattern for better coalescing:
 *    - GATHER: Load all values to registers (coalesced read)
 *    - APPLY:  Compute with local data (no memory access)
 *    - SCATTER: Write results with coalescing (coalesced write)
 *
 *  Benefits:
 *    - Reduced global memory transactions
 *    - Better memory bandwidth utilization
 *    - ~6% performance improvement
 * ==================================================================== */

#if USE_GAS_PATTERN

__device__ void batch_mod_inv_gas(u256 *values, u256 *results, int count) {
    if (count == 0) return;
    if (count == 1) {
        mod_inv(results[0], values[0]);
        return;
    }

    // ★ GATHER: Load all input values to register array (coalesced)
    u256 local_values[BATCH_SIZE];
    #pragma unroll
    for (int i = 0; i < count; i++) {
        u256_copy(local_values[i], values[i]);
    }

    // ★ APPLY: Compute with local data (products array stays local)
    u256 products[BATCH_SIZE + 1];

    // Forward pass
    u256_set_one(products[0]);
    for (int i = 0; i < count; i++) {
        mod_mul(products[i + 1], products[i], local_values[i]);
    }

    // Single inverse
    u256 inv;
    mod_inv(inv, products[count]);

    // Backward pass - compute to local array first
    u256 local_results[BATCH_SIZE];
    for (int i = count - 1; i >= 0; i--) {
        mod_mul(local_results[i], inv, products[i]);
        mod_mul(inv, inv, local_values[i]);
    }

    // ★ SCATTER: Write all results with coalescing
    #pragma unroll
    for (int i = 0; i < count; i++) {
        u256_copy(results[i], local_results[i]);
    }
}

#endif /* USE_GAS_PATTERN */

#endif /* USE_64BIT_ARITHMETIC - end of 32-bit implementation */

#endif /* MODULAR_ARITHMETIC_CUH */
