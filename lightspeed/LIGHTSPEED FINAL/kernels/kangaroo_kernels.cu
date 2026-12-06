// kernels/kangaroo_kernels.cu
// VERSIONE CORRETTA - DP test su coordinate AFFINE

#include "kangaroo_kernels.h"
#include "device_math.h"
#include "gpu_hash_table.h"
#include "kangaroo_constants.h"
#include "kangaroo_hash.h"
#include "gpu_context.h"
#include <cstdio>
#include <cuda_runtime.h>

// ================================================================================================================
// DP export slot reservation with per-type quotas.
//
// The export buffer is shared by tame and wild DPs through one counter. Without
// a quota, whichever type emits first can take all DP_EXPORT_CAPACITY slots and
// starve the other — and a cross-type collision needs BOTH a tame AND a wild DP
// present, so once one type is starved the DP stream yields ZERO cross-type
// matches (observed on the 48-bit self-test: tame=262144, wild=0). Each type is
// capped at half the capacity so neither can starve the other.
//
//   counts[0] = slot allocator   counts[1] = tame attempts   counts[2] = wild attempts
//
// Returns a slot index in [0, capacity) to write, or -1 to skip this DP.
// On a correctly sized run neither half is ever reached, so this is a no-op;
// it only bites when the buffer would otherwise overflow.
// ================================================================================================================
__device__ __forceinline__ int dp_reserve_slot(int* counts, int capacity, int packed_wild)
{
    int is_tame = ((packed_wild & 0x03) == 0);
    int half    = capacity >> 1;
    int q = atomicAdd(&counts[is_tame ? 1 : 2], 1);
    if (q >= half) return -1;                 // this type's half is full
    int pos = atomicAdd(&counts[0], 1);
    if (pos >= capacity) return -1;           // buffer full (belt-and-braces)
    return pos;
}

// ================================================================================================================
// Costanti GPU: jump table, distanze dei salti, modulo DP e ordine n
// Queste vengono inizializzate da host via cudaMemcpyToSymbol prima del lancio del mega kernel.
// ================================================================================================================
__constant__ Point_Device_Affine c_jump_table[MAX_JUMP_TABLE_SIZE];
__constant__ uint256_t             c_jump_distances[MAX_JUMP_TABLE_SIZE];
__constant__ uint64_t              c_dp_modulus;
__constant__ uint256_t             c_n;
__constant__ uint32_t              c_dp_check_interval;
__constant__ uint32_t              c_affine_auto;
__constant__ uint32_t              c_affine_interval;
__constant__ int                   c_use_cpu_hash_only;  // Skip GPU hash insert when true
__constant__ uint32_t              c_jump_table_size;

// ================================================================================================================
// A/B test flags: set to 1 to disable, 0 to enable
// ================================================================================================================
#define DISABLE_NEGMAP_AB_TEST 0

// Point #7: attempt to replace the history-dependent 2-cycle handling in the
// LIVE kernel (kernelA_rcstyle_core) with the deterministic escape that already
// exists in the BATCH_K kernel around line 610 and never runs.
//
// MEASURED 4 Sep 2026, puzzle #60, interleaved and cold: THIS DOES NOT WORK.
//     flag off (kprev patch)   26.5 s, solved
//     flag on  (det. escape)   600 s, TIMEOUT, never solves
//
// Why, from the logs — and the reason is worth keeping:
//     flag on:  1.72 GH/s (FASTER per hop, the kprev compare is gone)
//               DP production exactly constant, 20480 tame / 28672 wild, every
//               round from r125 to r140, and hash fill frozen at 0.02%
//     flag off: hash fill climbing 0.37% -> 0.63%, new DPs arriving
//
// Constant DP counts with a flat hash table means the SAME distinguished points
// are being re-emitted: the kangaroos are trapped in cycles and the walk goes
// nowhere fast. The escape here only detects a FIXED POINT (x_new == kx, period
// 1). A real fruitless cycle under the negation map is period 2 — x0 -> x1 -> x0
// — and this never sees it. The ugly `if (j == kprev_arr[k])` patch is the only
// thing in the live kernel that breaks period-2 loops, which is why it cannot
// simply be deleted, however badly it breaks path merging.
//
// The real fix is the RCKangaroo machinery and nothing cheaper: a ring buffer of
// the last MD_LEN accumulated distances, repeat detection at EVEN offsets only
// (negation-map cycles have even length), and an escape taken at a canonical
// point of the cycle so that two kangaroos meeting there still escape
// identically. See /srv/condivisa/RICERCA_7_CICLI_STERILI.md.
//
// Left at 0. Do not re-try the cheap version; this is what it does.
#ifndef NEGMAP_DET_ESCAPE
#define NEGMAP_DET_ESCAPE 0
#endif

// Instrumentation for point #7: how often does the history-dependent patch
// actually fire? That rate IS the rate at which path merging is broken, so it
// bounds what fixing it can possibly buy. Off by default; per-thread registers
// with a single atomicAdd at writeback, so the hot loop pays nothing but the
// increments.
#ifndef NEGMAP_COUNTERS
#define NEGMAP_COUNTERS 0
#endif
#if NEGMAP_COUNTERS
__device__ unsigned long long g_nm_kprev = 0;   // times j == kprev (merge broken)
__device__ unsigned long long g_nm_fix   = 0;   // times x_new == kx (fixed point)
__device__ unsigned long long g_nm_steps = 0;   // hops walked
#endif

// WALK-ONLY benchmark mode: removes distance tracking, DP, hash from rcstyle kernel.
// Results will be wrong (no collisions) but measures pure EC walk throughput.
#define RCSTYLE_WALK_ONLY_BENCH 0

// ================================================================================================================
// DEBUG: Print constant memory values as seen from THIS translation unit
// ================================================================================================================
__global__ void debug_constant_memory_kernel() {
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        printf("[CONST_MEM] c_jump_distances[0].limbs[0]=%lu [1].limbs[0]=%lu [2].limbs[0]=%lu\n",
            (unsigned long)c_jump_distances[0].limbs[0],
            (unsigned long)c_jump_distances[1].limbs[0],
            (unsigned long)c_jump_distances[2].limbs[0]);
        printf("[CONST_MEM] c_n.limbs[3]=0x%016lx  c_n.limbs[0]=0x%016lx\n",
            (unsigned long)c_n.limbs[3], (unsigned long)c_n.limbs[0]);
        printf("[CONST_MEM] c_dp_modulus=%lu\n", (unsigned long)c_dp_modulus);
        printf("[CONST_MEM] c_dp_check_interval=%u\n", (unsigned)c_dp_check_interval);
    }
}

// ================================================================================================================
// AUDIT: Count tame vs wild entries in hash table
// ================================================================================================================
__global__ void audit_hash_table_types(GPUHashTable* table, int* tame_count, int* wild_count) {
    for (uint64_t i = blockIdx.x * blockDim.x + threadIdx.x;
         i < table->capacity;
         i += (uint64_t)blockDim.x * gridDim.x) {
        if (table->entries[i].is_valid == 2) {  // ENTRY_VALID
            int type = table->entries[i].is_wild & 0x03;  // extract type bits only
            if (type == 0)
                atomicAdd(tame_count, 1);
            else  // wild+ (1) or wild- (2)
                atomicAdd(wild_count, 1);
        }
    }
}

// ================================================================================================================
// VERIFY: Check the kangaroo walk invariant WITH negation map:
//   TAME: (-1)^inv * distance * G == current_point (in affine)
//   WILD+: (-1)^inv * (Q' + distance * G) == current_point (in affine)
// If this fails, point addition or distance tracking is broken.
// ================================================================================================================
__global__ void verify_kangaroo_walk_consistency(
    Kangaroo* d_kangaroos,
    Point_Device_Jacobian G_jac,
    Point_Device_Jacobian Q_jac,
    int tame_idx,
    int wild_idx)
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    // Check TAME kangaroo: P = (-1)^inv * dist * G
    {
        Kangaroo* k = &d_kangaroos[tame_idx];
        int inv = k->inv_flag;
        Point_Device_Jacobian expected = device_point_mul(k->distance, G_jac);
        if (inv) {
            // Negate expected: (x, -y, z)
            uint256_t zero = {{0, 0, 0, 0}};
            expected.y = field_sub(zero, expected.y);
        }
        Point_Device_Affine exp_aff = device_jacobian_to_affine(expected);
        Point_Device_Affine cur_aff = device_jacobian_to_affine(k->current_point);

        bool x_match = device_uint256_equals(exp_aff.x, cur_aff.x);
        bool y_match = device_uint256_equals(exp_aff.y, cur_aff.y);

        printf("[WALK_CHECK] TAME[%d] inv=%d (-1)^inv*dist*G vs current: X=%d Y=%d\n",
            tame_idx, inv, (int)x_match, (int)y_match);
        if (!x_match || !y_match) {
            printf("[WALK_CHECK]   EXP X=0x%016lx%016lx  ACT X=0x%016lx%016lx\n",
                (unsigned long)exp_aff.x.limbs[3], (unsigned long)exp_aff.x.limbs[0],
                (unsigned long)cur_aff.x.limbs[3], (unsigned long)cur_aff.x.limbs[0]);
            printf("[WALK_CHECK]   EXP Y.low=0x%016lx  ACT Y.low=0x%016lx\n",
                (unsigned long)exp_aff.y.limbs[0], (unsigned long)cur_aff.y.limbs[0]);
            printf("[WALK_CHECK]   dist=0x%016lx_%016lx  inv=%d  prev_jump=%d\n",
                (unsigned long)k->distance.limbs[1], (unsigned long)k->distance.limbs[0],
                inv, (int)k->prev_jump);
        }
    }

    // Check WILD+ kangaroo: P = (-1)^inv * (Q' + dist * G)
    {
        Kangaroo* k = &d_kangaroos[wild_idx];
        int inv = k->inv_flag;
        Point_Device_Jacobian dG = device_point_mul(k->distance, G_jac);
        Point_Device_Jacobian expected = device_point_add(Q_jac, dG);
        if (inv) {
            uint256_t zero = {{0, 0, 0, 0}};
            expected.y = field_sub(zero, expected.y);
        }
        Point_Device_Affine exp_aff = device_jacobian_to_affine(expected);
        Point_Device_Affine cur_aff = device_jacobian_to_affine(k->current_point);

        bool x_match = device_uint256_equals(exp_aff.x, cur_aff.x);
        bool y_match = device_uint256_equals(exp_aff.y, cur_aff.y);

        printf("[WALK_CHECK] WILD[%d] inv=%d (-1)^inv*(Q+dist*G) vs current: X=%d Y=%d\n",
            wild_idx, inv, (int)x_match, (int)y_match);
        if (!x_match || !y_match) {
            printf("[WALK_CHECK]   EXP X=0x%016lx%016lx  ACT X=0x%016lx%016lx\n",
                (unsigned long)exp_aff.x.limbs[3], (unsigned long)exp_aff.x.limbs[0],
                (unsigned long)cur_aff.x.limbs[3], (unsigned long)cur_aff.x.limbs[0]);
            printf("[WALK_CHECK]   EXP Y.low=0x%016lx  ACT Y.low=0x%016lx\n",
                (unsigned long)exp_aff.y.limbs[0], (unsigned long)cur_aff.y.limbs[0]);
            printf("[WALK_CHECK]   dist=0x%016lx_%016lx  inv=%d  prev_jump=%d\n",
                (unsigned long)k->distance.limbs[1], (unsigned long)k->distance.limbs[0],
                inv, (int)k->prev_jump);
        }
    }
}

// ================================================================================================================
// BRUTE FORCE: Compare all tame vs wild kangaroo positions (affine) to detect convergence
// This bypasses the hash table entirely. If a match is found but coll_rate=0%, the hash table is broken.
// ================================================================================================================
__global__ void brute_force_tame_wild_check(
    Kangaroo* d_kangaroos,
    int num_tame,
    int total_kangaroos,
    int* match_found)
{
    // Single thread does all comparisons (only 32*64 = 2048)
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    for (int t = 0; t < num_tame; t++) {
        Point_Device_Affine tame_aff = device_jacobian_to_affine(d_kangaroos[t].current_point);

        for (int w = num_tame; w < total_kangaroos; w++) {
            Point_Device_Affine wild_aff = device_jacobian_to_affine(d_kangaroos[w].current_point);

            if (device_uint256_equals(tame_aff.x, wild_aff.x) &&
                device_uint256_equals(tame_aff.y, wild_aff.y)) {

                printf("[BRUTE_FORCE] MATCH! TAME[%d] == WILD[%d]\n", t, w);
                printf("  tame dist=0x%016lx  wild dist=0x%016lx\n",
                    (unsigned long)d_kangaroos[t].distance.limbs[0],
                    (unsigned long)d_kangaroos[w].distance.limbs[0]);
                printf("  X.low=0x%016lx  Y.low=0x%016lx\n",
                    (unsigned long)tame_aff.x.limbs[0], (unsigned long)tame_aff.y.limbs[0]);
                atomicExch(match_found, 1);
            }
        }
    }

    // Also check WITHIN-TYPE convergence (tame-tame and wild-wild)
    int tame_tame_matches = 0;
    int wild_wild_matches = 0;

    for (int i = 0; i < num_tame; i++) {
        Point_Device_Affine a_aff = device_jacobian_to_affine(d_kangaroos[i].current_point);
        for (int j = i + 1; j < num_tame; j++) {
            Point_Device_Affine b_aff = device_jacobian_to_affine(d_kangaroos[j].current_point);
            if (device_uint256_equals(a_aff.x, b_aff.x))
                tame_tame_matches++;
        }
    }

    for (int i = num_tame; i < total_kangaroos; i++) {
        Point_Device_Affine a_aff = device_jacobian_to_affine(d_kangaroos[i].current_point);
        for (int j = i + 1; j < total_kangaroos; j++) {
            Point_Device_Affine b_aff = device_jacobian_to_affine(d_kangaroos[j].current_point);
            if (device_uint256_equals(a_aff.x, b_aff.x))
                wild_wild_matches++;
        }
    }

    if (*match_found == 0) {
        printf("[BRUTE_FORCE] No tame-wild match. tame-tame_pairs=%d wild-wild_pairs=%d\n",
            tame_tame_matches, wild_wild_matches);
        printf("[BRUTE_FORCE] TAME[0] dist=0x%016lx  WILD[%d] dist=0x%016lx\n",
            (unsigned long)d_kangaroos[0].distance.limbs[0],
            num_tame,
            (unsigned long)d_kangaroos[num_tame].distance.limbs[0]);
    }
}

// ================================================================================================================
// VERIFY SOLUTION: Computes k*G and checks if result == Q (affine X match)
// Single-thread kernel called from host to verify GLV candidate k values.
// out_ok is set to 1 if k*G == Q, 0 otherwise.
// ================================================================================================================
__global__ void verify_solution_kernel(
    uint256_t             k,
    Point_Device_Jacobian G,
    Point_Device_Jacobian Q,
    int*                  out_ok)
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    *out_ok = 0;

    // Compute k * G
    Point_Device_Jacobian kG = device_point_mul(k, G);
    Point_Device_Affine kG_aff = device_jacobian_to_affine(kG);

    // Convert Q to affine for comparison
    Point_Device_Affine Q_aff = device_jacobian_to_affine(Q);

    // Compare X coordinates (sufficient for secp256k1 â€” if x matches, point is Q or -Q,
    // and both are valid solutions since -k is also a valid discrete log)
    if (device_uint256_equals(kG_aff.x, Q_aff.x)) {
        *out_ok = 1;
    }
}

// ================================================================================================================
// HOST-CALLABLE: Initialize constant memory from within the same TU where symbols are defined
// This avoids cross-TU issues with -rdc=true where extern __constant__ may resolve to different copies
// ================================================================================================================
void init_constant_jump_table(const Point_Device_Affine* h_table, const uint256_t* h_dist, int jump_table_size) {
    cudaMemcpyToSymbol(c_jump_table, h_table, sizeof(Point_Device_Affine) * jump_table_size);
    cudaMemcpyToSymbol(c_jump_distances, h_dist, sizeof(uint256_t) * jump_table_size);
    uint32_t jts = (uint32_t)jump_table_size;
    cudaMemcpyToSymbol(c_jump_table_size, &jts, sizeof(uint32_t));
}



void init_constant_n(const uint256_t* h_n) {
    cudaMemcpyToSymbol(c_n, h_n, sizeof(uint256_t));
}

void init_constant_dp(const uint64_t* dp) {
    cudaMemcpyToSymbol(c_dp_modulus, dp, sizeof(uint64_t));
}

void init_constant_dp_check_interval(const uint32_t* val) {
    cudaMemcpyToSymbol(c_dp_check_interval, val, sizeof(uint32_t));
}

void init_constant_affine_params(const uint32_t* auto_flag, const uint32_t* interval) {
    cudaMemcpyToSymbol(c_affine_auto, auto_flag, sizeof(uint32_t));
    cudaMemcpyToSymbol(c_affine_interval, interval, sizeof(uint32_t));
}

