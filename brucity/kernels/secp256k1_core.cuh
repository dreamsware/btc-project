/**
 * secp256k1_core.cuh - Elliptic curve operations for secp256k1
 *
 * Extracted from vanity_btc_batch_complete.cu for modularity
 * Implements:
 *  - Jacobian coordinate EC point representation
 *  - Point doubling (ec_double)
 *  - Point addition (ec_add)
 *  - Scalar multiplication (ec_mul_G)
 *  - Affine conversion (ec_to_affine)
 */

#ifndef SECP256K1_CORE_CUH
#define SECP256K1_CORE_CUH

#include "modular_arithmetic.cuh"

/* ====================================================================
 *  SECP256K1 CONSTANTS
 * ==================================================================== */

/* Generator point G (affine coordinates) */
__constant__ u256 GX = INIT_U256(
    0x16F81798u, 0x59F2815Bu, 0x2DCE28D9u, 0x029BFCDBu,
    0xCE870B07u, 0x55A06295u, 0xF9DCBBACu, 0x79BE667Eu
);

__constant__ u256 GY = INIT_U256(
    0xFB10D4B8u, 0x9C47D08Fu, 0xA6855419u, 0xFD17B448u,
    0x0E1108A8u, 0x5DA4FBFCu, 0x26A3C465u, 0x483ADA77u
);

/* ====================================================================
 *  ELLIPTIC CURVE POINT (Jacobian coordinates)
 *
 *  Jacobian: (X, Y, Z) represents affine point (X/Z^2, Y/Z^3)
 *  - Point at infinity: Z = 0
 *  - Affine conversion requires modular inversion
 *  - Faster for repeated operations (no inversions during computation)
 * ==================================================================== */

struct ECPoint {
    u256 x, y, z;
};

__device__ void ec_set_infinity(ECPoint &p) {
    u256_set_zero(p.x);
    u256_set_one(p.y);
    u256_set_zero(p.z);
}

__device__ int ec_is_infinity(const ECPoint &p) {
    return u256_is_zero(p.z);
}

/* ====================================================================
 *  POINT DOUBLING: R = 2P
 *
 *  Jacobian doubling formulas (for curve y^2 = x^3 + 7):
 *    S = 4*X*Y^2
 *    M = 3*X^2
 *    X' = M^2 - 2*S
 *    Y' = M*(S - X') - 8*Y^4
 *    Z' = 2*Y*Z
 *
 *  Cost: 4 mul + 4 sqr + 8 add/sub
 * ==================================================================== */

__device__ void ec_double(ECPoint &r, const ECPoint &p) {
    if (ec_is_infinity(p) || u256_is_zero(p.y)) {
        ec_set_infinity(r);
        return;
    }
    u256 s, m, t, tmp, ysq;

    mod_sqr(ysq, p.y);

    mod_mul(s, p.x, ysq);
    mod_add(s, s, s);
    mod_add(s, s, s);

    mod_sqr(m, p.x);
    u256_copy(tmp, m);
    mod_add(m, m, tmp);
    mod_add(m, m, tmp);

    mod_sqr(t, m);
    mod_sub(t, t, s);
    mod_sub(t, t, s);

    u256_copy(r.x, t);

    mod_sub(tmp, s, t);
    mod_mul(tmp, m, tmp);
    u256 y4;
    mod_sqr(y4, ysq);
    mod_add(y4, y4, y4);
    mod_add(y4, y4, y4);
    mod_add(y4, y4, y4);
    mod_sub(r.y, tmp, y4);

    mod_mul(r.z, p.y, p.z);
    mod_add(r.z, r.z, r.z);
}

/* ====================================================================
 *  POINT ADDITION: R = P + Q
 *
 *  Jacobian addition formulas (handles special cases):
 *    - P or Q at infinity: return the other point
 *    - P == Q: use doubling
 *    - P == -Q: return infinity
 *
 *  Cost: 11 mul + 5 sqr + 9 add/sub
 * ==================================================================== */

