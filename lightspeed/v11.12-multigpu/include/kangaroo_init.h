#pragma once
#include "gpu_hash_table.h"
#include "kangaroo_types.h"

__global__ void init_hash_table_kernel(GPUHashTable* table);

// Re-seed one kangaroo after a WILD+/WILD- mirror merge, so the two stop
// walking as a duplicated pair. See kangaroo_init.cu for the invariant.
__global__ void reseed_kangaroo_kernel(
    Kangaroo*             d_kangaroos,
    int                   kang_id,
    uint256_t             new_dist,
    Point_Device_Jacobian base,
    Point_Device_Jacobian g_jac,
    int                   kang_type);