// ================================================================================================================
// [MEGA KERNEL] Affine-only walk â€” direct affine addition every hop.
//
// Pure affine walk: normalize once at start, then direct affine addition.
// Per-hop cost: 1 field_inv + 1 field_sqr + 2 field_mul (vs old: 1 inv + 4 sqr + 10 mul)
// Savings: 3 field_sqr + 8 field_mul per hop (~60% fewer field ops outside field_inv).
// ================================================================================================================
__global__ __launch_bounds__(256, 2) void launch_kangaroo_mega_kernel(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_hops_per_round,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_kangaroos) return;

    // ========================================================================
    // AFFINE-ONLY WALK: Load state, normalize to affine once, then stay in
    // affine. Each hop uses direct affine addition (1 field_inv for dx).
    // Write back with Z=1 at end of round.
    // ========================================================================

    // Load from global memory (distance as 192-bit signed)
    Point_Device_Jacobian jac_point = d_kangaroos[idx].current_point;
    uint64_t              dist192[3];
    dist192[0] = d_kangaroos[idx].distance.limbs[0];
    dist192[1] = d_kangaroos[idx].distance.limbs[1];
    dist192[2] = d_kangaroos[idx].distance.limbs[2];
    const uint32_t        local_wild = d_kangaroos[idx].is_wild;
    uint32_t              local_inv  = d_kangaroos[idx].inv_flag;
    uint32_t              prev_j     = d_kangaroos[idx].prev_jump;

    // Normalize to affine once (subsequent hops stay in affine)
    Point_Device_Affine aff_init = device_jacobian_to_affine(jac_point);
    uint256_t local_x = aff_init.x;
    uint256_t local_y = aff_init.y;

    const uint32_t DP_CHECK_INTERVAL = c_dp_check_interval;
    const uint64_t mask = c_dp_modulus - 1ULL;

    for (int steps = 0; steps < max_hops_per_round; ++steps)
    {
        // ====================================================================
        // DP CHECK â€” every DP_CHECK_INTERVAL steps (always in affine)
        // ====================================================================
        if ((steps & (DP_CHECK_INTERVAL - 1)) == 0)
        {
            // Early exit if collision already found
            if (*d_collision_found) goto writeback;

            bool dp_pass = ((local_x.limbs[0] & mask) == 0ULL);

            if (dp_pass)
            {
                // Convert 192-bit signed â†’ mod-N for hash insert and export
                uint256_t dp_dist = dist192_to_mod_n(dist192, c_n);

                // Pack inv_flag into is_wild: bits 0-1 = type, bit 2 = inv_flag
                int32_t packed_wild = (local_wild & 0x03) | ((local_inv & 1) << 2) | (idx << 3);

                // DP export for cross-GPU collision detection
                if (d_dp_export != nullptr) {
                    int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                    if (pos >= 0) {
                        dp_export_fill(d_dp_export[pos], local_x, dp_dist, packed_wild, gpu_id);
                    }
                }

                Point_Device_Affine dp_point;
                dp_point.x = local_x;
                dp_point.y = local_y;

                int hit = industrial_hash_table_insert(
                    d_hash_table, &dp_point, &dp_dist, packed_wild,
                    d_solution, d_collision_found);
                if (hit) goto writeback;

                // GLV equivalence class lookups
                #if 1
                {
                    uint256_t glv_x1 = field_mul_ptx(local_x, d_GLV_BETA);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x1,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 1);
                    if (hit) goto writeback;

                    uint256_t glv_x2 = field_mul_ptx(local_x, d_GLV_BETA2);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x2,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 2);
                    if (hit) goto writeback;
                }
                #endif
            }
        }

        // ====================================================================
        // AFFINE HOP: Direct affine addition P + J[j]
        // Cost: 1 field_inv + 1 field_sqr + 2 field_mul + negation map
        // ====================================================================
        {
            // Step index from affine X (splitmix64 hash)
            uint64_t h = local_x.limbs[0] ^ local_x.limbs[1]
                       ^ local_x.limbs[2] ^ local_x.limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            uint32_t j = (uint32_t)(h & ((uint32_t)c_jump_table_size - 1));

            // --- 2-cycle prevention (negation map) ---
            // If same jump index as previous step, skip to next.
            // Prevents the dominant 2-cycle: Pâ†’neg(P+S_j)â†’P when j repeats.
            if (j == prev_j) j = (j + 1) & ((uint32_t)c_jump_table_size - 1);
            prev_j = j;

            uint256_t Jx = c_jump_table[j].x;
            uint256_t Jy = c_jump_table[j].y;

            // dx = Jx - Px (denominator for affine addition)
            uint256_t dx = field_sub(Jx, local_x);

            // Guard: dx == 0 means P.x == J.x (probability ~2^-256)
            if (device_uint256_is_zero(dx)) continue;

            uint256_t inv_dx = field_inv(dx);

            // Affine addition: P + J[j]
            // lambda = (Jy - Py) / (Jx - Px)
            uint256_t dy  = field_sub(Jy, local_y);
            uint256_t lam = field_mul_ptx(dy, inv_dx);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), local_x), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(local_x, x_new)), local_y);

            // --- SOTA: Y-parity canonicalization (negation map) ---
            uint32_t negate = (y_new.limbs[0] & 1);  // 1 if y is odd
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);  // y = p - y (negate in field)
            }

            // Distance update: 192-bit signed arithmetic (3 PTX instructions)
            if (local_inv == 0)
                dist192_add(dist192, c_jump_distances[j]);
            else
                dist192_sub(dist192, c_jump_distances[j]);

            // Toggle inv AFTER distance update
            local_inv ^= negate;

            local_x = x_new;
            local_y = y_new;
        }
    }

writeback:
    // Write back as Jacobian with Z=1 (affine â†’ trivial Jacobian)
    d_kangaroos[idx].current_point.x = local_x;
    d_kangaroos[idx].current_point.y = local_y;
    d_kangaroos[idx].current_point.z = {1, 0, 0, 0};
    d_kangaroos[idx].current_point.is_infinity = 0;
    d_kangaroos[idx].distance.limbs[0] = dist192[0];
    d_kangaroos[idx].distance.limbs[1] = dist192[1];
    d_kangaroos[idx].distance.limbs[2] = dist192[2];
    d_kangaroos[idx].distance.limbs[3] = 0;
    d_kangaroos[idx].inv_flag  = (uint8_t)local_inv;
    d_kangaroos[idx].prev_jump = (uint16_t)prev_j;
}

// ================================================================================================================
// [BATCH MEGA KERNEL] Per-thread multi-kangaroo with Montgomery batch inversion.
//
// Each thread handles BATCH_K kangaroos. Per step:
//   Phase 1: Compute step index + dx for all K kangaroos
//   Phase 2: Montgomery batch inversion: 1 field_inv + 3*(K-1) field_mul
//   Phase 3: Complete affine addition + DP check for all K kangaroos
//
// Amortizes field_inv over K kangaroos. With K=8: ~6.5x speedup.
// DP_CHECK_INTERVAL=1 preserved, trail convergence guaranteed.
// ================================================================================================================

template<int BATCH_K>
__global__ __launch_bounds__(256, 2)
void launch_kangaroo_mega_kernel_batch(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_hops_per_round,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    const int total_threads = total_kangaroos / BATCH_K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * BATCH_K;

    // ========================================================================
    // Load K kangaroo states and normalize to affine
    // ========================================================================
    uint256_t kx[BATCH_K], ky[BATCH_K], kdist[BATCH_K];
    uint32_t  kwild[BATCH_K], kinv[BATCH_K];
    uint32_t  kprev[BATCH_K];

    #pragma unroll 8
    for (int k = 0; k < BATCH_K; k++) {
        Point_Device_Jacobian jac = d_kangaroos[base + k].current_point;
        Point_Device_Affine aff = device_jacobian_to_affine(jac);
        kx[k]    = aff.x;
        ky[k]    = aff.y;
        kdist[k] = d_kangaroos[base + k].distance;
        kwild[k] = d_kangaroos[base + k].is_wild;
        kinv[k]  = d_kangaroos[base + k].inv_flag;
        kprev[k] = d_kangaroos[base + k].prev_jump;
    }

    const uint64_t mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // Main loop: each iteration = 1 hop per kangaroo, batched
    // ========================================================================
    for (int steps = 0; steps < max_hops_per_round; ++steps)
    {
        // Early exit if collision already found
        if (*d_collision_found) goto writeback_batch;

        // ====================================================================
        // Phase 1: Compute step indices and dx for all K kangaroos
        // ====================================================================
        uint256_t dx[BATCH_K];
        uint32_t  jidx[BATCH_K];
        bool      valid[BATCH_K];

        #pragma unroll 8
        for (int k = 0; k < BATCH_K; k++) {
            // Step index from affine X (splitmix64 hash)
            uint64_t h = kx[k].limbs[0] ^ kx[k].limbs[1]
                       ^ kx[k].limbs[2] ^ kx[k].limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            jidx[k] = (uint32_t)(h & ((uint32_t)c_jump_table_size - 1));

            // --- 2-cycle prevention (negation map) ---
            if (jidx[k] == kprev[k]) jidx[k] = (jidx[k] + 1) & ((uint32_t)c_jump_table_size - 1);
            kprev[k] = jidx[k];

            dx[k] = field_sub(c_jump_table[jidx[k]].x, kx[k]);
            valid[k] = !device_uint256_is_zero(dx[k]);
            if (!valid[k]) {
                // dx=0 is ~2^-256 probability; use 1 as placeholder for batch
                dx[k] = {1, 0, 0, 0};
            }
        }

        // ====================================================================
        // Phase 2: Montgomery batch inversion
        // 1 field_inv + 3*(K-1) field_mul for K inverses
        // ====================================================================
        uint256_t acc[BATCH_K];
        acc[0] = dx[0];

        #pragma unroll 8
        for (int k = 1; k < BATCH_K; k++) {
            acc[k] = field_mul_ptx(acc[k - 1], dx[k]);
        }

        uint256_t inv = field_inv(acc[BATCH_K - 1]);

        uint256_t inv_dx[BATCH_K];

        #pragma unroll 8
        for (int k = BATCH_K - 1; k > 0; k--) {
            inv_dx[k] = field_mul_ptx(inv, acc[k - 1]);
            inv = field_mul_ptx(inv, dx[k]);
        }
        inv_dx[0] = inv;

        // ====================================================================
        // Phase 3: Complete affine additions, negation map, and DP checks
        // ====================================================================
        #pragma unroll 8
        for (int k = 0; k < BATCH_K; k++) {
            if (!valid[k]) continue;  // dx was zero, skip this hop

            uint256_t Jx = c_jump_table[jidx[k]].x;
            uint256_t Jy = c_jump_table[jidx[k]].y;

            // Affine addition: P + J[j]
            uint256_t dy  = field_sub(Jy, ky[k]);
            uint256_t lam = field_mul_ptx(dy, inv_dx[k]);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), kx[k]), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(kx[k], x_new)), ky[k]);

            // --- SOTA: Y-parity canonicalization (negation map) ---
            uint32_t negate = (y_new.limbs[0] & 1);
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);
            }

            // --- 2-cycle escape (deterministic from x) ---
            if (device_uint256_equals(x_new, kx[k])) {
                jidx[k] = (jidx[k] + 1) & ((uint32_t)c_jump_table_size - 1);
                uint256_t Jx2 = c_jump_table[jidx[k]].x;
                uint256_t Jy2 = c_jump_table[jidx[k]].y;
                uint256_t dx2 = field_sub(Jx2, kx[k]);
                if (!device_uint256_is_zero(dx2)) {
                    uint256_t inv2 = field_inv(dx2);
                    uint256_t dy2 = field_sub(Jy2, ky[k]);
                    uint256_t lam2 = field_mul_ptx(dy2, inv2);
                    x_new = field_sub(field_sub(field_sqr(lam2), kx[k]), Jx2);
                    y_new = field_sub(
                        field_mul_ptx(lam2, field_sub(kx[k], x_new)), ky[k]);
                    negate = (y_new.limbs[0] & 1);
                    if (negate) {
                        uint256_t zero = {0, 0, 0, 0};
                        y_new = field_sub(zero, y_new);
                    }
                }
            }

            // Distance update: 192-bit signed arithmetic (3 PTX instructions)
            if (kinv[k] == 0)
                dist192_add(kdist[k].limbs, c_jump_distances[jidx[k]]);
            else
                dist192_sub(kdist[k].limbs, c_jump_distances[jidx[k]]);

            // Toggle inv AFTER distance update
            kinv[k] ^= negate;

            kx[k] = x_new;
            ky[k] = y_new;

            // DP check
            if ((x_new.limbs[0] & mask) == 0ULL)
            {
                // Convert 192-bit signed â†’ mod-N for hash insert and export
                uint256_t dp_dist = dist192_to_mod_n(kdist[k].limbs, c_n);

                // Pack inv_flag into is_wild
                int32_t packed_wild = (kwild[k] & 0x03) | ((kinv[k] & 1) << 2) | ((base + k) << 3);

                // DP export for cross-GPU collision detection
                if (d_dp_export != nullptr) {
                    int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                    if (pos >= 0) {
                        dp_export_fill(d_dp_export[pos], x_new, dp_dist, packed_wild, gpu_id);
                    }
                }

                Point_Device_Affine dp_point;
                dp_point.x = x_new;
                dp_point.y = y_new;

                int hit = industrial_hash_table_insert(
                    d_hash_table, &dp_point, &dp_dist, packed_wild,
                    d_solution, d_collision_found);
                if (hit) goto writeback_batch;

                // GLV equivalence class lookups
                #if 1
                {
                    uint256_t glv_x1 = field_mul_ptx(x_new, d_GLV_BETA);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x1,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 1);
                    if (hit) goto writeback_batch;

                    uint256_t glv_x2 = field_mul_ptx(x_new, d_GLV_BETA2);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x2,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 2);
                    if (hit) goto writeback_batch;
                }
                #endif
            }
        }
    }

writeback_batch:
    // Write back all K kangaroos (affine â†’ trivial Jacobian with Z=1)
    #pragma unroll 8
    for (int k = 0; k < BATCH_K; k++) {
        d_kangaroos[base + k].current_point.x = kx[k];
        d_kangaroos[base + k].current_point.y = ky[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        kdist[k].limbs[3] = 0;
        d_kangaroos[base + k].distance  = kdist[k];
        d_kangaroos[base + k].inv_flag  = (uint8_t)kinv[k];
        d_kangaroos[base + k].prev_jump = (uint16_t)kprev[k];
    }
}

// Explicit template instantiations (unrolled batch)
template __global__ void launch_kangaroo_mega_kernel_batch<1>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch<2>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch<4>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch<8>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch<16>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch<32>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);

// ================================================================================================================
// [STREAMING BATCH KERNEL] Per-thread multi-kangaroo with Montgomery batch inversion.
//
// Unlike the unrolled batch kernel which keeps ALL K kangaroos in registers simultaneously,
// this kernel processes K kangaroos in two passes, keeping only 1 kangaroo's state in
// registers at a time. The dx and acc arrays are stored in local memory (L1-cached).
//
// Forward pass (k = 0..K-1):
//   Read kx[k] from local array, compute step_index + dx, accumulate Montgomery product
//
// field_inv(accumulated_product) â†’ single inversion for all K kangaroos
//
// Backward pass (k = K-1..0):
//   Extract individual inverse from Montgomery chain
//   Read kx[k], ky[k] from local array
//   Complete affine addition, update local arrays, DP check
//
// All kangaroo state in local arrays (L1-cached), NOT global memory per hop.
// Global memory: 1 read at kernel start + 1 write at kernel end + rare DP writes.
// Shared memory: jump table (32 KB) + jump distances (16 KB) = 48 KB
// ================================================================================================================

