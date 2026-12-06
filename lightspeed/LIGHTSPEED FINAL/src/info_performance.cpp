#include <thread>
#include <mutex>
#include <atomic>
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
// CAMPIONATORE DI CARICO GPU
//
// Perche' esiste: il pannello interrogava NVML DOPO la fine del round, quando
// nessun kernel e' residente, e presentava quel valore come consumo sotto
// carico. Il 30/08/2026 su RTX 3080 quella lettura dava 135 W, e da li' era
// stato concluso che la scheda "stalla, non e' satura". Campionando dall'esterno
// DURANTE il kernel: 268 W di media, picco 339 W (limite 340), memoria all'83%,
// e SW Thermal Slowdown ATTIVO con il clock sceso da 1935 a 1425 MHz su un
// massimo di 2115. L'unica cosa a vuoto era la misura.
//
// Qui il campionamento gira in un thread separato per tutta la durata del round
// e il pannello legge medie e picchi, non un istante arbitrario.
// ============================================================================
namespace {

struct GpuLoadStats {
    unsigned long long n        = 0;   // campioni con kernel residente
    unsigned long long n_all    = 0;   // campioni totali
    unsigned long long p_sum    = 0;   // mW
    unsigned int       p_max    = 0;   // mW
    unsigned long long clk_sum  = 0;
    unsigned int       clk_min  = 0xFFFFFFFFu;
    unsigned int       clk_max  = 0;
    unsigned int       t_max    = 0;
    unsigned long long mem_sum  = 0;
    bool               throttled = false;
};

std::mutex        g_load_mtx;
GpuLoadStats      g_load;
std::atomic<bool> g_load_run{false};
std::thread       g_load_thr;
int               g_load_dev = 0;

void gpu_load_loop()
{
    nvmlDevice_t dev;
    if (nvmlDeviceGetHandleByIndex(g_load_dev, &dev) != NVML_SUCCESS) return;

    while (g_load_run.load(std::memory_order_relaxed)) {
        nvmlUtilization_t util{};
        unsigned int p_mw = 0, clk = 0, temp = 0;
        unsigned long long reasons = 0;

        bool ok_util = (nvmlDeviceGetUtilizationRates(dev, &util) == NVML_SUCCESS);
        nvmlDeviceGetPowerUsage(dev, &p_mw);
        nvmlDeviceGetClockInfo(dev, NVML_CLOCK_SM, &clk);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
        nvmlDeviceGetTemperature(dev, NVML_TEMPERATURE_GPU, &temp);
#pragma GCC diagnostic pop
        bool ok_thr = (nvmlDeviceGetCurrentClocksThrottleReasons(dev, &reasons) == NVML_SUCCESS);

        {
            std::lock_guard<std::mutex> lk(g_load_mtx);
            g_load.n_all++;
            // "sotto carico" = la memoria sta lavorando: e' il segnale che
            // distingue un kernel residente da una pausa fra round.
            if (ok_util && util.memory > 0) {
                g_load.n++;
                g_load.p_sum  += p_mw;
                if (p_mw > g_load.p_max) g_load.p_max = p_mw;
                g_load.clk_sum += clk;
                if (clk < g_load.clk_min) g_load.clk_min = clk;
                if (clk > g_load.clk_max) g_load.clk_max = clk;
                if (temp > g_load.t_max) g_load.t_max = temp;
                g_load.mem_sum += util.memory;
                if (ok_thr && (reasons & (nvmlClocksThrottleReasonSwThermalSlowdown |
                                          nvmlClocksThrottleReasonHwThermalSlowdown |
                                          nvmlClocksThrottleReasonSwPowerCap |
                                          nvmlClocksThrottleReasonHwPowerBrakeSlowdown)))
                    g_load.throttled = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

} // namespace

void gpu_load_sampler_start(int device_index)
{
    if (g_load_run.load()) return;
    nvmlInit();
    g_load_dev = device_index;
    g_load_run.store(true);
    g_load_thr = std::thread(gpu_load_loop);
}

void gpu_load_sampler_stop()
{
    if (!g_load_run.load()) return;
    g_load_run.store(false);
    if (g_load_thr.joinable()) g_load_thr.join();
}

// Restituisce le statistiche accumulate e azzera, cosi' ogni round riporta il
// proprio carico. false se nessun campione e' caduto durante un kernel.
bool gpu_load_sampler_take(unsigned& p_avg_w, unsigned& p_max_w,
                           unsigned& clk_avg, unsigned& clk_min,
                           unsigned& t_max, unsigned& mem_avg,
                           bool& throttled)
{
    std::lock_guard<std::mutex> lk(g_load_mtx);
    if (g_load.n == 0) { g_load = GpuLoadStats(); return false; }
    p_avg_w   = (unsigned)(g_load.p_sum / g_load.n / 1000ULL);
    p_max_w   = g_load.p_max / 1000u;
    clk_avg   = (unsigned)(g_load.clk_sum / g_load.n);
    clk_min   = g_load.clk_min;
    t_max     = g_load.t_max;
    mem_avg   = (unsigned)(g_load.mem_sum / g_load.n);
    throttled = g_load.throttled;
    g_load = GpuLoadStats();
    return true;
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

    // Historical speed — v11.19: dai hop MISURATI, non ricalcolata dal nominale.
    // Qui c'era `config.kangaroos * config.max_hops * rounds`, cioe' esattamente
    // l'assunzione che la v11.18 ha smontato, e per giunta il parametro
    // total_hops (gia' corretto) veniva ignorato. Effetto misurato sulla run B
    // del self-test 48: il pannello diceva "Speed (avg): 4.357 GH/s" mentre la
    // riga [R1] diceva 1.515 GH/s. Stesso round, stesso schermo, 2,9x di scarto.
    // Si divide per elapsed_seconds (non per il tempo dei soli round): questa
    // media INCLUDE l'overhead host, com'e' sempre stato documentato qui sotto.
    double speed_hist = 0.0;
    if (elapsed_seconds > 0.0)
    {
        speed_hist = total_hops / elapsed_seconds;
    }

    // NVML (per GPU)
    unsigned int gpu_util, temperature, power_draw;
    get_nvml_stats(gpu_index, gpu_util, temperature, power_draw);

    // Valori misurati DURANTE il kernel (vedi il campionatore piu' sopra).
    // Se non ci sono campioni sotto carico si ricade sulla lettura istantanea,
    // ma etichettata come tale: un numero letto a kernel fermo non e' il
    // consumo del solver e non va presentato come se lo fosse.
    unsigned ld_p_avg=0, ld_p_max=0, ld_clk_avg=0, ld_clk_min=0,
             ld_t_max=0, ld_mem=0;
    bool ld_throttled=false;
    const bool have_load = gpu_load_sampler_take(ld_p_avg, ld_p_max,
                                                 ld_clk_avg, ld_clk_min,
                                                 ld_t_max, ld_mem, ld_throttled);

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
    std::cout << make_col(have_load ? "Power (load):" : "Power (idle!):",
                          have_load
                            ? std::to_string(ld_p_avg) + " W avg / " + std::to_string(ld_p_max) + " max"
                            : std::to_string(power_draw) + " W", C)
              << make_col("Rounds/s:",           fmt(rounds_per_sec, 4), C)
              << make_col("Speed (avg):",        fmt(avg_ghs, 3) + " GH/s", C)
              << "\n";

    // Row 3
    std::cout << make_col("Temperature:",
                          (have_load ? std::to_string(ld_t_max) + " \xC2\xB0""C max"
                                     : std::to_string(temperature) + " \xC2\xB0""C"), C)
              << make_col("Registers/thread:",   " " + std::to_string(regs), C)
              << make_col("vs RTX 4090:",        fmt(pct_of_4090, 1) + " %", C)
              << "\n";

    // Row 4
    std::cout << make_col("SM occupancy:",       fmt(sm_occupancy_static, 1) + " %", C)
              << make_col("Total hops:",         fmt(total_hops, 0), C)
              << make_col("(ref 4090=14.5",      "5090=19.3 GH/s)", C)
              << "\n";

    // Riga 4b — il clock e il throttling sono il dato che mancava: una GPU al
    // 100% di "utilization" con il clock sceso di un terzo non e' satura, e'
    // strozzata, e nessuna ottimizzazione del kernel recupera quel terzo.
    if (have_load) {
        std::cout << make_col("SM clock:",
                              std::to_string(ld_clk_avg) + " MHz avg / " +
                              std::to_string(ld_clk_min) + " min", C)
                  << make_col("Mem utilization:", std::to_string(ld_mem) + " %", C)
                  << make_col("Throttling:", ld_throttled ? "SI - clock ridotto" : "no", C)
                  << "\n";
    }

    // Row 5
    std::cout << make_col("Hash fill:",          fmt(hash_fill, 2) + " %", C)
              << make_col("Hops this round:",    " " + fmt(hops_this_round, 0), C)
              << make_col("Time elapsed:",       fmt(elapsed_seconds, 1) + " s", C)
              << "\n";
}
