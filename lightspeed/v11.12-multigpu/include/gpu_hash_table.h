#pragma once
#ifndef GPU_HASH_TABLE_H
#define GPU_HASH_TABLE_H

#include "unified_types.h"
#include "kangaroo_types.h"

// HASH_TABLE_SIZE è deprecato e NON deve essere usato.
// La dimensione della tabella è ora solo dinamica tramite GPUHashTable::capacity.
// Se qualche file lo definisce, lo annulliamo per evitare usi accidentali.
#ifdef HASH_TABLE_SIZE
#undef HASH_TABLE_SIZE
#endif

// Entry state values (must match kernels)
#ifndef ENTRY_FREE
#define ENTRY_FREE   0
#endif
#ifndef ENTRY_LOCKED
#define ENTRY_LOCKED 1
#endif
#ifndef ENTRY_VALID
#define ENTRY_VALID  2
#endif

// Maximum linear probing attempts (tunable)
#ifndef MAX_PROBES
#define MAX_PROBES 64
#endif

// ---------------------------------------------------------------------------
// Collision records.
//
// The kernels used to publish collisions with
//     if (atomicCAS(collision_found, 0, 1) == 0) { ...write solution... }
// which let exactly ONE collision per round be examined and silently threw
// away every other one. If the first collision of a round was a degenerate
// WILD+/WILD- mirror merge and the second was the genuine solution, the
// solution was discarded unexamined.
//
// Now `collision_found` is an atomic SLOT COUNTER, not a boolean: each
// collision claims its own record. The host resolves them all and stops at
// the first that verifies against k*G. Non-zero still means "collisions
// happened", so every existing `if (flag)` test keeps working.
//
// Layout per record (4 uint256_t):
//   [0] distance of the entry already in the table
//   [1] distance of the incoming kangaroo
//   [2] limbs = {type_existing, type_new, inv_existing, inv_new}
//   [3] limbs = {glv_orbit, kang_id_existing, kang_id_new, unused}
// ---------------------------------------------------------------------------
#define COLLISION_RECORD_SLOTS 4
#define MAX_COLLISION_RECORDS  64

// Hash table entry (56 bytes).
//
// FINGERPRINT — 128 bits taken from limbs[1] and limbs[2] of the affine X.
// limbs[0] must NOT be used: the DP test is (x.limbs[0] & (dp_modulus-1)) == 0,
// so every stored DP has its low dp_bits zeroed. A fingerprint built on
// limbs[0] therefore carries only (64 - dp_bits) bits of entropy — with the
// auto-sized dp_modulus (~2^46) that is 18 bits, i.e. spurious cross-type
// matches become certain by pigeonhole long before the table fills.
// limbs[1..2] are untouched by the DP mask and give the full 128 bits.
//
// DISTANCE — full 256 bits. The kernels reduce the signed 192-bit walk
// distance mod n (dist192_to_mod_n), so a negative distance is stored as
// n - |d|, a value just under 2^256. Truncating to 128 (or even 192) bits
// corrupts it, and a corrupted distance turns a genuine collision into a
// wrong private key.
struct HashEntry {
    int32_t  is_valid;      // 4 bytes: ENTRY_FREE / LOCKED / VALID
    int32_t  is_wild;       // 4 bytes: bits 0-1 = type (0 tame, 1 wild+, 2 wild-), bit 2 = inv_flag
    uint64_t fp_lo;         // 8 bytes: affine X limbs[1]
    uint64_t fp_hi;         // 8 bytes: affine X limbs[2]
    uint64_t dist[4];       // 32 bytes: distance mod n, full 256-bit
};

static_assert(sizeof(HashEntry) == 56,
              "HashEntry must stay 56 bytes: 128-bit fingerprint + 256-bit distance");

// ---------------------------------------------------------------------------
// Fingerprint and bucket hash — single definition shared by every table
// (GPU insert, GPU x-only insert, GLV lookup, host cross-GPU table).
// Keeping these in one place is what prevents the limbs[0] regression from
// creeping back into one of the copies.
// ---------------------------------------------------------------------------
__host__ __device__ inline uint64_t ht_fp_lo(const uint256_t& x) { return x.limbs[1]; }
__host__ __device__ inline uint64_t ht_fp_hi(const uint256_t& x) { return x.limbs[2]; }

// Bucket hash: mixes limbs[1..3] (never limbs[0], for the reason above)
// through the murmur3 finalizer.
__host__ __device__ inline uint64_t ht_bucket_hash(const uint256_t& x) {
    uint64_t h = x.limbs[1] ^ (x.limbs[2] << 13) ^ (x.limbs[3] >> 7);
    h ^= h >> 33; h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

// Descriptor passed to kernels (resides in device memory or managed memory)
struct GPUHashTable {
    HashEntry*          entries;          // device pointer
    unsigned long long* size;             // device pointer
    unsigned long long* collision_count;  // device pointer
    uint64_t            dp_modulus;       // DP modulus
    uint64_t            capacity;         // REAL table size (dynamic)
};

// Host helper: compute required allocation size for entries
static inline size_t gpu_hash_table_entries_bytes(size_t table_size) {
    return table_size * sizeof(HashEntry);
}

#endif // GPU_HASH_TABLE_H

