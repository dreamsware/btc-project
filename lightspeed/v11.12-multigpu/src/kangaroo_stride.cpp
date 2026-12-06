#include "kangaroo_stride.h"
#include <iostream>

uint256_t compute_stride_auto(const Config& config,
                              const uint256_t& range_low,
                              const uint256_t& range_size)
{
    // Proper 256-bit / 64-bit division: stride = range_low / num_tame
    uint64_t divisor = (uint64_t)config.num_tame;
    uint256_t result = {0, 0, 0, 0};
    uint64_t remainder = 0;
    for (int i = 3; i >= 0; i--) {
        __uint128_t current = ((__uint128_t)remainder << 64) | range_low.limbs[i];
        result.limbs[i] = (uint64_t)(current / divisor);
        remainder = (uint64_t)(current % divisor);
    }
    if (result.limbs[0] == 0 && result.limbs[1] == 0 &&
        result.limbs[2] == 0 && result.limbs[3] == 0)
        result.limbs[0] = 1;

    return result;
}

uint256_t compute_stride_from_config(const Config& config)
{
    // Parse hex string (e.g., "0x1234...") or decimal string to uint256_t
    // NOTE: For STRIDE config, hex format recommended for values >64-bit
    std::string s = config.stride_raw;

    // Try to parse as uint64_t for backward compatibility with small values
    try {
        uint64_t val = std::stoull(s, nullptr, 0);  // 0 = auto-detect base (0x prefix = hex)
        return (uint256_t){val, 0, 0, 0};
    } catch (...) {
        // If parsing fails or value too large, warn and return 1
        std::cerr << "[WARNING] STRIDE value '" << s << "' too large or invalid, using 1" << std::endl;
        return (uint256_t){1, 0, 0, 0};
    }
}

uint256_t resolve_stride(const Config& config,
                         const uint256_t& range_low,
                         const uint256_t& range_size)
{
    if (config.stride_raw == "AUTO" || config.stride_raw == "auto")
        return compute_stride_auto(config, range_low, range_size);

    return compute_stride_from_config(config);
}
