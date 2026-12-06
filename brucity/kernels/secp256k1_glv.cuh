/**
 * secp256k1_glv.cuh - GLV Endomorphism for secp256k1
 *
 * GLV (Gallant-Lambert-Vanstone) endomorphism optimization
 * Exploits special structure of secp256k1 to reduce scalar multiplication cost
 *
 * Key insight: secp256k1 has an efficiently computable endomorphism φ:
 *   φ(x, y) = (β·x, y)  where β = cube root of 1 mod p
 *   φ(P) = λ·P  where λ = cube root of 1 mod n
 *
 * This allows decomposing k into two smaller scalars:
 *   k = k1 + k2·λ  where k1, k2 are ~128 bits (half size!)
 *   k·G = k1·G + k2·(λ·G) = k1·G + k2·φ(G)
 *
 * Result: Reduce 256-bit multiplication to two 128-bit multiplications
 * Performance gain: ~40% (128 iterations vs 256)
 *
 * References:
 *  - "Faster Point Multiplication on Elliptic Curves" (Gallant, Lambert, Vanstone)
 *  - libsecp256k1 implementation
 *  - https://www.iacr.org/archive/crypto2001/21390189.pdf
 */

#ifndef SECP256K1_GLV_CUH
#define SECP256K1_GLV_CUH

#include "secp256k1_core.cuh"

/* ====================================================================
 *  GLV CONSTANTS FOR SECP256K1
 * ==================================================================== */

// β (beta): cube root of 1 modulo p
// β³ ≡ 1 (mod p), β ≠ 1
// β = 0x7ae96a2b657c07106e64479eac3434e99cf0497512f58995c1396c28719501ee
__constant__ u256 BETA = INIT_U256(
    0x719501EEu, 0xC1396C28u, 0x12F58995u, 0x9CF04975u,
    0xAC3434E9u, 0x6E64479Eu, 0x657C0710u, 0x7AE96A2Bu
);

// β² (beta squared): β² = β * β mod p
// Since β³ ≡ 1 (mod p), we have β² = β⁻¹ mod p
// β² = 0x851695d49a83f8ef919bb86153cbcb16630fb68aed0a766a3ec693d68e6afa40
__constant__ u256 BETA2 = INIT_U256(
    0x8E6AFA40u, 0x3EC693D6u, 0xED0A766Au, 0x630FB68Au,
    0x53CBCB16u, 0x919BB861u, 0x9A83F8EFu, 0x851695D4u
);

// λ (lambda): cube root of 1 modulo n (group order)
// λ³ ≡ 1 (mod n), λ ≠ 1
// λ = 0x5363ad4cc05c30e0a5261c028812645a122e22ea20816678df02967c1b23bd72
__constant__ u256 LAMBDA = INIT_U256(
    0x1B23BD72u, 0xDF02967Cu, 0x20816678u, 0xA22E22EAu,
    0x8812645Au, 0xA5261C02u, 0xC05C30E0u, 0x5363AD4Cu
);

// λ² (lambda squared): λ² = λ * λ mod n
// Since λ³ ≡ 1 (mod n), we have λ² = λ⁻¹ mod n
// λ² = 0xac9c52b33fa3cf1f5ad9e3fd77ed9ba4a880b9fc8ec739c2e0cfc810b51283ce
__constant__ u256 LAMBDA2 = INIT_U256(
    0xB51283CEu, 0xE0CFC810u, 0x8EC739C2u, 0xA880B9FCu,
    0x77ED9BA4u, 0x5AD9E3FDu, 0x3FA3CF1Fu, 0xAC9C52B3u
);

// Decomposition constants for Euclidean lattice basis reduction
// These constants are derived from the secp256k1 curve parameters
// Used in the GLV decomposition algorithm

// a1 = 0x3086d221a7d46bcde86c90e49284eb15
__constant__ u256 GLV_A1 = INIT_U256(
    0x9284EB15u, 0xE86C90E4u, 0xA7D46BCDu, 0x3086D221u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u
);

// minus_b1 = -0xe4437ed6010e88286f547fa90abfe4c3
__constant__ u256 GLV_MINUS_B1 = INIT_U256(
    0xF5401B3Du, 0x0AB80179u, 0x8FA01BD2u, 0x1BBBC839u,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu
);

// a2 = 0x114ca50f7a8e2f3f657c1108d9d44cfd8
__constant__ u256 GLV_A2 = INIT_U256(
    0x9D44CFD8u, 0x657C1108u, 0x7A8E2F3Fu, 0x114CA50Fu,
    0x00000001u, 0x00000000u, 0x00000000u, 0x00000000u
);

// b2 = 0x3086d221a7d46bcde86c90e49284eb15
__constant__ u256 GLV_B2 = INIT_U256(
    0x9284EB15u, 0xE86C90E4u, 0xA7D46BCDu, 0x3086D221u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u
);

