#include "../include/secp256k1_params.h"
#include "../include/unified_types.h"

// Basic 256-bit integer operations
__device__ uint256_t device_uint256_add(const uint256_t& a, const uint256_t& b) {
    uint256_t res;
    unsigned __int128 carry = 0;
    unsigned __int128 sum = (unsigned __int128)a.limbs[0] + b.limbs[0];
    res.limbs[0] = (uint64_t)sum;
    carry = sum >> 64;
    sum = (unsigned __int128)a.limbs[1] + b.limbs[1] + carry;
    res.limbs[1] = (uint64_t)sum;
    carry = sum >> 64;
    sum = (unsigned __int128)a.limbs[2] + b.limbs[2] + carry;
    res.limbs[2] = (uint64_t)sum;
    carry = sum >> 64;
    sum = (unsigned __int128)a.limbs[3] + b.limbs[3] + carry;
    res.limbs[3] = (uint64_t)sum;
    return res;
}

__device__ uint256_t device_uint256_sub(const uint256_t& a, const uint256_t& b) {
    uint256_t res;
    unsigned __int128 borrow = 0;
    unsigned __int128 diff = (unsigned __int128)a.limbs[0] - b.limbs[0];
    res.limbs[0] = (uint64_t)diff;
    borrow = (diff >> 64) & 1;
    diff = (unsigned __int128)a.limbs[1] - b.limbs[1] - borrow;
    res.limbs[1] = (uint64_t)diff;
    borrow = (diff >> 64) & 1;
    diff = (unsigned __int128)a.limbs[2] - b.limbs[2] - borrow;
    res.limbs[2] = (uint64_t)diff;
    borrow = (diff >> 64) & 1;
    diff = (unsigned __int128)a.limbs[3] - b.limbs[3] - borrow;
    res.limbs[3] = (uint64_t)diff;
    return res;
}

__device__ uint256_t device_uint256_shr(const uint256_t& a, int shift) {
    if (shift != 1) return a;
    uint256_t res;
    res.limbs[0] = (a.limbs[0] >> 1) | (a.limbs[1] << 63);
    res.limbs[1] = (a.limbs[1] >> 1) | (a.limbs[2] << 63);
    res.limbs[2] = (a.limbs[2] >> 1) | (a.limbs[3] << 63);
    res.limbs[3] = (a.limbs[3] >> 1);
    return res;
}

// Modular arithmetic functions
__device__ uint256_t device_mod_add(const uint256_t& a, const uint256_t& b, const uint256_t& mod) {
    uint256_t sum = device_uint256_add(a, b);
    if (sum >= mod || sum < a) {
        sum = device_uint256_sub(sum, mod);
    }
    return sum;
}

__device__ uint256_t device_mod_sub(const uint256_t& a, const uint256_t& b, const uint256_t& mod) {
    uint256_t diff;
    if (a < b) {
        diff = device_uint256_add(device_uint256_sub(a, b), mod);
    } else {
        diff = device_uint256_sub(a, b);
    }
    return diff;
}

