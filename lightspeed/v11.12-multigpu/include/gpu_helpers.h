#pragma once
#include <string>
#include <sstream>
#include <iomanip>
#include <cuda_runtime.h>
#include "unified_types.h"
#include "gpu_hash_table.h"

// ------------------ Formatting ------------------
inline std::string uint256_to_hex(const uint256_t& v) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0')
        << std::setw(16) << v.limbs[3]
        << std::setw(16) << v.limbs[2]
        << std::setw(16) << v.limbs[1]
        << std::setw(16) << v.limbs[0];
    return oss.str();
}

// ------------------ Hash table helpers ------------------
inline void init_gpu_hash_table(GPUHashTable* table, size_t size) {
    cudaMalloc(&table->entries, size * sizeof(HashEntry));
    cudaMalloc(&table->size, sizeof(int));
    cudaMalloc(&table->collision_count, sizeof(unsigned long long));
    cudaMemset(table->entries, 0, size * sizeof(HashEntry));
    cudaMemset(table->size, 0, sizeof(int));
    cudaMemset(table->collision_count, 0, sizeof(unsigned long long));
}

inline void free_gpu_hash_table(GPUHashTable* table) {
    if (table->entries) cudaFree(table->entries);
    if (table->size) cudaFree(table->size);
    if (table->collision_count) cudaFree(table->collision_count);
}

// ------------------ Curve constants (host copies) ------------------
inline uint256_t get_secp256k1_order() {
    return uint256_t{{
        0xBFD25E8CD0364141ULL,
        0xBAAEDCE6AF48A03BULL,
        0xFFFFFFFFFFFFFFFEULL,
        0xFFFFFFFFFFFFFFFFULL
    }};
}

inline Point_Device_Jacobian get_secp256k1_generator_jac() {
    Point_Device_Jacobian g;
    g.x = uint256_t{{
        0x59F2815B16F81798ULL, // LSB
        0x029BFCDB2DCE28D9ULL,
        0x55A06295CE870B07ULL,
        0x79BE667EF9DCBBACULL  // MSB
    }};
    g.y = uint256_t{{
        0x9C47D08FFB10D4B8ULL, // LSB
        0xFD17B448A6855419ULL,
        0x5DA4FBFC0E1108A8ULL,
        0x483ADA7726A3C465ULL  // MSB
    }};
    g.z = uint256_t{{1,0,0,0}};
    g.is_infinity = 0;
    return g;
}


// Placeholder parser (replace with real compressed/uncompressed parser if you have one)
inline Point_Device_Jacobian load_public_key_jac(const std::string&) {
    // For wiring; return non-zero point so kernels run.
    return get_secp256k1_generator_jac();
}

// ------------------ Autoscaler ------------------
// Pick DP modulus so DPs/round ≈ (hash_table_size / target_load_divisor)
inline uint64_t autoscale_dp_modulus(uint64_t kangaroos,
                                     uint64_t hops_per_round,
                                     uint64_t hash_table_size,
                                     uint64_t target_load_divisor = 4,
                                     uint64_t min_dp_pow2 = 10,   // min 1024
                                     uint64_t max_dp_pow2 = 20) { // max 2^20
    if (target_load_divisor == 0) target_load_divisor = 4;
    // desired DPs per round
    double max_inserts = double(hash_table_size) / double(target_load_divisor);
    double dp = double(kangaroos) * double(hops_per_round) / max_inserts;
    if (dp < 1.0) dp = 1.0;

    // round up to next power of two within [2^min, 2^max]
    uint64_t d = 1;
    while (d < (uint64_t)dp) d <<= 1;
    uint64_t minv = (1ULL << min_dp_pow2), maxv = (1ULL << max_dp_pow2);
    if (d < minv) d = minv;
    if (d > maxv) d = maxv;
    return d;
}
struct GSPlan {
    uint64_t kangaroos;      // N_k
    uint64_t table_entries;  // T
    uint64_t dp_modulus;     // power of two
    uint32_t hops_per_round; // H
    uint32_t decorrel_steps; // K (seed decorrelation)
    uint32_t tame_seeds;     // N_SEEDS
};

// Round up to next power of 2
static inline uint64_t next_pow2(uint64_t x) {
    if (x <= 1) return 1;
    --x; x |= x>>1; x |= x>>2; x |= x>>4; x |= x>>8; x |= x>>16; x |= x>>32;
    return x + 1;
}

static inline uint64_t clamp_pow2(uint64_t x, uint64_t min_pow2, uint64_t max_pow2) {
    uint64_t p = next_pow2(x);
    if (p < (1ULL << min_pow2)) p = (1ULL << min_pow2);
    if (p > (1ULL << max_pow2)) p = (1ULL << max_pow2);
    return p;
}
#include "kangaroo_types.h"
GSPlan plan_gaudry_schost_params(
    uint64_t vram_bytes,           // total VRAM on this GPU
    double   headroom_gb = 3.0,    // reserve
    uint32_t bytes_per_kang = 160, // 128..160
    uint32_t bytes_per_entry = 64, // table entry
    uint32_t hops_per_round = 2048,// H
    uint32_t decorrel_steps = 32,  // K
    uint32_t tame_seeds = 16384    // N_SEEDS
) {
    GSPlan p{};
    const uint64_t headroom = (uint64_t)(headroom_gb * 1024.0 * 1024.0 * 1024.0);
    const uint64_t usable   = (vram_bytes > headroom) ? (vram_bytes - headroom) : (uint64_t)(0.8 * vram_bytes);

    // Split usable: ~65% kangaroos, ~35% table
    const double frac_k = 0.65;
    const double frac_t = 0.35;

    uint64_t budget_k = (uint64_t)(usable * frac_k);
    uint64_t budget_t = (uint64_t)(usable * frac_t);

    uint64_t max_k      = budget_k / bytes_per_kang;
    uint64_t max_entries= budget_t / bytes_per_entry;

    // Table as pow2 between 2^20 and 2^26 (1M..67M)
    uint64_t T = clamp_pow2(max_entries, 20, 26);

    // Kangaroos: keep a little cushion (95%)
    uint64_t N_k = (uint64_t)(max_k * 0.95);
    if (N_k < 4096) N_k = 4096; // floor

    // dp_modulus so DPs/round ~ T/10
    const double target_inserts = (double)T / 10.0;
    double dp = (double)N_k * (double)hops_per_round / target_inserts;
    if (dp < 1.0) dp = 1.0;
    uint64_t dp_mod = clamp_pow2((uint64_t)dp, 10, 26); // 2^10..2^26

    p.kangaroos      = N_k;
    p.table_entries  = T;
    p.dp_modulus     = dp_mod;
    p.hops_per_round = hops_per_round;
    p.decorrel_steps = decorrel_steps;
    p.tame_seeds     = tame_seeds;
    return p;
}