template<int BATCH_K>
__global__ __launch_bounds__(256, 1)
void launch_kangaroo_mega_kernel_batch_streaming(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_hops_per_round,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    // ========================================================================
    // Load jump table + distances into shared memory (all threads cooperate)
    // ========================================================================
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    __shared__ uint256_t           s_jdist[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;  // jts is always power-of-2
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jump[i]  = c_jump_table[i];
        s_jdist[i] = c_jump_distances[i];
    }
    __syncthreads();

    const int total_threads = total_kangaroos / BATCH_K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * BATCH_K;
    const uint64_t mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // Load ALL kangaroo state into local arrays (one-time global memory read)
    // ========================================================================
    uint256_t kx[BATCH_K], ky[BATCH_K], kdist[BATCH_K];
    uint32_t  kwild[BATCH_K], kinv[BATCH_K], kprev[BATCH_K];

    for (int k = 0; k < BATCH_K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            kx[k] = kang.current_point.x;
            ky[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            kx[k] = aff.x;
            ky[k] = aff.y;
        }
        kdist[k] = kang.distance;
        kwild[k] = kang.is_wild;
        kinv[k]  = kang.inv_flag;
        kprev[k] = kang.prev_jump;
    }

    // Batch inversion working arrays (local memory)
    uint256_t local_dx[BATCH_K];
    uint256_t local_acc[BATCH_K];
    bool      local_valid[BATCH_K];
    uint32_t  local_jidx[BATCH_K];

    for (int steps = 0; steps < max_hops_per_round; ++steps)
    {
        // Early exit if collision already found
        if (*d_collision_found) goto writeback_streaming;

        // ====================================================================
        // FORWARD PASS: compute dx and accumulate Montgomery product
        // ====================================================================
        uint256_t acc = {0, 0, 0, 0};

        for (int k = 0; k < BATCH_K; k++) {
            // Step index from affine X (splitmix64 hash)
            uint64_t h = kx[k].limbs[0] ^ kx[k].limbs[1]
                       ^ kx[k].limbs[2] ^ kx[k].limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            uint32_t j = (uint32_t)(h & jts_mask);

            // --- 2-cycle prevention (negation map) ---
            if (j == kprev[k]) j = (j + 1) & jts_mask;
            kprev[k] = j;

            local_jidx[k] = j;

            uint256_t dx = field_sub(s_jump[j].x, kx[k]);
            bool valid = !device_uint256_is_zero(dx);
            if (!valid) {
                dx = {1, 0, 0, 0};
            }

            local_dx[k] = dx;
            local_valid[k] = valid;

            if (k == 0) {
                acc = dx;
            } else {
                acc = field_mul_ptx(acc, dx);
            }
            local_acc[k] = acc;
        }

        // ====================================================================
        // Single Montgomery batch inversion
        // ====================================================================
        uint256_t inv = field_inv(local_acc[BATCH_K - 1]);

        // ====================================================================
        // BACKWARD PASS: extract inverses, complete additions, update local state
        // ====================================================================
        for (int k = BATCH_K - 1; k >= 0; k--) {
            // Extract individual inverse
            uint256_t inv_dxk;
            if (k > 0) {
                inv_dxk = field_mul_ptx(inv, local_acc[k - 1]);
                inv = field_mul_ptx(inv, local_dx[k]);
            } else {
                inv_dxk = inv;
            }

            if (!local_valid[k]) continue;  // dx was zero, skip

            uint32_t j = local_jidx[k];

            uint256_t Jx = s_jump[j].x;
            uint256_t Jy = s_jump[j].y;

            // Affine addition: P + J[j]
            uint256_t dy  = field_sub(Jy, ky[k]);
            uint256_t lam = field_mul_ptx(dy, inv_dxk);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), kx[k]), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(kx[k], x_new)), ky[k]);

            // --- SOTA: Y-parity canonicalization (negation map) ---
            uint32_t negate = (y_new.limbs[0] & 1);
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);
            }

            // --- 2-cycle escape (deterministic from x) ---
            if (device_uint256_equals(x_new, kx[k])) {
                j = (j + 1) & jts_mask;
                uint256_t Jx2 = s_jump[j].x;
                uint256_t Jy2 = s_jump[j].y;
                uint256_t dx2 = field_sub(Jx2, kx[k]);
                if (!device_uint256_is_zero(dx2)) {
                    uint256_t inv2 = field_inv(dx2);
                    uint256_t dy2 = field_sub(Jy2, ky[k]);
                    uint256_t lam2 = field_mul_ptx(dy2, inv2);
                    x_new = field_sub(field_sub(field_sqr(lam2), kx[k]), Jx2);
                    y_new = field_sub(
                        field_mul_ptx(lam2, field_sub(kx[k], x_new)), ky[k]);
                    negate = (y_new.limbs[0] & 1);
                    if (negate) {
                        uint256_t zero = {0, 0, 0, 0};
                        y_new = field_sub(zero, y_new);
                    }
                }
            }

            // Distance update: 192-bit signed arithmetic (3 PTX instructions)
            if (kinv[k] == 0)
                dist192_add(kdist[k].limbs, c_jump_distances[j]);
            else
                dist192_sub(kdist[k].limbs, c_jump_distances[j]);

            // Toggle inv AFTER distance update
            kinv[k] ^= negate;

            // Update local state (no global memory write!)
            kx[k] = x_new;
            ky[k] = y_new;

            // DP check (rare: only writes to global memory on DP events)
            if ((x_new.limbs[0] & mask) == 0ULL)
            {
                // Convert 192-bit signed â†’ mod-N for hash insert and export
                uint256_t dp_dist = dist192_to_mod_n(kdist[k].limbs, c_n);

                // Pack inv_flag into is_wild
                int32_t packed_wild = (kwild[k] & 0x03) | ((kinv[k] & 1) << 2) | ((base + k) << 3);

                // DP export for cross-GPU collision detection
                if (d_dp_export != nullptr) {
                    int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                    if (pos >= 0) {
                        dp_export_fill(d_dp_export[pos], x_new, dp_dist, packed_wild, gpu_id);
                    }
                }

                Point_Device_Affine dp_point;
                dp_point.x = x_new;
                dp_point.y = y_new;

                int hit = industrial_hash_table_insert(
                    d_hash_table, &dp_point, &dp_dist, packed_wild,
                    d_solution, d_collision_found);
                if (hit) goto writeback_streaming;

                // GLV equivalence class lookups
                #if 1
                {
                    uint256_t glv_x1 = field_mul_ptx(x_new, d_GLV_BETA);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x1,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 1);
                    if (hit) goto writeback_streaming;

                    uint256_t glv_x2 = field_mul_ptx(x_new, d_GLV_BETA2);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x2,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 2);
                    if (hit) goto writeback_streaming;
                }
                #endif
            }
        }
    }

writeback_streaming:
    // Write back ALL kangaroo state to global memory (one-time cost)
    for (int k = 0; k < BATCH_K; k++) {
        d_kangaroos[base + k].current_point.x = kx[k];
        d_kangaroos[base + k].current_point.y = ky[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        kdist[k].limbs[3] = 0;
        d_kangaroos[base + k].distance  = kdist[k];
        d_kangaroos[base + k].inv_flag  = (uint8_t)kinv[k];
        d_kangaroos[base + k].prev_jump = (uint16_t)kprev[k];
    }
    return;
}

// Explicit template instantiations (streaming batch)
template __global__ void launch_kangaroo_mega_kernel_batch_streaming<16>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch_streaming<32>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);
template __global__ void launch_kangaroo_mega_kernel_batch_streaming<64>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);

// ================================================================================================================
// [LOCAL MEMORY KERNEL A] RCKangaroo-style local memory walk kernel.
//
// Walk-only kernel for K>=32. Uses local memory arrays (L1-cached) instead of
// register arrays, processing ONE kangaroo at a time in forward/backward passes.
//
// Forward pass (k=0..K-1):
//   Load Lx[k] from local memory (L1), compute jump index, accumulate Montgomery product
//
// field_inv(accumulated_product) -> single inversion for all K kangaroos
//
// Backward pass (k=K-1..0):
//   Extract individual inverse from Montgomery chain
//   Load Lx[k], Ly[k] from local memory (L1 HIT)
//   Complete affine addition + negation map
//   Write Lx[k], Ly[k] back to local memory
//   Write d_jumps_log for KernelB + DP staging
//
// Local memory per thread: Lx[K] + Ly[K] + partial_acc[K] + jinfo[K] + kprev[K]
//   K=64: 2048 + 2048 + 2048 + 128 + 128 = 6400 bytes
// Shared memory: s_jump[512] = 32 KB (walk table only)
// Register pressure: ~60-80 (only scalar working variables)
// ================================================================================================================

template<int K>
__global__ __launch_bounds__(256, 1)
void kernelA_local(
    Kangaroo* __restrict__ d_kangaroos,
    uint16_t*  d_jumps_log,
    uint256_t* d_dp_staging,
    uint8_t*   d_dp_kang_count,
    const Point_Device_Affine* __restrict__ d_jmp2_points,
    uint8_t*   d_L1S2,
    int        total_kangaroos,
    int        steps_per_cycle)
{
    // ========================================================================
    // Load jump table into shared memory (avoids constant memory serialization)
    // ========================================================================
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;  // jts is always power-of-2
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x)
        s_jump[i] = c_jump_table[i];
    __syncthreads();

    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;
    const uint64_t mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // LOCAL MEMORY ARRAYS (backed by L1 cache on sm_86+)
    // partial_acc[] is reused in-place: forward build â†’ backward extraction,
    // backward build â†’ forward extraction, alternating each step.
    // ========================================================================
    uint256_t Lx[K], Ly[K];          // kangaroo coordinates
    uint256_t partial_acc[K];         // Montgomery partial products (reused both directions)
    uint16_t  jinfo[K];              // bits 0-8 = jump_idx, bit 9 = valid, bit 13 = use_jmp2
    uint16_t  kprev_arr[K];          // 2-cycle prevention
    uint8_t   l1s2[K];              // L1S2 loop detection state

    // ========================================================================
    // Load all kangaroo x,y from global -> local (one-time cost)
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            Lx[k] = kang.current_point.x;
            Ly[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            Lx[k] = aff.x;
            Ly[k] = aff.y;
        }
        kprev_arr[k] = (uint16_t)kang.prev_jump;
        l1s2[k] = d_L1S2[base + k];
    }

    // ========================================================================
    // INITIAL PREPARATION: build first Montgomery chain forward (0â†’K-1)
    // This is the only standalone forward pass; subsequent chains are built
    // merged into the backward/forward extraction passes.
    // ========================================================================
    uint256_t acc;

    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        uint256_t kx = Lx[k];

        uint64_t h = kx.limbs[0] ^ kx.limbs[1] ^ kx.limbs[2] ^ kx.limbs[3];
        h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27; h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        uint32_t j = (uint32_t)(h & jts_mask);

        if (j == kprev_arr[k]) j = (j + 1) & jts_mask;
        kprev_arr[k] = (uint16_t)j;

        bool use_jmp2 = (l1s2[k] != 0);
        uint256_t Jx;
        if (use_jmp2)
            Jx = d_jmp2_points[j].x;
        else
            Jx = s_jump[j].x;

        uint256_t dx = field_sub(Jx, kx);
        bool valid = !device_uint256_is_zero(dx);
        if (!valid) dx = {1, 0, 0, 0};

        jinfo[k] = (uint16_t)((j & 0x1FF) | (valid ? 0x200 : 0) | (use_jmp2 ? 0x2000 : 0));

        if (k == 0) {
            acc = dx;
        } else {
            partial_acc[k - 1] = acc;
            acc = field_mul_ptx(acc, dx);
        }
    }

    // ========================================================================
    // MAIN LOOP: merged backward+forward with alternating direction
    //
    // Each step: inversion â†’ single pass that BOTH extracts individual inverses
    // (completing the current step's additions) AND builds the Montgomery chain
    // for the next step. This eliminates a separate forward pass, saving one
    // full Lx[] read per step. Direction alternates for L1 cache locality.
    //
    // Chain built forward (0â†’K-1) is extracted backward (K-1â†’0), and vice versa.
    // partial_acc[] is reused in-place: reads from current chain at index
    // (k + g_inc), writes for next chain at index (k - g_inc). These indices
    // never conflict because reads stay ahead of writes.
    // ========================================================================
    int g_beg = K - 1, g_end = -1, g_inc = -1;  // first extraction: backward

    for (int step = 0; step < steps_per_cycle; ++step) {

        uint256_t inv = field_inv(acc);
        uint256_t next_acc;
        const bool build_next = (step < steps_per_cycle - 1);

        int k = g_beg;
        #pragma unroll 1
        while (k != g_end) {
            uint32_t j = jinfo[k] & 0x1FF;
            bool valid = (jinfo[k] & 0x200) != 0;
            bool use_jmp2 = (jinfo[k] & 0x2000) != 0;

            // Load current kangaroo position
            uint256_t kx = Lx[k];
            uint256_t ky = Ly[k];

            // Recompute dx (same as chain-build phase used)
            uint256_t Jx_orig;
            if (use_jmp2) Jx_orig = d_jmp2_points[j].x;
            else          Jx_orig = s_jump[j].x;
            uint256_t dx = field_sub(Jx_orig, kx);
            if (!valid) dx = {1, 0, 0, 0};

            // === EXTRACT individual inverse from Montgomery chain ===
            // For the last element in extraction direction, inv IS the result.
            // For others, multiply inv by the partial product at neighbor index.
            bool is_last = ((k + g_inc) == g_end);
            uint256_t inv_dxk;
            if (!is_last) {
                inv_dxk = field_mul_ptx(inv, partial_acc[k + g_inc]);
                inv = field_mul_ptx(inv, dx);
            } else {
                inv_dxk = inv;
            }

            // === EC ADDITION + negation map ===
            uint16_t log_entry = (uint16_t)(j & 0x1FF);
            uint256_t x_new = kx, y_new = ky;
            uint32_t negate = 0;

            if (valid) {
                uint256_t Jy;
                if (use_jmp2) {
                    Jy = d_jmp2_points[j].y;
                    l1s2[k] = 0;
                    log_entry |= 0x2000;
                } else {
                    Jy = s_jump[j].y;
                }

                uint256_t dy = field_sub(Jy, ky);
                uint256_t lam = field_mul_ptx(dy, inv_dxk);
                x_new = field_sub(field_sub(field_sqr(lam), kx), Jx_orig);
                y_new = field_sub(
                    field_mul_ptx(lam, field_sub(kx, x_new)), ky);

                #if !DISABLE_NEGMAP_AB_TEST
                negate = (y_new.limbs[0] & 1);
                if (negate) {
                    uint256_t zero = {{0, 0, 0, 0}};
                    y_new = field_sub(zero, y_new);
                }
                #endif

                // 2-cycle escape (extremely rare)
                if (device_uint256_equals(x_new, kx)) {
                    j = (j + 1) & jts_mask;
                    uint256_t Jx2 = s_jump[j].x;
                    uint256_t Jy2 = s_jump[j].y;
                    uint256_t dx2 = field_sub(Jx2, kx);
                    if (!device_uint256_is_zero(dx2)) {
                        uint256_t inv2 = field_inv(dx2);
                        uint256_t dy2 = field_sub(Jy2, ky);
                        uint256_t lam2 = field_mul_ptx(dy2, inv2);
                        x_new = field_sub(field_sub(field_sqr(lam2), kx), Jx2);
                        y_new = field_sub(
                            field_mul_ptx(lam2, field_sub(kx, x_new)), ky);
                        #if !DISABLE_NEGMAP_AB_TEST
                        negate = (y_new.limbs[0] & 1);
                        if (negate) {
                            uint256_t zero = {0, 0, 0, 0};
                            y_new = field_sub(zero, y_new);
                        }
                        #endif
                    }
                    log_entry = (uint16_t)(j & 0x1FF);
                }

                log_entry |= (uint16_t)((negate & 1) << 9);

                // L1S2 prediction
                if (!use_jmp2) {
                    uint64_t h_pred = x_new.limbs[0] ^ x_new.limbs[1]
                                    ^ x_new.limbs[2] ^ x_new.limbs[3];
                    h_pred ^= h_pred >> 30; h_pred *= 0xbf58476d1ce4e5b9ULL;
                    h_pred ^= h_pred >> 27; h_pred *= 0x94d049bb133111ebULL;
                    h_pred ^= h_pred >> 31;
                    uint32_t j_pred = (uint32_t)(h_pred & jts_mask);
                    if (j_pred == j) {
                        l1s2[k] = 1;
                    }
                }

                // DP check
                if ((x_new.limbs[0] & mask) == 0ULL) {
                    int kang_id = base + k;
                    int dp_idx = d_dp_kang_count[kang_id];
                    if (dp_idx < GPUContext::MAX_DP_PER_KANG) {
                        d_dp_staging[kang_id * GPUContext::MAX_DP_PER_KANG + dp_idx] = x_new;
                        d_dp_kang_count[kang_id] = (uint8_t)(dp_idx + 1);
                        log_entry |= 0x8000;
                    }
                }
            }

            // Update local state
            Lx[k] = x_new;
            Ly[k] = y_new;

            // Record current step's jump for kprev (correct for final writeback)
            kprev_arr[k] = (uint16_t)(log_entry & 0x1FF);

            // === BUILD NEXT CHAIN (merged with extraction, skip on last step) ===
            if (build_next) {
                uint64_t hh = x_new.limbs[0] ^ x_new.limbs[1]
                            ^ x_new.limbs[2] ^ x_new.limbs[3];
                hh ^= hh >> 30; hh *= 0xbf58476d1ce4e5b9ULL;
                hh ^= hh >> 27; hh *= 0x94d049bb133111ebULL;
                hh ^= hh >> 31;
                uint32_t j_next = (uint32_t)(hh & jts_mask);

                if (j_next == kprev_arr[k]) j_next = (j_next + 1) & jts_mask;
                kprev_arr[k] = (uint16_t)j_next;

                bool next_use_jmp2 = (l1s2[k] != 0);
                uint256_t next_Jx;
                if (next_use_jmp2)
                    next_Jx = d_jmp2_points[j_next].x;
                else
                    next_Jx = s_jump[j_next].x;

                uint256_t next_dx = field_sub(next_Jx, x_new);
                bool next_valid = !device_uint256_is_zero(next_dx);
                if (!next_valid) next_dx = {1, 0, 0, 0};

                jinfo[k] = (uint16_t)((j_next & 0x1FF)
                           | (next_valid ? 0x200 : 0)
                           | (next_use_jmp2 ? 0x2000 : 0));

                if (k == g_beg) {
                    next_acc = next_dx;
                } else {
                    // Store partial product BEFORE multiply (at neighbor index)
                    // Reads from partial_acc happen at (k + g_inc), writes at (k - g_inc).
                    // These never collide because reads stay ahead of writes.
                    partial_acc[k - g_inc] = next_acc;
                    next_acc = field_mul_ptx(next_acc, next_dx);
                }
            }

            d_jumps_log[(base + k) * steps_per_cycle + step] = log_entry;

            k += g_inc;
        }

        if (build_next) {
            acc = next_acc;

            // Flip direction for next step
            if (g_inc < 0) {
                g_beg = 0; g_end = K; g_inc = 1;
            } else {
                g_beg = K - 1; g_end = -1; g_inc = -1;
            }
        }
    }

    // ========================================================================
    // Writeback: local -> global (one-time cost)
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        d_kangaroos[base + k].current_point.x = Lx[k];
        d_kangaroos[base + k].current_point.y = Ly[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        d_kangaroos[base + k].prev_jump = kprev_arr[k];
        d_L1S2[base + k] = l1s2[k];
    }
}

