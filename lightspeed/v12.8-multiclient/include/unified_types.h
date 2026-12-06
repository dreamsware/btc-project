#pragma once
#ifndef __host__
#define __host__
#endif
#ifndef __device__
#define __device__
#endif
#ifndef __global__
#define __global__
#endif

#include <stdint.h>
#include <string>

// ======================================================
// 256-bit integer
// ======================================================
struct uint256_t {
    uint64_t limbs[4];
};

// Equality (element-wise)
__host__ __device__ inline bool operator==(const uint256_t& a, const uint256_t& b) {
    return (a.limbs[0] == b.limbs[0] &&
            a.limbs[1] == b.limbs[1] &&
            a.limbs[2] == b.limbs[2] &&
            a.limbs[3] == b.limbs[3]);
}

__host__ __device__ inline bool operator!=(const uint256_t& a, const uint256_t& b) {
    return !(a == b);
}

// Lexicographic comparison treating limbs[3] as MSB
__host__ __device__ inline bool operator<(const uint256_t& a, const uint256_t& b) {
    if (a.limbs[3] != b.limbs[3]) return a.limbs[3] < b.limbs[3];
    if (a.limbs[2] != b.limbs[2]) return a.limbs[2] < b.limbs[2];
    if (a.limbs[1] != b.limbs[1]) return a.limbs[1] < b.limbs[1];
    return a.limbs[0] < b.limbs[0];
}

__host__ __device__ inline bool operator>(const uint256_t& a, const uint256_t& b) {
    return b < a;
}

__host__ __device__ inline bool operator<=(const uint256_t& a, const uint256_t& b) {
    return !(b < a);
}

__host__ __device__ inline bool operator>=(const uint256_t& a, const uint256_t& b) {
    return !(a < b);
}

// ======================================================
// Affine point (device)
// ======================================================
struct Point_Device_Affine {
    uint256_t x;
    uint256_t y;
};

// ======================================================
// Jacobian point (base type) — aligned + padded
// ======================================================
struct alignas(8) Point_Jacobian {
    uint256_t x;          // 32 bytes
    uint256_t y;          // 32 bytes
    uint256_t z;          // 32 bytes
    uint32_t  is_infinity; // 4 bytes
    uint32_t  _pad;        // 4 bytes → totale 104 bytes (multiplo di 8)
};

// ======================================================
// Jacobian point (device)
// ======================================================
typedef Point_Jacobian Point_Device_Jacobian;

// ======================================================
// Affine point (CPU)
// ======================================================
struct CPUECPoint {
    uint256_t x;
    uint256_t y;
};

// ======================================================
// Kangaroo configuration (HOST SIDE)
// ======================================================
struct Config {
    std::string public_key_hex;

    uint256_t range_start;
    uint256_t range_end;

    uint64_t dp_modulus;
    int      max_hops;

    int num_tame;
    int num_wild;

    int kangaroos;

    uint256_t known_private_key;

    int log_n_round;

    int block_size;
    int num_blocks;
    int sm_count;

    long long hash_capacity;

    std::string stride_raw = "AUTO";

    uint32_t dp_check_interval;   // ogni quanti step fare il DP test

    bool     affine_auto;         // true = AUTO, false = manuale

    uint32_t affine_interval;     // intervallo conversione affine se non AUTO

    int jump_table_size = 512;    // SOTA: 512 entries (RCKangaroo JMP_CNT=512)
    uint64_t jump_table_seed = 0;  // random seed for jump table PRNG (0 = time-based)

    int num_gpus = 0;             // 0 = auto-detect via cudaGetDeviceCount

    int checkpoint_interval = 900; // checkpoint every N seconds (0 = disabled, default 900 = 15 min)

    int kangaroos_per_thread = 16;  // SOTA: K=16, amortizes field_inv over 16 kangaroos

    int steps_per_cycle = 1024;    // SOTA: 1024 hops per cycle (reduces kernel launch overhead)

    bool dp_auto = false;         // true = compute DP_MODULUS from RCKangaroo formula (overrides dp_modulus)
    double dp_overhead_target = 0.25;  // target overhead ratio for auto DP calculation (0.125-1.0)

    bool use_cpu_hash_only = false;   // RCKangaroo-style: CPU hash table only, no GPU hash (for >64-bit)
    int dp_stream_interval = 4;       // Stream DPs to CPU every N cycles (default 4 = every 1024 hops with 256 steps/cycle)

    // Network distributed mode (client connects to server for DP collection)
    std::string server_address;       // "host:port" — empty = standalone mode
    int net_batch_size = 4096;        // DPs per network batch
    int net_stats_interval = 30;      // seconds between stats reports to server
};

