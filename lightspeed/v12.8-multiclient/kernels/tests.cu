#include <iostream>
#include <cuda_runtime.h>

#include "tests.h"
#include "device_math.h"
#include "unified_types.h"
#include "hex_utils.h"

// ===========================================================================================================================================
// [1] DEBUG TAME AFFINE FIRST 5 (GPU)
// ===========================================================================================================================================
__global__ void debug_tame_affine_first5(
    const Point_Device_Jacobian* d_tame_seeds,
    Point_Device_Affine*         out_aff)
{
    int tid = threadIdx.x + blockIdx.x * blockDim.x;
    if (tid >= 5) return;
    out_aff[tid] = device_jacobian_to_affine(d_tame_seeds[tid]);
}

void run_debug_tame_affine_first5(const Point_Device_Jacobian* d_tame_seeds)
{
    Point_Device_Affine h_aff[5];
    Point_Device_Affine* d_aff;
    cudaMalloc(&d_aff, 5 * sizeof(Point_Device_Affine));

    debug_tame_affine_first5<<<1, 5>>>(d_tame_seeds, d_aff);
    cudaDeviceSynchronize();

    cudaMemcpy(h_aff, d_aff, 5 * sizeof(Point_Device_Affine), cudaMemcpyDeviceToHost);
    cudaFree(d_aff);

    std::cout << "[DEBUG GPU] primi 5 tame seeds in affine:\n";
    for (int i = 0; i < 5; i++)
        std::cout << "  [" << i << "] X=" << uint256_to_hex_string(h_aff[i].x)
                  << "  Y=" << uint256_to_hex_string(h_aff[i].y) << "\n";
}

// ===========================================================================================================================================
// [2] DEBUG MUL SMALL (1*G e 2*G)
// ===========================================================================================================================================
__global__ void debug_mul_small_kernel(
    Point_Device_Jacobian G,
    Point_Device_Affine*  out1,
    Point_Device_Affine*  out2)
{
    if (threadIdx.x || blockIdx.x) return;

    uint256_t one = {{1,0,0,0}};

    Point_Device_Jacobian P1 = device_point_mul(one, G);
    Point_Device_Jacobian P2 = device_point_double(G);

    out1[0] = device_jacobian_to_affine(P1);
    out2[0] = device_jacobian_to_affine(P2);
}

// ===========================================================================================================================================
// [3] DEBUG MUL FULL (k0 * G)
// ===========================================================================================================================================
__global__ void debug_mul_kernel(
    Point_Device_Jacobian G,
    const uint256_t*      d_tame_seed_dist,
    Point_Device_Affine*  out_aff)
{
    if (threadIdx.x || blockIdx.x) return;

    uint256_t k = d_tame_seed_dist[0];
    Point_Device_Jacobian P = device_point_mul(k, G);
    *out_aff = device_jacobian_to_affine(P);
}

// ===========================================================================================================================================
// [4] DEBUG HASH TABLE EXTENDED
// ===========================================================================================================================================
__global__ void debug_hash_table_extended(GPUHashTable* table)
{
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        printf("[HASH_EXT] size=%llu / %llu  collisions=%llu  dp_mod=%llu\n",
            (unsigned long long)(*table->size),
            (unsigned long long)table->capacity,
            (unsigned long long)(table->collision_count ? *table->collision_count : 0ULL),
            (unsigned long long)table->dp_modulus);
    }
}


__global__ void debug_kangaroo_state(Kangaroo* ks, int idx)
{
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        Kangaroo k = ks[idx];
        printf("[KANGAROO %d] wild=%d  dist0=%llu dist1=%llu dist2=%llu dist3=%llu  x_low=%llu\n",
            idx,
            k.is_wild,
            (unsigned long long)k.distance.limbs[0],
            (unsigned long long)k.distance.limbs[1],
            (unsigned long long)k.distance.limbs[2],
            (unsigned long long)k.distance.limbs[3],
            (unsigned long long)k.current_point.x.limbs[0]);
    }
}



// ===========================================================================================================================================
// [5] DEBUG HASH TABLE BASIC
// ===========================================================================================================================================
__global__ void debug_hash_table_stats(GPUHashTable* table)
{
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        // placeholder
    }
}

// ===========================================================================================================================================
// [6] NUOVO: DEBUG COMPLETO TAME SEEDS (GPU + HOST)
// ===========================================================================================================================================
void test_tame_seeds_gpu(
    const Point_Device_Jacobian* d_tame_seeds,
    const uint256_t*             d_tame_seed_dist,
    Point_Device_Jacobian        g_jac,
    int                          num_tame)
{
    std::cout << "\n==================== DEBUG TAME SEEDS (FULL) ====================\n";

    // 1) primi 5 tame seeds in affine
    run_debug_tame_affine_first5(d_tame_seeds);

    // 2) copia distanze tame
    std::vector<uint256_t> h_dist(num_tame);
    cudaMemcpy(h_dist.data(), d_tame_seed_dist,
               num_tame * sizeof(uint256_t),
               cudaMemcpyDeviceToHost);

    std::cout << "[DEBUG] prime distanze tame:\n";
    for (int i = 0; i < std::min(8, num_tame); i++)
        std::cout << "  dist[" << i << "] = " << uint256_to_hex_string(h_dist[i]) << "\n";

    // 3) test 1*G e 2*G
    {
        Point_Device_Affine *d_aff1, *d_aff2;
        cudaMalloc(&d_aff1, sizeof(Point_Device_Affine));
        cudaMalloc(&d_aff2, sizeof(Point_Device_Affine));

        debug_mul_small_kernel<<<1,1>>>(g_jac, d_aff1, d_aff2);
        cudaDeviceSynchronize();

        Point_Device_Affine h1, h2;
        cudaMemcpy(&h1, d_aff1, sizeof(Point_Device_Affine), cudaMemcpyDeviceToHost);
        cudaMemcpy(&h2, d_aff2, sizeof(Point_Device_Affine), cudaMemcpyDeviceToHost);

        std::cout << "[DBG 1*G] X=" << uint256_to_hex_string(h1.x)
                  << "  Y=" << uint256_to_hex_string(h1.y) << "\n";

        std::cout << "[DBG 2*G] X=" << uint256_to_hex_string(h2.x)
                  << "  Y=" << uint256_to_hex_string(h2.y) << "\n";

        cudaFree(d_aff1);
        cudaFree(d_aff2);
    }

    // 4) test k0 * G
    {
        Point_Device_Affine* d_aff;
        cudaMalloc(&d_aff, sizeof(Point_Device_Affine));

        debug_mul_kernel<<<1,1>>>(g_jac, d_tame_seed_dist, d_aff);
        cudaDeviceSynchronize();

        Point_Device_Affine h_aff;
        cudaMemcpy(&h_aff, d_aff, sizeof(Point_Device_Affine), cudaMemcpyDeviceToHost);

        std::cout << "[DBG MUL] (k0*G).x = "
                  << uint256_to_hex_string(h_aff.x) << "\n";

        cudaFree(d_aff);
    }

    std::cout << "=================================================================\n";
}

