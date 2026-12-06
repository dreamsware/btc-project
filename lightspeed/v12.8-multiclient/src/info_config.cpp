#include "info_config.h"
#include <iostream>
#include <iomanip>
#include <sstream>

// Column width for each field
static const int COL_W = 26;

// Format a [KEY=VALUE] tag padded to COL_W
static void print_tag(const std::string& tag, bool newline = false) {
    std::cout << std::left << std::setw(COL_W) << tag;
    if (newline) std::cout << "\n";
}

// Convert hash_capacity to "2<<xx" format
static std::string format_shift(long long value) {
    int shift = 0;
    long long v = value;
    while (v > 1) { v >>= 1; shift++; }
    return "2<<" + std::to_string(shift);
}

void print_info_config(const Config& config,
                       int block_size,
                       int num_blocks,
                       int total_threads,
                       int sm_count,
                       int warp_count,
                       float warps_per_sm)
{
    std::cout << "---------------------------------------------------------------------------- INFO CONFIG -----------------------------------------------------------------------\n";

    // Row 1
    print_tag("[DP_MOD=" + std::to_string(config.dp_modulus) + "]");
    print_tag("[MAX_HOPS=" + std::to_string(config.max_hops) + "]");
    print_tag("[LOG=" + std::to_string(config.log_n_round) + "]");
    print_tag("[HASH=" + format_shift(config.hash_capacity) + "]");
    print_tag("[DP_CHK=" + std::to_string(config.dp_check_interval) + "]");
    std::string affine_str = config.affine_auto ? "AUTO" : std::to_string(config.affine_interval);
    print_tag("[AFFINE=" + affine_str + "]", true);

    // Row 2
    print_tag("[TAME=" + std::to_string(config.num_tame) + "]");
    print_tag("[WILD=" + std::to_string(config.num_wild) + "]");
    print_tag("[KANG=" + std::to_string(config.kangaroos) + "]");
    print_tag("[BLK=" + std::to_string(block_size) + "]");
    print_tag("[NBLK=" + std::to_string(num_blocks) + "]");
    print_tag("[THREADS=" + std::to_string(total_threads) + "]", true);

    // Row 3
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << warps_per_sm;

    print_tag("[SM=" + std::to_string(sm_count) + "]");
    print_tag("[WARPS=" + std::to_string(warp_count) + "]");
    print_tag("[W/SM=" + oss.str() + "]");
    print_tag("[JUMP=" + std::to_string(config.jump_table_size) + "]", true);
}