// Explicit template instantiations for kernelA_local
template __global__ void kernelA_local<32>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*, int, int);
template __global__ void kernelA_local<64>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*, int, int);

// ================================================================================================================
// Host-side dispatcher for kernelA_local (selects template by K)
// ================================================================================================================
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
    int            steps_per_cycle)
{
    #define LAUNCH_KA_LOCAL(K) \
        kernelA_local<K><<<grid, block>>>( \
            d_kangaroos, d_jumps_log, d_dp_staging, d_dp_kang_count, \
            d_jmp2_points, d_L1S2, \
            total_kangaroos, steps_per_cycle)

    switch (kangaroos_per_thread) {
        case 32: LAUNCH_KA_LOCAL(32); break;
        case 64: LAUNCH_KA_LOCAL(64); break;
        default:
            printf("[ERROR] Unsupported K=%d for kernelA_local (supported: 32, 64)\n",
                   kangaroos_per_thread);
            LAUNCH_KA_LOCAL(64);
            break;
    }

    #undef LAUNCH_KA_LOCAL
}


// ================================================================================================================
// kernelA_regwave: Register-wave walk kernel â€” 1 kangaroo per thread, warp-level batch inversion
//
// Each warp of 32 threads cooperatively inverts 32 dx values using ONE field_inv call
// via parallel prefix/suffix products over __shfl_sync.
// Positions live entirely in registers (~16 regs for x,y) â†’ 0 local memory.
// Target: launch_bounds(256, 2) â†’ 2 blocks/SM â†’ 66% occupancy (vs 33% for K=8).
// ================================================================================================================
#ifndef DISABLE_L1S2_AB_TEST
#define DISABLE_L1S2_AB_TEST 0  // Enable L1S2 loop detection
#endif

__global__ __launch_bounds__(256, 2)
void kernelA_regwave(
    Kangaroo* __restrict__ d_kangaroos,
    uint16_t*  d_jumps_log,
    uint256_t* d_dp_staging,
    uint8_t*   d_dp_kang_count,
    const Point_Device_Affine* __restrict__ d_jmp2_points,
    uint8_t*   d_L1S2,
    int        total_kangaroos,
    int        steps_per_cycle)
{
    // Load jump table into shared memory (avoids constant memory serialization)
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x)
        s_jump[i] = c_jump_table[i];
    __syncthreads();

    const int kang_id = blockIdx.x * blockDim.x + threadIdx.x;
    const bool active = (kang_id < total_kangaroos);
    const int lane = threadIdx.x & 31;
    const uint64_t dp_mask = c_dp_modulus - 1ULL;
    const uint32_t FULL_MASK = 0xFFFFFFFF;
    const uint256_t ONE = {{1, 0, 0, 0}};

    // Load kangaroo state into REGISTERS
    uint256_t pos_x, pos_y;
    uint16_t prev_j = 0xFFFF;
#if !DISABLE_L1S2_AB_TEST
    uint8_t l1s2_state = 0;
#endif

    if (active) {
        const Kangaroo& kang = d_kangaroos[kang_id];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            pos_x = kang.current_point.x;
            pos_y = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            pos_x = aff.x;
            pos_y = aff.y;
        }
        prev_j = kang.prev_jump;
#if !DISABLE_L1S2_AB_TEST
        l1s2_state = d_L1S2[kang_id];
#endif
    } else {
        pos_x = ONE;
        pos_y = ONE;  // dummy for inactive threads â€” dx=ONE won't affect warp product
    }

    // Main walk loop
    for (int step = 0; step < steps_per_cycle; ++step) {

        // --- Phase 1: Compute jump index and dx ---
        uint32_t j = 0;
        uint256_t Jx, dx;
        bool valid = false;
#if !DISABLE_L1S2_AB_TEST
        bool use_jmp2 = false;
#endif

        if (active) {
            uint64_t h = pos_x.limbs[0] ^ pos_x.limbs[1]
                       ^ pos_x.limbs[2] ^ pos_x.limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            j = (uint32_t)(h & jts_mask);
            if (j == prev_j) j = (j + 1) & jts_mask;

#if !DISABLE_L1S2_AB_TEST
            use_jmp2 = (l1s2_state != 0);
            Jx = use_jmp2 ? d_jmp2_points[j].x : s_jump[j].x;
#else
            Jx = s_jump[j].x;
#endif
            dx = field_sub(Jx, pos_x);
            valid = !device_uint256_is_zero(dx);
            if (!valid) dx = ONE;  // identity: doesn't corrupt warp product
        } else {
            dx = ONE;
        }

        // --- Phase 2: Warp prefix product (inclusive) ---
        // After 5 rounds: prefix[lane] = dx_0 * dx_1 * ... * dx_lane
        uint256_t prefix = dx;
        #pragma unroll
        for (int delta = 1; delta < 32; delta <<= 1) {
            uint256_t temp = shfl_up_sync_uint256(FULL_MASK, prefix, delta);
            if (lane >= (int)delta)
                prefix = field_mul_ptx(temp, prefix);
        }

        // --- Warp suffix product (inclusive) ---
        // After 5 rounds: suffix[lane] = dx_lane * dx_{lane+1} * ... * dx_31
        uint256_t suffix = dx;
        #pragma unroll
        for (int delta = 1; delta < 32; delta <<= 1) {
            uint256_t temp = shfl_down_sync_uint256(FULL_MASK, suffix, delta);
            if (lane + (int)delta < 32)
                suffix = field_mul_ptx(suffix, temp);
        }

        // --- Lane 31 does field_inv, broadcast to all ---
        uint256_t total_inv;
        if (lane == 31)
            total_inv = field_inv(prefix);  // prefix[31] = product of all dx
        total_inv = shfl_sync_uint256(FULL_MASK, total_inv, 31);

        // --- Extract individual inverse ---
        // inv_dx[lane] = prefix_excl * total_inv * suffix_excl = 1/dx[lane]
        // NOTE: ALL lanes must participate in shfl_sync â€” do NOT put inside ternary
        uint256_t prefix_shifted = shfl_up_sync_uint256(FULL_MASK, prefix, 1);
        uint256_t prefix_excl = (lane > 0) ? prefix_shifted : ONE;
        uint256_t suffix_shifted = shfl_down_sync_uint256(FULL_MASK, suffix, 1);
        uint256_t suffix_excl = (lane < 31) ? suffix_shifted : ONE;
        uint256_t inv_dx = field_mul_ptx(field_mul_ptx(prefix_excl, total_inv), suffix_excl);

        // --- Phase 3: EC addition + negation map + DP + log ---
        uint16_t log_entry = 0;

        if (active && valid) {
            uint256_t Jy;
#if !DISABLE_L1S2_AB_TEST
            if (use_jmp2) {
                Jy = d_jmp2_points[j].y;
                l1s2_state = 0;
                log_entry = (uint16_t)((j & 0x1FF) | 0x2000);
            } else {
                Jy = s_jump[j].y;
                log_entry = (uint16_t)(j & 0x1FF);
            }
#else
            Jy = s_jump[j].y;
            log_entry = (uint16_t)(j & 0x1FF);
#endif

            uint256_t dy  = field_sub(Jy, pos_y);
            uint256_t lam = field_mul_ptx(dy, inv_dx);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), pos_x), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(pos_x, x_new)), pos_y);

            // NEGATION MAP: controlled by DISABLE_NEGMAP_AB_TEST (defined at file top)
            #if !DISABLE_NEGMAP_AB_TEST
            uint32_t negate = (y_new.limbs[0] & 1);
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);
            }
            #else
            uint32_t negate = 0;
            #endif

            // 2-cycle escape (extremely rare doubling collision)
            if (device_uint256_equals(x_new, pos_x)) {
                j = (j + 1) & jts_mask;
                uint256_t Jx2 = s_jump[j].x;
                uint256_t Jy2 = s_jump[j].y;
                uint256_t dx2 = field_sub(Jx2, pos_x);
                if (!device_uint256_is_zero(dx2)) {
                    uint256_t inv2 = field_inv(dx2);
                    uint256_t dy2 = field_sub(Jy2, pos_y);
                    uint256_t lam2 = field_mul_ptx(dy2, inv2);
                    x_new = field_sub(field_sub(field_sqr(lam2), pos_x), Jx2);
                    y_new = field_sub(
                        field_mul_ptx(lam2, field_sub(pos_x, x_new)), pos_y);
                    #if !DISABLE_NEGMAP_AB_TEST
                    negate = (y_new.limbs[0] & 1);
                    if (negate) {
                        uint256_t zero = {0, 0, 0, 0};
                        y_new = field_sub(zero, y_new);
                    }
                    #endif
                }
                log_entry = (uint16_t)(j & 0x1FF);
            }

            log_entry |= (uint16_t)((negate & 1) << 9);

            // L1S2 prediction: if next step would hash to same j, flag for jmp2
#if !DISABLE_L1S2_AB_TEST
            if (!use_jmp2) {
                uint64_t h_next = x_new.limbs[0] ^ x_new.limbs[1]
                                ^ x_new.limbs[2] ^ x_new.limbs[3];
                h_next ^= h_next >> 30; h_next *= 0xbf58476d1ce4e5b9ULL;
                h_next ^= h_next >> 27; h_next *= 0x94d049bb133111ebULL;
                h_next ^= h_next >> 31;
                uint32_t j_next = (uint32_t)(h_next & jts_mask);
                if (j_next == j)
                    l1s2_state = 1;
            }
#endif

            // DP check
            if ((x_new.limbs[0] & dp_mask) == 0ULL) {
                int dp_idx = d_dp_kang_count[kang_id];
                if (dp_idx < GPUContext::MAX_DP_PER_KANG) {
                    d_dp_staging[kang_id * GPUContext::MAX_DP_PER_KANG + dp_idx] = x_new;
                    d_dp_kang_count[kang_id] = (uint8_t)(dp_idx + 1);
                    log_entry |= 0x8000;
                }
            }

            pos_x = x_new;
            pos_y = y_new;
            prev_j = (uint16_t)(log_entry & 0x1FF);
        }

        if (active)
            d_jumps_log[kang_id * steps_per_cycle + step] = log_entry;
    }

    // Writeback kangaroo state
    if (active) {
        d_kangaroos[kang_id].current_point.x = pos_x;
        d_kangaroos[kang_id].current_point.y = pos_y;
        d_kangaroos[kang_id].current_point.z = {1, 0, 0, 0};
        d_kangaroos[kang_id].current_point.is_infinity = 0;
        d_kangaroos[kang_id].prev_jump = prev_j;
#if !DISABLE_L1S2_AB_TEST
        d_L1S2[kang_id] = l1s2_state;
#endif
    }
}


// ================================================================================================================
// kernelA_rcstyle_core: Template core for unified kernel â€” merged batch inversion
//                       + inline distance tracking + DP/hash/GLV.
//
// K=8:  Lx[8]/Ly[8] fit in registers (~128 regs), rest in tiny local (~400 B) â†’ L1-cached.
//       launch_bounds(256,1) â†’ 255 regs max, 8 warps/SM. Eliminates d_jumps_log overhead.
// K=64: All arrays in local memory (~8 KB/thread) â†’ L2-backed.
//       launch_bounds(512,1) â†’ 128 regs max, 16 warps/SM.
//
// Both use merged build/extract Montgomery inversion with alternating direction.
// Jump distances from constant memory (1 access/kangaroo/step).
// ================================================================================================================

template<int K>
__device__ __forceinline__
void kernelA_rcstyle_core(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    // ========================================================================
    // Load jump table + distances into shared memory (avoids constant memory serialization)
    // ========================================================================
    // Jump points + compact distances in shared memory.
    // Distances stored as 128-bit (lo, hi) instead of uint256_t â€” saves 8KB per block.
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    __shared__ uint64_t            s_jdist_lo[MAX_JUMP_TABLE_SIZE];
    __shared__ uint64_t            s_jdist_hi[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jump[i]     = c_jump_table[i];
        s_jdist_lo[i] = c_jump_distances[i].limbs[0];
        s_jdist_hi[i] = c_jump_distances[i].limbs[1];
    }
    __syncthreads();

    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;
    const uint64_t dp_mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // LOCAL MEMORY ARRAYS â€” split into EC-walk vs distance groups
    // Group 1: EC walk (hot loop) â€” compiler keeps Lx/Ly in registers for small K
    // ========================================================================
    uint256_t Lx[K], Ly[K];          // kangaroo affine coordinates
    uint256_t partial_acc[K];         // Montgomery partial products (reused both directions)
    uint16_t  jinfo[K];             // bits 0-8 = jump_idx, bit 9 = valid
    uint16_t  kprev_arr[K];         // 2-cycle prevention
#if NEGMAP_COUNTERS
    unsigned long long c_kprev = 0, c_fix = 0, c_steps = 0;
#endif

    // ========================================================================
    // Group 2: Distance tracking (separate loop after EC walk)
    // ========================================================================
#if !RCSTYLE_WALK_ONLY_BENCH
    uint64_t  Ldist[K][3];           // 192-bit signed distances
    uint8_t   Linv[K];              // inv_flag per kangaroo
    uint8_t   Lwild[K];             // is_wild per kangaroo (bits 0-1 = type)
#endif

    // ========================================================================
    // Load all kangaroo state from global -> local (one-time cost)
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            Lx[k] = kang.current_point.x;
            Ly[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            Lx[k] = aff.x;
            Ly[k] = aff.y;
        }
#if !RCSTYLE_WALK_ONLY_BENCH
        Ldist[k][0] = kang.distance.limbs[0];
        Ldist[k][1] = kang.distance.limbs[1];
        Ldist[k][2] = kang.distance.limbs[2];
        Linv[k]  = kang.inv_flag;
        Lwild[k] = (uint8_t)(kang.is_wild & 0x03);
#endif
        kprev_arr[k] = (uint16_t)kang.prev_jump;
    }

    // ========================================================================
    // INITIAL PREPARATION: build first Montgomery chain forward (0â†’K-1)
    // ========================================================================
    uint256_t acc;

    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        uint256_t kx = Lx[k];

        uint64_t h = kx.limbs[0] ^ kx.limbs[1] ^ kx.limbs[2] ^ kx.limbs[3];
        h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27; h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        uint32_t j = (uint32_t)(h & jts_mask);

#if !NEGMAP_DET_ESCAPE
        // History-dependent: two kangaroos on the same point with different
        // previous jumps pick different jumps and never merge. See NEGMAP_DET_ESCAPE.
        if (j == kprev_arr[k]) {
            j = (j + 1) & jts_mask;
#if NEGMAP_COUNTERS
            c_kprev++;
#endif
        }
