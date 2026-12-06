#include "secp256k1_params_host.h"

// ============================================================================
// DEFINIZIONI CORRETTE dei parametri secp256k1 lato HOST (CPU)
// ============================================================================
// IMPORTANTE: uint256_t usa limbs in little-endian!
//   limbs[0] = bits 0-63   (LSB)
//   limbs[1] = bits 64-127
//   limbs[2] = bits 128-191
//   limbs[3] = bits 192-255 (MSB)
// ============================================================================

// -----------------------------------------------------------------------------
// Primo del campo p
// p = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F
// -----------------------------------------------------------------------------
uint256_t h_SECP256K1_P = {{
    0xFFFFFFFEFFFFFC2FULL,      // limb[0] LSB
    0xFFFFFFFFFFFFFFFFULL,      // limb[1]
    0xFFFFFFFFFFFFFFFFULL,      // limb[2]
    0xFFFFFFFFFFFFFFFFULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// Ordine del gruppo n  
// n = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
// -----------------------------------------------------------------------------
uint256_t h_SECP256K1_N = {{
    0xBFD25E8CD0364141ULL,      // limb[0] LSB
    0xBAAEDCE6AF48A03BULL,      // limb[1]
    0xFFFFFFFFFFFFFFFEULL,      // limb[2]
    0xFFFFFFFFFFFFFFFFULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// Generator G in coordinate Jacobiane
// Gx = 0x79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798
// Gy = 0x483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8
// Gz = 1
// -----------------------------------------------------------------------------
Point_Jacobian h_SECP256K1_G = {
    /* x */ {{
        0x59F2815B16F81798ULL,  // limb[0] LSB
        0x029BFCDB2DCE28D9ULL,  // limb[1]
        0x55A06295CE870B07ULL,  // limb[2]
        0x79BE667EF9DCBBACULL   // limb[3] MSB
    }},
    /* y */ {{
        0x9C47D08FFB10D4B8ULL,  // limb[0] LSB
        0xFD17B448A6855419ULL,  // limb[1]
        0x5DA4FBFC0E1108A8ULL,  // limb[2]
        0x483ADA7726A3C465ULL   // limb[3] MSB
    }},
    /* z */ {{1, 0, 0, 0}},
    /* is_infinity */ 0
};
