#pragma once
#ifndef NET_TYPES_H
#define NET_TYPES_H

#include "unified_types.h"
#include <cstdint>

// ============================================================================
// DPExportNetEntry — 56 bytes, sent over network to server.
// Same layout as DPExportEntry in gpu_context.h (the client memcpy's between
// them and static_asserts the size), but with no CUDA dependency so the
// server builds with plain g++.
//   fp_lo/fp_hi : affine X limbs[1..2] (limbs[0] is zeroed by the DP mask)
//   dist        : distance mod n, full 256 bit
// The solver's DP export already canonicalises X (identity orbit), so the
// server needs no GLV rotation lookups.
// ============================================================================
struct __attribute__((packed)) DPExportNetEntry {
    uint64_t fp_lo;
    uint64_t fp_hi;
    uint64_t dist[4];
    int32_t  is_wild;       // bits 0-1: type (0=tame,1=wild+,2=wild-), bit 2: inv_flag
    int32_t  gpu_id;        // client_id * 1000 + local_gpu_id
};
static_assert(sizeof(DPExportNetEntry) == 56, "DPExportNetEntry must be 56 bytes");

// ============================================================================
// GLV constants for server-side field multiplication (mod P)
// These are the same values used on GPU in secp256k1_params.h/cu
// ============================================================================
namespace glv {

// secp256k1 field prime P
static constexpr uint256_t SECP256K1_P = {{
    0xFFFFFFFEFFFFFC2FULL, 0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL
}};

// secp256k1 group order N
static constexpr uint256_t SECP256K1_N = {{
    0xBFD25E8CD0364141ULL, 0xBAAEDCE6AF48A03BULL,
    0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL
}};

// GLV beta (cube root of unity mod P): beta^3 = 1 mod P
// beta = 0x7AE96A2B657C0710 6E64479EAC3434E9 9CF04975128968 78 7FD17B448A68554199C47D08FFB10D4B8
// Correct hex:
static constexpr uint256_t GLV_BETA = {{
    0x851695D49A83F8EFULL, 0x7AE96A2B657C0710ULL,
    0x6E64479EAC3434E9ULL, 0x9CF0497512896878ULL
}};

// GLV beta^2 mod P
static constexpr uint256_t GLV_BETA2 = {{
    0xE4437ED6010E8828ULL, 0x6F547FA90ABFE4C4ULL,
    0x221208AC9DF506C6ULL, 0x0000000000000003ULL
}};

// GLV lambda mod N (endomorphism scalar)
static constexpr uint256_t GLV_LAMBDA = {{
    0xDF02967C1B23BD72ULL, 0x122E22EA20816678ULL,
    0xA5261C028812645AULL, 0x5363AD4CC05C30E0ULL
}};

// GLV lambda^2 mod N
static constexpr uint256_t GLV_LAMBDA2 = {{
    0xE0CFC810B51283CEULL, 0xA880B9FC8EC739C2ULL,
    0x5AD9E3FD77ED9BA4ULL, 0xAC9C52B33FA3CF1FULL
}};

// Inverse of 2 mod N (for wild+/wild- resolution)
static constexpr uint256_t INV2_MOD_N = {{
    0xDFE92F46681B20A1ULL, 0x5D576E7357A4501DULL,
    0xFFFFFFFFFFFFFFFFULL, 0x7FFFFFFFFFFFFFFFULL
}};

}  // namespace glv

// ============================================================================
// Network default constants
// ============================================================================
#define NET_DEFAULT_PORT          19800
#define NET_DEFAULT_BATCH_SIZE    4096
#define NET_DEFAULT_STATS_SEC     30
#define NET_MAX_CLIENTS           1000
#define NET_PROTOCOL_VERSION      2

#endif // NET_TYPES_H