#endif
        kprev_arr[k] = (uint16_t)j;

        uint256_t Jx = s_jump[j].x;
        uint256_t dx = field_sub(Jx, kx);
        bool valid = !device_uint256_is_zero(dx);
        if (!valid) dx = {1, 0, 0, 0};

        jinfo[k] = (uint16_t)((j & 0x1FF) | (valid ? 0x200 : 0));

        if (k == 0) {
            acc = dx;
        } else {
            partial_acc[k - 1] = acc;
            acc = field_mul_i(acc, dx);
        }
    }

    // ========================================================================
    // MAIN LOOP: merged backward+forward with alternating direction
    // + inline distance tracking, DP check, hash insert, GLV
    // ========================================================================
    int g_beg = K - 1, g_end = -1, g_inc = -1;  // first extraction: backward

    for (int step = 0; step < max_steps; ++step) {

        // Early exit if collision already found
        if (*d_collision_found) goto writeback_rc;

        uint256_t inv = field_inv(acc);
        uint256_t next_acc;
        const bool build_next = (step < max_steps - 1);

        // ================================================================
        // PHASE 1: EC WALK â€” extract inverse, add point, build next chain
        // (No distance arrays accessed â€” compiler can optimize registers)
        // ================================================================
        int k = g_beg;
        #pragma unroll 1
        while (k != g_end) {
            uint32_t j = jinfo[k] & 0x1FF;
            bool valid = (jinfo[k] & 0x200) != 0;

            // Load current kangaroo position
            uint256_t kx = Lx[k];
            uint256_t ky = Ly[k];

            // Recompute dx
            uint256_t Jx_orig = s_jump[j].x;
            uint256_t dx = field_sub(Jx_orig, kx);
            if (!valid) dx = {1, 0, 0, 0};

            // === EXTRACT individual inverse from Montgomery chain ===
            bool is_last = ((k + g_inc) == g_end);
            uint256_t inv_dxk;
            if (!is_last) {
                inv_dxk = field_mul_i(inv, partial_acc[k + g_inc]);
                inv = field_mul_i(inv, dx);
            } else {
                inv_dxk = inv;
            }

            // === EC ADDITION + negation map ===
            uint256_t x_new = kx, y_new = ky;

            if (valid) {
                uint256_t Jy = s_jump[j].y;
                uint256_t dy = field_sub(Jy, ky);
                uint256_t lam = field_mul_i(dy, inv_dxk);
                x_new = field_sub(field_sub(field_sqr_ptx(lam), kx), Jx_orig);
                y_new = field_sub(
                    field_mul_i(lam, field_sub(kx, x_new)), ky);

                #if !DISABLE_NEGMAP_AB_TEST
                uint32_t neg = (y_new.limbs[0] & 1);
                if (neg) {
                    uint256_t zero = {{0, 0, 0, 0}};
                    y_new = field_sub(zero, y_new);
                }
                #endif

                // 2-cycle escape.
#if NEGMAP_COUNTERS
                c_steps++;
#endif
                if (__builtin_expect(device_uint256_equals(x_new, kx), 0)) {
#if NEGMAP_COUNTERS
                    c_fix++;
#endif
#if NEGMAP_DET_ESCAPE
                    // Deterministic from the point: j comes from h(x), so j+1 does
                    // too. Two kangaroos that meet here escape the same way, which
                    // is what keeps the paths merging. Rare enough to afford its
                    // own field_inv. Ported from the BATCH_K kernel (~line 610),
                    // which had it right and is not the kernel that runs.
                    uint32_t j2  = (j + 1) & jts_mask;
                    uint256_t Jx2 = s_jump[j2].x;
                    uint256_t dx2 = field_sub(Jx2, kx);
                    if (!device_uint256_is_zero(dx2)) {
                        uint256_t inv2 = field_inv(dx2);
                        uint256_t Jy2  = s_jump[j2].y;
                        uint256_t dy2  = field_sub(Jy2, ky);
                        uint256_t lam2 = field_mul_i(dy2, inv2);
                        x_new = field_sub(field_sub(field_sqr_ptx(lam2), kx), Jx2);
                        y_new = field_sub(field_mul_i(lam2, field_sub(kx, x_new)), ky);
                        uint32_t neg2 = 0;
                        #if !DISABLE_NEGMAP_AB_TEST
                        neg2 = (y_new.limbs[0] & 1);
                        if (neg2) { uint256_t z = {{0, 0, 0, 0}}; y_new = field_sub(z, y_new); }
                        #endif
#if !RCSTYLE_WALK_ONLY_BENCH
                        if (Linv[k] == 0)
                            dist192_add_128(Ldist[k], s_jdist_lo[j2], s_jdist_hi[j2]);
                        else
                            dist192_sub_128(Ldist[k], s_jdist_lo[j2], s_jdist_hi[j2]);
                        #if !DISABLE_NEGMAP_AB_TEST
                        Linv[k] ^= (neg2 & 1);
                        #endif
#endif
                    } else {
                        x_new = kx;
                        y_new = ky;
                    }
#else
                    // skip the step; kprev_arr breaks the cycle next iteration
                    x_new = kx;
                    y_new = ky;
#endif
                } else {
#if !RCSTYLE_WALK_ONLY_BENCH
                // === INLINE DISTANCE UPDATE (compact 128-bit from shared) ===
                if (Linv[k] == 0)
                    dist192_add_128(Ldist[k], s_jdist_lo[j], s_jdist_hi[j]);
                else
                    dist192_sub_128(Ldist[k], s_jdist_lo[j], s_jdist_hi[j]);

                #if !DISABLE_NEGMAP_AB_TEST
                Linv[k] ^= (neg & 1);
                #endif
#endif
                } // else (not 2-cycle)
            }

            // Update local state
            Lx[k] = x_new;
            Ly[k] = y_new;
            kprev_arr[k] = (uint16_t)(j & 0x1FF);

#if !RCSTYLE_WALK_ONLY_BENCH
            // === DP CHECK (rare: ~1/DP_MODULUS hops) ===
            if ((x_new.limbs[0] & dp_mask) == 0ULL) {
                uint256_t dp_dist = dist192_to_mod_n(Ldist[k], c_n);
                int32_t packed_wild = (Lwild[k] & 0x03) | ((Linv[k] & 1) << 2) | ((base + k) << 3);

                if (d_dp_export != nullptr) {
                    int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                    if (pos >= 0) {
                        dp_export_fill(d_dp_export[pos], x_new, dp_dist, packed_wild, gpu_id);
                    }
                }

                int hit = 0;
                if (!c_use_cpu_hash_only) {
                    Point_Device_Affine dp_point;
                    dp_point.x = x_new;
                    dp_point.y = y_new;
                    hit = industrial_hash_table_insert(
                        d_hash_table, &dp_point, &dp_dist, packed_wild,
                        d_solution, d_collision_found);
                }
                if (hit) goto writeback_rc;

                if (!c_use_cpu_hash_only) {
                    uint256_t glv_x1 = field_mul_i(x_new, d_GLV_BETA);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x1,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 1);
                    if (hit) goto writeback_rc;

                    uint256_t glv_x2 = field_mul_i(x_new, d_GLV_BETA2);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x2,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 2);
                    if (hit) goto writeback_rc;
                }
            }
#endif

            // === BUILD NEXT CHAIN (merged with extraction, skip on last step) ===
            if (build_next) {
                uint64_t hh = x_new.limbs[0] ^ x_new.limbs[1]
                            ^ x_new.limbs[2] ^ x_new.limbs[3];
                hh ^= hh >> 30; hh *= 0xbf58476d1ce4e5b9ULL;
                hh ^= hh >> 27; hh *= 0x94d049bb133111ebULL;
                hh ^= hh >> 31;
                uint32_t j_next = (uint32_t)(hh & jts_mask);

#if !NEGMAP_DET_ESCAPE
                if (j_next == kprev_arr[k]) {
                    j_next = (j_next + 1) & jts_mask;
#if NEGMAP_COUNTERS
                    c_kprev++;
#endif
                }
#endif
                kprev_arr[k] = (uint16_t)j_next;

                uint256_t next_Jx = s_jump[j_next].x;
                uint256_t next_dx = field_sub(next_Jx, x_new);
                bool next_valid = !device_uint256_is_zero(next_dx);
                if (!next_valid) next_dx = {1, 0, 0, 0};

                jinfo[k] = (uint16_t)((j_next & 0x1FF) | (next_valid ? 0x200 : 0));

                if (k == g_beg) {
                    next_acc = next_dx;
                } else {
                    partial_acc[k - g_inc] = next_acc;
                    next_acc = field_mul_i(next_acc, next_dx);
                }
            }

            k += g_inc;
        }

        if (build_next) {
            acc = next_acc;

            // Flip direction for next step
            if (g_inc < 0) {
                g_beg = 0; g_end = K; g_inc = 1;
            } else {
                g_beg = K - 1; g_end = -1; g_inc = -1;
            }
        }
    }

writeback_rc:
#if NEGMAP_COUNTERS
    atomicAdd(&g_nm_kprev, c_kprev);
    atomicAdd(&g_nm_fix,   c_fix);
    atomicAdd(&g_nm_steps, c_steps);
#endif
    // ========================================================================
    // Writeback: local -> global (one-time cost)
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        d_kangaroos[base + k].current_point.x = Lx[k];
        d_kangaroos[base + k].current_point.y = Ly[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
#if !RCSTYLE_WALK_ONLY_BENCH
        uint256_t dist_out;
        dist_out.limbs[0] = Ldist[k][0];
        dist_out.limbs[1] = Ldist[k][1];
        dist_out.limbs[2] = Ldist[k][2];
        dist_out.limbs[3] = 0;
        d_kangaroos[base + k].distance  = dist_out;
        d_kangaroos[base + k].inv_flag  = Linv[k];
#endif
        d_kangaroos[base + k].prev_jump = kprev_arr[k];
    }
    return;
}

// K=64 wrapper: 512 threads, 128 regs max, launch with MANY small blocks for occupancy
__global__ __launch_bounds__(512, 1)
void kernelA_rcstyle(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<64>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// K=8 wrapper: 256 threads, 2 blocks/SM target â€” forces â‰¤128 regs for better occupancy
__global__ __launch_bounds__(256, 2)
void kernelA_rcstyle8(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<8>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// K=12 wrapper: 256 threads, 2 blocks/SM
__global__ __launch_bounds__(256, 2)
void kernelA_rcstyle12(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<12>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// K=16 wrapper: 256 threads, 2 blocks/SM.
// NB: (256,3) e' stato provato il 29/08 [EXPERIMENT #3] e NON linka: con -rdc=true il tetto
//     di 80 reg non copre glv_hash_table_lookup (100) ne' industrial_hash_table_insert (92).
//     E non darebbe occupancy comunque: la shared (40960 B) ammette solo 2 blocchi/SM.
__global__ __launch_bounds__(256, 2)
void kernelA_rcstyle16(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<16>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// K=24 wrapper: 256 threads, 1 block/SM
__global__ __launch_bounds__(256, 1)
void kernelA_rcstyle24(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<24>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// K=32 wrapper: 256 threads, 1 block/SM
__global__ __launch_bounds__(256, 1)
void kernelA_rcstyle32(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    kernelA_rcstyle_core<32>(d_kangaroos, d_collision_found, d_solution,
        d_hash_table, total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// ================================================================================================================
// kernel_aos_to_soa: copy kangaroo positions from AoS d_kangaroos[] to SoA d_pos_x[], d_pos_y[]
// One thread per kangaroo. Uses interleaved indexing for warp coalescing.
// Called once at init and after KernelC modifies positions.
// ================================================================================================================
template<int K>
__global__ void kernel_aos_to_soa(
    const Kangaroo* __restrict__ d_kangaroos,
    uint256_t* __restrict__ d_pos_x,
    uint256_t* __restrict__ d_pos_y,
    int total_kangaroos)
{
    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= total_kangaroos) return;
    const int stride = total_kangaroos / K;
    int k_local = tid % K;
    int t_idx   = tid / K;
    int soa_idx = k_local * stride + t_idx;

    const auto& pt = d_kangaroos[tid].current_point;
    const uint256_t& z = pt.z;
    if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
        d_pos_x[soa_idx] = pt.x;
        d_pos_y[soa_idx] = pt.y;
    } else {
        Point_Device_Affine aff = device_jacobian_to_affine(pt);
        d_pos_x[soa_idx] = aff.x;
        d_pos_y[soa_idx] = aff.y;
    }
}

// Explicit template instantiations for kernel_aos_to_soa
template __global__ void kernel_aos_to_soa<32>(const Kangaroo*, uint256_t*, uint256_t*, int);
template __global__ void kernel_aos_to_soa<64>(const Kangaroo*, uint256_t*, uint256_t*, int);


// ================================================================================================================
// kernelA_soa: SoA position layout walk kernel for K>=32
// Identical to kernelA_local except kangaroo positions live in global SoA buffers
// (d_pos_x[], d_pos_y[]) with interleaved thread indexing for perfect warp coalescing,
// instead of per-thread local memory arrays Lx[K], Ly[K].
// ================================================================================================================
template<int K>
__global__ __launch_bounds__(256, 2)
void kernelA_soa(
    Kangaroo* __restrict__ d_kangaroos,
    uint16_t*  d_jumps_log,
    uint256_t* d_dp_staging,
    uint8_t*   d_dp_kang_count,
    const Point_Device_Affine* __restrict__ d_jmp2_points,
    uint8_t*   d_L1S2,
    uint256_t* __restrict__ d_pos_x,
    uint256_t* __restrict__ d_pos_y,
    int        total_kangaroos,
    int        steps_per_cycle)
{
    // ========================================================================
    // Load jump table into shared memory (avoids constant memory serialization)
    // ========================================================================
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;  // jts is always power-of-2
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x)
        s_jump[i] = c_jump_table[i];
    __syncthreads();

    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;
    const int stride = total_threads;  // = total_kangaroos / K
    const uint64_t mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // LOCAL MEMORY ARRAYS (small â€” fits in L1 cache)
    // Positions are in SoA global memory, NOT here.
    // ========================================================================
    uint256_t partial_acc[K];         // Montgomery partial products (reused both directions)
    uint16_t  jinfo[K];              // bits 0-8 = jump_idx, bit 9 = valid, bit 13 = use_jmp2
    uint16_t  kprev_arr[K];          // 2-cycle prevention
    uint8_t   l1s2[K];              // L1S2 loop detection state

    // ========================================================================
    // Load kprev and l1s2 from global (one-time cost)
    // Positions already in SoA buffers â€” no load needed
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        kprev_arr[k] = (uint16_t)d_kangaroos[base + k].prev_jump;
        l1s2[k] = d_L1S2[base + k];
    }

    // ========================================================================
    // INITIAL PREPARATION: build first Montgomery chain forward (0â†’K-1)
    // ========================================================================
    uint256_t acc;

    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        uint256_t kx = d_pos_x[k * stride + idx];

        uint64_t h = kx.limbs[0] ^ kx.limbs[1] ^ kx.limbs[2] ^ kx.limbs[3];
        h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27; h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        uint32_t j = (uint32_t)(h & jts_mask);

        if (j == kprev_arr[k]) j = (j + 1) & jts_mask;
        kprev_arr[k] = (uint16_t)j;

        bool use_jmp2 = (l1s2[k] != 0);
        uint256_t Jx;
        if (use_jmp2)
            Jx = d_jmp2_points[j].x;
        else
            Jx = s_jump[j].x;

        uint256_t dx = field_sub(Jx, kx);
        bool valid = !device_uint256_is_zero(dx);
        if (!valid) dx = {1, 0, 0, 0};

        jinfo[k] = (uint16_t)((j & 0x1FF) | (valid ? 0x200 : 0) | (use_jmp2 ? 0x2000 : 0));

        if (k == 0) {
            acc = dx;
        } else {
            partial_acc[k - 1] = acc;
            acc = field_mul_ptx(acc, dx);
        }
    }

    // ========================================================================
    // MAIN LOOP: merged backward+forward with alternating direction
    // ========================================================================
    int g_beg = K - 1, g_end = -1, g_inc = -1;  // first extraction: backward

    for (int step = 0; step < steps_per_cycle; ++step) {

        uint256_t inv = field_inv(acc);
        uint256_t next_acc;
        const bool build_next = (step < steps_per_cycle - 1);

        int k = g_beg;
        #pragma unroll 1
        while (k != g_end) {
            uint32_t j = jinfo[k] & 0x1FF;
            bool valid = (jinfo[k] & 0x200) != 0;
            bool use_jmp2 = (jinfo[k] & 0x2000) != 0;

            // Load current kangaroo position from SoA
            const int soa_k = k * stride + idx;
            uint256_t kx = d_pos_x[soa_k];
            uint256_t ky = d_pos_y[soa_k];

            // Recompute dx (same as chain-build phase used)
            uint256_t Jx_orig;
            if (use_jmp2) Jx_orig = d_jmp2_points[j].x;
            else          Jx_orig = s_jump[j].x;
            uint256_t dx = field_sub(Jx_orig, kx);
            if (!valid) dx = {1, 0, 0, 0};

            // === EXTRACT individual inverse from Montgomery chain ===
            bool is_last = ((k + g_inc) == g_end);
            uint256_t inv_dxk;
            if (!is_last) {
                inv_dxk = field_mul_ptx(inv, partial_acc[k + g_inc]);
                inv = field_mul_ptx(inv, dx);
            } else {
                inv_dxk = inv;
            }

            // === EC ADDITION + negation map ===
            uint16_t log_entry = (uint16_t)(j & 0x1FF);
            uint256_t x_new = kx, y_new = ky;
            uint32_t negate = 0;

            if (valid) {
                uint256_t Jy;
                if (use_jmp2) {
                    Jy = d_jmp2_points[j].y;
                    l1s2[k] = 0;
                    log_entry |= 0x2000;
                } else {
                    Jy = s_jump[j].y;
                }

                uint256_t dy = field_sub(Jy, ky);
                uint256_t lam = field_mul_ptx(dy, inv_dxk);
                x_new = field_sub(field_sub(field_sqr(lam), kx), Jx_orig);
                y_new = field_sub(
                    field_mul_ptx(lam, field_sub(kx, x_new)), ky);

                #if !DISABLE_NEGMAP_AB_TEST
                negate = (y_new.limbs[0] & 1);
                if (negate) {
                    uint256_t zero = {{0, 0, 0, 0}};
                    y_new = field_sub(zero, y_new);
                }
                #endif

                // 2-cycle escape (extremely rare)
                if (device_uint256_equals(x_new, kx)) {
                    j = (j + 1) & jts_mask;
                    uint256_t Jx2 = s_jump[j].x;
                    uint256_t Jy2 = s_jump[j].y;
                    uint256_t dx2 = field_sub(Jx2, kx);
                    if (!device_uint256_is_zero(dx2)) {
                        uint256_t inv2 = field_inv(dx2);
                        uint256_t dy2 = field_sub(Jy2, ky);
                        uint256_t lam2 = field_mul_ptx(dy2, inv2);
                        x_new = field_sub(field_sub(field_sqr(lam2), kx), Jx2);
                        y_new = field_sub(
                            field_mul_ptx(lam2, field_sub(kx, x_new)), ky);
                        #if !DISABLE_NEGMAP_AB_TEST
                        negate = (y_new.limbs[0] & 1);
                        if (negate) {
                            uint256_t zero = {0, 0, 0, 0};
                            y_new = field_sub(zero, y_new);
                        }
                        #endif
                    }
                    log_entry = (uint16_t)(j & 0x1FF);
                }

                log_entry |= (uint16_t)((negate & 1) << 9);

                // L1S2 prediction
                if (!use_jmp2) {
                    uint64_t h_pred = x_new.limbs[0] ^ x_new.limbs[1]
                                    ^ x_new.limbs[2] ^ x_new.limbs[3];
                    h_pred ^= h_pred >> 30; h_pred *= 0xbf58476d1ce4e5b9ULL;
                    h_pred ^= h_pred >> 27; h_pred *= 0x94d049bb133111ebULL;
                    h_pred ^= h_pred >> 31;
                    uint32_t j_pred = (uint32_t)(h_pred & jts_mask);
                    if (j_pred == j) {
                        l1s2[k] = 1;
                    }
                }

                // DP check
                if ((x_new.limbs[0] & mask) == 0ULL) {
                    int kang_id = base + k;
                    int dp_idx = d_dp_kang_count[kang_id];
                    if (dp_idx < GPUContext::MAX_DP_PER_KANG) {
                        d_dp_staging[kang_id * GPUContext::MAX_DP_PER_KANG + dp_idx] = x_new;
                        d_dp_kang_count[kang_id] = (uint8_t)(dp_idx + 1);
                        log_entry |= 0x8000;
                    }
                }
            }

            // Update SoA state
            d_pos_x[soa_k] = x_new;
            d_pos_y[soa_k] = y_new;

            // Record current step's jump for kprev
            kprev_arr[k] = (uint16_t)(log_entry & 0x1FF);

            // === BUILD NEXT CHAIN (merged with extraction, skip on last step) ===
            if (build_next) {
                uint64_t hh = x_new.limbs[0] ^ x_new.limbs[1]
                            ^ x_new.limbs[2] ^ x_new.limbs[3];
                hh ^= hh >> 30; hh *= 0xbf58476d1ce4e5b9ULL;
                hh ^= hh >> 27; hh *= 0x94d049bb133111ebULL;
                hh ^= hh >> 31;
                uint32_t j_next = (uint32_t)(hh & jts_mask);

                if (j_next == kprev_arr[k]) j_next = (j_next + 1) & jts_mask;
                kprev_arr[k] = (uint16_t)j_next;

                bool next_use_jmp2 = (l1s2[k] != 0);
                uint256_t next_Jx;
                if (next_use_jmp2)
                    next_Jx = d_jmp2_points[j_next].x;
                else
                    next_Jx = s_jump[j_next].x;

                uint256_t next_dx = field_sub(next_Jx, x_new);
                bool next_valid = !device_uint256_is_zero(next_dx);
                if (!next_valid) next_dx = {1, 0, 0, 0};

                jinfo[k] = (uint16_t)((j_next & 0x1FF)
                           | (next_valid ? 0x200 : 0)
                           | (next_use_jmp2 ? 0x2000 : 0));

                if (k == g_beg) {
                    next_acc = next_dx;
                } else {
                    partial_acc[k - g_inc] = next_acc;
                    next_acc = field_mul_ptx(next_acc, next_dx);
                }
            }

            d_jumps_log[(base + k) * steps_per_cycle + step] = log_entry;

            k += g_inc;
        }

        if (build_next) {
            acc = next_acc;

            // Flip direction for next step
            if (g_inc < 0) {
                g_beg = 0; g_end = K; g_inc = 1;
            } else {
                g_beg = K - 1; g_end = -1; g_inc = -1;
            }
        }
    }

    // ========================================================================
    // Writeback: SoA -> AoS (for KernelB/C compatibility)
    // SoA buffers are authoritative; write positions back to d_kangaroos
    // ========================================================================
    #pragma unroll 1
    for (int k = 0; k < K; k++) {
        int soa_k = k * stride + idx;
        d_kangaroos[base + k].current_point.x = d_pos_x[soa_k];
        d_kangaroos[base + k].current_point.y = d_pos_y[soa_k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        d_kangaroos[base + k].prev_jump = kprev_arr[k];
        d_L1S2[base + k] = l1s2[k];
    }
}

// Explicit template instantiations for kernelA_soa
template __global__ void kernelA_soa<8>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*,
    uint256_t*, uint256_t*, int, int);
template __global__ void kernelA_soa<16>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*,
    uint256_t*, uint256_t*, int, int);
template __global__ void kernelA_soa<24>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*,
    uint256_t*, uint256_t*, int, int);
