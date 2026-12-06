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

// Compact hash table entry (32 bytes). Uses a 64-bit fingerprint of the
// affine X coordinate instead of the full 64-byte point. False positive
// rate is ~2^-64 per comparison — negligible over the algorithm's lifetime.
// Distance stored as 128 bits (sufficient for ranges up to 128 bits).
struct HashEntry {
    int32_t  is_valid;      // 4 bytes: ENTRY_FREE / LOCKED / VALID
    int32_t  is_wild;       // 4 bytes: bits 0-1 = type (0 tame, 1 wild+, 2 wild-), bit 2 = inv_flag
    uint64_t fingerprint;   // 8 bytes: low 64 bits of affine X
    uint64_t dist_lo;       // 8 bytes: distance.limbs[0]
    uint64_t dist_hi;       // 8 bytes: distance.limbs[1]
};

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

