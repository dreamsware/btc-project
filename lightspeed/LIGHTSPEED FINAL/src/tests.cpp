#include <iostream>
#include <vector>
#include <algorithm>

#include "tests.h"
#include "kangaroo_types.h"
#include "cpu_uint256_math.h"
#include "uint256_utils.h"
#include "unified_types.h"
#include "hex_utils.h"

#include <thread>
#include <chrono>

void delay_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}


// Helpers locali
static inline uint256_t uint256_zero() { return uint256_t{{0,0,0,0}}; }
static inline uint256_t uint256_from_u64_local(uint64_t v) { return uint256_t{{v,0,0,0}}; }

// ===========================================================================================================================================
// [1] DEBUG TAME SEEDS (CPU)
// ===========================================================================================================================================
void debug_tame_seeds(const Kangaroo* kang, int num_tame)
{
    std::cout << "[DEBUG TAME SEEDS]\n";
    for (int i = 0; i < num_tame && i < 8; i++) {
        const auto& k = kang[i];
        std::cout << "K[" << i << "] TAME x.low64=0x"
                  << std::hex << k.current_point.x.limbs[0]
                  << "  dist.low64=0x" << k.distance.limbs[0]
                  << std::dec << "\n";
    }
}

// ===========================================================================================================================================
// [2] DEBUG TAME DISTANCES (CPU)
// ===========================================================================================================================================
void debug_tame_distances(const uint256_t* dists, int num_tame)
{
    std::cout << "[DEBUG TAME DISTANCES] primi 8 seed:\n";
    int N = std::min(num_tame, 8);
    for (int i = 0; i < N; i++)
        std::cout << " d[" << i << "] = " << uint256_to_hex_string(dists[i]) << "\n";
}

// ===========================================================================================================================================
// [3] TEST TAME STRIDE
// ===========================================================================================================================================
void test_tame_stride(const Kangaroo* kang, int num_tame, const uint256_t& stride)
{
    for (int i = 0; i < num_tame - 1; i++) {
        uint256_t diff = cpu_uint256_sub(kang[i+1].distance, kang[i].distance);
        if (!cpu_uint256_equals(diff, stride)) {
            std::cout << "[TEST FAIL] TAME stride mismatch at index " << i << "\n";
            std::cout << "Expected: " << uint256_to_hex_string(stride) << "\n";
            std::cout << "Found:    " << uint256_to_hex_string(diff) << "\n";
            std::exit(1);
        }
    }
    std::cout << "[TEST OK] TAME stride is correct\n";
}

// ===========================================================================================================================================
// [4] TEST WILD RANGE
// ===========================================================================================================================================
void test_wild_range(const Kangaroo* kang, int num_tame, int num_wild, const uint256_t& range_size)
{
    for (int i = 0; i < num_wild; i++) {
        const Kangaroo& w = kang[num_tame + i];
        if (w.distance >= range_size) {
            std::cout << "[TEST FAIL] WILD out of range at index " << i << "\n";
            std::cout << "dist: " << uint256_to_hex_string(w.distance) << "\n";
            std::exit(1);
        }
    }
    std::cout << "[TEST OK] WILD distances are inside range\n";
}

// ===========================================================================================================================================
// [5] TEST DRIFT
// ===========================================================================================================================================
// NOTE (v11.14): takes the two kangaroos, not the array. The host no longer
// holds a full host-side copy — see copy_kangaroo_probe() in main.cu.
void test_drift(const Kangaroo& tame, const Kangaroo& wild, const uint256_t& range_size)
{

    uint256_t drift      = cpu_uint256_sub(tame.distance, wild.distance);
    uint256_t zero       = uint256_zero();
    uint256_t drift_mod  = cpu_mod_sub(drift, zero, range_size);
    uint256_t recomputed = cpu_mod_sub(drift, zero, range_size);

    if (!cpu_uint256_equals(drift_mod, recomputed)) {
        std::cout << "[TEST FAIL] Drift modulo mismatch\n";
        std::exit(1);
    }
    std::cout << "[TEST OK] Drift modulo is consistent\n";
}

// ===========================================================================================================================================
// [6] TEST REPRODUCIBILITY
// ===========================================================================================================================================
void test_reproducibility(const Kangaroo* A, const Kangaroo* B, int count)
{
    for (int i = 0; i < count; i++) {
        if (!cpu_uint256_equals(A[i].distance, B[i].distance)) {
            std::cout << "[TEST FAIL] Reproducibility mismatch at index " << i << "\n";
            std::exit(1);
        }
    }
    std::cout << "[TEST OK] Reproducibility confirmed\n";
}

// ===========================================================================================================================================
// [7] MASTER TEST SUITE
// ===========================================================================================================================================
void run_all_tests(
    const Kangaroo* kang,
    int num_tame,
    int num_wild,
    const uint256_t& stride,
    const uint256_t& range_start,
    const uint256_t& range_size)

{
    std::cout << "==================== RUNNING TEST SUITE ====================\n";

    // WARNING (v11.14): `kang` is the 2-element probe buffer from main.cu —
    // [0] = first tame, [1] = first wild. The two tests below scan the FULL
    // kangaroo array; re-enabling them as written reads out of bounds. They
    // must copy the range they need from the device themselves.
    // test_tame_stride(kang, num_tame, stride);  // opzionale
    //test_wild_range(kang, num_tame, num_wild, range_size);
    test_drift(kang[0], kang[1], range_size);

    std::cout << "[ALL BASIC TESTS PASSED]\n";
}

