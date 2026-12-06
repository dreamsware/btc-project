#pragma once
#ifndef SERVER_HASH_TABLE_H
#define SERVER_HASH_TABLE_H

#include "net_types.h"
#include <vector>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <atomic>
#include <string>

// ============================================================================
// Server-side DP entry — stored in hash table (40 bytes)
// ============================================================================
struct ServerDPEntry {
    uint64_t fingerprint;   // low 64 bits of affine X (original, not GLV-rotated)
    uint64_t dist_lo;
    uint64_t dist_hi;
    int32_t  is_wild;       // bits 0-1: type, bit 2: inv_flag
    int32_t  gpu_id;        // client_id * 1000 + local_gpu_id
    bool     occupied;
};

// ============================================================================
// CollisionInfo — returned when a cross-type collision is found
// ============================================================================
struct CollisionInfo {
    // Existing entry in hash table
    uint64_t ex_dist_lo;
    uint64_t ex_dist_hi;
    int32_t  ex_is_wild;
    int32_t  ex_gpu_id;

    // Incoming entry
    uint64_t in_dist_lo;
    uint64_t in_dist_hi;
    int32_t  in_is_wild;
    int32_t  in_gpu_id;

    // Full affine X of incoming (for verification)
    uint256_t in_affine_x;
};

// ============================================================================
// ServerHashTable — open-addressing hash table with GLV 3x lookup
//
// For each incoming DP with affine_x:
//   1. fp = affine_x.limbs[0]  (original)
//   2. fp_beta = field_mul(affine_x, BETA, P).limbs[0]  (GLV rotation 1)
//   3. fp_beta2 = field_mul(affine_x, BETA2, P).limbs[0]  (GLV rotation 2)
// Lookup all 3 fingerprints for cross-type collision.
// Insert under original fingerprint only.
// ============================================================================
class ServerHashTable {
public:
    explicit ServerHashTable(size_t capacity);

    // Insert a DP with GLV 3x lookup. Returns:
    //   false = inserted, no collision
    //   true  = collision found, info filled
    bool insert_with_glv(const DPExportNetEntry& dp, CollisionInfo& info);

    // Simple lookup only (no insert). Returns true if fingerprint exists
    // as cross-type entry.
    bool lookup_only(uint64_t fingerprint, int is_wild_type, ServerDPEntry& out) const;

    void   clear();
    size_t size()     const { return count_.load(); }
    size_t capacity() const { return capacity_; }

    // Checkpoint: serialize all entries to binary
    bool save_checkpoint(const std::string& filepath) const;
    bool load_checkpoint(const std::string& filepath);

    // Stats
    std::atomic<uint64_t> total_inserts{0};
    std::atomic<uint64_t> total_collisions{0};
    std::atomic<uint64_t> total_glv_hits{0};    // collisions via beta/beta2 path

private:
    // Core insert/lookup on a single fingerprint
    bool insert_entry(uint64_t fingerprint, const DPExportNetEntry& dp, CollisionInfo& info);
    bool lookup_entry(uint64_t fingerprint, int is_wild_type, ServerDPEntry& out) const;

    // CPU field multiplication: result = (a * b) mod P, where a and b are 256-bit
    static uint256_t cpu_field_mul(const uint256_t& a, const uint256_t& b);

    std::vector<ServerDPEntry> entries_;
    size_t capacity_;
    std::atomic<size_t> count_{0};

    // Stripe locks: 256 mutexes covering table regions
    static constexpr int NUM_LOCKS = 256;
    mutable std::mutex locks_[NUM_LOCKS];
    std::mutex& lock_for(size_t idx) const {
        return locks_[idx % NUM_LOCKS];
    }
};

#endif // SERVER_HASH_TABLE_H
