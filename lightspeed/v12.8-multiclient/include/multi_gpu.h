#pragma once
#ifndef MULTI_GPU_H
#define MULTI_GPU_H

#include "gpu_context.h"
#include "cpu_hash_table.h"
#include "unified_types.h"
#include <vector>
#include <string>

// Detect available GPUs and return count (respects config.num_gpus override)
int multi_gpu_detect(const Config& config);

// Initialize all GPU contexts: allocate device memory, hash tables, DP export buffers
void multi_gpu_init(std::vector<GPUContext>& gpus, int num_gpus, const Config& config);

// Free all device memory for all GPUs
void multi_gpu_cleanup(std::vector<GPUContext>& gpus);

// Get GPU device name via NVML
std::string multi_gpu_get_name(int device_id);

#endif // MULTI_GPU_H
