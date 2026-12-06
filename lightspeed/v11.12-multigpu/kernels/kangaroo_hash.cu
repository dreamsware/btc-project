// kernels/kangaroo_hash.cu - VERSIONE FIXATA
// FIX: Collision formula corretta (Modern Pollard Kangaroo)

#include "kangaroo_kernels.h"
#include "device_math.h"
#include "gpu_hash_table.h"
#include "kangaroo_constants.h"
#include <cstdio>
#include <cuda_runtime.h>

// Diagnostic counters for hash table insert debugging
__device__ unsigned long long g_ht_new_insert = 0;
__device__ unsigned long long g_ht_dup_same = 0;
__device__ unsigned long long g_ht_dup_diff_collision = 0;
__device__ unsigned long long g_ht_probe_exhausted = 0;
__device__ unsigned long long g_ht_total_calls = 0;

#ifndef ENTRY_FREE
#define ENTRY_FREE   0
#endif
#ifndef ENTRY_LOCKED
#define ENTRY_LOCKED 1
#endif
#ifndef ENTRY_VALID
#define ENTRY_VALID  2
#endif

// ============================================================================
// Hash function: mixes X coordinate limbs for good distribution.
// Delegates to ht_bucket_hash (gpu_hash_table.h) so bucket selection is
// defined exactly once and cannot drift between the insert paths.
// NOTE: limbs[0] is deliberately excluded — the DP test zeroes its low
// dp_bits, so every stored DP shares that constant prefix.
// ============================================================================
__device__ uint64_t better_hash(const Point_Device_Affine* p) {
    return ht_bucket_hash(p->x);
}

// ============================================================================
// uint256_t copy helper
// ============================================================================
__device__ void device_uint256_copy(uint256_t* dst, const uint256_t* src) {
    #pragma unroll
    for (int i = 0; i < 4; ++i) dst->limbs[i] = src->limbs[i];
}

// ============================================================================
// XORShift32 PRNG for decorrelation
// ============================================================================
__device__ uint32_t xorshift32(uint32_t x) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x;
}

// ============================================================================
// Deterministic jump index from affine point (avoids redundant conversion)
// Uses splitmix64-style hash for full avalanche — prevents per-trajectory
// bias in mean step size that causes drift instead of random walk.
// ============================================================================
__device__ uint32_t device_step_index_from_affine(
    const Point_Device_Affine& A,
    int nSteps)
{
    // Mix all limbs of X coordinate for maximum entropy
    uint64_t h = A.x.limbs[0] ^ A.x.limbs[1] ^ A.x.limbs[2] ^ A.x.limbs[3];

    // Splitmix64 finalizer — excellent avalanche properties
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27; h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;

    return (nSteps > 0) ? (uint32_t)(h % (uint32_t)nSteps) : 0u;
}

// ============================================================================
// Deterministic jump index from current point (Jacobian version - converts internally)
// Uses affine X coordinate bytes mixing for pseudo-random selection
// ============================================================================
__device__ uint32_t device_step_index_from_point(
    const Point_Device_Jacobian& P,
    int nSteps)
{
    Point_Device_Affine A = device_jacobian_to_affine(P);
    return device_step_index_from_affine(A, nSteps);
}

// ============================================================================
// Deterministic jump index from Jacobian X coordinate (no affine conversion)
// ============================================================================
__device__ uint32_t device_step_index_from_jacobian(
    const Point_Device_Jacobian& P,
    int nSteps)
{
    uint64_t h = P.x.limbs[0] ^ P.x.limbs[1] ^ P.x.limbs[2] ^ P.x.limbs[3];
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27; h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return (nSteps > 0) ? (uint32_t)(h % (uint32_t)nSteps) : 0u;
}

