#include "unified_types.h"
#include "cpu_ecc_jacobian.h"
#include "cpu_uint256_math.h"
#include "secp256k1_params_host.h"

/**
 * @brief Doubles a point in Jacobian coordinates on the CPU.
 * @param p The point to double.
 * @return The resulting point, 2*P.
 */
Point_Jacobian host_point_double(const Point_Jacobian& p) {
    if (p.is_infinity) {
        return { {{0}}, {{0}}, {{0}}, true };
    }

    const uint256_t& P = h_SECP256K1_P;
    uint256_t Y2 = cpu_mod_mul(p.y, p.y, P);
    uint256_t S = cpu_mod_mul({{4,0,0,0}}, cpu_mod_mul(p.x, Y2, P), P);
    uint256_t M = cpu_mod_mul({{3,0,0,0}}, cpu_mod_mul(p.x, p.x, P), P);

    Point_Jacobian result;
    result.x = cpu_mod_sub(cpu_mod_mul(M, M, P), cpu_mod_add(S, S, P), P);
    
    uint256_t T = cpu_mod_sub(S, result.x, P);
    result.y = cpu_mod_mul(M, T, P);
    T = cpu_mod_mul({{8,0,0,0}}, cpu_mod_mul(Y2, Y2, P), P);
    result.y = cpu_mod_sub(result.y, T, P);

    result.z = cpu_mod_mul({{2,0,0,0}}, cpu_mod_mul(p.y, p.z, P), P);
    result.is_infinity = false;

    return result;
}

/**
 * @brief Adds two points in Jacobian coordinates on the CPU.
 * @param p1 The first point.
 * @param p2 The second point.
 * @return The resulting point, P1 + P2.
 */
Point_Jacobian host_point_add(const Point_Jacobian& p1, const Point_Jacobian& p2) {
    if (p1.is_infinity) return p2;
    if (p2.is_infinity) return p1;

    const uint256_t& P = h_SECP256K1_P;
    uint256_t Z1_2 = cpu_mod_mul(p1.z, p1.z, P);
    uint256_t Z2_2 = cpu_mod_mul(p2.z, p2.z, P);
    uint256_t U1 = cpu_mod_mul(p1.x, Z2_2, P);
    uint256_t U2 = cpu_mod_mul(p2.x, Z1_2, P);
    uint256_t S1 = cpu_mod_mul(p1.y, cpu_mod_mul(p2.z, Z2_2, P), P);
    uint256_t S2 = cpu_mod_mul(p2.y, cpu_mod_mul(p1.z, Z1_2, P), P);

    if (cpu_uint256_equals(U1, U2)) {
        if (cpu_uint256_equals(S1, S2)) {
            return host_point_double(p1);
        } else {
            return { {{0}}, {{0}}, {{0}}, true }; // Point at infinity
        }
    }

    uint256_t H = cpu_mod_sub(U2, U1, P);
    uint256_t R = cpu_mod_sub(S2, S1, P);
    uint256_t H2 = cpu_mod_mul(H, H, P);
    uint256_t H3 = cpu_mod_mul(H, H2, P);
    uint256_t U1_H2 = cpu_mod_mul(U1, H2, P);

    Point_Jacobian result;
    result.x = cpu_mod_sub(cpu_mod_mul(R, R, P), cpu_mod_add(H3, cpu_mod_add(U1_H2, U1_H2, P), P), P);
    
    uint256_t T = cpu_mod_sub(U1_H2, result.x, P);
    result.y = cpu_mod_mul(R, T, P);
    T = cpu_mod_mul(S1, H3, P);
    result.y = cpu_mod_sub(result.y, T, P);

    result.z = cpu_mod_mul(cpu_mod_mul(p1.z, p2.z, P), H, P);
    result.is_infinity = false;
    
    return result;
}