__device__ uint256_t device_mod_mul(const uint256_t& a,
                                    const uint256_t& b,
                                    const uint256_t& mod) {
    // 1) Prodotto completo 512 bit in 8 limb da 64 bit
    unsigned __int128 acc;
    uint64_t t[8];

    #pragma unroll
    for (int i = 0; i < 8; ++i) t[i] = 0;

    // Schoolbook 4x4 -> 8 limb
    #pragma unroll
    for (int i = 0; i < 4; ++i) {
        acc = 0;
        #pragma unroll
        for (int j = 0; j < 4; ++j) {
            acc += (unsigned __int128)a.limbs[i] * b.limbs[j] + t[i + j];
            t[i + j] = (uint64_t)acc;
            acc >>= 64;
        }
        t[i + 4] = (uint64_t)acc;
    }

    // Ora t[0..3] = low 256 bit, t[4..7] = high 256 bit
    uint256_t low;
    uint256_t high;

    low.limbs[0] = t[0];
    low.limbs[1] = t[1];
    low.limbs[2] = t[2];
    low.limbs[3] = t[3];

    high.limbs[0] = t[4];
    high.limbs[1] = t[5];
    high.limbs[2] = t[6];
    high.limbs[3] = t[7];

    // 2) Riduzione modulo p = 2^256 - 2^32 - 977 (secp256k1)
    //    product = low + high * (2^32 + 977)

    // h_shift = high << 32
    uint256_t h_shift;
    h_shift.limbs[0] = (high.limbs[0] << 32);
    h_shift.limbs[1] = (high.limbs[1] << 32) | (high.limbs[0] >> 32);
    h_shift.limbs[2] = (high.limbs[2] << 32) | (high.limbs[1] >> 32);
    h_shift.limbs[3] = (high.limbs[3] << 32) | (high.limbs[2] >> 32);

    // h_mul = high * 977
    uint256_t h_mul;
    unsigned __int128 c = 0;
    #pragma unroll
    for (int i = 0; i < 4; ++i) {
        c += (unsigned __int128)high.limbs[i] * 977ULL;
        h_mul.limbs[i] = (uint64_t)c;
        c >>= 64;
    }

    // t_red = low + h_shift + h_mul
    uint256_t t_red = low;
    t_red = device_uint256_add(t_red, h_shift);
    t_red = device_uint256_add(t_red, h_mul);

   // Final normalization WITHOUT device_uint256_gte
// Compare manually limb by limb
bool ge =
    (t_red.limbs[3] > mod.limbs[3]) ||
    (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] > mod.limbs[2]) ||
    (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] == mod.limbs[2] && t_red.limbs[1] > mod.limbs[1]) ||
    (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] == mod.limbs[2] && t_red.limbs[1] == mod.limbs[1] && t_red.limbs[0] >= mod.limbs[0]);

if (ge) {
    t_red = device_uint256_sub(t_red, mod);

    // second subtract if still >= mod
    bool ge2 =
        (t_red.limbs[3] > mod.limbs[3]) ||
        (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] > mod.limbs[2]) ||
        (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] == mod.limbs[2] && t_red.limbs[1] > mod.limbs[1]) ||
        (t_red.limbs[3] == mod.limbs[3] && t_red.limbs[2] == mod.limbs[2] && t_red.limbs[1] == mod.limbs[1] && t_red.limbs[0] >= mod.limbs[0]);

    if (ge2)
        t_red = device_uint256_sub(t_red, mod);
}

return t_red;

}



// Modular exponentiation: base^exp mod mod (Fermat per l'inverso)
__device__ uint256_t device_mod_pow(uint256_t base,
                                    uint256_t exp,
                                    const uint256_t& mod) {
    uint256_t res = {{1, 0, 0, 0}}; // 1

    for (int i = 0; i < 256; ++i) {
        if (exp.limbs[0] & 1ULL) {
            res = device_mod_mul(res, base, mod);
        }
        base = device_mod_mul(base, base, mod);
        exp  = device_uint256_shr(exp, 1);
    }

    return res;
}

__device__ uint256_t device_mod_inv(const uint256_t& n, const uint256_t& mod) {
    uint256_t two       = {{2, 0, 0, 0}};
    uint256_t exp       = device_uint256_sub(mod, two); // mod-2
    return device_mod_pow(n, exp, mod);
}

// Elliptic Curve Point Arithmetic in Jacobian Coordinates (DEVICE)