template __global__ void kernelA_soa<32>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*,
    uint256_t*, uint256_t*, int, int);
template __global__ void kernelA_soa<64>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*,
    const Point_Device_Affine*, uint8_t*,
    uint256_t*, uint256_t*, int, int);

// ================================================================================================================
// Host-side dispatcher for kernelA_soa (selects template by K)
// ================================================================================================================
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
    int            steps_per_cycle)
{
    // Configure shared memory carve-out (once) for 2 blocks/SM with 32KB shared each
    static bool soa_configured = false;
    if (!soa_configured) {
        cudaFuncSetAttribute(kernelA_soa<8>,  cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_soa<16>, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_soa<24>, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_soa<32>, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_soa<64>, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        soa_configured = true;
    }

    #define LAUNCH_KA_SOA(K) \
        kernelA_soa<K><<<grid, block>>>( \
            d_kangaroos, d_jumps_log, d_dp_staging, d_dp_kang_count, \
            d_jmp2_points, d_L1S2, \
            d_pos_x, d_pos_y, \
            total_kangaroos, steps_per_cycle)

    switch (kangaroos_per_thread) {
        case 8:  LAUNCH_KA_SOA(8);  break;
        case 16: LAUNCH_KA_SOA(16); break;
        case 24: LAUNCH_KA_SOA(24); break;
        case 32: LAUNCH_KA_SOA(32); break;
        case 64: LAUNCH_KA_SOA(64); break;
        default:
            printf("[ERROR] Unsupported K=%d for kernelA_soa (supported: 8,16,24,32,64)\n",
                   kangaroos_per_thread);
            LAUNCH_KA_SOA(8);
            break;
    }

    #undef LAUNCH_KA_SOA
}


// ================================================================================================================
// Host-side dispatcher: launches the batch kernel with correct template parameter
// ================================================================================================================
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
    int            gpu_id)
{
    #define LAUNCH_BATCH(K) \
        launch_kangaroo_mega_kernel_batch<K><<<grid, block>>>( \
            d_kangaroos, d_collision_found, d_solution, d_hash_table, \
            total_kangaroos, max_hops_per_round, \
            d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id)

    #define LAUNCH_STREAMING(K) \
        launch_kangaroo_mega_kernel_batch_streaming<K><<<grid, block>>>( \
            d_kangaroos, d_collision_found, d_solution, d_hash_table, \
            total_kangaroos, max_hops_per_round, \
            d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id)

    // K<=8: unrolled batch (all K kangaroos in registers)
    // K>=16: streaming batch (local memory, 1 kangaroo in registers at a time)
    switch (kangaroos_per_thread) {
        case 1:  LAUNCH_BATCH(1);      break;
        case 2:  LAUNCH_BATCH(2);      break;
        case 4:  LAUNCH_BATCH(4);      break;
        case 8:  LAUNCH_BATCH(8);      break;
        case 16: LAUNCH_STREAMING(16); break;
        case 32: LAUNCH_STREAMING(32); break;
        case 64: LAUNCH_STREAMING(64); break;
        default: LAUNCH_BATCH(8);      break;
    }

    #undef LAUNCH_BATCH
    #undef LAUNCH_STREAMING
}

// ================================================================================================================
// [SPLIT KERNEL A] EC Walk Only â€” no distance tracking, no hash table, no GLV.
//
// Each thread handles K contiguous kangaroos. Performs Montgomery batch inversion
// to amortize field_inv across K additions per step. Writes jump indices to
// d_jumps_log for KernelB. When a DP is detected, stores x-coordinate to
// d_dp_staging for KernelB hash insert.
//
// Register savings vs mega kernel: removes kdist[K] (K*4 regs), device_mod_add,
// hash table operations, GLV lookups, d_collision_found polling.
// This enables K=16-24 without catastrophic spilling.
// ================================================================================================================
template<int K>
__global__ __launch_bounds__(256, 1)
void kernelA_walk_batch(
    Kangaroo* __restrict__ d_kangaroos,
    uint16_t*  d_jumps_log,
    uint256_t* d_dp_staging,
    uint8_t*   d_dp_kang_count,
    const Point_Device_Affine* __restrict__ d_jmp2_points,
    uint8_t*   d_L1S2,
    int        total_kangaroos,
    int        steps_per_cycle)
{
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;  // jts is always power-of-2
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jump[i] = c_jump_table[i];
    }
    __syncthreads();

    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;

    uint256_t kx[K], ky[K];
    uint32_t  kprev[K];
#define DISABLE_L1S2_AB_TEST 0  // Enable L1S2 loop detection
#if !DISABLE_L1S2_AB_TEST
    uint8_t   l1s2[K];   // L1S2 loop detection state
#endif

    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            kx[k] = kang.current_point.x;
            ky[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            kx[k] = aff.x;
            ky[k] = aff.y;
        }
        kprev[k] = kang.prev_jump;
#if !DISABLE_L1S2_AB_TEST
        l1s2[k] = d_L1S2[base + k];
#endif
    }

    const uint64_t mask = c_dp_modulus - 1ULL;

    for (int step = 0; step < steps_per_cycle; ++step)
    {
        // Phase 1: Compute step indices + dx
        uint256_t dx[K];
        uint32_t  jidx[K];
        bool      valid[K];

        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            uint64_t h = kx[k].limbs[0] ^ kx[k].limbs[1]
                       ^ kx[k].limbs[2] ^ kx[k].limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            jidx[k] = (uint32_t)(h & jts_mask);

            if (jidx[k] == kprev[k]) jidx[k] = (jidx[k] + 1) & jts_mask;
            kprev[k] = jidx[k];

#if !DISABLE_L1S2_AB_TEST
            uint256_t Jx;
            if (l1s2[k] != 0)
                Jx = d_jmp2_points[jidx[k]].x;
            else
                Jx = s_jump[jidx[k]].x;
#else
            uint256_t Jx = s_jump[jidx[k]].x;
#endif

            dx[k] = field_sub(Jx, kx[k]);
            valid[k] = !device_uint256_is_zero(dx[k]);
            if (!valid[k]) {
                dx[k] = {1, 0, 0, 0};
            }
        }

        // Phase 2: Montgomery batch inversion
        uint256_t acc[K];
        acc[0] = dx[0];
        #pragma unroll 8
        for (int k = 1; k < K; k++) {
            acc[k] = field_mul_ptx(acc[k - 1], dx[k]);
        }
        uint256_t inv = field_inv(acc[K - 1]);
        uint256_t inv_dx[K];
        #pragma unroll 8
        for (int k = K - 1; k > 0; k--) {
            inv_dx[k] = field_mul_ptx(inv, acc[k - 1]);
            inv = field_mul_ptx(inv, dx[k]);
        }
        inv_dx[0] = inv;

        // Phase 3: Affine additions + L1S2 prediction + jumps_log
        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            uint16_t log_entry = (uint16_t)(jidx[k] & 0x1FF);

            if (valid[k]) {
                uint256_t Jx, Jy;
#if !DISABLE_L1S2_AB_TEST
                bool is_jmp2 = (l1s2[k] != 0);
                if (is_jmp2) {
                    Jx = d_jmp2_points[jidx[k]].x;
                    Jy = d_jmp2_points[jidx[k]].y;
                    l1s2[k] = 0;
                    log_entry |= 0x2000;
                } else {
                    Jx = s_jump[jidx[k]].x;
                    Jy = s_jump[jidx[k]].y;
                }
#else
                Jx = s_jump[jidx[k]].x;
                Jy = s_jump[jidx[k]].y;
#endif

                uint256_t dy  = field_sub(Jy, ky[k]);
                uint256_t lam = field_mul_ptx(dy, inv_dx[k]);
                uint256_t x_new = field_sub(field_sub(field_sqr(lam), kx[k]), Jx);
                uint256_t y_new = field_sub(
                    field_mul_ptx(lam, field_sub(kx[k], x_new)), ky[k]);

                // NEGATION MAP: controlled by DISABLE_NEGMAP_AB_TEST (defined at file top)
                #if !DISABLE_NEGMAP_AB_TEST
                uint32_t negate = (y_new.limbs[0] & 1);
                if (negate) {
                    uint256_t zero = {{0, 0, 0, 0}};
                    y_new = field_sub(zero, y_new);
                }
                #else
                uint32_t negate = 0;  // no negation
                #endif

                // 2-cycle escape (extremely rare doubling collision)
                if (device_uint256_equals(x_new, kx[k])) {
                    jidx[k] = (jidx[k] + 1) & jts_mask;
                    uint256_t Jx2 = s_jump[jidx[k]].x;
                    uint256_t Jy2 = s_jump[jidx[k]].y;
                    uint256_t dx2 = field_sub(Jx2, kx[k]);
                    if (!device_uint256_is_zero(dx2)) {
                        uint256_t inv2 = field_inv(dx2);
                        uint256_t dy2 = field_sub(Jy2, ky[k]);
                        uint256_t lam2 = field_mul_ptx(dy2, inv2);
                        x_new = field_sub(field_sub(field_sqr(lam2), kx[k]), Jx2);
                        y_new = field_sub(
                            field_mul_ptx(lam2, field_sub(kx[k], x_new)), ky[k]);
                        #if !DISABLE_NEGMAP_AB_TEST
                        negate = (y_new.limbs[0] & 1);
                        if (negate) {
                            uint256_t zero = {0, 0, 0, 0};
                            y_new = field_sub(zero, y_new);
                        }
                        #endif
                    }
                    log_entry = (uint16_t)(jidx[k] & 0x1FF);
                }

                log_entry |= (uint16_t)((negate & 1) << 9);

                // L1S2 prediction: if next step would hash to same j, flag for jmp2
#if !DISABLE_L1S2_AB_TEST
                if (!is_jmp2) {
                    uint64_t h_next = x_new.limbs[0] ^ x_new.limbs[1]
                                    ^ x_new.limbs[2] ^ x_new.limbs[3];
                    h_next ^= h_next >> 30; h_next *= 0xbf58476d1ce4e5b9ULL;
                    h_next ^= h_next >> 27; h_next *= 0x94d049bb133111ebULL;
                    h_next ^= h_next >> 31;
                    uint32_t j_next = (uint32_t)(h_next & jts_mask);
                    if (j_next == jidx[k]) {
                        l1s2[k] = 1;  // flag for next step
                    }
                }
#endif

                kx[k] = x_new;
                ky[k] = y_new;

                // DP check
                if ((x_new.limbs[0] & mask) == 0ULL) {
                    int kang_id = base + k;
                    int dp_idx = d_dp_kang_count[kang_id];
                    if (dp_idx < GPUContext::MAX_DP_PER_KANG) {
                        d_dp_staging[kang_id * GPUContext::MAX_DP_PER_KANG + dp_idx] = x_new;
                        d_dp_kang_count[kang_id] = (uint8_t)(dp_idx + 1);
                        log_entry |= 0x8000;
                    }
                }
            }

            d_jumps_log[(base + k) * steps_per_cycle + step] = log_entry;
        }
    }

    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        d_kangaroos[base + k].current_point.x = kx[k];
        d_kangaroos[base + k].current_point.y = ky[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        d_kangaroos[base + k].prev_jump = (uint16_t)kprev[k];
#if !DISABLE_L1S2_AB_TEST
        d_L1S2[base + k] = l1s2[k];
#endif
    }
}

template __global__ void kernelA_walk_batch<8>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*, const Point_Device_Affine*, uint8_t*, int, int);
template __global__ void kernelA_walk_batch<16>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*, const Point_Device_Affine*, uint8_t*, int, int);
template __global__ void kernelA_walk_batch<24>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*, const Point_Device_Affine*, uint8_t*, int, int);
template __global__ void kernelA_walk_batch<32>(
    Kangaroo*, uint16_t*, uint256_t*, uint8_t*, const Point_Device_Affine*, uint8_t*, int, int);