__device__ void ec_add(ECPoint &r, const ECPoint &p, const ECPoint &q) {
    if (ec_is_infinity(p)) { u256_copy(r.x,q.x); u256_copy(r.y,q.y); u256_copy(r.z,q.z); return; }
    if (ec_is_infinity(q)) { u256_copy(r.x,p.x); u256_copy(r.y,p.y); u256_copy(r.z,p.z); return; }

    u256 z1sq, z2sq, u1, u2, s1, s2, h, i, j, rr, v, tmp;

    mod_sqr(z1sq, p.z);
    mod_sqr(z2sq, q.z);
    mod_mul(u1, p.x, z2sq);
    mod_mul(u2, q.x, z1sq);
    mod_mul(tmp, q.z, z2sq);
    mod_mul(s1, p.y, tmp);
    mod_mul(tmp, p.z, z1sq);
    mod_mul(s2, q.y, tmp);

    if (u256_cmp(u1, u2) == 0) {
        if (u256_cmp(s1, s2) == 0) {
            ec_double(r, p);
            return;
        }
        ec_set_infinity(r);
        return;
    }

    mod_sub(h, u2, u1);
    mod_add(i, h, h);
    mod_sqr(i, i);
    mod_mul(j, h, i);
    mod_sub(rr, s2, s1);
    mod_add(rr, rr, rr);
    mod_mul(v, u1, i);

    mod_sqr(r.x, rr);
    mod_sub(r.x, r.x, j);
    mod_sub(r.x, r.x, v);
    mod_sub(r.x, r.x, v);

    mod_sub(tmp, v, r.x);
    mod_mul(tmp, rr, tmp);
    u256 s1j;
    mod_mul(s1j, s1, j);
    mod_add(s1j, s1j, s1j);
    mod_sub(r.y, tmp, s1j);

    mod_add(tmp, p.z, q.z);
    mod_sqr(tmp, tmp);
    mod_sub(tmp, tmp, z1sq);
    mod_sub(tmp, tmp, z2sq);
    mod_mul(r.z, tmp, h);
}

/* ====================================================================
 *  SCALAR MULTIPLICATION: R = k * G
 *
 *  Binary double-and-add method (baseline)
 *    - Scans scalar k from MSB to LSB
 *    - Doubles accumulated result for each bit
 *    - Adds G if bit is 1
 *
 *  Cost: ~256 doublings + ~128 additions (on average)
 *  Total: ~256*(4M+4S) + 128*(11M+5S) ≈ 2432M + 1664S
 *
 *  This is the main performance bottleneck (~65% of kernel time)
 * ==================================================================== */

