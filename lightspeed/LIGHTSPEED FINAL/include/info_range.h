#pragma once

#include <string>
#include <iostream>
#include <iomanip>

#include "unified_types.h"          // Config, uint256_t, Point_Device_Jacobian

// Forward declaration: basta per usare un puntatore a Kangaroo
struct Kangaroo;

void print_info_range(const Config& config,
                      const uint256_t& range_size,
                      const uint256_t& d0,
                      const uint256_t& stride,
                      const Point_Device_Jacobian& first_wild,
                      const Kangaroo* h_kang_probe);  // 2 elementi: [0] tame, [1] wild

