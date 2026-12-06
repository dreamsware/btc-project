#include "../include/secp256k1_params.h"

// ============================================================================
// DEFINITIONS - VALORI CORRETTI secp256k1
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
//
// Hex breakdown (8 chars = 4 bytes):
// FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFE FFFFFC2F
//                                                       ^^^^^^^^ ^^^^^^^^
//                                                        limbs[0] = 0xFFFFFFFEFFFFFC2F
// -----------------------------------------------------------------------------
__constant__ uint256_t d_SECP256K1_P = {{
    0xFFFFFFFEFFFFFC2FULL,      // limb[0] LSB - bits 0-63
    0xFFFFFFFFFFFFFFFFULL,      // limb[1] - bits 64-127
    0xFFFFFFFFFFFFFFFFULL,      // limb[2] - bits 128-191
    0xFFFFFFFFFFFFFFFFULL       // limb[3] MSB - bits 192-255
}};

// -----------------------------------------------------------------------------
// Ordine del gruppo n
// n = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
//
// Hex breakdown:
// FFFFFFFF FFFFFFFF FFFFFFFE BAAEDCE6 AF48A03B BFD25E8C D0364141
//                                     ^^^^^^^^ ^^^^^^^^^^^^^^^^
//                                     limbs[1] limbs[0]
// limbs[0] = 0xBFD25E8CD0364141 (last 16 hex chars)
// limbs[1] = 0xBAAEDCE6AF48A03B (prev 16 hex chars)
// limbs[2] = 0xFFFFFFFFFFFFFFFE
// limbs[3] = 0xFFFFFFFFFFFFFFFF
// -----------------------------------------------------------------------------
__constant__ uint256_t d_SECP256K1_N = {{
    0xBFD25E8CD0364141ULL,      // limb[0] LSB
    0xBAAEDCE6AF48A03BULL,      // limb[1]
    0xFFFFFFFFFFFFFFFEULL,      // limb[2]
    0xFFFFFFFFFFFFFFFFULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// GLV Endomorphism: beta (cube root of unity mod p) — normal domain
// beta = 0x7ae96a2b657c07106e64479eac3434e99cf0497512f58995c1396c28719501ee
// -----------------------------------------------------------------------------
__constant__ uint256_t d_GLV_BETA = {{
    0xC1396C28719501EEULL,      // limb[0] LSB
    0x9CF0497512F58995ULL,      // limb[1]
    0x6E64479EAC3434E9ULL,      // limb[2]
    0x7AE96A2B657C0710ULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// GLV Endomorphism: beta^2 mod p — normal domain
// beta2 = 0x851695d49a83f8ef919bb86153cbcb16630fb68aed0a766a3ec693d68e6afa40
// -----------------------------------------------------------------------------
__constant__ uint256_t d_GLV_BETA2 = {{
    0x3EC693D68E6AFA40ULL,      // limb[0] LSB
    0x630FB68AED0A766AULL,      // limb[1]
    0x919BB86153CBCB16ULL,      // limb[2]
    0x851695D49A83F8EFULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// GLV: lambda (cube root of unity mod n) — used host-side for candidate resolution
// lambda = 0x5363ad4cc05c30e0a5261c028812645a122e22ea20816678df02967c1b23bd72
// -----------------------------------------------------------------------------
__constant__ uint256_t d_GLV_LAMBDA = {{
    0xDF02967C1B23BD72ULL,      // limb[0] LSB
    0x122E22EA20816678ULL,      // limb[1]
    0xA5261C028812645AULL,      // limb[2]
    0x5363AD4CC05C30E0ULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// GLV: lambda^2 mod n — used host-side for candidate resolution
// lambda2 = 0xac9c52b33fa3cf1f5ad9e3fd77ed9ba4a880b9fc8ec739c2e0cfc810b51283ce
// -----------------------------------------------------------------------------
__constant__ uint256_t d_GLV_LAMBDA2 = {{
    0xE0CFC810B51283CEULL,      // limb[0] LSB
    0xA880B9FC8EC739C2ULL,      // limb[1]
    0x5AD9E3FD77ED9BA4ULL,      // limb[2]
    0xAC9C52B33FA3CF1FULL       // limb[3] MSB
}};

// -----------------------------------------------------------------------------
// Range size (inizializzato da host se necessario)
// -----------------------------------------------------------------------------
__constant__ uint256_t d_RANGE_SIZE;
