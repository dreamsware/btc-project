// kangaroo_init_wt_decorrelation.cu
// ============================================================================
// KERNEL: Initialize Kangaroos (TAME + WILD+ + WILD-)
//
// All kangaroos load from pre-computed seed arrays:
//   TAME:  uniformly spaced across [0, half_range]
//   WILD+: uniformly spaced offsets from Q'  (eliminates convergence)
//   WILD-: uniformly spaced offsets from -Q' (eliminates convergence)
// ============================================================================

#include "kangaroo_init_wt_decorrelation.h"
#include "kangaroo_types.h"
#include "unified_types.h"

__global__ void launch_initialize_kangaroos_kernel(
    Kangaroo*                       d_kangaroos,
    const Point_Device_Jacobian*    d_tame_seeds,
    const uint256_t*                d_tame_seed_dist,
    int                             n_tame_seeds,
    const Point_Device_Jacobian*    d_wild_plus_seeds,
    const uint256_t*                d_wild_plus_seed_dist,
    const Point_Device_Jacobian*    d_wild_minus_seeds,
    const uint256_t*                d_wild_minus_seed_dist,
    int                             n_wild_plus,
    int                             total_kangaroos)
{
    const int tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= total_kangaroos) return;

    Kangaroo* k = &d_kangaroos[tid];

    const bool is_tame      = (n_tame_seeds > 0) && (tid < n_tame_seeds);
    const bool is_wild_plus = !is_tame && (tid < n_tame_seeds + n_wild_plus);

    if (is_tame) {
        k->is_wild       = 0;
        k->current_point = d_tame_seeds[tid];
        k->distance      = d_tame_seed_dist[tid];
    } else if (is_wild_plus) {
        k->is_wild       = 1;
        int wild_idx     = tid - n_tame_seeds;
        k->current_point = d_wild_plus_seeds[wild_idx];
        k->distance      = d_wild_plus_seed_dist[wild_idx];
    } else {
        k->is_wild       = 2;
        int wild_idx     = tid - n_tame_seeds - n_wild_plus;
        k->current_point = d_wild_minus_seeds[wild_idx];
        k->distance      = d_wild_minus_seed_dist[wild_idx];
    }

    // SOTA negation map: initialize inv_flag=0 (canonical), prev_jump=0xFFFF (no previous)
    k->inv_flag   = 0;
    k->prev_jump  = 0xFFFF;
}
