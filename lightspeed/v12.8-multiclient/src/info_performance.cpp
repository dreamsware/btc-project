#include <iostream>
#include <iomanip>
#include <chrono>
#include <sstream>
#include <string>
#include <cmath>

#include <nvml.h>
#include "info_performance.h"

// ============================================================================
// FORMAT hh:mm:ss
// ============================================================================
static std::string format_hhmmss(double seconds)
{
    if (seconds < 0)
        return "N/A";

    long s = static_cast<long>(seconds);

    int hours   = s / 3600;
    int minutes = (s % 3600) / 60;
    int secs    = s % 60;

    std::ostringstream oss;
    oss << std::setw(2) << std::setfill('0') << hours   << ":"
        << std::setw(2) << std::setfill('0') << minutes << ":"
        << std::setw(2) << std::setfill('0') << secs;

    return oss.str();
}

// ============================================================================
// NVML HELPER (parameterized by device index)
// ============================================================================
static void get_nvml_stats(int device_index,
                           unsigned int& gpu_util,
                           unsigned int& temperature,
                           unsigned int& power_draw)
{
    nvmlInit();

    nvmlDevice_t device;
    nvmlDeviceGetHandleByIndex(device_index, &device);

    nvmlUtilization_t util;
    nvmlDeviceGetUtilizationRates(device, &util);
    gpu_util = util.gpu;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    nvmlDeviceGetTemperature(device, NVML_TEMPERATURE_GPU, &temperature);
#pragma GCC diagnostic pop

    unsigned int power_mw;
    nvmlDeviceGetPowerUsage(device, &power_mw);
    power_draw = power_mw / 1000;

    nvmlShutdown();
}

// ============================================================================
// COLUMN FORMATTER
// ============================================================================
static std::string make_col(const std::string& label,
                            const std::string& value,
                            int col_width)
{
    std::ostringstream oss;

    oss << std::left  << std::setw(26) << label
        << std::right << std::setw(18) << value;

    int padding = col_width - 44;
    if (padding < 0) padding = 1;

    return oss.str() + std::string(padding, ' ');
}

// ============================================================================
// PERFORMANCE PANEL (3 COLUMNS, 6 ROWS) — legacy single-GPU version
// ============================================================================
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
                            double hash_fill)
{
    // Delegate to GPU 0 version
    print_info_performance_gpu(0, "GPU", round_ms, hops_this_round, hops_per_sec,
        avg_hops_per_sec, total_hops, rounds_per_sec, sm_occupancy_static,
        regs, config, rounds, start_time, hash_fill);
}

// ============================================================================
// PER-GPU PERFORMANCE PANEL with GPU name header
// ============================================================================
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
                                double hash_fill)
{
    // Elapsed time
    auto now = std::chrono::high_resolution_clock::now();
    double elapsed_seconds =
        std::chrono::duration<double>(now - start_time).count();

    // Historical speed
    double speed_hist = 0.0;
    if (elapsed_seconds > 0.0)
    {
        double total_hops_hist =
            double(config.kangaroos) *
            double(config.max_hops) *
            double(rounds);

        speed_hist = total_hops_hist / elapsed_seconds;
    }

    // NVML (per GPU)
    unsigned int gpu_util, temperature, power_draw;
    get_nvml_stats(gpu_index, gpu_util, temperature, power_draw);

    // Derived metrics
    double collisions_per_sec = (round_ms > 0) ? hops_this_round / (round_ms / 1000.0) : 0.0;

    double warp_eff = sm_occupancy_static * 3.0;
    if (warp_eff > 100.0) warp_eff = 100.0;

    double kernel_latency = (rounds_per_sec > 0) ? round_ms / rounds_per_sec : 0.0;

    // Hash full ETA
    double fill_rate = (hash_fill > 0 && elapsed_seconds > 0)
                       ? hash_fill / elapsed_seconds
                       : 0.0;

    double eta_seconds = (fill_rate > 0)
                         ? (100.0 - hash_fill) / fill_rate
                         : -1.0;

    // Round efficiency
    double round_eff = (round_ms > 0)
                       ? (kernel_latency / round_ms) * 100.0
                       : 0.0;

    // EMH/s = MH/s × √(GLV×Symmetry) = MH/s × √6
    constexpr double ALGO_REDUCTION = 6.0; // GLV 3x * Symmetry 2x
    double emh_hist  = speed_hist  * sqrt(ALGO_REDUCTION);
    double emh_round = hops_per_sec * sqrt(ALGO_REDUCTION);

    // ========================================================================
    // OUTPUT: GPU header + 3 COLUMNS (GPU / ROUND / EFFICIENCY), 8 ROWS
    // ========================================================================
    const int C = 50;

    // GPU header line
    {
        std::ostringstream hdr;
        hdr << "--GPU" << gpu_index << "---------" << gpu_name;
        std::string hdr_str = hdr.str();
        int pad = 156 - (int)hdr_str.size();
        if (pad < 3) pad = 3;
        hdr_str += std::string(pad, '-');
        std::cout << hdr_str << "\n";
    }

    // Column headers
    std::cout << "\033[43;30m" << make_col("GPU", "", C) << "\033[0m"
              << "\033[42;30m" << make_col("ROUND", "", C) << "\033[0m"
              << "\033[44;37m" << make_col("EFFICIENCY", "", C) << "\033[0m"
              << "\n";

    // Row 1
    std::cout << make_col("GPU utilization:",    std::to_string(gpu_util) + " %", C)
              << make_col("Round time:",         std::to_string(round_ms) + " ms", C)
              << make_col("Warp efficiency:",    std::to_string(warp_eff) + " %", C)
              << "\n";

    // Row 2
    std::cout << make_col("Power draw:",         std::to_string(power_draw) + " W", C)
              << make_col("Round efficiency:",   std::to_string(round_eff) + " %", C)
              << make_col("Kernel latency:",     std::to_string(kernel_latency) + " \xC2\xB5""s", C)
              << "\n";

    // Row 3
    std::cout << make_col("Temperature:",        std::to_string(temperature) + " \xC2\xB0""C", C)
              << make_col("Rounds/s:",           std::to_string(rounds_per_sec), C)
              << make_col("Registers per thread:", " " + std::to_string(regs), C)
              << "\n";

    // Row 4
    std::cout << make_col("Hash fill:",          std::to_string(hash_fill) + " %", C)
              << make_col("Total hops:",         std::to_string(total_hops), C)
              << make_col("SM occupancy:",       std::to_string(sm_occupancy_static) + " %", C)
              << "\n";

    // Row 5 — Speed MH/s
    std::cout << make_col("Speed:",              std::to_string(speed_hist / 1e6) + " MH/s", C)
              << make_col("Hops this round:",    " " + std::to_string(hops_this_round), C)
              << make_col("Collisions/s:",       std::to_string(collisions_per_sec), C)
              << "\n";

    // Row 6 — Real speed EMH/s
    std::cout << make_col("Real speed",          std::to_string(emh_hist / 1e6) + " EMH/s", C)
              << make_col("HOPS/s this round:",  std::to_string(hops_per_sec / 1e6) + " MH/s", C)
              << make_col("", "", C)
              << "\n";

    // Row 7 — Time elapsed + EMH/s this round
    std::cout << make_col("Time elapsed:",       std::to_string(elapsed_seconds), C)
              << make_col("HOPS/s this round:",  std::to_string(emh_round / 1e6) + " EMH/s", C)
              << make_col("", "", C)
              << "\n";
}
