#ifndef KANGAROO_CONSTANTS_H
#define KANGAROO_CONSTANTS_H

#include "unified_types.h"
#include "gpu_hash_table.h"

// Kangaroo solver constants
#define MAX_JUMP_TABLE_SIZE 512

// Order of the curve (OK to keep, not duplicated)
#define SECP256K1_N_HEX "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141"

// REMOVE curve parameters duplicated in secp256k1_params.h
// #define SECP256K1_G_HEX ...
// #define SECP256K1_P_MINUS_2_0 ...
// #define SECP256K1_P_MINUS_2_1 ...
// #define SECP256K1_P_MINUS_2_2 ...
// #define SECP256K1_P_MINUS_2_3 ...

// Kangaroo runtime parameters
#define KANGAROO_COUNT 100000
#define MAX_HOPS 100000
#define MAX_DPS 1000000

#endif // KANGAROO_CONSTANTS_H

