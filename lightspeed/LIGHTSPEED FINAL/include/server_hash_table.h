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

// Server-side DP entry (64 bytes with padding)
struct ServerDPEntry {
    uint64_t fp_lo;
    uint64_t fp_hi;
    uint64_t dist[4];
    int32_t  is_wild;       // bits 0-1: type, bit 2: inv_flag
    int32_t  gpu_id;        // client_id * 1000 + local_gpu_id
    bool     occupied;
};

// Returned when a tame/wild collision is found
struct CollisionInfo {
    uint64_t ex_dist[4];
    int32_t  ex_is_wild;
    int32_t  ex_gpu_id;
    uint64_t in_dist[4];
    int32_t  in_is_wild;
    int32_t  in_gpu_id;
};

// Open-addressing table over the full 128-bit fingerprint, same semantics as
// CPUHashTable in the solver: same-type matches are ignored, a tame/wild
// (or wild+/wild-) match is a collision. One writer (the inserter thread);
// the mutex only protects against the stats/checkpoint threads.
class ServerHashTable {
public:
    explicit ServerHashTable(size_t capacity);

    // false = inserted (or ignored), true = collision, info filled
    bool insert_and_check(const DPExportNetEntry& dp, CollisionInfo& info);

    size_t size()     const { return count_.load(); }
    size_t capacity() const { return capacity_; }

    bool save_checkpoint(const std::string& filepath) const;
    bool load_checkpoint(const std::string& filepath);

    std::atomic<uint64_t> total_inserts{0};
    std::atomic<uint64_t> total_collisions{0};
    std::atomic<uint64_t> total_dropped{0};   // table too full: DP not stored

private:
    std::vector<ServerDPEntry> entries_;
    size_t capacity_;
    std::atomic<size_t> count_{0};
    mutable std::mutex mtx_;
};

#endif // SERVER_HASH_TABLE_H
