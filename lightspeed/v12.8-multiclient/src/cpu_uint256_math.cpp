#include "cpu_uint256_math.h"

// confronto base
static bool cpu_uint256_lt(const uint256_t& a, const uint256_t& b) {
    if (a.limbs[3] != b.limbs[3]) return a.limbs[3] < b.limbs[3];
    if (a.limbs[2] != b.limbs[2]) return a.limbs[2] < b.limbs[2];
    if (a.limbs[1] != b.limbs[1]) return a.limbs[1] < b.limbs[1];
    return a.limbs[0] < b.limbs[0];
}

// sottrazione base (già dichiarata in header)
uint256_t cpu_uint256_sub(const uint256_t& a, const uint256_t& b) {
    uint256_t r;
    unsigned __int128 borrow = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 ai = (unsigned __int128)a.limbs[i];
        unsigned __int128 bi = (unsigned __int128)b.limbs[i];
        unsigned __int128 res = ai - bi - borrow;
        r.limbs[i] = (uint64_t)res;
        borrow = (res >> 64) & 1;
    }
    return r;
}


// somma base (now public for use in main.cu)
uint256_t cpu_uint256_add(const uint256_t& a, const uint256_t& b) {
    uint256_t result;
    unsigned __int128 carry = 0;

    for (int i = 0; i < 4; i++) {
        carry += (unsigned __int128)a.limbs[i] + b.limbs[i];
        result.limbs[i] = (uint64_t)carry;
        carry >>= 64;
    }

    return result;
}

// divide by 2 (right shift by 1 bit)
uint256_t cpu_uint256_div2(const uint256_t& val) {
    uint256_t result;
    result.limbs[0] = (val.limbs[0] >> 1) | (val.limbs[1] << 63);
    result.limbs[1] = (val.limbs[1] >> 1) | (val.limbs[2] << 63);
    result.limbs[2] = (val.limbs[2] >> 1) | (val.limbs[3] << 63);
    result.limbs[3] = val.limbs[3] >> 1;
    return result;
}

// confronto di uguaglianza (dichiarato in header)
bool cpu_uint256_equals(const uint256_t& a, const uint256_t& b) {
    return (a.limbs[0] == b.limbs[0] &&
            a.limbs[1] == b.limbs[1] &&
            a.limbs[2] == b.limbs[2] &&
            a.limbs[3] == b.limbs[3]);
}

// addizione modulare
uint256_t cpu_mod_add(const uint256_t& a, const uint256_t& b, const uint256_t& mod) {
    uint256_t sum = cpu_uint256_add(a, b);
    if (cpu_uint256_lt(mod, sum) || cpu_uint256_equals(sum, mod) || cpu_uint256_lt(sum, a)) {
        sum = cpu_uint256_sub(sum, mod);
    }
    return sum;
}

// sottrazione modulare
uint256_t cpu_mod_sub(const uint256_t& a, const uint256_t& b, const uint256_t& mod) {
    if (cpu_uint256_lt(a, b)) {
        uint256_t tmp = cpu_uint256_sub(mod, b);
        return cpu_uint256_add(tmp, a);
    }
    return cpu_uint256_sub(a, b);
}

// moltiplicazione modulare semplice (shift-and-add)
uint256_t cpu_mod_mul(const uint256_t& a, const uint256_t& b, const uint256_t& mod) {
    uint256_t result{{0,0,0,0}};
    uint256_t temp   = a;

    for (int bit = 0; bit < 256; ++bit) {
        int limb_idx = bit / 64;
        int bit_idx  = bit % 64;
        uint64_t mask = (uint64_t)1 << bit_idx;

        if (b.limbs[limb_idx] & mask) {
            result = cpu_mod_add(result, temp, mod);
        }
        temp = cpu_mod_add(temp, temp, mod);
    }

    return result;
}

// conversione a double (già dichiarata in header)
double cpu_uint256_to_double(const uint256_t& val) {
    const double two64 = 18446744073709551616.0; // 2^64
    double d3 = (double)val.limbs[3];
    double d2 = (double)val.limbs[2];
    double d1 = (double)val.limbs[1];
    double d0 = (double)val.limbs[0];

    return (((d3 * two64 + d2) * two64 + d1) * two64 + d0);
}

