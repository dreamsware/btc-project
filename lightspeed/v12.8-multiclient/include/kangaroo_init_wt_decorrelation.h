#ifndef KANGAROO_INIT_WT_DECORRELATION_H
#define KANGAROO_INIT_WT_DECORRELATION_H

#include "kangaroo_types.h"
#include "unified_types.h"

// Kernel: initialize tame + wild+ + wild- kangaroos from pre-computed seeds
__global__ void launch_initialize_kangaroos_kernel(
    Kangaroo* d_kangaroos,
    const Point_Device_Jacobian* d_tame_seeds,
    const uint256_t* d_tame_seed_dist,
    int n_tame_seeds,
    const Point_Device_Jacobian* d_wild_plus_seeds,
    const uint256_t* d_wild_plus_seed_dist,
    const Point_Device_Jacobian* d_wild_minus_seeds,
    const uint256_t* d_wild_minus_seed_dist,
    int n_wild_plus,
    int total_kangaroos);

#endif
