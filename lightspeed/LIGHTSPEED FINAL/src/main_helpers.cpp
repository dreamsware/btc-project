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
// That version then over-corrected: it picked DP_MODULUS as SMALL as memory
// allows, to fill the table to TARGET_FILL, and capped the kangaroo count to
// hold the overhead ratio. Both halves are wrong, and v11.21 replaces them.
//
// WHY THE OLD POLICY WAS WRONG (measured 4 Sep 2026, puzzle #60 and #70,
// fixed herd of 2,228,208 kangaroos, one run per point):
//
//     DP        #60 time   #60 K     #60 GH/s   |   #70 time    #70 K
//     2^5         69.5 s   13.84      0.170     |
//     2^8         28.9 s    7.29      0.259     |
//     2^11        30.4 s    8.04      0.268     |
//     2^14        26.3 s    8.73      0.352     |   1170.7 s    15.87
//     2^17        15.3 s    7.63      0.748     |    450.0 s    14.81
//     2^20        17.9 s   22.84      1.674     |    371.5 s    16.32
//
// Two things the old model does not predict:
//   - Throughput rises ~10x with DP_MODULUS, because the DP path (hash insert
//     plus two GLV lookups) costs ~5.3x a hop. The old model counts hops only,
//     so this term is invisible to it and it walks straight into the worst end.
//   - The overhead term `num_kangaroos * DP / sqrt(N)` is NOT REAL on this
//     machine. It predicts K should rise from 1.9 to 386 between DP=2^8 and
//     DP=2^17 on #60. Measured K over that same span: flat at 7-9.
//
// On a real run the old policy picked DP_MODULUS = 32 for puzzle #60 and took
// 223.5 s, against 15.3 s at DP=2^17 — 14.6x, with the hash table sitting at
// 0.07% fill either way. The 3.5 GB table auto-sized from spare VRAM was the
// driver: a big table makes `min_dp` tiny, and DP was chosen to FILL it.
//
// THIS VERSION:
//   1. DP_MODULUS as LARGE as possible, subject to still producing
//      DP_TARGET_COUNT distinguished points. Bigger DP is strictly cheaper per
//      hop; the only thing it can break is having too few DPs to collide.
//   2. The table constraint stays, but only as a LOWER bound on DP — a larger
//      DP produces fewer DPs, so it always fits.
//   3. The kangaroo cap is now ADVISORY. It rested on the overhead-ratio model
//      above, which the measurement disproves, and enforcing it would cut the
//      herd to ~6k kangaroos and starve the GPU. The ratio is still printed.
// ============================================================================

// Expected operations to solve, in units of sqrt(N), for the SOTA method.
static const double K_SOTA = 1.15;

// Fill the hash table to this fraction at solve time. Must stay well below
// the 0.85 refresh threshold in main.cu, which discards accumulated DPs.
static const double TARGET_FILL = 0.40;

// Target overhead ratio. RCKangaroo's published table:
//   0.125 -> 4.0% overhead   0.25 -> 7.7%   0.50 -> 14.5%
//   1.000 -> 26.0%           4.00 -> 71.0%
// Kept for the printed diagnostic only; no longer enforced (see header).
static const double TARGET_RATIO = 0.25;

// Herd cap on small ranges: kangaroos <= sqrt(N) / HERD_DIVISOR. Measured on
// puzzle #60 at a fixed DP of 2^17, one run per point:
//
//     kangaroos     time      K_eff    GH/s
//       557,040     83.7 s    77.02    1.280   <- too few: K explodes
//     1,114,080     16.5 s     9.48    0.770   <- optimum, sqrt(N)/680
//     2,228,208     26.4 s    18.75    0.750
//     4,456,416     26.5 s    16.98    0.727
//     8,249,424     41.2 s    29.65    0.704   <- what VRAM auto-detect picks
//
// Both ends hurt and the middle is flat, so the divisor is a plateau, not a
// knife edge. On a real target this never binds: for a 140-bit range
// sqrt(N)/700 is ~1.2e18 kangaroos, far past any VRAM budget, and the herd is
// set by the card as before. It only bites on the small test puzzles, which is
// exactly where the VRAM-driven herd was 8x too large.
static const double HERD_DIVISOR = 700.0;

// Never cap below this: 557k kangaroos measured WORSE than 1.1M (K 77 vs 9.5),
// so starving the GPU is not a safe direction to err in.
static const long long HERD_FLOOR = 1000000;