// ================================================================================================================
// [DP HANDLER â€” __noinline__] Processes a distinguished point event.
// Extracted to a separate noinline function to prevent DP/hash/GLV code from
// increasing register pressure in the hot walk loop. Only called on DP events
// (~0.05% of hops), so call overhead is negligible.
// Returns 1 if collision found, 0 otherwise.
// ================================================================================================================
__device__ __noinline__
int handle_dp_event_noinline(
    GPUHashTable*  d_hash_table,
    int*           d_collision_found,
    uint256_t*     d_solution,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id,
    const uint256_t& x_dp,
    const uint256_t& y_dp,
    const uint64_t*  dist192,
    uint8_t        kinv,
    uint8_t        kwild,
    int            kang_id)
{
    // Convert 192-bit signed â†’ mod-N
    uint256_t dp_dist = dist192_to_mod_n(dist192, c_n);
    int32_t packed_wild = (kwild & 0x03) | ((kinv & 1) << 2) | (kang_id << 3);

    // DP export for cross-GPU collision detection
    if (d_dp_export != nullptr) {
        int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
        if (pos >= 0) {
            dp_export_fill(d_dp_export[pos], x_dp, dp_dist, packed_wild, gpu_id);
        }
    }

    // Hash table insert (intra-GPU collision detection)
    Point_Device_Affine dp_point;
    dp_point.x = x_dp;
    dp_point.y = y_dp;

    int hit = 0;
    if (!c_use_cpu_hash_only) {
        hit = industrial_hash_table_insert(
            d_hash_table, &dp_point, &dp_dist, packed_wild,
            d_solution, d_collision_found);
    }
    if (hit) return 1;

    // GLV equivalence class lookups
    {
        uint256_t glv_x1 = field_mul_ptx(x_dp, d_GLV_BETA);
        hit = glv_hash_table_lookup(
            d_hash_table, &glv_x1,
            &dp_dist, packed_wild,
            d_solution, d_collision_found, 1);
        if (hit) return 1;

        uint256_t glv_x2 = field_mul_ptx(x_dp, d_GLV_BETA2);
        hit = glv_hash_table_lookup(
            d_hash_table, &glv_x2,
            &dp_dist, packed_wild,
            d_solution, d_collision_found, 2);
        if (hit) return 1;
    }

    return 0;
}

// ================================================================================================================
// [UNIFIED K=8 KERNEL] Walk + Distance + DP â€” based on kernelA_walk_batch<8> structure.
//
// Preserves the Phase 1-2-3 pattern that keeps kx[8]/ky[8] in registers (~250 regs).
// Distances stored as local arrays (stack, L1-cached), NOT in registers.
// DP/hash/GLV via __noinline__ helper to prevent register bloat in hot loop.
// Jump distances from shared memory (avoids constant cache serialization).
// Shared memory: s_jump (32 KB) + s_jdist (16 KB) = 48 KB â†’ 80 KB L1.
//
// Eliminates: d_jumps_log writes, d_dp_staging, d_dp_kang_count, KernelB, KernelC.
// ================================================================================================================
__global__ __launch_bounds__(256, 1)
void kernelA_unified8(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    __shared__ uint256_t           s_jdist[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jump[i]  = c_jump_table[i];
        s_jdist[i] = c_jump_distances[i];
    }
    __syncthreads();

    const int K = 8;
    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;

    // ========================================================================
    // Positions: kept in registers (128 regs for kx[8]+ky[8])
    // ========================================================================
    uint256_t kx[K], ky[K];
    uint32_t  kprev[K];

    // ========================================================================
    // Distances: kept in stack (local memory, L1-cached)
    // A/B TEST: kwild in local array vs global read at DP
    // ========================================================================
    uint64_t kdist[K][3];
    uint8_t  kinv[K];
    uint8_t  kwild[K];  // A/B TEST: re-added to verify performance impact

    // Load all kangaroo state
    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            kx[k] = kang.current_point.x;
            ky[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            kx[k] = aff.x;
            ky[k] = aff.y;
        }
        kprev[k] = kang.prev_jump;
        kdist[k][0] = kang.distance.limbs[0];
        kdist[k][1] = kang.distance.limbs[1];
        kdist[k][2] = kang.distance.limbs[2];
        kinv[k]  = kang.inv_flag;
        kwild[k] = (uint8_t)(kang.is_wild & 0x03);
    }

    const uint64_t mask = c_dp_modulus - 1ULL;

    // DEBUG: print mask on first thread
    if (idx == 0 && threadIdx.x == 0 && blockIdx.x == 0) {
        printf("[KERNEL_DEBUG] c_dp_modulus=%llu mask=%llu (hex=0x%llx)\n",
               (unsigned long long)c_dp_modulus, (unsigned long long)mask, (unsigned long long)mask);
    }

    for (int step = 0; step < max_steps; ++step)
    {
        // Early exit if collision found
        if (*d_collision_found) goto writeback_u8;

        // ====================================================================
        // Phase 1: Compute step indices + dx (identical to walk_batch)
        // ====================================================================
        uint256_t dx[K];
        uint32_t  jidx[K];
        bool      valid[K];

        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            uint64_t h = kx[k].limbs[0] ^ kx[k].limbs[1]
                       ^ kx[k].limbs[2] ^ kx[k].limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            jidx[k] = (uint32_t)(h & jts_mask);

            if (jidx[k] == kprev[k]) jidx[k] = (jidx[k] + 1) & jts_mask;
            kprev[k] = jidx[k];

            uint256_t Jx = s_jump[jidx[k]].x;
            dx[k] = field_sub(Jx, kx[k]);
            valid[k] = !device_uint256_is_zero(dx[k]);
            if (!valid[k]) {
                dx[k] = {1, 0, 0, 0};
            }
        }

        // ====================================================================
        // Phase 2: Montgomery batch inversion with PTX-optimized mul
        // Using field_mul_ptx (__noinline__) to control register pressure.
        // RCKangaroo-style mul.wide.u32 (1-cycle) vs old mul.lo/hi.u64 (3-5 cycles)
        // ====================================================================
        uint256_t acc[K];
        acc[0] = dx[0];
        #pragma unroll 8
        for (int k = 1; k < K; k++) {
            acc[k] = field_mul_ptx(acc[k - 1], dx[k]);
        }
        uint256_t inv = field_inv(acc[K - 1]);
        uint256_t inv_dx[K];
        #pragma unroll 8
        for (int k = K - 1; k > 0; k--) {
            inv_dx[k] = field_mul_ptx(inv, acc[k - 1]);
            inv = field_mul_ptx(inv, dx[k]);
        }
        inv_dx[0] = inv;

        // ====================================================================
        // Phase 3: Affine additions + negmap + distance update + DP check
        // ====================================================================
        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            if (valid[k]) {
                uint256_t Jx = s_jump[jidx[k]].x;
                uint256_t Jy = s_jump[jidx[k]].y;

                uint256_t dy  = field_sub(Jy, ky[k]);
                uint256_t lam = field_mul_ptx(dy, inv_dx[k]);
                uint256_t x_new = field_sub(field_sub(field_sqr_ptx(lam), kx[k]), Jx);
                uint256_t y_new = field_sub(
                    field_mul_ptx(lam, field_sub(kx[k], x_new)), ky[k]);

                // NEGATION MAP
                #if !DISABLE_NEGMAP_AB_TEST
                uint32_t negate = (y_new.limbs[0] & 1);
                if (negate) {
                    uint256_t zero = {{0, 0, 0, 0}};
                    y_new = field_sub(zero, y_new);
                }
                #else
                uint32_t negate = 0;
                #endif

                // 2-cycle escape (extremely rare)
                if (device_uint256_equals(x_new, kx[k])) {
                    jidx[k] = (jidx[k] + 1) & jts_mask;
                    uint256_t Jx2 = s_jump[jidx[k]].x;
                    uint256_t Jy2 = s_jump[jidx[k]].y;
                    uint256_t dx2 = field_sub(Jx2, kx[k]);
                    if (!device_uint256_is_zero(dx2)) {
                        uint256_t inv2 = field_inv(dx2);
                        uint256_t dy2 = field_sub(Jy2, ky[k]);
                        uint256_t lam2 = field_mul_ptx(dy2, inv2);
                        x_new = field_sub(field_sub(field_sqr_ptx(lam2), kx[k]), Jx2);
                        y_new = field_sub(
                            field_mul_ptx(lam2, field_sub(kx[k], x_new)), ky[k]);
                        #if !DISABLE_NEGMAP_AB_TEST
                        negate = (y_new.limbs[0] & 1);
                        if (negate) {
                            uint256_t zero = {0, 0, 0, 0};
                            y_new = field_sub(zero, y_new);
                        }
                        #endif
                    }
                }

                // Update position (register-to-register)
                kx[k] = x_new;
                ky[k] = y_new;

                // DISTANCE UPDATE: 3 PTX ops (dist from shared memory)
                if (kinv[k] == 0)
                    dist192_add(kdist[k], s_jdist[jidx[k]]);
                else
                    dist192_sub(kdist[k], s_jdist[jidx[k]]);
                kinv[k] ^= (uint8_t)negate;

                // DP CHECK + inline hash insert + GLV (rare, ~0.05% of hops)
                if ((x_new.limbs[0] & mask) == 0ULL) {
                    uint256_t dp_dist = dist192_to_mod_n(kdist[k], c_n);
                    int32_t packed_wild = (kwild[k] & 0x03) | ((kinv[k] & 1) << 2) | ((base + k) << 3);

                    if (d_dp_export != nullptr) {
                        int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                        if (pos >= 0) {
                            dp_export_fill(d_dp_export[pos], x_new, dp_dist, packed_wild, gpu_id);
                        }
                    }

                    int hit = 0;
                    if (!c_use_cpu_hash_only) {
                        Point_Device_Affine dp_point;
                        dp_point.x = x_new;
                        dp_point.y = y_new;

                        hit = industrial_hash_table_insert(
                            d_hash_table, &dp_point, &dp_dist, packed_wild,
                            d_solution, d_collision_found);
                    }
                    if (hit) goto writeback_u8;

                    if (!c_use_cpu_hash_only) {
                        uint256_t glv_x1 = field_mul_ptx(x_new, d_GLV_BETA);
                        hit = glv_hash_table_lookup(
                            d_hash_table, &glv_x1,
                            &dp_dist, packed_wild,
                            d_solution, d_collision_found, 1);
                        if (hit) goto writeback_u8;

                        uint256_t glv_x2 = field_mul_ptx(x_new, d_GLV_BETA2);
                        hit = glv_hash_table_lookup(
                            d_hash_table, &glv_x2,
                            &dp_dist, packed_wild,
                            d_solution, d_collision_found, 2);
                        if (hit) goto writeback_u8;
                    }
                }
            }
        }
    }

writeback_u8:
    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        d_kangaroos[base + k].current_point.x = kx[k];
        d_kangaroos[base + k].current_point.y = ky[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        d_kangaroos[base + k].prev_jump = (uint16_t)kprev[k];
        d_kangaroos[base + k].distance.limbs[0] = kdist[k][0];
        d_kangaroos[base + k].distance.limbs[1] = kdist[k][1];
        d_kangaroos[base + k].distance.limbs[2] = kdist[k][2];
        d_kangaroos[base + k].inv_flag = kinv[k];
    }
}

// ================================================================================================================
// [UNIFIED KERNEL] Walk + Distance + DP Hash Insert â€” single kernel, no jumps_log
//
// Merges KernelA and KernelB into a single kernel. Eliminates d_jumps_log global
// memory traffic and KernelB launch overhead (~7% of total).
//
// Distance and inv_flag are loaded from global memory per-kangaroo per-step in Phase 3
// (L1-cached after first access). No persistent kdist/kinv arrays needed.
//
// Shared memory: s_jump (walk table) + s_jdist (distance table) = ~36 KB for 512 entries
// ================================================================================================================
template<int K>
__global__ __launch_bounds__(256, 1)
void kernel_unified(
    Kangaroo* __restrict__ d_kangaroos,
    int*           d_collision_found,
    uint256_t*     d_solution,
    GPUHashTable*  d_hash_table,
    int            total_kangaroos,
    int            max_steps,
    DPExportEntry* __restrict__ d_dp_export,
    int*           d_dp_export_count,
    int            dp_export_capacity,
    int            gpu_id)
{
    // ========================================================================
    // Load jump table + distances into shared memory
    // ========================================================================
    __shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE];
    __shared__ uint256_t           s_jdist[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    const uint32_t jts_mask = jts - 1;  // jts is always power-of-2
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jump[i]  = c_jump_table[i];
        s_jdist[i] = c_jump_distances[i];
    }
    __syncthreads();

    const int total_threads = total_kangaroos / K;
    const int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= total_threads) return;

    const int base = idx * K;

    // ========================================================================
    // Load K kangaroo x,y coordinates
    // Fast path: Z={1,0,0,0} after round 1, skip Jacobianâ†’Affine
    // ========================================================================
    uint256_t kx[K], ky[K];
    uint32_t  kprev[K];

    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        const Kangaroo& kang = d_kangaroos[base + k];
        const uint256_t& z = kang.current_point.z;
        if (z.limbs[0] == 1 && z.limbs[1] == 0 && z.limbs[2] == 0 && z.limbs[3] == 0) {
            kx[k] = kang.current_point.x;
            ky[k] = kang.current_point.y;
        } else {
            Point_Device_Affine aff = device_jacobian_to_affine(kang.current_point);
            kx[k] = aff.x;
            ky[k] = aff.y;
        }
        kprev[k] = kang.prev_jump;
    }

    const uint64_t mask = c_dp_modulus - 1ULL;

    // ========================================================================
    // Main loop: each step = 1 hop per kangaroo, batched
    // ========================================================================
    for (int step = 0; step < max_steps; ++step)
    {
        // Early exit if collision found by another thread
        if (*d_collision_found) goto writeback_unified;

        // ====================================================================
        // Phase 1: Compute step indices + dx
        // ====================================================================
        uint256_t dx[K];
        uint32_t  jidx[K];
        bool      valid[K];

        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            uint64_t h = kx[k].limbs[0] ^ kx[k].limbs[1]
                       ^ kx[k].limbs[2] ^ kx[k].limbs[3];
            h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27; h *= 0x94d049bb133111ebULL;
            h ^= h >> 31;
            jidx[k] = (uint32_t)(h & jts_mask);

            if (jidx[k] == kprev[k]) jidx[k] = (jidx[k] + 1) & jts_mask;
            kprev[k] = jidx[k];

            dx[k] = field_sub(s_jump[jidx[k]].x, kx[k]);
            valid[k] = !device_uint256_is_zero(dx[k]);
            if (!valid[k]) {
                dx[k] = {1, 0, 0, 0};
            }
        }

        // ====================================================================
        // Phase 2: Montgomery batch inversion
        // ====================================================================
        uint256_t acc[K];
        acc[0] = dx[0];

        #pragma unroll 8
        for (int k = 1; k < K; k++) {
            acc[k] = field_mul_ptx(acc[k - 1], dx[k]);
        }

        uint256_t inv = field_inv(acc[K - 1]);

        uint256_t inv_dx[K];

        #pragma unroll 8
        for (int k = K - 1; k > 0; k--) {
            inv_dx[k] = field_mul_ptx(inv, acc[k - 1]);
            inv = field_mul_ptx(inv, dx[k]);
        }
        inv_dx[0] = inv;

        // ====================================================================
        // Phase 3: Affine additions + negation map + distance + DP insert
        // ====================================================================
        #pragma unroll 8
        for (int k = 0; k < K; k++) {
            if (!valid[k]) continue;

            uint32_t j = jidx[k];
            uint256_t Jx = s_jump[j].x;
            uint256_t Jy = s_jump[j].y;

            uint256_t dy  = field_sub(Jy, ky[k]);
            uint256_t lam = field_mul_ptx(dy, inv_dx[k]);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), kx[k]), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(kx[k], x_new)), ky[k]);

            // --- SOTA: Y-parity canonicalization ---
            #if !DISABLE_NEGMAP_AB_TEST
            uint32_t negate = (y_new.limbs[0] & 1);
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);
            }
            #else
            uint32_t negate = 0;
            #endif

            // --- 2-cycle escape ---
            if (device_uint256_equals(x_new, kx[k])) {
                j = (j + 1) & jts_mask;
                uint256_t Jx2 = s_jump[j].x;
                uint256_t Jy2 = s_jump[j].y;
                uint256_t dx2 = field_sub(Jx2, kx[k]);
                if (!device_uint256_is_zero(dx2)) {
                    uint256_t inv2 = field_inv(dx2);
                    uint256_t dy2 = field_sub(Jy2, ky[k]);
                    uint256_t lam2 = field_mul_ptx(dy2, inv2);
                    x_new = field_sub(field_sub(field_sqr(lam2), kx[k]), Jx2);
                    y_new = field_sub(
                        field_mul_ptx(lam2, field_sub(kx[k], x_new)), ky[k]);
                    #if !DISABLE_NEGMAP_AB_TEST
                    negate = (y_new.limbs[0] & 1);
                    if (negate) {
                        uint256_t zero = {0, 0, 0, 0};
                        y_new = field_sub(zero, y_new);
                    }
                    #endif
                }
            }

            // Update point
            kx[k] = x_new;
            ky[k] = y_new;

            // --- Distance update: 192-bit signed (load from global, L1-cached) ---
            int kang_id = base + k;
            uint64_t dist192[3];
            dist192[0] = d_kangaroos[kang_id].distance.limbs[0];
            dist192[1] = d_kangaroos[kang_id].distance.limbs[1];
            dist192[2] = d_kangaroos[kang_id].distance.limbs[2];
            uint32_t  kinv = d_kangaroos[kang_id].inv_flag;

            if (kinv == 0)
                dist192_add(dist192, c_jump_distances[j]);
            else
                dist192_sub(dist192, c_jump_distances[j]);

            kinv ^= negate;

            // Store back 192-bit distance + inv
            d_kangaroos[kang_id].distance.limbs[0] = dist192[0];
            d_kangaroos[kang_id].distance.limbs[1] = dist192[1];
            d_kangaroos[kang_id].distance.limbs[2] = dist192[2];
            d_kangaroos[kang_id].inv_flag = (uint8_t)kinv;

            // --- DP check + hash insert ---
            if ((x_new.limbs[0] & mask) == 0ULL) {
                // Convert 192-bit signed â†’ mod-N for hash insert and export
                uint256_t dp_dist = dist192_to_mod_n(dist192, c_n);
                int32_t packed_wild = (d_kangaroos[kang_id].is_wild & 0x03) | ((kinv & 1) << 2) | (kang_id << 3);

                // DP export for cross-GPU collision detection
                if (d_dp_export != nullptr) {
                    int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                    if (pos >= 0) {
                        dp_export_fill(d_dp_export[pos], x_new, dp_dist, packed_wild, gpu_id);
                    }
                }

                int hit = 0;
                if (!c_use_cpu_hash_only) {
                    Point_Device_Affine dp_point;
                    dp_point.x = x_new;
                    dp_point.y = y_new;

                    hit = industrial_hash_table_insert(
                        d_hash_table, &dp_point, &dp_dist, packed_wild,
                        d_solution, d_collision_found);
                }
                if (hit) goto writeback_unified;

                // GLV equivalence class lookups
                if (!c_use_cpu_hash_only) {
                    uint256_t glv_x1 = field_mul_ptx(x_new, d_GLV_BETA);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x1,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 1);
                    if (hit) goto writeback_unified;

                    uint256_t glv_x2 = field_mul_ptx(x_new, d_GLV_BETA2);
                    hit = glv_hash_table_lookup(
                        d_hash_table, &glv_x2,
                        &dp_dist, packed_wild,
                        d_solution, d_collision_found, 2);
                    if (hit) goto writeback_unified;
                }
            }
        }
    }

