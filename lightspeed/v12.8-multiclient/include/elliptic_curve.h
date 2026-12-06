#ifndef ELLIPTIC_CURVE_H
#define ELLIPTIC_CURVE_H

#include "unified_types.h"

// -----------------------------------------------------------------------------
// Strutture punti lato host
// -----------------------------------------------------------------------------

// Punto affine lato host (già esistente nel tuo progetto)
struct Point_Affine {
    uint256_t x;
    uint256_t y;
    bool      infinity;
};

// Punto Jacobiano lato host
struct CPUPointJacobian {
    uint256_t x;
    uint256_t y;
    uint256_t z;
    bool      is_infinity;
};

// Conversione affine -> Jacobiano (Z = 1)
inline CPUPointJacobian affine_to_jacobian(const Point_Affine& P) {
    CPUPointJacobian R;
    R.x = P.x;
    R.y = P.y;
    R.z = {{1,0,0,0}};
    R.is_infinity = P.infinity;
    return R;
}

// -----------------------------------------------------------------------------
// Host-side EC functions (affine)
// -----------------------------------------------------------------------------

bool is_point_on_curve(const Point_Affine& point);
Point_Affine point_add(const Point_Affine& p, const Point_Affine& q);
Point_Affine point_double(const Point_Affine& p);
Point_Affine point_mul(const uint256_t& k, const Point_Affine& point);
Point_Affine point_negate(const Point_Affine& point);

// -----------------------------------------------------------------------------
// Normalizzazione sequenziale di punti Jacobiani (dichiarazione)
// Implementazione in un .cpp (es. device_library_host.cpp o elliptic_curve.cpp)
// -----------------------------------------------------------------------------

void cpu_normalize_jacobian_sequence(
    Point_Affine* out,
    const CPUPointJacobian* in,
    int n,
    const uint256_t& modP
);

#endif // ELLIPTIC_CURVE_H