__device__ void ec_mul_G(ECPoint &result, const u256 k) {
    ECPoint G_jac;
    u256_copy(G_jac.x, GX);
    u256_copy(G_jac.y, GY);
    u256_set_one(G_jac.z);

    ec_set_infinity(result);

    int started = 0;
    // NO #pragma unroll — branches in loop body confuse NVCC unrolling
    for (int bit = 255; bit >= 0; bit--) {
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

/* ====================================================================
 *  AFFINE CONVERSION: (x, y) = (X/Z^2, Y/Z^3)
 *
 *  Converts Jacobian coordinates to affine coordinates
 *  Requires one modular inversion (expensive!)
 *
 *  Cost: 1 inv + 3 mul + 1 sqr
 *  Note: Batch inversion optimization amortizes this cost across
 *        multiple points by doing all inversions together
 * ==================================================================== */

__device__ void ec_to_affine(u256 ax, u256 ay, const ECPoint &p) {
    u256 zinv, zinv2, zinv3;
    mod_inv(zinv, p.z);
    mod_sqr(zinv2, zinv);
    mod_mul(zinv3, zinv2, zinv);
    mod_mul(ax, p.x, zinv2);
    mod_mul(ay, p.y, zinv3);
}

/* ====================================================================
 *  MIXED ADDITION: R = P(Jacobian) + Q(affine)
 *
 *  Optimized for adding affine point to Jacobian point
 *  Cost: 7 mul + 4 sqr + 9 add/sub (vs 11 mul + 5 sqr for full addition)
 * ==================================================================== */

__device__ void ec_add_mixed(ECPoint &r, const ECPoint &p, const u256 qx, const u256 qy) {
    if (ec_is_infinity(p)) {
        u256_copy(r.x, qx);
        u256_copy(r.y, qy);
        u256_set_one(r.z);
        return;
    }

    u256 z1sq, u2, s2, h, hh, i, j, rr, v, tmp;

    // u2 = qx * z1^2
    mod_sqr(z1sq, p.z);
    mod_mul(u2, qx, z1sq);

    // s2 = qy * z1^3
    mod_mul(tmp, p.z, z1sq);
    mod_mul(s2, qy, tmp);

    // Check if points are equal or inverse
    if (u256_cmp(p.x, u2) == 0) {
        if (u256_cmp(p.y, s2) == 0) {
            ec_double(r, p);
        } else {
            ec_set_infinity(r);
        }
        return;
    }

    // h = u2 - x1
    mod_sub(h, u2, p.x);

    // hh = h^2
    mod_sqr(hh, h);

    // i = 4 * hh
    mod_add(i, hh, hh);
    mod_add(i, i, i);

    // j = h * i
    mod_mul(j, h, i);

    // r = 2 * (s2 - y1)
    mod_sub(rr, s2, p.y);
    mod_add(rr, rr, rr);

    // v = x1 * i
    mod_mul(v, p.x, i);

    // x3 = r^2 - j - 2*v
    mod_sqr(r.x, rr);
    mod_sub(r.x, r.x, j);
    mod_sub(r.x, r.x, v);
    mod_sub(r.x, r.x, v);

    // y3 = r * (v - x3) - 2 * y1 * j
    mod_sub(tmp, v, r.x);
    mod_mul(tmp, rr, tmp);
    mod_mul(r.y, p.y, j);
    mod_add(r.y, r.y, r.y);
    mod_sub(r.y, tmp, r.y);

    // z3 = (z1 + h)^2 - z1^2 - hh = 2 * z1 * h
    mod_mul(r.z, p.z, h);
    mod_add(r.z, r.z, r.z);
}

/* ====================================================================
 *  BATCH JACOBIAN TO AFFINE CONVERSION
 *
 *  Convert N Jacobian points to affine using Montgomery trick
 *  Cost: 1 inversion + (3*N + 1) multiplications
 *  vs N inversions for sequential conversion
 *
 *  Savings for N=16: 15 inversions ≈ 7680 multiplications!
 * ==================================================================== */

__device__ void batch_jacobian_to_affine(
    const ECPoint *jac_points,
    u256 *affine_x,
    u256 *affine_y,
    int count
) {
    if (count == 0) return;

    if (count == 1) {
        ec_to_affine(affine_x[0], affine_y[0], jac_points[0]);
        return;
    }

    // Extract Z coordinates
    u256 z_coords[BATCH_SIZE];
    u256 z_inv[BATCH_SIZE];

    for (int i = 0; i < count; i++) {
        u256_copy(z_coords[i], jac_points[i].z);
    }

    // Batch invert all Z coordinates using Montgomery trick
    batch_mod_inv(z_coords, z_inv, count);

    // Convert each point: (x, y) = (X/Z^2, Y/Z^3)
    for (int i = 0; i < count; i++) {
        u256 zinv2, zinv3;
        mod_sqr(zinv2, z_inv[i]);
        mod_mul(zinv3, zinv2, z_inv[i]);
        mod_mul(affine_x[i], jac_points[i].x, zinv2);
        mod_mul(affine_y[i], jac_points[i].y, zinv3);
    }
}

#endif /* SECP256K1_CORE_CUH */
