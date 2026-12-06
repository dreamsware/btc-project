#pragma once
#include <chrono>
#include <string>
#include "info_config.h"

void print_info_performance(double round_ms,
                            double hops_this_round,
                            double hops_per_sec,
                            double avg_hops_per_sec,
                            double total_hops,
                            double rounds_per_sec,
                            double sm_occupancy_static,
                            int regs,
                            const Config& config,
                            long long rounds,
                            const std::chrono::high_resolution_clock::time_point& start_time,
                            double hash_fill);

// Per-GPU performance panel with GPU name header
void print_info_performance_gpu(int gpu_index,
                                const std::string& gpu_name,
                                double round_ms,
                                double hops_this_round,
                                double hops_per_sec,
                                double avg_hops_per_sec,
                                double total_hops,
                                double rounds_per_sec,
                                double sm_occupancy_static,
                                int regs,
                                const Config& config,
                                long long rounds,
                                const std::chrono::high_resolution_clock::time_point& start_time,
                                double hash_fill);

