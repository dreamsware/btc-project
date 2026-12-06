#include <iostream>
#include <cstdio>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <algorithm>
#include <cuda_runtime.h>
#include "unified_types.h"
#include "hex_utils.h"
#include "main_helpers.h"


void checkCudaErrors(cudaError_t err, const char *file, int line) {
    if (err != cudaSuccess) {
        std::cerr << "\nCUDA Error: " << cudaGetErrorString(err)
                  << " at " << file << ":" << line << std::endl;
        exit(EXIT_FAILURE);
    }
}

std::string formatNumberWithCommas(long long num) {
    std::string s = std::to_string(num);
    int insert_pos = s.length() - 3;

    while (insert_pos > 0) {
        s.insert(insert_pos, ",");
        insert_pos -= 3;
    }

    return s;
}

void print_device_info(int device_id) {
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, device_id);

    std::cout 
        << "Using Device " << device_id << ": " << prop.name
        << ", CUDA Cores: " << formatNumberWithCommas(prop.multiProcessorCount * 128)
        << ", Global Memory: " 
        << formatNumberWithCommas(prop.totalGlobalMem / (1024 * 1024)) << " MB"
        << std::endl;
}

std::string uint256_to_hex(const uint256_t& val) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0');

    ss << std::setw(16) << val.limbs[3];
    ss << std::setw(16) << val.limbs[2];
    ss << std::setw(16) << val.limbs[1];
    ss << std::setw(16) << val.limbs[0];

    return ss.str();
}

// ============================================================================
// DP_MODULUS and kangaroo-count sizing.
//
// The old version sized DP_MODULUS from memory alone, with a safety factor of
// 50 (i.e. fill the table to 1/20 of capacity). That is catastrophically
// expensive, because DP_MODULUS also drives the *work* overhead:
//
//     overhead ratio = num_kangaroos * DP_MODULUS / sqrt(N)
//     total work     = (K_SOTA + ratio) * sqrt(N)
//
// With safety=50 on a 24 GB card the auto-sizer picked DP_MODULUS = 2^47 with
// 36M kangaroos: ratio 48.6, i.e. K_effective ~= 49.7 against RCKangaroo's
// 1.15 — about 43x more work — while leaving the hash table at 1.3% fill and
// letting only 2.4% of kangaroos ever emit a single DP.
//
// This version balances BOTH constraints:
//   1. DP_MODULUS as SMALL as memory allows (fill the table to TARGET_FILL),
//      because smaller DP_MODULUS means lower overhead.
//   2. Then cap the kangaroo count so the overhead ratio stays at
//      TARGET_RATIO, since ratio scales linearly with the kangaroo count.
//
// Result on 24 GB: DP_MODULUS = 2^43, ~3M kangaroos, K_effective ~= 1.40.
// ============================================================================

// Expected operations to solve, in units of sqrt(N), for the SOTA method.
static const double K_SOTA = 1.15;

// Fill the hash table to this fraction at solve time. Must stay well below
// the 0.85 refresh threshold in main.cu, which discards accumulated DPs.
static const double TARGET_FILL = 0.40;

// Target overhead ratio. RCKangaroo's published table:
//   0.125 -> 4.0% overhead   0.25 -> 7.7%   0.50 -> 14.5%
//   1.000 -> 26.0%           4.00 -> 71.0%
static const double TARGET_RATIO = 0.25;

static int uint256_bit_length(const uint256_t& v) {
    for (int i = 3; i >= 0; i--) {
        if (v.limbs[i] != 0)
            return i * 64 + (64 - __builtin_clzll(v.limbs[i]));
    }
    return 0;
}

uint64_t calculate_optimal_dp_modulus(const uint256_t& range_width,
                                       int dp_check_interval,
                                       long long hash_capacity,
                                       long long num_kangaroos,
                                       long long* out_max_kangaroos) {
    if (out_max_kangaroos) *out_max_kangaroos = num_kangaroos;

    int bit_length = uint256_bit_length(range_width);
    if (bit_length == 0) return 4;

    // The symmetry method halves the interval actually searched, so the
    // relevant square root is over range_width/2, not range_width.
    double sqrt_n = pow(2.0, (bit_length - 1) / 2.0);

    // --- 1. Smallest DP_MODULUS whose DP count still fits the table ---
    double dp_budget = TARGET_FILL * (double)hash_capacity;
    double min_dp = (K_SOTA * sqrt_n) / (dp_budget * (double)dp_check_interval);

    uint64_t dp = 4;
    while ((double)dp < min_dp) dp <<= 1;

    // --- 2. Cap the kangaroo count so the overhead ratio stays on target ---
    if (out_max_kangaroos && num_kangaroos > 0) {
        double max_kang = TARGET_RATIO * sqrt_n / (double)dp;
        if (max_kang < 1.0) max_kang = 1.0;
        if (max_kang < (double)num_kangaroos)
            *out_max_kangaroos = (long long)max_kang;
    }

    double dps      = K_SOTA * sqrt_n / ((double)dp * (double)dp_check_interval);
    long long kang  = out_max_kangaroos ? *out_max_kangaroos : num_kangaroos;
    double ratio    = (double)kang * (double)dp / sqrt_n;

    fprintf(stderr,
            "[DP_SIZING] range=%d bit  sqrt(N)=%.3e  DP_MODULUS=2^%.0f\n",
            bit_length, sqrt_n, log2((double)dp));
    fprintf(stderr,
            "[DP_SIZING] DPs at solve=%.3e  table fill=%.1f%%  kangaroos=%lld\n",
            dps, 100.0 * dps / (double)hash_capacity, kang);
    fprintf(stderr,
            "[DP_SIZING] overhead ratio=%.3f  ->  K_effective=%.2f  (SOTA=1.15)\n",
            ratio, K_SOTA + ratio);
    if (num_kangaroos > 0 && kang < num_kangaroos) {
        fprintf(stderr,
                "[DP_SIZING] kangaroo count capped %lld -> %lld to hold the ratio;\n"
                "[DP_SIZING]   more kangaroos would ADD work, not remove it.\n",
                num_kangaroos, kang);
    }

    return dp;
}

