#ifndef KANGAROO_KERNELS_H
#define KANGAROO_KERNELS_H

#include "unified_types.h"
#include "kangaroo_types.h"
#include "gpu_hash_table.h"
#include "kangaroo_constants.h"
#include "gpu_context.h"
#include <cuda_runtime.h>


// HashTable init
__global__ void init_hash_table_kernel(GPUHashTable* table);

// SoA positions init: copy from d_kangaroos (AoS) to d_pos_x/d_pos_y (SoA)
void launch_init_soa_positions(
    int K,
    dim3 grid,
    dim3 block,
    const Kangaroo* d_kangaroos,
    uint256_t* d_pos_x,
    uint256_t* d_pos_y,
    int total_kangaroos);

// Jump table: J[j] = s_j * G (affine Montgomery); D[j] = s_j (mod n)
__global__ void build_jump_table_kernel(
    Point_Device_Affine*   d_jump_table,
    uint256_t*             d_jump_distances,
    Point_Device_Jacobian  g_jac,
    uint256_t              n,
    int                    step_base,
    int                    jump_table_size,
    uint64_t               seed);

// Build N tame seeds
__global__ void build_tame_seeds_kernel(
    Point_Device_Jacobian* d_tame_seeds,
    uint256_t*             d_tame_seed_dist,
    int                    n_tame_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  g_jac,
    uint256_t              n);

// Build N wild seeds: position = base_point + offset*G  (uniform spacing)
__global__ void build_wild_seeds_kernel(
    Point_Device_Jacobian* d_wild_seeds,
    uint256_t*             d_wild_seed_dist,
    int                    n_wild_seeds,
    uint256_t              d0,
    uint256_t              stride,
    Point_Device_Jacobian  base_point,
    Point_Device_Jacobian  g_jac,
    uint256_t              n);

// DEBUG: converte tame_seeds[0] in affine per confronto
__global__ void debug_tame0_affine(
    const Point_Device_Jacobian* d_tame_seeds,
    Point_Device_Affine*         out_aff);

// Initialize kangaroos (tame + wild+ + wild-) from pre-computed seeds
__global__ void launch_initialize_kangaroos_kernel(
    Kangaroo*                    d_kangaroos,
    const Point_Device_Jacobian* d_tame_seeds,
    const uint256_t*             d_tame_seed_dist,
    int                          n_tame_seeds,
    const Point_Device_Jacobian* d_wild_plus_seeds,
    const uint256_t*             d_wild_plus_seed_dist,
    const Point_Device_Jacobian* d_wild_minus_seeds,
    const uint256_t*             d_wild_minus_seed_dist,
    int                          n_wild_plus,
    int                          total_kangaroos);

