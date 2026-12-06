#include "uint256_utils.h"

// =============================================================
//  IMPLEMENTAZIONE FUNZIONI uint256_t (CPU)
// =============================================================

// Divisione uint256_t / uint32_t (risultato intero)
uint256_t uint256_div_u32(const uint256_t& a, uint32_t b) {
    uint256_t q = {{0,0,0,0}};
    unsigned __int128 rem = 0;

    for (int i = 0; i < 4; i++) {
        unsigned __int128 cur = (rem << 64) | a.limbs[i];
        q.limbs[i] = (uint64_t)(cur / b);
        rem        = cur % b;
    }
    return q;
}

// x < y ?
bool uint256_lt(const uint256_t &x, const uint256_t &y) {
    for (int i = 3; i >= 0; --i) {
        if (x.limbs[i] < y.limbs[i]) return true;
        if (x.limbs[i] > y.limbs[i]) return false;
    }
    return false;
}

// x == 0 ?
bool uint256_is_zero(const uint256_t &x) {
    return (x.limbs[0] == 0 &&
            x.limbs[1] == 0 &&
            x.limbs[2] == 0 &&
            x.limbs[3] == 0);
}

// r = a - b (mod 2^256)
uint256_t uint256_sub(const uint256_t &a, const uint256_t &b) {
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

// true se il modulo sta in 64 bit
bool uint256_mod_is_64bit(const uint256_t &m) {
    return (m.limbs[1] == 0 &&
            m.limbs[2] == 0 &&
            m.limbs[3] == 0);
}

// modulo veloce per moduli <= 64 bit
uint256_t uint256_mod_u64(const uint256_t &a, uint64_t m) {
    __uint128_t rem = 0;
    for (int i = 3; i >= 0; --i) {
        __uint128_t cur = (rem << 64) | a.limbs[i];
        rem = cur % m;
    }
    uint256_t r = {{0,0,0,0}};
    r.limbs[0] = (uint64_t)rem;
    return r;
}

// modulo generico (fallback)
uint256_t uint256_mod_generic(uint256_t a, const uint256_t &m) {
    if (uint256_is_zero(m)) return a;
    if (uint256_lt(a, m)) return a;
    while (!uint256_lt(a, m)) {
        a = uint256_sub(a, m);
    }
    return a;
}

// dispatcher intelligente
uint256_t cpu_uint256_mod(const uint256_t &a, const uint256_t &m) {
    if (uint256_is_zero(m)) return a;
    if (uint256_mod_is_64bit(m)) {
        return uint256_mod_u64(a, m.limbs[0]);
    } else {
        return uint256_mod_generic(a, m);
    }
}

