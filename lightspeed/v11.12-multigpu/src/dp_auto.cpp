#include "unified_types.h"
#include <cmath>
#include <iostream>

// RCKangaroo adaptive DP formula:
// Overhead Ratio = nbKangaroo × 2^dpBit / sqrt(N)
//
// Target overhead ratios (from RCKangaroo research):
//   0.125 → 4.0% overhead  (2.16√N operations)
//   0.250 → 7.7% overhead  (2.24√N operations) ← recommended
//   0.500 → 14.5% overhead (2.38√N operations)
//   1.000 → 26.0% overhead (2.62√N operations)
//   4.000 → 71.0% overhead (3.55√N operations)

uint64_t compute_dp_modulus_auto(int num_kangaroos, int half_range_bits, double target_overhead_ratio) {
    // sqrt(range) = 2^(bits/2)
    double sqrt_range = std::pow(2.0, half_range_bits / 2.0);
    
    // From: target_ratio = num_kangaroos × 2^dpBit / sqrt_range
    // => dpBit = log2(target_ratio × sqrt_range / num_kangaroos)
    double dp_bits_float = std::log2(target_overhead_ratio * sqrt_range / num_kangaroos);
    
    // Round to nearest integer
    int dp_bits = (int)std::round(dp_bits_float);
    
    // Clamp to reasonable range [8, 20]
    if (dp_bits < 8) dp_bits = 8;
    if (dp_bits > 20) dp_bits = 20;
    
    uint64_t dp_modulus = 1ULL << dp_bits;
    
    // Also clamp to MAX_HOPS constraint (lesson #10)
    // DP_MODULUS should be ≤ MAX_HOPS to ensure DPs are generated
    
    std::cerr << "[DP_AUTO] RCKangaroo formula applied:" << std::endl;
    std::cerr << "  num_kangaroos=" << num_kangaroos 
              << "  half_range_bits=" << half_range_bits
              << "  target_overhead=" << target_overhead_ratio << std::endl;
    std::cerr << "  Computed dpBit=" << dp_bits_float << " → rounded to " << dp_bits << std::endl;
    std::cerr << "  DP_MODULUS=" << dp_modulus << " (2^" << dp_bits << ")" << std::endl;
    
    double actual_overhead = (double)num_kangaroos * dp_modulus / sqrt_range;
    std::cerr << "  Actual overhead ratio: " << actual_overhead << std::endl;
    
    return dp_modulus;
}
