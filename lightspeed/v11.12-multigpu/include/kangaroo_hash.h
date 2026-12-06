#pragma once
#include "unified_types.h"
#include "gpu_hash_table.h"
#include "device_math.h"
#include "kangaroo_constants.h"

// Helpers
__device__ uint64_t better_hash(const Point_Device_Affine* p);
__device__ void device_uint256_copy(uint256_t* dst, const uint256_t* src);
__device__ uint32_t xorshift32(uint32_t x);

// Step index
__device__ uint32_t device_step_index_from_point(
    const Point_Device_Jacobian& P,
    int nSteps);

__device__ uint32_t device_step_index_from_affine(
    const Point_Device_Affine& A,
    int nSteps);

__device__ uint32_t device_step_index_from_jacobian(
    const Point_Device_Jacobian& P,
    int nSteps);

// GLV hash table lookup (no insert, for equivalence class detection).
// glv_power records WHICH endomorphism produced glv_x (1 = phi/beta,
// 2 = phi^2/beta^2). Stored in solution[3] so the host can reconstruct the
// correct relation instead of brute-forcing every orbit.
__device__ int glv_hash_table_lookup(
    GPUHashTable* table,
    const uint256_t* glv_x,
    const uint256_t* my_distance,
    int           my_is_wild,
    uint256_t*    solution,
    int*          collision_found,
    int           glv_power);

// Hash table insert
__device__ int industrial_hash_table_insert(
    GPUHashTable* table,
    const Point_Device_Affine* point,
    const uint256_t* distance,
    int is_wild,
    uint256_t* solution,
    int* collision_found);

// Hash table insert (X-only variant for split-kernel KernelB)
__device__ int industrial_hash_table_insert_xonly(
    GPUHashTable* table,
    const uint256_t* dp_x,
    const uint256_t* distance,
    int is_wild,
    uint256_t* solution,
    int* collision_found);

