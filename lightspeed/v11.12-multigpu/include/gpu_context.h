#pragma once
#ifndef GPU_CONTEXT_H
#define GPU_CONTEXT_H

#include "unified_types.h"
#include "kangaroo_types.h"
#include "gpu_hash_table.h"
#include <stdint.h>

// DP export entry: written by mega kernel when a distinguished point is found.
// Host reads these after each round for cross-GPU collision detection.
// Layout mirrors HashEntry: 128-bit fingerprint from affine X limbs[1..2]
// (limbs[0] is zeroed by the DP mask — see gpu_hash_table.h) and the full
// 256-bit distance mod n.
struct DPExportEntry {
    uint64_t fp_lo;        // affine X limbs[1]
    uint64_t fp_hi;        // affine X limbs[2]
    uint64_t dist[4];      // distance mod n, full 256-bit
    int32_t  is_wild;      // bits 0-1: type (0=tame, 1=wild+, 2=wild-), bit 2: inv_flag
    int32_t  gpu_id;       // which GPU produced this DP
};

static_assert(sizeof(DPExportEntry) == 56,
              "DPExportEntry is serialized raw into checkpoints — bump CKPT_VERSION if it changes");

// Fill a DP export slot. Single definition so the fingerprint/distance
// widths cannot drift between the eight kernel export sites.
__host__ __device__ inline void dp_export_fill(DPExportEntry&   e,
                                               const uint256_t& x,
                                               const uint256_t& dist,
                                               int32_t          is_wild,
                                               int32_t          gpu_id)
{
    e.fp_lo   = ht_fp_lo(x);
    e.fp_hi   = ht_fp_hi(x);
    e.dist[0] = dist.limbs[0];
    e.dist[1] = dist.limbs[1];
    e.dist[2] = dist.limbs[2];
    e.dist[3] = dist.limbs[3];
    e.is_wild = is_wild;
    e.gpu_id  = gpu_id;
}

// Per-GPU state: all device memory, hash table descriptors, and stats for one GPU.
struct GPUContext {
    int device_id;

    // Device memory
    Kangaroo*              d_kangaroos;
    Point_Device_Affine*   d_jump_table;
    uint256_t*             d_jump_distances;
    int*                   d_collision_found;
    uint256_t*             d_solution;
    Point_Device_Jacobian* d_tame_seeds;
    uint256_t*             d_tame_seed_dist;

    // Hash table (per-GPU)
    GPUHashTable  h_hash_table;   // host-side descriptor (mirrors device)
    GPUHashTable* d_hash_table;
    HashEntry*    d_entries;
    unsigned long long* d_size;
    unsigned long long* d_collision_count;

    // DP export buffer (device side)
    DPExportEntry* d_dp_export;
    int*           d_dp_export_count;
    static constexpr int DP_EXPORT_CAPACITY = 1 << 18; // 256K entries

    // Two-kernel split buffers (KernelA → KernelB communication)
    uint16_t*  d_jumps_log;       // jump index (bits 0-8) + negate (bit 9) + JMP2 (bit 13) + DP flag (bit 15) per hop per kangaroo
    uint256_t* d_dp_staging;      // DP x-coordinates for KernelB hash insert
    uint8_t*   d_dp_kang_count;   // per-kangaroo DP count (KernelA writes, KernelB reads)
    int*       d_dp_overflow_count; // diagnostic: how many DPs were dropped
    static constexpr int MAX_DP_PER_KANG = 4; // max DPs per kangaroo per cycle

    // SoA position buffers for kernelA_soa (K>=32)
    // Layout: d_pos_x[k * stride + thread_idx] where stride = total_kangaroos / K
    uint256_t* d_pos_x;
    uint256_t* d_pos_y;

    // L1S2 loop detection (Phase 2a)
    uint8_t*             d_L1S2;           // per-kangaroo L1S2 state (0 or 1)
    Point_Device_Affine* d_jmp2_points;    // jmp2 table points (global memory, used when L1S2 triggered)
    uint256_t*           d_jmp2_distances; // jmp2 table distances

    // Rolling buffer cycle detection + KernelC escape (Phase 2b)
    static constexpr int MD_LEN = 10;     // rolling buffer length (RCKangaroo-style)
    uint64_t*            d_loop_table;     // MD_LEN * kangaroos (low 64 bits of distance)
    uint32_t*            d_looped_kangs;   // [0]=count, [1]=counter, [2..]=kang_id|last_idx
    Point_Device_Affine* d_jmp3_points;    // jmp3 table (large jumps) for loop escape
    uint256_t*           d_jmp3_distances; // jmp3 table distances

    // Per-GPU stats
    double total_hops;
    double total_time_ms;
    int    rounds;
    int    hash_epoch;
    unsigned long long cum_dps;
    double sm_occupancy;

    // Per-GPU config copies (partition of total kangaroos)
    int num_tame;
    int num_wild;
    int kangaroos;  // num_tame + num_wild
};

#endif // GPU_CONTEXT_H
