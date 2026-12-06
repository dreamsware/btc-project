#include "gpu_hash_table.h"
#include "kangaroo_constants.h"
#include "kangaroo_types.h"
#include "unified_types.h"
#include "device_math.h"
#include <cuda_runtime.h>

// ============================================================================
// RE-SEED A SINGLE KANGAROO
//
// When a WILD+ and a WILD- merge as mirror images (d_wp + d_wm == 0 mod n)
// they walk identically forever, emitting the same DPs and re-reporting the
// same information-free collision every round. Re-seeding one of the two
// breaks the pair and returns its throughput to the search.
//
// Establishes the walk invariant the kernels rely on:
//     (-1)^inv_flag * (base + distance*G) == current_point
// with current_point canonicalised to even affine y, exactly as the walk
// does after each hop.
// ============================================================================
__global__ void reseed_kangaroo_kernel(
    Kangaroo*             d_kangaroos,
    int                   kang_id,
    uint256_t             new_dist,
    Point_Device_Jacobian base,       // Q' for WILD+, -Q' for WILD-
    Point_Device_Jacobian g_jac,
    int                   kang_type)  // 1 = WILD+, 2 = WILD-
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    Point_Device_Jacobian P = device_point_mul(new_dist, g_jac);
    P = device_point_add(base, P);

    // Canonical representative: even affine y, flip recorded in inv_flag.
    Point_Device_Affine A = device_jacobian_to_affine(P);
    uint32_t inv = (uint32_t)(A.y.limbs[0] & 1ULL);
    if (inv) {
        uint256_t zero = {{0, 0, 0, 0}};
        P.y = field_sub(zero, P.y);
    }

    d_kangaroos[kang_id].current_point = P;
    d_kangaroos[kang_id].distance      = new_dist;
    d_kangaroos[kang_id].is_wild       = (uint32_t)kang_type;
    d_kangaroos[kang_id].inv_flag      = (uint8_t)inv;
    d_kangaroos[kang_id].prev_jump     = 0xFFFF;
}

__global__ void init_hash_table_kernel(GPUHashTable* table) {
    const int tid = blockIdx.x * blockDim.x + threadIdx.x;

    if (tid < static_cast<int>(table->capacity)) {
        table->entries[tid].is_valid = ENTRY_FREE;
        table->entries[tid].is_wild  = -1;
        table->entries[tid].fp_lo    = 0;
        table->entries[tid].fp_hi    = 0;
        table->entries[tid].dist[0]  = 0;
        table->entries[tid].dist[1]  = 0;
        table->entries[tid].dist[2]  = 0;
        table->entries[tid].dist[3]  = 0;
    }

    if (tid == 0) {
        *table->size = 0;
        if (table->collision_count) {
            *table->collision_count = 0ULL;
        }
    }
}

// Initialize SoA position buffers from AoS kangaroo array
// Layout: d_pos_x[k * stride + thread_idx] for coalesced access
// Each thread handles K consecutive kangaroos from d_kangaroos and scatters them to SoA
template <int K>
__global__ void init_soa_positions_kernel(
    const Kangaroo* __restrict__ d_kangaroos,
    uint256_t* __restrict__ d_pos_x,
    uint256_t* __restrict__ d_pos_y,
    int total_kangaroos)
{
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    const int total_threads = total_kangaroos / K;
    if (idx >= total_threads) return;

    const int base = idx * K;          // Linear AoS base index
    const int stride = total_threads;  // SoA stride (= total_kangaroos / K)

    // Copy K consecutive kangaroos from AoS to SoA with strided layout
    // Always convert to affine: points may have Z != 1 at startup
    #pragma unroll
    for (int k = 0; k < K; k++) {
        const int aos_idx = base + k;
        const int soa_idx = k * stride + idx;
        const uint256_t& z = d_kangaroos[aos_idx].current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            d_pos_x[soa_idx] = d_kangaroos[aos_idx].current_point.x;
            d_pos_y[soa_idx] = d_kangaroos[aos_idx].current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(d_kangaroos[aos_idx].current_point);
            d_pos_x[soa_idx] = aff.x;
            d_pos_y[soa_idx] = aff.y;
        }
    }
}

// Template instantiations
template __global__ void init_soa_positions_kernel<8>(
    const Kangaroo*, uint256_t*, uint256_t*, int);
template __global__ void init_soa_positions_kernel<16>(
    const Kangaroo*, uint256_t*, uint256_t*, int);
template __global__ void init_soa_positions_kernel<24>(
    const Kangaroo*, uint256_t*, uint256_t*, int);
template __global__ void init_soa_positions_kernel<32>(
    const Kangaroo*, uint256_t*, uint256_t*, int);
template __global__ void init_soa_positions_kernel<64>(
    const Kangaroo*, uint256_t*, uint256_t*, int);

// Launcher function
void launch_init_soa_positions(
    int K,
    dim3 grid,
    dim3 block,
    const Kangaroo* d_kangaroos,
    uint256_t* d_pos_x,
    uint256_t* d_pos_y,
    int total_kangaroos)
{
    #define LAUNCH_INIT_SOA(K_VAL) \
        init_soa_positions_kernel<K_VAL><<<grid, block>>>( \
            d_kangaroos, d_pos_x, d_pos_y, total_kangaroos)

    switch (K) {
        case 8:  LAUNCH_INIT_SOA(8);  break;
        case 16: LAUNCH_INIT_SOA(16); break;
        case 24: LAUNCH_INIT_SOA(24); break;
        case 32: LAUNCH_INIT_SOA(32); break;
        case 64: LAUNCH_INIT_SOA(64); break;
        default:
            printf("[ERROR] Unsupported K=%d for SoA init (supported: 8,16,24,32,64)\n", K);
            break;
    }

    #undef LAUNCH_INIT_SOA
}
