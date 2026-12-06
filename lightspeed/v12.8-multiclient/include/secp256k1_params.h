#ifndef SECP256K1_PARAMS_H
#define SECP256K1_PARAMS_H

#include "unified_types.h"
#include <cstdint>

// ============================================================================
// PARAMETRI secp256k1 - VALORI CORRETTI
// ============================================================================
// IMPORTANTE: I limbs sono in little-endian!
//   limbs[0] = LSB (bits 0-63)
//   limbs[3] = MSB (bits 192-255)
// ============================================================================

// -----------------------------------------------------------------------------
// Prime field P (modulus of secp256k1)
// P = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F
// -----------------------------------------------------------------------------
#define SECP256K1_P_HEX "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F"

#define SECP256K1_P_0 0xFFFFFFFEFFFFFC2FULL  // LSB
#define SECP256K1_P_1 0xFFFFFFFFFFFFFFFFULL
#define SECP256K1_P_2 0xFFFFFFFFFFFFFFFFULL
#define SECP256K1_P_3 0xFFFFFFFFFFFFFFFFULL  // MSB

// -----------------------------------------------------------------------------
// Order N of the generator point G
// N = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
// -----------------------------------------------------------------------------
#define SECP256K1_N_HEX "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141"

#define SECP256K1_N_0 0xBFD25E8CD0364141ULL  // LSB
#define SECP256K1_N_1 0xBAAEDCE6AF48A03BULL
#define SECP256K1_N_2 0xFFFFFFFFFFFFFFFEULL
#define SECP256K1_N_3 0xFFFFFFFFFFFFFFFFULL  // MSB

// -----------------------------------------------------------------------------
// Generator point G (uncompressed hex)
// -----------------------------------------------------------------------------
#define SECP256K1_G_HEX \
"0479BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798" \
"483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8"

// -----------------------------------------------------------------------------
// Constant P-2 (used for modular inverse via Fermat's Little Theorem)
// P-2 = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2D
// -----------------------------------------------------------------------------
#define SECP256K1_P_MINUS_2_0 0xFFFFFFFEFFFFFC2DULL  // LSB (P_0 - 2)
#define SECP256K1_P_MINUS_2_1 0xFFFFFFFFFFFFFFFFULL
#define SECP256K1_P_MINUS_2_2 0xFFFFFFFFFFFFFFFFULL
#define SECP256K1_P_MINUS_2_3 0xFFFFFFFFFFFFFFFFULL  // MSB

// ===============================
// Device-side curve params (declared here, defined in secp256k1_params.cu)
// ===============================

extern __constant__ uint256_t d_SECP256K1_P;
extern __constant__ uint256_t d_SECP256K1_N;

// GLV endomorphism constants (normal domain — no Montgomery)
extern __constant__ uint256_t d_GLV_BETA;        // beta mod p (cube root of unity)
extern __constant__ uint256_t d_GLV_BETA2;       // beta^2 mod p
extern __constant__ uint256_t d_GLV_LAMBDA;      // lambda mod n
extern __constant__ uint256_t d_GLV_LAMBDA2;     // lambda^2 mod n

#endif // SECP256K1_PARAMS_H