// ============================================================================
// GLV HASH TABLE LOOKUP (no insert)
// Searches the hash table for an entry whose fingerprint matches the given
// GLV-transformed affine X coordinate. Used for GLV equivalence class
// detection: phi(P) and phi^2(P) have x' = beta*x or beta^2*x mod p.
// The negation map is free since we use x-only fingerprints.
//
// glv_x: full affine X of the GLV-transformed point (normal domain, not Mont)
// Uses the same hashing scheme as industrial_hash_table_insert for consistency.
//
// Returns: 0 = no match, 1 = collision found (solution populated)
// ============================================================================
__device__ int glv_hash_table_lookup(
    GPUHashTable* table,
    const uint256_t* glv_x,
    const uint256_t* my_distance,
    int           my_is_wild,
    uint256_t*    solution,
    int*          collision_found,
    int           glv_power)
{
    const uint64_t base   = ht_bucket_hash(*glv_x) % table->capacity;
    const uint64_t fp_lo  = ht_fp_lo(*glv_x);   // 128-bit fingerprint
    const uint64_t fp_hi  = ht_fp_hi(*glv_x);
    int probes = 0;

    while (probes < MAX_PROBES) {
        const uint64_t idx = (base + probes) % table->capacity;
        HashEntry* e = &table->entries[idx];
        int state = e->is_valid;

        if (state == ENTRY_FREE)
            return 0;  // Empty slot — no match possible

        if (state == ENTRY_VALID) {
            if (e->fp_lo == fp_lo && e->fp_hi == fp_hi) {
                // Compare type only (bits 0-1), ignoring inv_flag (bit 2)
                int type_existing = e->is_wild & 0x03;
                int type_new      = my_is_wild & 0x03;
                if (type_existing == type_new)
                    return 0;  // Same type → skip

                // Cross-type GLV collision!
                // Store distances: solution[0]=existing, solution[1]=new
                uint256_t entry_dist = {{e->dist[0], e->dist[1], e->dist[2], e->dist[3]}};

                if (table->collision_count)
                    atomicAdd((unsigned long long*)table->collision_count, 1ULL);

                // Claim a record slot. Every collision is kept, not just the
                // first — see MAX_COLLISION_RECORDS in gpu_hash_table.h.
                int slot = atomicAdd(collision_found, 1);
                if (slot < MAX_COLLISION_RECORDS) {
                    uint256_t* rec = &solution[slot * COLLISION_RECORD_SLOTS];
                    for (int li = 0; li < 4; ++li)
                        rec[0].limbs[li] = entry_dist.limbs[li];
                    for (int li = 0; li < 4; ++li)
                        rec[1].limbs[li] = my_distance->limbs[li];
                    // Store type pair + inv_flags
                    rec[2].limbs[0] = (uint64_t)type_existing;
                    rec[2].limbs[1] = (uint64_t)type_new;
                    rec[2].limbs[2] = (uint64_t)((e->is_wild >> 2) & 1);   // existing inv
                    rec[2].limbs[3] = (uint64_t)((my_is_wild >> 2) & 1);   // new inv
                    // GLV orbit: the stored entry is always identity, the
                    // incoming side was transformed by phi^glv_power.
                    rec[3].limbs[0] = (uint64_t)glv_power;
                    rec[3].limbs[1] = (uint64_t)(uint32_t)(e->is_wild >> 3);       // existing kang id
                    rec[3].limbs[2] = (uint64_t)(uint32_t)(my_is_wild >> 3);       // new kang id
                    rec[3].limbs[3] = 0;
                    __threadfence();
                }
                return 1;
            }
        }

        ++probes;
    }
    return 0;
}