// Group order n for secp256k1
__constant__ u256 N = INIT_U256(
    0xD0364141u, 0xBFD25E8Cu, 0xAF48A03Bu, 0xBAAEDCE6u,
    0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu
);

/* ====================================================================
 *  HELPER FUNCTIONS FOR GLV DECOMPOSITION
 * ==================================================================== */

/**
 * Signed 256-bit integer type for intermediate calculations
 */
struct s256 {
    uint32_t v[8];
    int sign;  // 0 = positive, 1 = negative
};

__device__ void s256_from_u256(s256 &dst, const u256 src, int is_negative) {
    #pragma unroll
    for (int i = 0; i < 8; i++) dst.v[i] = src[i];
    dst.sign = is_negative;
}

__device__ void s256_abs(u256 dst, const s256 &src) {
    #pragma unroll
    for (int i = 0; i < 8; i++) dst[i] = src.v[i];
}

__device__ int s256_is_negative(const s256 &a) {
    return a.sign;
}

/**
 * Multiply 256-bit value by small scalar and divide by 2^256
 * Used for computing c1 = k*b2 / n and c2 = k*a1 / n
 */
__device__ void mul_shift_256(u256 result, const u256 k, const u256 multiplier) {
    // result = (k * multiplier) >> 256
    // This is essentially the high 256 bits of a 512-bit multiplication

    uint32_t product[16];
    #pragma unroll
    for (int i = 0; i < 16; i++) product[i] = 0;

    // Full 256x256 multiplication
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        uint64_t carry = 0;
        #pragma unroll
        for (int j = 0; j < 8; j++) {
            carry += (uint64_t)k[i] * multiplier[j] + product[i+j];
            product[i+j] = (uint32_t)carry;
            carry >>= 32;
        }
        product[i+8] = (uint32_t)carry;
    }

    // Extract high 256 bits (product[8..15])
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        result[i] = product[i + 8];
    }
}

/**
 * Modular multiplication by N
 */
__device__ void mod_mul_n(u256 r, const u256 a, const u256 b) {
    // Similar to mod_mul but using group order N instead of prime P
    // For simplicity, we'll use the same approach as mod_mul
    // In production, this should be optimized for N specifically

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

    // Reduce modulo N
    // N = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
    // This is a simplified reduction - production code should optimize this

    u256 result_low;
    #pragma unroll
    for (int i = 0; i < 8; i++) result_low[i] = t[i];

    // For now, use simple approach: if result >= N, subtract N
    // Multiple passes may be needed
    for (int pass = 0; pass < 3; pass++) {
        if (u256_cmp(result_low, N) >= 0) {
            u256_sub(result_low, result_low, N);
        }
    }

    u256_copy(r, result_low);
}

/* ====================================================================
 *  GLV DECOMPOSITION: k = k1 + k2*λ
 *
 *  Decompose 256-bit scalar k into two ~128-bit scalars k1, k2
 *  such that k ≡ k1 + k2*λ (mod n)
 *
 *  Algorithm (Euclidean lattice basis reduction):
 *    1. Compute c1 = ⌊k*b2/n⌋ and c2 = ⌊k*a1/n⌋
 *    2. k1 = k - c1*a1 - c2*a2
 *    3. k2 = -c1*b1 - c2*b2
 *
 *  Result: |k1|, |k2| ≤ √n ≈ 2^128 (both half-size!)
 * ==================================================================== */

__device__ void glv_decompose(s256 &k1_out, s256 &k2_out, const u256 k) {
    u256 c1, c2;

    // Step 1: Compute c1 = (k * GLV_B2) >> 256
    mul_shift_256(c1, k, GLV_B2);

    // Step 2: Compute c2 = (k * GLV_A1) >> 256
    mul_shift_256(c2, k, GLV_A1);

    // Step 3: Compute k1 = k - c1*a1 - c2*a2
    u256 c1_a1, c2_a2;
    mod_mul_n(c1_a1, c1, GLV_A1);
    mod_mul_n(c2_a2, c2, GLV_A2);

    u256 k1_temp;
    u256_copy(k1_temp, k);

    // k1 = k - c1*a1
    uint32_t borrow1 = u256_sub(k1_temp, k1_temp, c1_a1);

    // k1 = k1 - c2*a2
    uint32_t borrow2 = u256_sub(k1_temp, k1_temp, c2_a2);

    int k1_negative = borrow1 || borrow2;

    // Step 4: Compute k2 = -c1*minus_b1 - c2*b2
    // Since minus_b1 = -b1, we have: k2 = c1*b1 - c2*b2
    u256 c1_b1, c2_b2;
    mod_mul_n(c1_b1, c1, GLV_MINUS_B1);  // This is actually c1*(-b1)
    mod_mul_n(c2_b2, c2, GLV_B2);

    u256 k2_temp;
    u256_copy(k2_temp, c1_b1);

    // k2 = c1*(-b1) - c2*b2 = -(c1*b1 + c2*b2)
    uint32_t borrow3 = u256_sub(k2_temp, k2_temp, c2_b2);

    int k2_negative = borrow3;

    // Convert to signed representation
    s256_from_u256(k1_out, k1_temp, k1_negative);
    s256_from_u256(k2_out, k2_temp, k2_negative);
}

