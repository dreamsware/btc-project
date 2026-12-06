#include <iostream>
#include <cstdio>
#include <cuda_runtime.h>

#include "tests.h"
#include "device_math.h"
#include "unified_types.h"
#include "hex_utils.h"
#include "kangaroo_hash.h"
#include "kangaroo_init.h"

// ===========================================================================================================================================
// [0] HASH TABLE SELF-TEST (GPU)
//
// Two deterministic regression checks, both of which FAIL on the pre-fix
// layout (64-bit fingerprint taken from x.limbs[0], 128-bit distance):
//
//   A) DISTANCE ROUND-TRIP — insert a TAME DP whose distance exceeds 2^128
//      (as every tame seed does on a 135-bit range, since stride ~ 2^113 and
//      j runs to ~2^20), then collide it with a WILD DP on the same X.
//      The distance reported back must be bit-identical to the one stored.
//      Pre-fix this loses limbs[2..3] and the derived key is wrong.
//
//   B) FINGERPRINT ENTROPY — insert a TAME and a WILD DP that share
//      x.limbs[0] (which the DP mask forces to a constant) but differ in
//      limbs[1]. These are different points and must NOT collide.
//      Pre-fix the fingerprint is limbs[0] alone, so this reports a bogus
//      cross-type collision — the false positives seen in production.
// ===========================================================================================================================================
__global__ void ht_selftest_kernel(GPUHashTable* table,
                                   uint256_t*    solution,
                                   int*          collision_found,
                                   int*          out)
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    // --- A) distance round-trip across a cross-type collision -----------
    // distance = 2^134 + 0x123456789ABCDEF : needs limbs[2], and we also
    // set limbs[3] to catch a 192-bit truncation.
    uint256_t dist_tame;
    dist_tame.limbs[0] = 0x0123456789ABCDEFULL;
    dist_tame.limbs[1] = 0xFEDCBA9876543210ULL;
    dist_tame.limbs[2] = 0x0000000040000000ULL;   // bit 134
    dist_tame.limbs[3] = 0x00000000DEADBEEFULL;   // must survive too

    uint256_t dist_wild = {{1, 2, 3, 4}};

    uint256_t xA;
    xA.limbs[0] = 0x0000000000000000ULL;  // DP-masked low limb
    xA.limbs[1] = 0x1111111111111111ULL;
    xA.limbs[2] = 0x2222222222222222ULL;
    xA.limbs[3] = 0x3333333333333333ULL;

    industrial_hash_table_insert_xonly(table, &xA, &dist_tame, 0 /*TAME*/,
                                       solution, collision_found);
    int hit = industrial_hash_table_insert_xonly(table, &xA, &dist_wild, 1 /*WILD+*/,
                                                 solution, collision_found);

    out[0] = hit;  // expect 1: same X, different type → real collision

    // solution[0] holds the stored (tame) distance — must round-trip exactly
    out[1] = (solution[0].limbs[0] == dist_tame.limbs[0] &&
              solution[0].limbs[1] == dist_tame.limbs[1] &&
              solution[0].limbs[2] == dist_tame.limbs[2] &&
              solution[0].limbs[3] == dist_tame.limbs[3]) ? 1 : 0;

    // --- B) two distinct points sharing the DP-masked limbs[0] ----------
    *collision_found = 0;

    uint256_t xB1, xB2;
    xB1.limbs[0] = 0x0000000000000000ULL;  // identical masked low limb
    xB1.limbs[1] = 0xAAAAAAAAAAAAAAAAULL;
    xB1.limbs[2] = 0xBBBBBBBBBBBBBBBBULL;
    xB1.limbs[3] = 0xCCCCCCCCCCCCCCCCULL;

    xB2 = xB1;
    xB2.limbs[1] = 0xAAAAAAAAAAAAAAABULL;  // differs by one bit, limbs[0] equal

    industrial_hash_table_insert_xonly(table, &xB1, &dist_wild, 0 /*TAME*/,
                                       solution, collision_found);
    int hit2 = industrial_hash_table_insert_xonly(table, &xB2, &dist_wild, 1 /*WILD+*/,
                                                  solution, collision_found);

    out[2] = hit2;  // expect 0: different points must not collide
}

bool run_hash_table_selftest()
{
    const uint64_t CAP = 4096;

    GPUHashTable  h_tab;
    GPUHashTable* d_tab      = nullptr;
    HashEntry*    d_entries  = nullptr;
    unsigned long long* d_sz = nullptr;
    unsigned long long* d_cc = nullptr;
    uint256_t*    d_sol      = nullptr;
    int*          d_flag     = nullptr;
    int*          d_out      = nullptr;

    cudaMalloc(&d_entries, CAP * sizeof(HashEntry));
    cudaMalloc(&d_sz, sizeof(unsigned long long));
    cudaMalloc(&d_cc, sizeof(unsigned long long));
    cudaMalloc(&d_tab, sizeof(GPUHashTable));
    cudaMalloc(&d_sol, (size_t)MAX_COLLISION_RECORDS * COLLISION_RECORD_SLOTS * sizeof(uint256_t));
    cudaMalloc(&d_flag, sizeof(int));
    cudaMalloc(&d_out, 3 * sizeof(int));

    h_tab.entries         = d_entries;
    h_tab.size            = d_sz;
    h_tab.collision_count = d_cc;
    h_tab.dp_modulus      = 0;
    h_tab.capacity        = CAP;
    cudaMemcpy(d_tab, &h_tab, sizeof(GPUHashTable), cudaMemcpyHostToDevice);

    cudaMemset(d_flag, 0, sizeof(int));
    cudaMemset(d_out, 0, 3 * sizeof(int));

    init_hash_table_kernel<<<(CAP + 255) / 256, 256>>>(d_tab);
    cudaDeviceSynchronize();

    ht_selftest_kernel<<<1, 1>>>(d_tab, d_sol, d_flag, d_out);
    cudaDeviceSynchronize();

    int h_out[3] = {0, 0, 0};
    cudaMemcpy(h_out, d_out, 3 * sizeof(int), cudaMemcpyDeviceToHost);

    bool ok_collide   = (h_out[0] == 1);
    bool ok_roundtrip = (h_out[1] == 1);
    bool ok_entropy   = (h_out[2] == 0);
    bool ok = ok_collide && ok_roundtrip && ok_entropy;

    printf("[HT_SELFTEST] cross-type collision detected : %s\n", ok_collide   ? "PASS" : "FAIL");
    printf("[HT_SELFTEST] 256-bit distance round-trip   : %s%s\n",
           ok_roundtrip ? "PASS" : "FAIL",
           ok_roundtrip ? "" : "  <-- distance is being truncated");
    printf("[HT_SELFTEST] fingerprint entropy (limbs[0]): %s%s\n",
           ok_entropy ? "PASS" : "FAIL",
           ok_entropy ? "" : "  <-- FALSE POSITIVE: distinct points collided");
    printf("[HT_SELFTEST] result: %s\n", ok ? "ALL PASS" : "FAILED");

    cudaFree(d_entries); cudaFree(d_sz); cudaFree(d_cc);
    cudaFree(d_tab); cudaFree(d_sol); cudaFree(d_flag); cudaFree(d_out);

    return ok;
}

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

