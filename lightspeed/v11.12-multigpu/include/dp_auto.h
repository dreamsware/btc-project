#pragma once
#include <stdint.h>

// Compute optimal DP_MODULUS using RCKangaroo's adaptive formula
// target_overhead_ratio: 0.125 (low overhead) to 1.0 (high overhead)
//   Recommended: 0.25 (7.7% overhead)
uint64_t compute_dp_modulus_auto(int num_kangaroos, int half_range_bits, double target_overhead_ratio);
