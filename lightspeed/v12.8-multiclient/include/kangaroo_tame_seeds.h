#pragma once
#include "unified_types.h"

__global__ void build_tame_seeds_kernel(
    Point_Device_Jacobian* d_tame_seeds,
    uint256_t*             d_tame_seed_dist,
    int                    n_tame_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  g_jac,
    uint256_t              n);

__global__ void build_wild_seeds_kernel(
    Point_Device_Jacobian* d_wild_seeds,
    uint256_t*             d_wild_seed_dist,
    int                    n_wild_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  base_point,
    Point_Device_Jacobian  g_jac,
    uint256_t              n);

