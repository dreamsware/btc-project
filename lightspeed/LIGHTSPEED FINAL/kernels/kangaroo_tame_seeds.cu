#include "device_math.h"
#include "unified_types.h"
#include "kangaroo_constants.h"
#include <cuda_runtime.h>

__global__ void build_tame_seeds_kernel(
    Point_Device_Jacobian* d_tame_seeds,
    uint256_t*             d_tame_seed_dist,
    int                    n_tame_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  g_jac,
    uint256_t              n
){
    const int j = blockIdx.x * blockDim.x + threadIdx.x;
    if (j >= n_tame_seeds) return;

    uint256_t idx = {{ (uint64_t)j, 0,0,0 }};

    uint256_t js   = device_mod_mul_schoolbook(idx, stride, n);  // mod-N, general modulus
    uint256_t dj   = device_mod_add(d0, js, n);

    d_tame_seed_dist[j] = dj;
    d_tame_seeds[j]     = device_point_mul(dj, g_jac);
}

// ============================================================================
// Wild seeds: position = base_point + offset * G  (uniform spacing)
// Eliminates wild convergence by spreading wilds across the range.
// ============================================================================
__global__ void build_wild_seeds_kernel(
    Point_Device_Jacobian* d_wild_seeds,
    uint256_t*             d_wild_seed_dist,
    int                    n_wild_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  base_point,
    Point_Device_Jacobian  g_jac,
    uint256_t              n
){
    const int j = blockIdx.x * blockDim.x + threadIdx.x;
    if (j >= n_wild_seeds) return;

    uint256_t idx = {{ (uint64_t)j, 0, 0, 0 }};
    uint256_t js  = device_mod_mul_schoolbook(idx, stride, n);
    uint256_t dj  = device_mod_add(d0, js, n);

    d_wild_seed_dist[j] = dj;
    Point_Device_Jacobian offset_point = device_point_mul(dj, g_jac);
    d_wild_seeds[j] = device_point_add(base_point, offset_point);
}

