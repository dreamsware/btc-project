#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// 256-bit unsigned integer (little-endian limbs: limbs[0] = LSB)
struct uint256_t {
    uint64_t limbs[4];
};

// Affine point on secp256k1
struct Point_Affine {
    uint256_t x;
    uint256_t y;
};

// Jacobian point on secp256k1 (X, Y, Z where x=X/Z^2, y=Y/Z^3)
struct Point_Jacobian {
    uint256_t X;
    uint256_t Y;
    uint256_t Z;
};

// Search mode
enum SearchMode {
    MODE_AUTO   = 0,   // auto-detect from ADDRESS/PUZZLE_FILE presence
    MODE_SINGLE = 1,   // single address brute force
    MODE_MULTI  = 2    // multi-target simultaneous search
};

// Brute force config
struct BruteConfig {
    std::string target_address;    // Bitcoin address (Base58Check)
    uint8_t     target_hash160[20]; // Decoded hash160
    uint256_t   range_start;
    uint256_t   range_end;
    int         block_size  = 256;
    int         num_blocks  = 256;
    int         num_gpus    = 0;   // 0 = auto
    SearchMode  mode        = MODE_AUTO;
    std::string puzzle_file;       // CSV file path for multi-target
    int         max_time    = 0;   // Max seconds (0 = unlimited)
    bool        use_glv     = true; // GLV endomorphism (6× checks vs 2×)
};
