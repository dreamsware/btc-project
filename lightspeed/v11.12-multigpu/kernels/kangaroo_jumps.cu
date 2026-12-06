#include "device_math.h"
#include "gpu_hash_table.h"
#include "kangaroo_constants.h"
#include <cuda_runtime.h>

__global__ void build_jump_table_kernel(
    Point_Device_Affine*   d_jump_table,
    uint256_t*             d_jump_distances,
    Point_Device_Jacobian  g_jac,
    uint256_t              n,
    int                    step_base,
    int                    jump_table_size,
    uint64_t               seed)
{
    const int j = blockIdx.x * blockDim.x + threadIdx.x;
    if (j >= jump_table_size) return;

    // =========================================================================
    // RANDOM JUMP SIZES - deterministic PRNG seeded per index + global seed
    // Each entry gets a unique random value in [1, 2^step_base]
    // step_base can be up to ~133 for puzzle 135, so use uint256_t arithmetic.
    // =========================================================================

    // Deterministic splitmix64 PRNG (generates 4 x u64 for full 256-bit randomness)
    uint64_t state = (uint64_t)(j + 1) * 6364136223846793005ULL + 1442695040888963407ULL + seed;
    state ^= state >> 30; state *= 0xbf58476d1ce4e5b9ULL;
    state ^= state >> 27; state *= 0x94d049bb133111ebULL;
    state ^= state >> 31;
    uint64_t r0 = state;

    state ^= state >> 30; state *= 0xbf58476d1ce4e5b9ULL;
    state ^= state >> 27; state *= 0x94d049bb133111ebULL;
    state ^= state >> 31;
    uint64_t r1 = state;

    state ^= state >> 30; state *= 0xbf58476d1ce4e5b9ULL;
    state ^= state >> 27; state *= 0x94d049bb133111ebULL;
    state ^= state >> 31;
    uint64_t r2 = state;

    state ^= state >> 30; state *= 0xbf58476d1ce4e5b9ULL;
    state ^= state >> 27; state *= 0x94d049bb133111ebULL;
    state ^= state >> 31;
    uint64_t r3 = state;

    // Apply masking directly to r0-r3 BEFORE creating struct
    if (step_base < 256) {
        int limb_idx = step_base / 64;
        int bit_idx  = step_base % 64;
        if (limb_idx < 4) {
            if (limb_idx == 0) r0 &= (1ULL << bit_idx) - 1ULL;
            else if (limb_idx == 1) r1 &= (1ULL << bit_idx) - 1ULL;
            else if (limb_idx == 2) r2 &= (1ULL << bit_idx) - 1ULL;
            else if (limb_idx == 3) r3 &= (1ULL << bit_idx) - 1ULL;

            // Zero all higher limbs
            if (limb_idx <= 0) { r1 = 0; r2 = 0; r3 = 0; }
            else if (limb_idx <= 1) { r2 = 0; r3 = 0; }
            else if (limb_idx <= 2) { r3 = 0; }
        }
    }

    // Ensure jump_size >= 1 (avoid zero jump)
    if (r0 == 0 && r1 == 0 && r2 == 0 && r3 == 0) {
        r0 = 1;
    }

    // Store distance via raw pointer (avoid -O3 struct assignment issues)
    uint64_t* raw_dist = (uint64_t*)d_jump_distances;
    raw_dist[j * 4 + 0] = r0;
    raw_dist[j * 4 + 1] = r1;
    raw_dist[j * 4 + 2] = r2;
    raw_dist[j * 4 + 3] = r3;

    // Build rand256 for device_point_mul
    uint256_t rand256;
    rand256.limbs[0] = r0;
    rand256.limbs[1] = r1;
    rand256.limbs[2] = r2;
    rand256.limbs[3] = r3;

    // Compute point: J[j] = jump_size * G
    Point_Device_Jacobian jac = device_point_mul(rand256, g_jac);

    // Convert to affine (normal domain) for mixed addition
    Point_Device_Affine aff = device_jacobian_to_affine(jac);
    d_jump_table[j] = aff;
}