writeback_unified:
    #pragma unroll 8
    for (int k = 0; k < K; k++) {
        d_kangaroos[base + k].current_point.x = kx[k];
        d_kangaroos[base + k].current_point.y = ky[k];
        d_kangaroos[base + k].current_point.z = {1, 0, 0, 0};
        d_kangaroos[base + k].current_point.is_infinity = 0;
        d_kangaroos[base + k].prev_jump = (uint16_t)kprev[k];
    }
}

// Explicit template instantiations for unified kernel
template __global__ void kernel_unified<8>(
    Kangaroo*, int*, uint256_t*, GPUHashTable*, int, int,
    DPExportEntry*, int*, int, int);

// Host-callable dispatch for unified kernel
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
    int            gpu_id)
{
    kernel_unified<8><<<grid, block>>>(
        d_kangaroos, d_collision_found, d_solution, d_hash_table,
        total_kangaroos, max_steps,
        d_dp_export, d_dp_export_count, dp_export_capacity, gpu_id);
}

// ================================================================================================================
// [SPLIT KERNEL B] Distance Accumulation + DP Export + Hash Insert + GLV Lookups
//
// Each thread handles 1 kangaroo. Reads the jumps_log written by KernelA,
// accumulates distances, and when a DP_FLAG is encountered, performs hash table
// insert and GLV equivalence lookups.
//
// This kernel is memory-bound (sequential reads from jumps_log, random hash
// table access on rare DPs). Register pressure is very low (~50 regs).
// ================================================================================================================
__global__ __launch_bounds__(256, 2)
void kernelB_distance_dp(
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
    uint32_t*        d_looped_kangs)
{
    // ========================================================================
    // Load primary jump distances into shared memory
    // jmp2 distances read from global memory when needed (rare ~0.2% of hops)
    // ========================================================================
    __shared__ uint256_t s_jdist[MAX_JUMP_TABLE_SIZE];
    const uint32_t jts = c_jump_table_size;
    for (uint32_t i = threadIdx.x; i < jts; i += blockDim.x) {
        s_jdist[i] = c_jump_distances[i];
    }
    __syncthreads();

    const int kang_id = blockIdx.x * blockDim.x + threadIdx.x;
    if (kang_id >= total_kangaroos) return;

    // Early exit if collision already found
    if (*d_collision_found) return;

    // Load kangaroo state (192-bit signed distance + type + inv_flag)
    uint64_t dist[3];
    dist[0] = d_kangaroos[kang_id].distance.limbs[0];
    dist[1] = d_kangaroos[kang_id].distance.limbs[1];
    dist[2] = d_kangaroos[kang_id].distance.limbs[2];
    const uint32_t is_wild = d_kangaroos[kang_id].is_wild;
    uint32_t inv = d_kangaroos[kang_id].inv_flag;
    int dp_idx = 0;

    // Rolling buffer for intra-cycle loop detection (MD_LEN entries, registers only)
#define DISABLE_ROLLING_BUF_AB_TEST 0  // Enable rolling buffer loop detection (L1S4..L1S10)
#if !DISABLE_ROLLING_BUF_AB_TEST
    constexpr int MD_LEN = GPUContext::MD_LEN;
    uint64_t loop_buf[MD_LEN];
    #pragma unroll
    for (int i = 0; i < MD_LEN; i++)
        loop_buf[i] = 0xFFFFFFFFFFFFFFFFULL;
    int cur_idx = 0;
#endif
    bool looped = false;

    // Process all steps for this kangaroo
    // CRITICAL: must process ALL steps to keep distance in sync with KernelA's position
    const uint16_t* my_log = d_jumps_log + (size_t)kang_id * steps_per_cycle;

    for (int step = 0; step < steps_per_cycle; ++step) {
        uint16_t entry = my_log[step];

        // Decode: bits 0-8 = jump_idx, bit 9 = negate_flag, bit 13 = JMP2_FLAG, bit 15 = DP flag
        uint32_t jump_idx = entry & 0x1FF;
        uint32_t neg_flag = (entry >> 9) & 1;
        bool jmp2_flag = (entry & 0x2000) != 0;

        // Accumulate distance: jmp1 from shared, jmp2 from global (rare ~0.2%)
        const uint256_t& jdist = jmp2_flag ? d_jmp2_distances[jump_idx] : s_jdist[jump_idx];
        if (inv == 0)
            dist192_add(dist, jdist);
        else
            dist192_sub(dist, jdist);

        // Toggle inv based on negate_flag from KernelA
        inv ^= neg_flag;

        // Rolling buffer cycle detection: check if dist[0] matches any previous entry
#if !DISABLE_ROLLING_BUF_AB_TEST
        if (!looped) {
            bool loop_found = false;
            for (int i = 1; i < MD_LEN; i++) {
                if (loop_buf[(cur_idx + i) % MD_LEN] == dist[0]) {
                    loop_found = true;
                    break;
                }
            }
            loop_buf[cur_idx] = dist[0];
            cur_idx = (cur_idx + 1) % MD_LEN;

            if (loop_found) {
                looped = true;
            }
        }
#endif

        // Check DP flag (bit 15)
        if (entry & 0x8000) {
            // Load DP x-coordinate from staging buffer
            uint256_t dp_x = d_dp_staging[kang_id * GPUContext::MAX_DP_PER_KANG + dp_idx];
            dp_idx++;

            // Convert 192-bit signed â†’ mod-N for hash insert and export
            uint256_t dist256 = dist192_to_mod_n(dist, c_n);

            // Pack inv_flag into is_wild
            int32_t packed_wild = (is_wild & 0x03) | ((inv & 1) << 2) | (kang_id << 3);

            // DP export for cross-GPU collision detection
            if (d_dp_export != nullptr) {
                int pos = dp_reserve_slot(d_dp_export_count, dp_export_capacity, packed_wild);
                if (pos >= 0) {
                    dp_export_fill(d_dp_export[pos], dp_x, dist256, packed_wild, gpu_id);
                }
            }

            // Hash table insert (intra-GPU collision detection)
            int hit = industrial_hash_table_insert_xonly(
                d_hash_table, &dp_x, &dist256, packed_wild,
                d_solution, d_collision_found);
            if (hit) goto done;

            // GLV equivalence class lookups
            #if 1
            {
                uint256_t glv_x1 = field_mul_ptx(dp_x, d_GLV_BETA);
                hit = glv_hash_table_lookup(
                    d_hash_table, &glv_x1, &dist256, packed_wild,
                    d_solution, d_collision_found, 1);
                if (hit) goto done;

                uint256_t glv_x2 = field_mul_ptx(dp_x, d_GLV_BETA2);
                hit = glv_hash_table_lookup(
                    d_hash_table, &glv_x2, &dist256, packed_wild,
                    d_solution, d_collision_found, 2);
                if (hit) goto done;
            }
            #endif
        }
    }

    // After full accumulation: mark for KernelC if loop was detected
    if (looped) {
        uint32_t pos = atomicAdd(&d_looped_kangs[0], 1);
        if (pos < (uint32_t)total_kangaroos) {  // guard against overflow
            d_looped_kangs[2 + pos] = (uint32_t)kang_id;
        }
    }

done:
    // Write back accumulated 192-bit distance and inv_flag
    d_kangaroos[kang_id].distance.limbs[0] = dist[0];
    d_kangaroos[kang_id].distance.limbs[1] = dist[1];
    d_kangaroos[kang_id].distance.limbs[2] = dist[2];
    d_kangaroos[kang_id].distance.limbs[3] = 0;
    d_kangaroos[kang_id].inv_flag = (uint8_t)inv;
}

// ================================================================================================================
// [KERNEL C] Loop Escape â€” processes looped kangaroos detected by KernelB
//
// Each thread atomically grabs a looped kangaroo from d_looped_kangs, loads its
// current position (already written back by KernelA), performs a single hop using
// the jmp3 table (large jumps) with field_inv, and updates position + distance.
// This breaks the cycle and returns the kangaroo to the random walk.
// ================================================================================================================
__global__ __launch_bounds__(256, 1)
void kernelC_loop_escape(
    Kangaroo*              d_kangaroos,
    uint32_t*              d_looped_kangs,
    Point_Device_Affine*   d_jmp3_points,
    uint256_t*             d_jmp3_distances,
    uint8_t*               d_L1S2,
    int                    jump_table_size,
    uint256_t*             d_pos_x,
    uint256_t*             d_pos_y,
    int                    K_val,
    int                    stride)
{
    // Load jmp3 table into shared memory
    __shared__ Point_Device_Affine s_jmp3[MAX_JUMP_TABLE_SIZE];
    __shared__ uint256_t s_jmp3_dist[MAX_JUMP_TABLE_SIZE];
    for (uint32_t i = threadIdx.x; i < (uint32_t)jump_table_size; i += blockDim.x) {
        s_jmp3[i] = d_jmp3_points[i];
        s_jmp3_dist[i] = d_jmp3_distances[i];
    }
    __syncthreads();

    const uint32_t count = d_looped_kangs[0];

    // Atomic work stealing
    while (true) {
        uint32_t idx = atomicAdd(&d_looped_kangs[1], 1);
        if (idx >= count) break;

        uint32_t kang_id = d_looped_kangs[2 + idx];

        // Load kangaroo position (affine, Z=1 after KernelA writeback)
        uint256_t kx = d_kangaroos[kang_id].current_point.x;
        uint256_t ky = d_kangaroos[kang_id].current_point.y;

        // Compute jump index using jmp3 table
        uint64_t h = kx.limbs[0] ^ kx.limbs[1] ^ kx.limbs[2] ^ kx.limbs[3];
        h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27; h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        uint32_t j3 = (uint32_t)(h & ((uint32_t)jump_table_size - 1));

        uint256_t Jx = s_jmp3[j3].x;
        uint256_t Jy = s_jmp3[j3].y;

        uint256_t dx = field_sub(Jx, kx);
        if (!device_uint256_is_zero(dx)) {
            uint256_t inv_dx = field_inv(dx);
            uint256_t dy = field_sub(Jy, ky);
            uint256_t lam = field_mul_ptx(dy, inv_dx);
            uint256_t x_new = field_sub(field_sub(field_sqr(lam), kx), Jx);
            uint256_t y_new = field_sub(
                field_mul_ptx(lam, field_sub(kx, x_new)), ky);

            // Negation map
            uint32_t negate = (y_new.limbs[0] & 1);
            if (negate) {
                uint256_t zero = {{0, 0, 0, 0}};
                y_new = field_sub(zero, y_new);
            }

            // Update distance (192-bit signed)
            uint64_t ddist[3];
            ddist[0] = d_kangaroos[kang_id].distance.limbs[0];
            ddist[1] = d_kangaroos[kang_id].distance.limbs[1];
            ddist[2] = d_kangaroos[kang_id].distance.limbs[2];
            uint32_t kinv = d_kangaroos[kang_id].inv_flag;

            if (kinv == 0)
                dist192_add(ddist, s_jmp3_dist[j3]);
            else
                dist192_sub(ddist, s_jmp3_dist[j3]);

            kinv ^= negate;

            // Writeback position + distance
            d_kangaroos[kang_id].current_point.x = x_new;
            d_kangaroos[kang_id].current_point.y = y_new;
            d_kangaroos[kang_id].current_point.z = {1, 0, 0, 0};
            d_kangaroos[kang_id].distance.limbs[0] = ddist[0];
            d_kangaroos[kang_id].distance.limbs[1] = ddist[1];
            d_kangaroos[kang_id].distance.limbs[2] = ddist[2];
            d_kangaroos[kang_id].distance.limbs[3] = 0;
            d_kangaroos[kang_id].inv_flag = (uint8_t)kinv;
            d_kangaroos[kang_id].prev_jump = 0xFFFF;  // reset prev_jump

            // Update SoA buffers if active (K>=32 path)
            if (d_pos_x != nullptr) {
                int k_local = kang_id % K_val;
                int t_idx   = kang_id / K_val;
                d_pos_x[k_local * stride + t_idx] = x_new;
                d_pos_y[k_local * stride + t_idx] = y_new;
            }
        }

        d_L1S2[kang_id] = 0;  // clear L1S2
    }
}

// ================================================================================================================
// Host-side dispatcher for KernelA (selects template by K)
// ================================================================================================================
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
    int            steps_per_cycle)
{
    #define LAUNCH_KA(K) \
        kernelA_walk_batch<K><<<grid, block>>>( \
            d_kangaroos, d_jumps_log, d_dp_staging, d_dp_kang_count, \
            d_jmp2_points, d_L1S2, \
            total_kangaroos, steps_per_cycle)

    switch (kangaroos_per_thread) {
        case 8:  LAUNCH_KA(8);  break;
        case 16: LAUNCH_KA(16); break;
        case 24: LAUNCH_KA(24); break;
        case 32: LAUNCH_KA(32); break;
        default:
            printf("[ERROR] Unsupported KANGAROOS_PER_THREAD=%d for split kernel (supported: 8,16,24,32)\n",
                   kangaroos_per_thread);
            LAUNCH_KA(8);
            break;
    }

    #undef LAUNCH_KA
}

// Query actual linked register counts for key kernels
void print_kernel_register_counts() {
    cudaFuncAttributes attr{};

    cudaFuncGetAttributes(&attr, kernelA_walk_batch<8>);
    printf("[REGS-LINKED] kernelA_walk_batch<8>: %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_walk_batch<16>);
    printf("[REGS-LINKED] kernelA_walk_batch<16>: %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_walk_batch<24>);
    printf("[REGS-LINKED] kernelA_walk_batch<24>: %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelB_distance_dp);
    printf("[REGS-LINKED] kernelB_distance_dp:   %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelC_loop_escape);
    printf("[REGS-LINKED] kernelC_loop_escape:   %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_soa<16>);
    printf("[REGS-LINKED] kernelA_soa<16>:       %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_soa<24>);
    printf("[REGS-LINKED] kernelA_soa<24>:       %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_soa<64>);
    printf("[REGS-LINKED] kernelA_soa<64>:       %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_regwave);
    printf("[REGS-LINKED] kernelA_regwave:       %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_rcstyle);
    printf("[REGS-LINKED] kernelA_rcstyle:       %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_rcstyle8);
    printf("[REGS-LINKED] kernelA_rcstyle8:      %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    // I kernel effettivamente lanciati per K=12/16/24/32 mancavano dal censimento.
    // Fino alla v11.12 si leggeva "kernelA_walk_batch<16>: 156 regs" e lo si prendeva
    // per la misura del kernel in esecuzione — ma con K>=8 walk_batch non viene MAI
    // lanciato: il dispatcher di main.cu va sempre su un rcstyle. Il kernel vivo
    // semplicemente non veniva stampato.
    cudaFuncGetAttributes(&attr, kernelA_rcstyle12);
    printf("[REGS-LINKED] kernelA_rcstyle12:     %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_rcstyle16);
    printf("[REGS-LINKED] kernelA_rcstyle16:     %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_rcstyle24);
    printf("[REGS-LINKED] kernelA_rcstyle24:     %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);

    cudaFuncGetAttributes(&attr, kernelA_rcstyle32);
    printf("[REGS-LINKED] kernelA_rcstyle32:     %d regs, %zu smem, %zu local\n",
           attr.numRegs, attr.sharedSizeBytes, attr.localSizeBytes);
}