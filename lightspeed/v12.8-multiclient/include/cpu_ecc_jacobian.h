#ifndef CPU_ECC_JACOBIAN_H
#define CPU_ECC_JACOBIAN_H

#include "unified_types.h"

// Forward declaration per i tipi usati solo per riferimento
struct Point_Affine;

extern "C" {
    void cpu_ec_to_jacobian(Point_Jacobian& result, const Point_Affine& point);
    void cpu_ec_to_affine(Point_Affine& result, const Point_Jacobian& point, const uint256_t& mod);
    void cpu_point_double(Point_Jacobian& R, const Point_Jacobian& P, const uint256_t& mod);
    void cpu_point_add(Point_Jacobian& R, const Point_Jacobian& P, const Point_Jacobian& Q, const uint256_t& mod);
    void cpu_point_mul(Point_Jacobian& R, const Point_Jacobian& P, const uint256_t& k, const uint256_t& mod);
}

#endif // CPU_ECC_JACOBIAN_H

