#pragma once
#ifndef CPU_HASH_TABLE_H
#define CPU_HASH_TABLE_H

#include "gpu_context.h"
#include <vector>
#include <cstddef>
#include <cstdint>

// Host-side entry for cross-GPU DP merging
struct CPUDPEntry {
    uint64_t fp_lo;         // affine X limbs[1]
    uint64_t fp_hi;         // affine X limbs[2]
    uint64_t dist[4];       // distance mod n, full 256-bit
    int32_t  is_wild;       // bits 0-1: type (0=tame, 1=wild+, 2=wild-), bit 2: inv_flag
    int32_t  gpu_id;
    bool     occupied;
};

// Open-addressing hash table on host for cross-GPU collision detection.
// Each GPU exports its DPs; the host inserts them here and checks for
// tame-wild collisions across different GPUs.
class CPUHashTable {
public:
    CPUHashTable(size_t capacity);

    // Insert a DP entry. Returns:
    //   -1  = inserted (no collision)
    //   >=0 = cross-GPU tame-wild collision found; value is the gpu_id
    //         of the existing entry that collided
    int insert_and_check(const DPExportEntry& dp);

    void   clear();
    size_t size()     const { return count_; }
    size_t capacity() const { return capacity_; }

    // Retrieve the colliding entry (valid after insert_and_check returns >= 0)
    const CPUDPEntry& get_collision_entry() const { return collision_entry_; }

    // Checkpoint: extract all occupied entries as DPExportEntry (for serialization)
    void get_occupied_entries(std::vector<DPExportEntry>& out) const;

private:
    std::vector<CPUDPEntry> entries_;
    size_t capacity_;
    size_t count_;
    CPUDPEntry collision_entry_;  // last colliding entry
};

#endif // CPU_HASH_TABLE_H
