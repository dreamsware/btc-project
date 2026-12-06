#pragma once
#include "unified_types.h"

__global__ void build_jump_table_kernel(
    Point_Device_Affine* d_jump_table,
    uint256_t* d_jump_distances,
    Point_Device_Jacobian g_jac,
    uint256_t n,
    int step_base,
    int jump_table_size,
    uint64_t seed);

