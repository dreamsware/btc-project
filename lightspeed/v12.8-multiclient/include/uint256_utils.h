#pragma once
#include "unified_types.h"

// ===============================
//  uint256_t UTILITIES (CPU)
// ===============================

// Divisione uint256_t / uint32_t (risultato intero)
uint256_t uint256_div_u32(const uint256_t& a, uint32_t b);

// Confronto: x < y ?
bool uint256_lt(const uint256_t &x, const uint256_t &y);

// x == 0 ?
bool uint256_is_zero(const uint256_t &x);

// r = a - b (mod 2^256)
uint256_t uint256_sub(const uint256_t &a, const uint256_t &b);

// true se il modulo sta in 64 bit
bool uint256_mod_is_64bit(const uint256_t &m);

// modulo veloce per moduli <= 64 bit
uint256_t uint256_mod_u64(const uint256_t &a, uint64_t m);

// modulo generico (fallback)
uint256_t uint256_mod_generic(uint256_t a, const uint256_t &m);

// dispatcher intelligente
uint256_t cpu_uint256_mod(const uint256_t &a, const uint256_t &m);

