#include "info_range.h"
#include "kangaroo_types.h"     // definizione completa di Kangaroo
#include "cpu_uint256_math.h"   // cpu_uint256_sub, cpu_mod_sub
#include "main_helpers.h"
#include <iostream>
#include <iomanip>

// Compute bit length of a uint256_t
static int uint256_bit_length(const uint256_t& v) {
    for (int i = 3; i >= 0; i--) {
        if (v.limbs[i] != 0)
            return i * 64 + (64 - __builtin_clzll(v.limbs[i]));
    }
    return 0;
}

void print_info_range(const Config&  config,
                      const uint256_t& range_size,
                      const uint256_t& d0,
                      const uint256_t& stride,
                      const Point_Device_Jacobian& first_wild,
                      const Kangaroo* h_kang_probe)
{
    std::cout << "START RANGE:     " << uint256_to_hex(config.range_start) << "\n";
    std::cout << "END RANGE:       " << uint256_to_hex(config.range_end)   << "\n";
    std::cout << "RANGE SIZE:      " << uint256_to_hex(range_size)         << "\n";
    std::cout << "RANGE:           " << uint256_bit_length(range_size) << "BITS\n";

    std::cout << "PUBLIC KEY:      " << config.public_key_hex              << "\n";

    // STRIDE + DRIFT MOD RANGE on same line
    {
        // 2-element probe from main.cu: [0] first tame, [1] first wild.
        // Before v11.14 this indexed a full host copy at [config.num_tame].
        const Kangaroo& k_tame = h_kang_probe[0];
        const Kangaroo& k_wild = h_kang_probe[1];

        uint256_t drift = cpu_uint256_sub(k_tame.distance, k_wild.distance);
        uint256_t zero = {0,0,0,0};
        uint256_t drift_mod = cpu_mod_sub(drift, zero, range_size);

        std::cout << "STRIDE:          " << uint256_to_hex(stride)
                  << "  DRIFT MOD RANGE: " << uint256_to_hex(drift_mod) << "\n";
    }

    // STRIDE AUTO/CONFIG value (decimal)
    if (config.stride_raw == "AUTO" || config.stride_raw == "auto")
        std::cout << "STRIDE AUTO:     " << stride.limbs[0] << "\n";
    else
        std::cout << "STRIDE CONFIG:   " << stride.limbs[0] << "\n";

    std::cout << "1st TAME SEED:   " << uint256_to_hex(d0)
              << "  1st WILD SEED X: 0x" << std::hex << first_wild.x.limbs[3]
              << "    1st WILD SEED Y: 0x" << first_wild.y.limbs[3] << std::dec << "\n";
}
