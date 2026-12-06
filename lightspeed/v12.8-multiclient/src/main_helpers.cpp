#include <iostream>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <algorithm>
#ifndef SERVER_BUILD
#include <cuda_runtime.h>
#endif
#include "unified_types.h"
#include "hex_utils.h"
#include "main_helpers.h"

#ifndef SERVER_BUILD
void checkCudaErrors(cudaError_t err, const char *file, int line) {
    if (err != cudaSuccess) {
        std::cerr << "\nCUDA Error: " << cudaGetErrorString(err)
                  << " at " << file << ":" << line << std::endl;
        exit(EXIT_FAILURE);
    }
}
#endif

std::string formatNumberWithCommas(long long num) {
    std::string s = std::to_string(num);
    int insert_pos = s.length() - 3;

    while (insert_pos > 0) {
        s.insert(insert_pos, ",");
        insert_pos -= 3;
    }

    return s;
}

#ifndef SERVER_BUILD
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
#endif

std::string uint256_to_hex(const uint256_t& val) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0');

    ss << std::setw(16) << val.limbs[3];
    ss << std::setw(16) << val.limbs[2];
    ss << std::setw(16) << val.limbs[1];
    ss << std::setw(16) << val.limbs[0];

    return ss.str();
}

uint64_t calculate_optimal_dp_modulus(const uint256_t& range_width,
                                       int dp_check_interval,
                                       long long hash_capacity) {
    // Find bit length of range
    int bit_length = 0;
    for (int i = 3; i >= 0; i--) {
        if (range_width.limbs[i] != 0) {
            bit_length = i * 64 + (64 - __builtin_clzll(range_width.limbs[i]));
            break;
        }
    }
    if (bit_length == 0) return 4;

    // sqrt(range) ~ 2^(bit_length/2)
    double sqrt_range = pow(2.0, bit_length / 2.0);

    // We want: expected DPs at solve < hash_capacity / safety_factor
    // Expected DPs at solve = 2.5 * sqrt(range) / (dp_modulus * dp_check_interval)
    // With safety=20: dp_modulus > 50 * sqrt(range) / (dp_check_interval * hash_capacity)
    double min_dp = 50.0 * sqrt_range / ((double)dp_check_interval * (double)hash_capacity);

    // Round up to next power of 2
    uint64_t dp = 4;
    while ((double)dp < min_dp) dp <<= 1;

    return dp;
}