// ...and never above this either. v11.25. The sqrt(N)/700 rule stops binding as
// the range grows — at 69 bits it allows 24.5M and the herd stays at whatever
// VRAM gives (8.25M), which is far too many. Puzzle #70, 4 runs per arm,
// randomized order:
//
//     auto (8.25M, DP 2^22)     median 257.0 s   spread 120.6-352.3   K 17.83
//     herd 2.23M,  DP 2^22      median 148.8 s   spread 128.6-169.6   K 10.26
//     herd 2.23M,  DP 2^20      median 129.6 s   spread 122.0-226.2   K  7.40
//
// That looked like 1.73x from the herd alone. IT DID NOT HOLD: confirmation
// runs of the shipped build on the same puzzle gave 771.0, 1176.7 and 465.7 s.
// Pooling every run of the identical configuration on #70 gives
//     128.6  137.0  160.7  169.6  465.7  771.0  1176.7   (n=7, spread 9.2x)
// and a 9.2x spread on one configuration swamps the effect. The four runs above
// were simply the tight end of the distribution.
//
// The cap is kept on PRINCIPLE, not on measurement: an unbounded herd is clearly
// wrong as the range grows, and RCKangaroo allocates 2,228,224 kangaroos
// regardless of range — the same number we arrived at. Do not quote a speedup.
//
// The value is not fitted to our two points alone: RCKangaroo allocates
// 2,228,224 kangaroos regardless of range, and our measurement lands on the
// same number independently.
static const long long HERD_MAX = 2228224;

// Distinguished points wanted at solve time. Empirical: at 16.5k DPs (#60 at
// DP=2^20) K degraded to 22.8, while 44k DPs (#60 at 2^17) and 374k (#70 at
// 2^20) were both healthy. 20k sits above the observed degradation and lands
// on the measured optimum for #70.
//
// Tuned to 5,000 in v11.23, then to 2,500 in v11.24 (5,000 still landed on
// 2^16 for #60: 36-48 s, against 15.4-19.0 s at 2^17). The count here is computed with K_SOTA = 1.15,
// while measured K on these ranges is 8-16, so the DP count actually produced
// is ~7x this number: a target of 5,000 delivers ~35,000 real DPs, above the
// 16.5k where degradation was observed. With 20,000 the sizer picked 2^14 for
// #60 and the run took 88-97 s against 16.5 s at 2^17 — the conservative value
// cost 5x. This is a measured constant, not a derived one; re-measure it if
// the DP path cost changes.
static const double DP_TARGET_COUNT = 2500.0;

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

    // --- 1. Largest DP_MODULUS that still yields DP_TARGET_COUNT points ---
    double dp_want = (K_SOTA * sqrt_n) / (DP_TARGET_COUNT * (double)dp_check_interval);

    uint64_t dp = 4;
    while ((double)(dp << 1) <= dp_want) dp <<= 1;

    // --- 2. Lower bound: the DPs must still fit the table. Raising DP only
    //        REDUCES the DP count, so this direction always converges. ---
    double dp_budget = TARGET_FILL * (double)hash_capacity;
    double min_dp = (K_SOTA * sqrt_n) / (dp_budget * (double)dp_check_interval);
    while ((double)dp < min_dp) dp <<= 1;

    // --- 3. Herd cap, from the measured plateau (see HERD_DIVISOR). The old
    //        cap used the overhead-ratio model, which is disproven; this one
    //        is a straight measurement and only binds on small ranges. ---
    if (out_max_kangaroos && num_kangaroos > 0) {
        long long max_kang = (long long)(sqrt_n / HERD_DIVISOR);
        if (max_kang < HERD_FLOOR) max_kang = HERD_FLOOR;
        if (max_kang > HERD_MAX)   max_kang = HERD_MAX;
        if (max_kang < num_kangaroos) *out_max_kangaroos = max_kang;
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
            "[DP_SIZING] overhead ratio=%.3f (target %.2f, NOT enforced — the model "
            "it rests on is disproven, see header)\n",
            ratio, TARGET_RATIO);
    fprintf(stderr,
            "[DP_SIZING] policy: DP as LARGE as possible for %.0f DPs at solve; "
            "herd = clamp(sqrt(N)/%.0f, %lld, %lld)\n",
            DP_TARGET_COUNT, HERD_DIVISOR, HERD_FLOOR, HERD_MAX);
    if (num_kangaroos > 0 && kang < num_kangaroos)
        fprintf(stderr, "[DP_SIZING] herd capped %lld -> %lld (measured plateau, not a model)\n",
                num_kangaroos, kang);

    return dp;
}