__device__ Point_Device_Jacobian point_double(const Point_Device_Jacobian& p) {
    Point_Device_Jacobian R{};

    if (p.is_infinity ||
        (p.y.limbs[0] == 0 && p.y.limbs[1] == 0 &&
         p.y.limbs[2] == 0 && p.y.limbs[3] == 0)) {
        R.is_infinity = true;
        return R;
    }

    const uint256_t& P = d_SECP256K1_P;

    uint256_t TWO   = {{2, 0, 0, 0}};
    uint256_t THREE = {{3, 0, 0, 0}};
    uint256_t FOUR  = {{4, 0, 0, 0}};
    uint256_t EIGHT = {{8, 0, 0, 0}};

    uint256_t Ysq = device_mod_mul(p.y, p.y, P);
    uint256_t S   = device_mod_mul(FOUR, p.x, P);
    S             = device_mod_mul(S, Ysq, P);
    uint256_t M   = device_mod_mul(THREE, device_mod_mul(p.x, p.x, P), P);

    R.x = device_mod_mul(M, M, P);
    R.x = device_mod_sub(R.x, device_mod_add(S, S, P), P);

    R.z = device_mod_mul(TWO, p.y, P);
    R.z = device_mod_mul(R.z, p.z, P);

    uint256_t T = device_mod_sub(S, R.x, P);
    R.y = device_mod_mul(M, T, P);

    T = device_mod_mul(Ysq, Ysq, P);
    T = device_mod_mul(EIGHT, T, P);
    R.y = device_mod_sub(R.y, T, P);

    R.is_infinity = false;
    return R;
}

__device__ Point_Device_Jacobian device_point_add(const Point_Device_Jacobian& p1,
                                                  const Point_Device_Jacobian& p2) {
    if (p1.is_infinity) return p2;
    if (p2.is_infinity) return p1;

    Point_Device_Jacobian R{};
    const uint256_t& P = d_SECP256K1_P;

    uint256_t Z1Z1 = device_mod_mul(p1.z, p1.z, P);
    uint256_t Z2Z2 = device_mod_mul(p2.z, p2.z, P);
    uint256_t U1   = device_mod_mul(p1.x, Z2Z2, P);
    uint256_t U2   = device_mod_mul(p2.x, Z1Z1, P);
    uint256_t S1   = device_mod_mul(p1.y, p2.z, P);
    S1             = device_mod_mul(S1, Z2Z2, P);
    uint256_t S2   = device_mod_mul(p2.y, p1.z, P);
    S2             = device_mod_mul(S2, Z1Z1, P);

    bool u_equal =
        (U1.limbs[0] == U2.limbs[0] && U1.limbs[1] == U2.limbs[1] &&
         U1.limbs[2] == U2.limbs[2] && U1.limbs[3] == U2.limbs[3]);

    if (u_equal) {
        bool s_equal =
            (S1.limbs[0] == S2.limbs[0] && S1.limbs[1] == S2.limbs[1] &&
             S1.limbs[2] == S2.limbs[2] && S1.limbs[3] == S2.limbs[3]);
        if (!s_equal) {
            R.is_infinity = true;
            return R;
        }
        return point_double(p1);
    }

    uint256_t H    = device_mod_sub(U2, U1, P);
    uint256_t R_   = device_mod_sub(S2, S1, P);
    uint256_t H2   = device_mod_mul(H, H, P);
    uint256_t H3   = device_mod_mul(H, H2, P);
    uint256_t U1H2 = device_mod_mul(U1, H2, P);

    R.x = device_mod_mul(R_, R_, P);
    R.x = device_mod_sub(R.x, H3, P);
    R.x = device_mod_sub(R.x, device_mod_add(U1H2, U1H2, P), P);

    uint256_t T    = device_mod_sub(U1H2, R.x, P);
    R.y            = device_mod_mul(R_, T, P);
    uint256_t S1H3 = device_mod_mul(S1, H3, P);
    R.y            = device_mod_sub(R.y, S1H3, P);

    R.z = device_mod_mul(p1.z, p2.z, P);
    R.z = device_mod_mul(R.z, H, P);

    R.is_infinity = false;
    return R;
}

// Point multiplication using the double-and-add algorithm
__device__ Point_Device_Jacobian device_point_mul(const uint256_t& k,
                                                  const Point_Device_Jacobian& p) {
    Point_Device_Jacobian res{};
    res.is_infinity = true;

    Point_Device_Jacobian temp = p;
    uint256_t temp_k           = k;

    for (int i = 0; i < 256; ++i) {
        if (temp_k.limbs[0] & 1ULL) {
            res = device_point_add(res, temp);
        }
        temp   = point_double(temp);
        temp_k = device_uint256_shr(temp_k, 1);
    }

    return res;
}


