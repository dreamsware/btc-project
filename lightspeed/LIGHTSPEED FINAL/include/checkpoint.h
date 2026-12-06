#pragma once
#ifndef CHECKPOINT_H
#define CHECKPOINT_H

#include "gpu_context.h"
#include "cpu_hash_table.h"
#include "unified_types.h"
#include <vector>
#include <string>
#include <cstdint>

// Global state saved/restored across checkpoint boundaries
struct CheckpointGlobalState {
    int    rounds;
    double total_hops;
    double total_time_ms;
    int    display_rounds;
    double elapsed_seconds;   // wall-clock elapsed since original start
};

// Binary file header (written first, fixed layout)
struct CheckpointFileHeader {
    char     magic[4];           // "LSCK"
    uint32_t version;            // 1
    int32_t  num_gpus;
    int32_t  rounds;
    double   total_hops;
    double   total_time_ms;
    int32_t  display_rounds;
    int32_t  _pad0;
    double   elapsed_seconds;
    int64_t  timestamp;          // time(NULL) when saved
    uint256_t range_start;       // compatibility check
    uint256_t range_end;         // compatibility check
    uint64_t dp_modulus;
    int64_t  hash_capacity;
    int32_t  total_num_tame;
    int32_t  total_num_wild;
};

// Per-GPU section header (precedes raw Kangaroo data)
struct CheckpointGPUSection {
    int32_t  device_id;
    int32_t  kangaroos_count;
    int32_t  num_tame;
    int32_t  num_wild;
    int32_t  hash_epoch;
    int32_t  _pad0;
    uint64_t cum_dps;
};

// Save full state to disk. Returns true on success.
// Uses atomic write (tmp file + rename) to prevent corruption.
bool checkpoint_save(const std::string& filepath,
                     const std::vector<GPUContext>& gpus,
                     const Config& config,
                     const CheckpointGlobalState& global_state,
                     const CPUHashTable* cpu_ht);

// Check if a compatible checkpoint file exists.
// Returns true if file exists AND is compatible with current config.
bool checkpoint_exists(const std::string& filepath, const Config& config);

// Load state from disk. Returns true on success.
// Restores kangaroo device memory, per-GPU stats, CPU hash table, global state.
bool checkpoint_load(const std::string& filepath,
                     std::vector<GPUContext>& gpus,
                     const Config& config,
                     CheckpointGlobalState& global_state,
                     CPUHashTable* cpu_ht);

// Generate checkpoint file path from config (uses public key for uniqueness)
std::string checkpoint_filepath(const Config& config);

#endif // CHECKPOINT_H