// ============================================================================
// HASH TABLE INSERT WITH LINEAR PROBING
// Returns: 0 = inserted, 1 = collision found
// ============================================================================
__device__ int industrial_hash_table_insert(
    GPUHashTable* table,
    const Point_Device_Affine* point,
    const uint256_t* distance,
    int is_wild,
    uint256_t* solution,
    int* collision_found)
{
    const uint64_t base = better_hash(point) % table->capacity;
    int probes = 0;

    const uint64_t fp_lo = ht_fp_lo(point->x);  // 128-bit fingerprint
    const uint64_t fp_hi = ht_fp_hi(point->x);

    while (probes < MAX_PROBES) {

        const uint64_t idx = (base + probes) % table->capacity;
        HashEntry* e = &table->entries[idx];
        int state = e->is_valid;

        // ========================================================================
        // SLOT FREE: Try to insert
        // ========================================================================
        if (state == ENTRY_FREE) {

            if (atomicCAS(&e->is_valid, ENTRY_FREE, ENTRY_LOCKED) == ENTRY_FREE) {

                // Store 128-bit fingerprint (affine X limbs[1..2])
                e->fp_lo = fp_lo;
                e->fp_hi = fp_hi;

                // Store distance (full 256-bit: it is reduced mod n, so a
                // negative walk distance is stored as n-|d| and needs all limbs)
                e->dist[0] = distance->limbs[0];
                e->dist[1] = distance->limbs[1];
                e->dist[2] = distance->limbs[2];
                e->dist[3] = distance->limbs[3];

                // Set type (0=TAME, 1=WILD+, 2=WILD-)
                e->is_wild = is_wild;

                __threadfence();
                e->is_valid = ENTRY_VALID;

                // Increment table size counter
                atomicAdd((unsigned long long*)table->size, 1ULL);
                return 0;  // Inserted successfully
            }

            // CAS failed, re-read state
            state = e->is_valid;
        }

        // ========================================================================
        // SLOT VALID: Check for collision (fingerprint match)
        // ========================================================================
        if (state == ENTRY_VALID) {

            if (e->fp_lo == fp_lo && e->fp_hi == fp_hi) {

                // Compare type only (bits 0-1), ignoring inv_flag (bit 2)
                int type_existing = e->is_wild & 0x03;
                int type_new      = is_wild & 0x03;
                if (type_existing == type_new)
                    return 0;  // Same type → skip

                // ================================================================
                // CROSS-TYPE COLLISION FOUND!
                // ================================================================

                // Reconstruct uint256_t distance from the stored 256-bit value
                uint256_t entry_dist = {{e->dist[0], e->dist[1], e->dist[2], e->dist[3]}};

                // Increment collision counter
                if (table->collision_count)
                    atomicAdd((unsigned long long*)table->collision_count, 1ULL);

                // Atomically set solution (first collision wins)
                // solution[0]=existing_dist, solution[1]=new_dist, solution[2]=type pair + inv
                // Claim a record slot. Every collision is kept, not just the
                // first — see MAX_COLLISION_RECORDS in gpu_hash_table.h.
                int slot = atomicAdd(collision_found, 1);
                if (slot < MAX_COLLISION_RECORDS) {
                    uint256_t* rec = &solution[slot * COLLISION_RECORD_SLOTS];
                    for (int li = 0; li < 4; ++li)
                        rec[0].limbs[li] = entry_dist.limbs[li];
                    for (int li = 0; li < 4; ++li)
                        rec[1].limbs[li] = distance->limbs[li];
                    rec[2].limbs[0] = (uint64_t)type_existing;
                    rec[2].limbs[1] = (uint64_t)type_new;
                    rec[2].limbs[2] = (uint64_t)((e->is_wild >> 2) & 1);   // existing inv
                    rec[2].limbs[3] = (uint64_t)((is_wild >> 2) & 1);      // new inv
                    // Direct X match: both sides are on the identity orbit.
                    rec[3].limbs[0] = 0;
                    rec[3].limbs[1] = (uint64_t)(uint32_t)(e->is_wild >> 3);   // existing kang id
                    rec[3].limbs[2] = (uint64_t)(uint32_t)(is_wild >> 3);      // new kang id
                    rec[3].limbs[3] = 0;
                    __threadfence();
                }

                return 1;  // Collision found!
            }
        }

        // Try next slot (linear probing)
        ++probes;
    }

    // Max probes reached, insertion failed
    return 0;
}

