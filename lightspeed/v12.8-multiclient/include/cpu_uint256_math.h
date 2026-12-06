#ifndef CPU_UINT256_MATH_H
#define CPU_UINT256_MATH_H

#include "unified_types.h"

// Operazioni base su uint256_t lato CPU
uint256_t cpu_uint256_add(const uint256_t& a, const uint256_t& b);
uint256_t cpu_uint256_sub(const uint256_t& a, const uint256_t& b);
uint256_t cpu_uint256_div2(const uint256_t& val);  // divide by 2 (right shift)
double cpu_uint256_to_double(const uint256_t& val);

// Operazioni modulari lato CPU (usate in cpu_ecc_jacobian.cpp)
uint256_t cpu_mod_add(const uint256_t& a, const uint256_t& b, const uint256_t& mod);
uint256_t cpu_mod_sub(const uint256_t& a, const uint256_t& b, const uint256_t& mod);
uint256_t cpu_mod_mul(const uint256_t& a, const uint256_t& b, const uint256_t& mod);

// Confronto di uguaglianza tra uint256_t
bool cpu_uint256_equals(const uint256_t& a, const uint256_t& b);

#endif // CPU_UINT256_MATH_H

