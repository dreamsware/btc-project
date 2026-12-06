#include "elliptic_curve.h"
#include "cpu_uint256_math.h"

// ------------------------------------------------------------
// Utility
// ------------------------------------------------------------
static inline bool uint256_is_zero(const uint256_t& a) {
    return (a.limbs[0] == 0 &&
            a.limbs[1] == 0 &&
            a.limbs[2] == 0 &&
            a.limbs[3] == 0);
}

static inline uint256_t uint256_from_u64(uint64_t v) {
    uint256_t r;
    r.limbs[0] = v;
    r.limbs[1] = 0;
    r.limbs[2] = 0;
    r.limbs[3] = 0;
    return r;
}

static inline uint256_t uint256_one() {
    return uint256_from_u64(1);
}

static inline uint256_t uint256_two() {
    return uint256_from_u64(2);
}

// shift-right di 1 bit
static void uint256_shr1(uint256_t& x) {
    uint64_t b0 = x.limbs[0];
    uint64_t b1 = x.limbs[1];
    uint64_t b2 = x.limbs[2];
    uint64_t b3 = x.limbs[3];

    x.limbs[0] = (b0 >> 1) | (b1 << 63);
    x.limbs[1] = (b1 >> 1) | (b2 << 63);
    x.limbs[2] = (b2 >> 1) | (b3 << 63);
    x.limbs[3] = (b3 >> 1);
}

// ------------------------------------------------------------
// Modular exponentiation: base^exp mod modP
// ------------------------------------------------------------
static uint256_t modexp(uint256_t base, uint256_t exp, const uint256_t& modP) {
    uint256_t result = uint256_one();

    while (!uint256_is_zero(exp)) {
        if (exp.limbs[0] & 1ULL) {
            result = cpu_mod_mul(result, base, modP);
        }
        base = cpu_mod_mul(base, base, modP);
        uint256_shr1(exp);
    }
    return result;
}

// ------------------------------------------------------------
// Jacobian → Affine normalization
// ------------------------------------------------------------
void cpu_normalize_jacobian_sequence(
    Point_Affine* out,
    const CPUPointJacobian* in,
    int n,
    const uint256_t& modP
){
    for (int i = 0; i < n; ++i) {
        const CPUPointJacobian& P = in[i];
        Point_Affine& R = out[i];

        if (P.is_infinity || uint256_is_zero(P.z)) {
            R.infinity = true;
            R.x = uint256_from_u64(0);
            R.y = uint256_from_u64(0);
            continue;
        }

        // z_inv = z^(p-2) mod p
        uint256_t exp = cpu_uint256_sub(modP, uint256_two());
        uint256_t z_inv = modexp(P.z, exp, modP);

        uint256_t z2 = cpu_mod_mul(z_inv, z_inv, modP);
        uint256_t z3 = cpu_mod_mul(z2, z_inv, modP);

        R.x = cpu_mod_mul(P.x, z2, modP);
        R.y = cpu_mod_mul(P.y, z3, modP);
        R.infinity = false;
    }
}

// ------------------------------------------------------------
// secp256k1: y^2 = x^3 + 7 mod p
// ------------------------------------------------------------
bool is_point_on_curve(const Point_Affine& point) {
    if (point.infinity)
        return true;

    const uint256_t modP = {{
    0xFFFFFFFEFFFFFC2FULL,
    0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL
}};


    uint256_t x = point.x;
    uint256_t y = point.y;

    uint256_t y2 = cpu_mod_mul(y, y, modP);

    uint256_t x2 = cpu_mod_mul(x, x, modP);
    uint256_t x3 = cpu_mod_mul(x2, x, modP);

    uint256_t seven = uint256_from_u64(7);
    uint256_t rhs = cpu_mod_add(x3, seven, modP);

    return (y2 == rhs);
}