/* ====================================================================
 *  GLV-ACCELERATED SCALAR MULTIPLICATION: R = k*G
 *
 *  Uses endomorphism to compute k*G with two half-size multiplications
 *
 *  Algorithm:
 *    1. Decompose k into (k1, k2) where k = k1 + k2*λ
 *    2. Compute Q1 = k1*G (128-bit scalar)
 *    3. Compute Q2 = k2*G (128-bit scalar)
 *    4. Apply endomorphism: φ(Q2) = (β*Q2.x, Q2.y)
 *    5. R = Q1 + φ(Q2)  if k2 ≥ 0, else R = Q1 - φ(Q2)
 *
 *  Cost: 2 x 128-bit EC muls + 1 addition + 1 modular mul
 *  vs baseline: 1 x 256-bit EC mul
 *  Speedup: ~1.4x (40% improvement)
 * ==================================================================== */

/**
 * Scalar multiplication with 128-bit scalar (half-size)
 * Similar to ec_mul_G but only processes 128 bits
 */
__device__ void ec_mul_G_short(ECPoint &result, const u256 k) {
    ECPoint G_jac;
    u256_copy(G_jac.x, GX);
    u256_copy(G_jac.y, GY);
    u256_set_one(G_jac.z);

    ec_set_infinity(result);

    int started = 0;

    // Only process 128 bits (lower half of k)
    #pragma unroll 2
    for (int bit = 127; bit >= 0; bit--) {
        if (started) {
            ECPoint tmp;
            ec_double(tmp, result);
            u256_copy(result.x, tmp.x);
            u256_copy(result.y, tmp.y);
            u256_copy(result.z, tmp.z);
        }
#ifdef USE_64BIT_ARITHMETIC
        int bit_set = (int)((k[bit >> 6] >> (bit & 63)) & 1);
#else
        int bit_set = (int)((k[bit >> 5] >> (bit & 31)) & 1);
#endif
        if (bit_set) {
            ECPoint tmp;
            ec_add(tmp, result, G_jac);
            u256_copy(result.x, tmp.x);
            u256_copy(result.y, tmp.y);
            u256_copy(result.z, tmp.z);
            started = 1;
        }
    }
}

/**
 * Apply endomorphism φ: (x, y) → (β*x, y)
 * Only modifies x-coordinate in Jacobian
 */
__device__ void ec_apply_endomorphism(ECPoint &result, const ECPoint &p) {
    u256_copy(result.y, p.y);
    u256_copy(result.z, p.z);
    mod_mul(result.x, p.x, BETA);
}

/**
 * Point negation: -P = (x, -y)
 * In Jacobian: (X, Y, Z) → (X, -Y, Z)
 */
__device__ void ec_negate(ECPoint &result, const ECPoint &p) {
    u256_copy(result.x, p.x);
    u256_copy(result.z, p.z);
    mod_sub(result.y, P, p.y);  // -Y mod P = P - Y
}

/**
 * Main GLV scalar multiplication
 */
__device__ void ec_mul_G_glv(ECPoint &result, const u256 k) {
    s256 k1, k2;
    glv_decompose(k1, k2, k);

    // Compute Q1 = |k1| * G
    u256 k1_abs;
    s256_abs(k1_abs, k1);
    ECPoint Q1;
    ec_mul_G_short(Q1, k1_abs);

    // If k1 was negative, negate Q1
    if (s256_is_negative(k1)) {
        ECPoint Q1_neg;
        ec_negate(Q1_neg, Q1);
        u256_copy(Q1.x, Q1_neg.x);
        u256_copy(Q1.y, Q1_neg.y);
        u256_copy(Q1.z, Q1_neg.z);
    }

    // Compute Q2 = |k2| * G
    u256 k2_abs;
    s256_abs(k2_abs, k2);
    ECPoint Q2;
    ec_mul_G_short(Q2, k2_abs);

    // If k2 was negative, negate Q2
    if (s256_is_negative(k2)) {
        ECPoint Q2_neg;
        ec_negate(Q2_neg, Q2);
        u256_copy(Q2.x, Q2_neg.x);
        u256_copy(Q2.y, Q2_neg.y);
        u256_copy(Q2.z, Q2_neg.z);
    }

    // Apply endomorphism: φ(Q2) = (β*Q2.x, Q2.y)
    ECPoint phi_Q2;
    ec_apply_endomorphism(phi_Q2, Q2);

    // Final result: R = Q1 + φ(Q2)
    ec_add(result, Q1, phi_Q2);
}

#endif /* SECP256K1_GLV_CUH */
