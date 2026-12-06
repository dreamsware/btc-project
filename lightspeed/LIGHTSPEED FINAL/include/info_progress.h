#pragma once
#include "gpu_hash_table.h"
#include "unified_types.h"
#include "info_config.h"
#include <cuda_runtime.h>

void print_info_progress(float percent,
                         double elapsed_seconds,
                         const Config& config,
                         const GPUHashTable* table,
                         Kangaroo* d_kangaroos,
                         int epoch,
                         unsigned long long cum_dps);