// ============================================================================
// HASH TABLE INSERT (X-only variant for KernelB split architecture)
// Same as industrial_hash_table_insert but takes uint256_t x directly
// instead of Point_Device_Affine*. Used when only x-coordinate is available.
// Returns: 0 = inserted, 1 = collision found
// ============================================================================
__device__ int industrial_hash_table_insert_xonly(
    GPUHashTable* table,
    const uint256_t* dp_x,
    const uint256_t* distance,
    int is_wild,
    uint256_t* solution,
    int* collision_found)
{
    const uint64_t base  = ht_bucket_hash(*dp_x) % table->capacity;
    const uint64_t fp_lo = ht_fp_lo(*dp_x);   // 128-bit fingerprint
    const uint64_t fp_hi = ht_fp_hi(*dp_x);
    int probes = 0;

    atomicAdd(&g_ht_total_calls, 1ULL);

    while (probes < MAX_PROBES) {
        const uint64_t idx = (base + probes) % table->capacity;
        HashEntry* e = &table->entries[idx];
        int state = e->is_valid;

        if (state == ENTRY_FREE) {
            if (atomicCAS(&e->is_valid, ENTRY_FREE, ENTRY_LOCKED) == ENTRY_FREE) {
                e->fp_lo = fp_lo;
                e->fp_hi = fp_hi;
                e->dist[0] = distance->limbs[0];
                e->dist[1] = distance->limbs[1];
                e->dist[2] = distance->limbs[2];
                e->dist[3] = distance->limbs[3];
                e->is_wild = is_wild;
                __threadfence();
                e->is_valid = ENTRY_VALID;
                atomicAdd((unsigned long long*)table->size, 1ULL);
                atomicAdd(&g_ht_new_insert, 1ULL);
                return 0;
            }
            state = e->is_valid;
        }

        if (state == ENTRY_VALID) {
            if (e->fp_lo == fp_lo && e->fp_hi == fp_hi) {
                // Compare type only (bits 0-1), ignoring inv_flag (bit 2)
                int type_existing = e->is_wild & 0x03;
                int type_new      = is_wild & 0x03;
                if (type_existing == type_new) {
                    atomicAdd(&g_ht_dup_same, 1ULL);
                    return 0;
                }

                atomicAdd(&g_ht_dup_diff_collision, 1ULL);
                uint256_t entry_dist = {e->dist[0], e->dist[1], e->dist[2], e->dist[3]};
                if (table->collision_count)
                    atomicAdd((unsigned long long*)table->collision_count, 1ULL);
                // Claim a record slot. Every collision is kept, not just the
                // first — see MAX_COLLISION_RECORDS in gpu_hash_table.h.
                int slot = atomicAdd(collision_found, 1);
                if (slot < MAX_COLLISION_RECORDS) {
                    uint256_t* rec = &solution[slot * COLLISION_RECORD_SLOTS];
                    for (int li = 0; li < 4; ++li)
                        rec[0].limbs[li] = entry_dist.limbs[li];
                    for (int li = 0; li < 4; ++li)
                        rec[1].limbs[li] = distance->limbs[li];
                    rec[2].limbs[0] = (uint64_t)type_existing;
                    rec[2].limbs[1] = (uint64_t)type_new;
                    rec[2].limbs[2] = (uint64_t)((e->is_wild >> 2) & 1);   // existing inv
                    rec[2].limbs[3] = (uint64_t)((is_wild >> 2) & 1);      // new inv
                    // Direct X match: both sides are on the identity orbit.
                    rec[3].limbs[0] = 0;
                    rec[3].limbs[1] = (uint64_t)(uint32_t)(e->is_wild >> 3);   // existing kang id
                    rec[3].limbs[2] = (uint64_t)(uint32_t)(is_wild >> 3);      // new kang id
                    rec[3].limbs[3] = 0;
                    __threadfence();
                }
                return 1;
            }
        }

        ++probes;
    }
    atomicAdd(&g_ht_probe_exhausted, 1ULL);
    return 0;
}
