#pragma once
#include "unified_types.h"
#include <string>

void print_info_config(const Config& config,
                       int block_size,
                       int num_blocks,
                       int total_threads,
                       int sm_count,
                       int warp_count,
                       float warps_per_sm);

