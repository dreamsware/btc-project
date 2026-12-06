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

    // ------------------------------------------------------------------
    // Throughput — measured, honest, in GH/s.
    //   round_ghs  : this round, all GPUs (hops_per_sec is the all-GPU sum)
    //   avg_ghs    : since start, includes host-side overhead (setup/verify)
    // Reference (RCKangaroo v4.0 turbo kernels, README §2):
    //   RTX 4090 = 14.5 GH/s   RTX 5090 = 19.3 GH/s
    // ------------------------------------------------------------------
    double round_ghs = hops_per_sec / 1e9;
    double avg_ghs   = speed_hist   / 1e9;

    constexpr double REF_4090_GHS = 14.5;
    double pct_of_4090 = (round_ghs / REF_4090_GHS) * 100.0;

    // Helper: format a double with fixed precision without <iomanip> churn.
    auto fmt = [](double v, int prec) {
        std::ostringstream o; o << std::fixed << std::setprecision(prec) << v; return o.str();
    };

    // ========================================================================
    // OUTPUT: GPU header + 3 COLUMNS (GPU / ROUND / THROUGHPUT), 5 ROWS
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
              << "\033[44;37m" << make_col("THROUGHPUT", "", C) << "\033[0m"
              << "\n";

    // Row 1
    std::cout << make_col("GPU utilization:",    std::to_string(gpu_util) + " %", C)
              << make_col("Round time:",         fmt(round_ms, 1) + " ms", C)
              << make_col("Speed (round):",      fmt(round_ghs, 3) + " GH/s", C)
              << "\n";

    // Row 2
    std::cout << make_col("Power draw:",         std::to_string(power_draw) + " W", C)
              << make_col("Rounds/s:",           fmt(rounds_per_sec, 4), C)
              << make_col("Speed (avg):",        fmt(avg_ghs, 3) + " GH/s", C)
              << "\n";

    // Row 3
    std::cout << make_col("Temperature:",        std::to_string(temperature) + " \xC2\xB0""C", C)
              << make_col("Registers/thread:",   " " + std::to_string(regs), C)
              << make_col("vs RTX 4090:",        fmt(pct_of_4090, 1) + " %", C)
              << "\n";

    // Row 4
    std::cout << make_col("SM occupancy:",       fmt(sm_occupancy_static, 1) + " %", C)
              << make_col("Total hops:",         fmt(total_hops, 0), C)
              << make_col("(ref 4090=14.5",      "5090=19.3 GH/s)", C)
              << "\n";

    // Row 5
    std::cout << make_col("Hash fill:",          fmt(hash_fill, 2) + " %", C)
              << make_col("Hops this round:",    " " + fmt(hops_this_round, 0), C)
              << make_col("Time elapsed:",       fmt(elapsed_seconds, 1) + " s", C)
              << "\n";
}