// Walk + DP insert (versione ottimizzata: usa costanti GPU per jump table, distanze, dp_modulus e n)
__global__ void launch_kangaroo_mega_kernel(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_hops_per_round,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// Debug table stats
__global__ void debug_hash_table_stats(GPUHashTable* table);
__global__ void debug_hash_table_extended(GPUHashTable* table);
__global__ void debug_kangaroo_state(Kangaroo* ks, int idx);

// GPU verifier
__global__ void verify_solution_kernel(
    uint256_t             k,
    Point_Device_Jacobian G,
    Point_Device_Jacobian Q,
    int*                  out_ok);

// Debug: print constant memory as seen by kernel TU
__global__ void debug_constant_memory_kernel();

// Audit: count tame vs wild entries in hash table
__global__ void audit_hash_table_types(GPUHashTable* table, int* tame_count, int* wild_count);

// Brute force: compare all tame vs wild current positions
__global__ void brute_force_tame_wild_check(
    Kangaroo* d_kangaroos,
    int num_tame,
    int total_kangaroos,
    int* match_found);

// Verify kangaroo walk invariant: distance*G == current_point (tame), Q+distance*G == current_point (wild)
__global__ void verify_kangaroo_walk_consistency(
    Kangaroo* d_kangaroos,
    Point_Device_Jacobian G_jac,
    Point_Device_Jacobian Q_jac,
    int tame_idx,
    int wild_idx);

// Host-callable: launch unified kernel (walk + distance + DP in single kernel)
void launch_kernel_unified(
    int            kangaroos_per_thread,
    dim3           grid,
    dim3           block,
    Kangaroo*      d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// AoS→SoA conversion: copy positions from d_kangaroos to SoA buffers
template<int K>
__global__ void kernel_aos_to_soa(
    const Kangaroo* __restrict__ d_kangaroos,
    uint256_t* __restrict__ d_pos_x,
    uint256_t* __restrict__ d_pos_y,
    int total_kangaroos);

// Host-callable: launch kernelA_soa (SoA position layout walk, K=32/64)
// Positions in global SoA buffers with interleaved indexing for warp coalescing
void launch_kernelA_soa(
    int            kangaroos_per_thread,
    dim3           grid,
    dim3           block,
    Kangaroo*      d_kangaroos,
    uint16_t*      d_jumps_log,
    uint256_t*     d_dp_staging,
    uint8_t*       d_dp_kang_count,
    const Point_Device_Affine* d_jmp2_points,
    uint8_t*       d_L1S2,
    uint256_t*     d_pos_x,
    uint256_t*     d_pos_y,
    int            total_kangaroos,
    int            steps_per_cycle);

// Host-callable: launch kernelA_local (local memory walk, K=32/64)
// Split kernel: walk-only, writes d_jumps_log for KernelB
void launch_kernelA_local(
    int            kangaroos_per_thread,
    dim3           grid,
    dim3           block,
    Kangaroo*      d_kangaroos,
    uint16_t*      d_jumps_log,
    uint256_t*     d_dp_staging,
    uint8_t*       d_dp_kang_count,
    const Point_Device_Affine* d_jmp2_points,
    uint8_t*       d_L1S2,
    int            total_kangaroos,
    int            steps_per_cycle);

// Host-callable: launch batch mega kernel (dispatcher selects template by K)
// K=1..16: unrolled batch (all K kangaroos in registers; K=16 spills ~8KB to L1)
// K=32,64: streaming batch (local memory, 1 kangaroo in registers at a time)
void launch_batch_kernel(
    int            kangaroos_per_thread,
    dim3           grid,
    dim3           block,
    Kangaroo*      d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_hops_per_round,
    DPExportEntry* d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// Split-kernel KernelB: distance accumulation + DP export + hash insert + loop detection
__global__ void kernelB_distance_dp(
    Kangaroo* __restrict__ d_kangaroos,
    const uint16_t*  d_jumps_log,
    const uint256_t* d_dp_staging,
    const uint8_t*   d_dp_kang_count,
    GPUHashTable*    d_hash_table,
    int*             d_collision_found,
    uint256_t*       d_solution,
    DPExportEntry* __restrict__ d_dp_export,
    int*             d_dp_export_count,
    int              dp_export_capacity,
    int              gpu_id,
    int              total_kangaroos,
    int              steps_per_cycle,
    const uint256_t* d_jmp2_distances,
    uint64_t*        d_loop_table,
    uint32_t*        d_looped_kangs);

// KernelC: loop escape — processes looped kangaroos detected by KernelB
// d_pos_x/d_pos_y: SoA position buffers (nullptr for K<32 path)
// K_val/stride: SoA layout params (0 when d_pos_x is nullptr)
__global__ void kernelC_loop_escape(
    Kangaroo*              d_kangaroos,
    uint32_t*              d_looped_kangs,
    Point_Device_Affine*   d_jmp3_points,
    uint256_t*             d_jmp3_distances,
    uint8_t*               d_L1S2,
    int                    jump_table_size,
    uint256_t*             d_pos_x,
    uint256_t*             d_pos_y,
    int                    K_val,
    int                    stride);

// Register-wave kernel: 1 kangaroo/thread, warp-level batch inversion
__global__ void kernelA_regwave(
    Kangaroo* __restrict__ d_kangaroos,
    uint16_t*  d_jumps_log,
    uint256_t* d_dp_staging,
    uint8_t*   d_dp_kang_count,
    const Point_Device_Affine* d_jmp2_points,
    uint8_t*   d_L1S2,
    int        total_kangaroos,
    int        steps_per_cycle);

// RCKangaroo-style unified kernel: K=64, 512 threads, merged batch inversion + distance + hash
__global__ void kernelA_rcstyle(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// RCKangaroo-style unified kernel: K=8, 256 threads, positions in registers + distance + hash
__global__ void kernelA_rcstyle8(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// RCKangaroo-style unified kernel: K=12
__global__ void kernelA_rcstyle12(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// RCKangaroo-style unified kernel: K=16
__global__ void kernelA_rcstyle16(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// RCKangaroo-style unified kernel: K=24
__global__ void kernelA_rcstyle24(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// RCKangaroo-style unified kernel: K=32
__global__ void kernelA_rcstyle32(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// Unified K=8 kernel: walk + distance + DP in one kernel, positions in registers
// Based on kernelA_walk_batch<8> structure for optimal register allocation (~250 regs).
// Distances in local stack, DP via __noinline__ handler. No d_jumps_log/KernelB/KernelC.
__global__ void kernelA_unified8(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id);

// Host-callable: launch KernelA (dispatcher selects template by K)
void launch_kernelA(
    int            kangaroos_per_thread,
    dim3           grid,
    dim3           block,
    Kangaroo*      d_kangaroos,
    uint16_t*      d_jumps_log,
    uint256_t*     d_dp_staging,
    uint8_t*       d_dp_kang_count,
    const Point_Device_Affine* d_jmp2_points,
    uint8_t*       d_L1S2,
    int            total_kangaroos,
    int            steps_per_cycle);

// Host-callable: init constant memory from kernel TU (avoids cross-TU -rdc=true issues)
void init_constant_jump_table(const Point_Device_Affine* h_table, const uint256_t* h_dist, int jump_table_size);
void init_constant_n(const uint256_t* h_n);
void init_constant_dp(const uint64_t* dp);
void init_constant_dp_check_interval(const uint32_t* val);
void init_constant_affine_params(const uint32_t* auto_flag, const uint32_t* interval);

extern __constant__ Point_Device_Affine c_jump_table[MAX_JUMP_TABLE_SIZE];
extern __constant__ uint256_t             c_jump_distances[MAX_JUMP_TABLE_SIZE];
extern __constant__ uint64_t              c_dp_modulus;
extern __constant__ uint256_t             c_n;

// nuovi parametri di config in constant memory
extern __constant__ uint32_t              c_dp_check_interval;
extern __constant__ uint32_t              c_affine_auto;
extern __constant__ uint32_t              c_affine_interval;

// Debug: print linked register counts for key kernels
void print_kernel_register_counts();

#endif // KANGAROO_KERNELS_H

