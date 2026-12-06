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


// ============================================================================
// Campionatore di carico GPU (implementato in src/info_performance.cpp).
// Il pannello leggeva NVML a round finito, cioe' a kernel fermo, e presentava
// quel valore come consumo sotto carico: su RTX 3080 dava 135 W mentre il
// solver ne tirava 268 di media. Va avviato prima del ciclo dei round.
// ============================================================================
void gpu_load_sampler_start(int device_index);
void gpu_load_sampler_stop();
bool gpu_load_sampler_take(unsigned& p_avg_w, unsigned& p_max_w,
                           unsigned& clk_avg, unsigned& clk_min,
                           unsigned& t_max, unsigned& mem_avg,
                           bool& throttled);
