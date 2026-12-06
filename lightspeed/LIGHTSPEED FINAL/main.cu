///HEADER INCLUDE//////////////////////////////////////////////////////////////////////////////////////////
#include <iostream>
#include <vector>
#include <cuda_runtime.h>
#include <string>
#include <fstream>
#include <iomanip>
#include <chrono>
#include <sstream>
#include <nvml.h>
#include <cmath>
#include <cstdio>
#include <unistd.h>
#include <unordered_set>

// External diagnostic counters from kangaroo_hash.cu
extern __device__ unsigned long long g_ht_new_insert;
extern __device__ unsigned long long g_ht_dup_same;
extern __device__ unsigned long long g_ht_dup_diff_collision;
extern __device__ unsigned long long g_ht_probe_exhausted;
extern __device__ unsigned long long g_ht_total_calls;

// External constant for CPU-only hash mode
extern __constant__ int c_use_cpu_hash_only;

#include "version.h"
#include "unified_types.h"
#include "kangaroo_constants.h"
#include "cpu_api.h"
#include "kangaroo_kernels.h"
#include "config_parser.h"
#include "cpu_uint256_math.h"
#include "gpu_hash_table.h"
#include "occupancy_utils.h"
#include "hex_utils.h"
#include "main_helpers.h"
#include "gpu_helpers.h"
#include "device_math.h"
#include "tests.h"
#include "kangaroo_stride.h"

#include "info_range.h"
#include "info_config.h"
#include "info_progress.h"
#include "info_performance.h"
#include "uint256_utils.h"

#include "gpu_context.h"
#include "kangaroo_init.h"
#include "cpu_hash_table.h"
#include "multi_gpu.h"
#include "checkpoint.h"
#include "dp_auto.h"
#include <thread>
#include "net_client.h"
#include "net_common.h"

// strumento temporaneo punto #7 — tenere allineato al flag in kangaroo_kernels.cu
#define NEGMAP_COUNTERS 0

// vedi il blocco "Test del doppio ripiegamento" piu' avanti
#ifndef WILD_SINGLE_GROUP
#define WILD_SINGLE_GROUP 0
#endif

#if NEGMAP_COUNTERS
// Point #7 instrumentation, see kangaroo_kernels.cu
extern __device__ unsigned long long g_nm_kprev;
extern __device__ unsigned long long g_nm_fix;
extern __device__ unsigned long long g_nm_steps;
#endif

// ─── Banner (reusable) ───
static const char* LIGHTSPEED_BANNER = R"BANNER(
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄
█                                                                                                      █
█  ── ─── ═══▶  █     █ █████ █  █ █████ ████ ████▄ █████ █████ █████ ████▄  ◀═══ ─── ── ─  ·  ★  ·  █
█  ── ─── ═══▶  █     █ █     █  █   █   █    █   █ █     █     █     █   █  ◀═══ ─── ── ─     ·      █
█  ── ─── ═══▶  █     █ █ ███ ████   █   ████ ████▄ ████  ████  ████  █   █  ◀═══ ─── ── ─  ★    ·   █
█  ── ─── ═══▶  █     █ █   █ █  █   █      █ █     █     █     █     █   █  ◀═══ ─── ── ─   ·        █
█  ── ─── ═══▶  █████ █ █████ █  █   █   ████ █     █████ █████ █████ ████▄  ◀═══ ─── ── ─  ·  ★  ·  █
█                                                                                                      █
▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
)BANNER";

static void draw_banner() {
    std::cout << "\033[38;5;46m" << LIGHTSPEED_BANNER << "\033[0m" << std::flush;
}

#define CHECK_CUDA(err) (checkCudaErrors(err, __FILE__, __LINE__))
void checkCudaErrors(cudaError_t err, const char *file, int line);
std::string formatNumberWithCommas(long long num);
void print_device_info(int device_id);
uint64_t calculate_optimal_dp_modulus(const uint256_t& range_width,
                                       int dp_check_interval,
                                       long long hash_capacity,
                                       long long num_kangaroos,
                                       long long* out_max_kangaroos);

// =============================================================
//  KANGAROO PROBE — the only two kangaroos the host ever reads
// =============================================================
// h_probe[0] = device kangaroo 0        (first tame)
// h_probe[1] = device kangaroo num_tame (first wild)
//
// Consumers: test_drift() in src/tests.cpp and print_info_range() in
// src/info_range.cpp. Neither has ever read anything else. Until v11.14 the
// whole array was copied instead — 144 B x kangaroos of PINNED, non-swappable
// host RAM (2.59 GiB on the 48-bit self-test) re-transferred every round.
//
// The buffer holds TWO elements. Any test that scans the full array must copy
// the range it needs itself.
static void copy_kangaroo_probe(Kangaroo* h_probe,
                                const Kangaroo* d_kangaroos,
                                int num_tame)
{
    CHECK_CUDA(cudaMemcpy(&h_probe[0], &d_kangaroos[0],
        sizeof(Kangaroo), cudaMemcpyDeviceToHost));
    CHECK_CUDA(cudaMemcpy(&h_probe[1], &d_kangaroos[num_tame],
        sizeof(Kangaroo), cudaMemcpyDeviceToHost));
}

// =============================================================
//  DP EXPORT COUNTERS — read all three, not just the cursor
// =============================================================
// d_dp_export_count is an int[3] filled by dp_reserve_slot() on the device:
//   [0] slots GRANTED (the write cursor)
//   [1] tame DPs ATTEMPTED
//   [2] wild DPs ATTEMPTED
//
// [0] can never exceed capacity — dp_reserve_slot returns -1 before
// incrementing past it — so the old `if (dp_count > DP_EXPORT_CAPACITY)`
// test was unreachable at all five read sites and [DP_OVERFLOW] never fired,
// not even when 99.9% of the DPs were being dropped. The quota clamp added in
// v11.12 (half the buffer per type) made the truncation silent again.
// [1] and [2] know the real figure and were being reset unread every round.
//
// Returns the number of entries actually present in the buffer, and reports
// what was dropped, per type.
// v11.18: tentativi DP del round, sommati su tutte le GPU. Un DP capita in media
// ogni DP_MODULUS passi, quindi questi contatori sono un CONTAPASSI: sono l'unica
// misura reale degli hop che l'host possieda. Azzerato a inizio round.
static double g_round_dp_attempts = 0.0;
// v11.19: lo stesso contapassi, ma tenuto separato per GPU. Il pannello e'
// per-GPU: senza questo dovrebbe mostrare il totale di tutte le schede sulla
// riga di una sola, oppure ricadere sul nominale (che e' l'errore che la
// v11.18 ha appena tolto di mezzo).
static const int G_MAX_GPUS_DP = 16;
static double g_round_dp_attempts_gpu[G_MAX_GPUS_DP] = {0.0};

static int read_dp_export_counts(const int* d_counts, int capacity, int gpu_id,
                                 int* out_gen_tame, int* out_gen_wild)
{
    int c[3] = {0, 0, 0};
    CHECK_CUDA(cudaMemcpy(c, d_counts, 3 * sizeof(int), cudaMemcpyDeviceToHost));

    int granted = c[0];
    int att_tame = c[1];
    int att_wild = c[2];

    // int32 counters: a very small DP_MODULUS with a long round can wrap them.
    // Report it rather than printing a negative "generated".
    if (att_tame < 0 || att_wild < 0) {
        fprintf(stderr, "[DP_OVERFLOW] GPU %d: attempt counter wrapped int32 "
                        "(tame=%d wild=%d) — figures below are unreliable\n",
                gpu_id, att_tame, att_wild);
    }

    if (out_gen_tame) *out_gen_tame = att_tame;
    if (out_gen_wild) *out_gen_wild = att_wild;

    if (att_tame > 0) g_round_dp_attempts += (double)att_tame;
    if (att_wild > 0) g_round_dp_attempts += (double)att_wild;
    if (gpu_id >= 0 && gpu_id < G_MAX_GPUS_DP) {          // v11.19
        if (att_tame > 0) g_round_dp_attempts_gpu[gpu_id] += (double)att_tame;
        if (att_wild > 0) g_round_dp_attempts_gpu[gpu_id] += (double)att_wild;
    }

    int half        = capacity / 2;
    int drop_tame   = (att_tame > half) ? (att_tame - half) : 0;
    int drop_wild   = (att_wild > half) ? (att_wild - half) : 0;
    long long att   = (long long)att_tame + (long long)att_wild;

    if (drop_tame > 0 || drop_wild > 0) {
        double pct = (att > 0) ? (100.0 * (drop_tame + drop_wild) / (double)att) : 0.0;
        fprintf(stderr,
            "[DP_OVERFLOW] GPU %d: generated %lld DPs (tame=%d wild=%d), buffer holds %d "
            "(quota %d/type) — DROPPED %d tame + %d wild = %d (%.2f%% lost). "
            "Raise DP_MODULUS or DP_EXPORT_CAPACITY.\n",
            gpu_id, att, att_tame, att_wild, capacity, half,
            drop_tame, drop_wild, drop_tame + drop_wild, pct);
    }

    if (granted > capacity) granted = capacity;   // cintura e bretelle
    if (granted < 0)        granted = 0;
    return granted;
}

// =============================================================
//  DIAG v11.16 — i canguri wild camminano davvero?
// =============================================================
// Il self-test a 48 bit non puo' rispondere: e' sovradimensionato ~13.000x,
// quindi passa anche con il flusso wild azzerato. E [DP_GEN] mostra i wild a
// 42.923 DP contro i 102.834.176 attesi, mentre i tame centrano la previsione.
//
// La distanza di un canguro viene aggiornata SOLO quando fa un salto: se dopo
// un round e' identica, quel canguro non ha camminato. Confrontarla prima/dopo
// e' quindi il test decisivo, e si fa interamente dall'host — senza toccare il
// kernel, che a 126 registri e' a due passi dal limite di 128 oltre il quale
// perderebbe un blocco per SM e falserebbe ogni misura.
static void diag_snapshot(const Kangaroo* d_kang, long long first, long long count,
                          int windows, int per_win, std::vector<Kangaroo>& out)
{
    out.clear();
    if (count <= 0 || windows <= 0 || per_win <= 0) return;
    if ((long long)windows * per_win > count) { windows = 1; per_win = (int)count; }
    out.resize((size_t)windows * per_win);
    long long stride = count / windows;
    for (int w = 0; w < windows; w++) {
        long long start = first + (long long)w * stride;
        if (start + per_win > first + count) start = first + count - per_win;
        CHECK_CUDA(cudaMemcpy(&out[(size_t)w * per_win], &d_kang[start],
                              (size_t)per_win * sizeof(Kangaroo), cudaMemcpyDeviceToHost));
    }
}

// v11.17: dettaglio PER FINESTRA. Il 12,5% globale di v11.16 era esattamente
// 1 finestra su 8, quindi il sospetto e' un problema di INTERVALLO DI INDICI,
// non di tipo. E i wild legittimi sono DUE tipi, WILD+ (1) e WILD- (2): il
// "tipo sbagliato=1024" di v11.16 era un errore del controllo, non del solver.
static void diag_report(const char* label, bool want_wild,
                        long long first, long long count, int windows, int per_win,
                        const std::vector<Kangaroo>& before,
                        const std::vector<Kangaroo>& after)
{
    size_t n = before.size();
    if (n == 0 || after.size() != n) { fprintf(stderr, "[DIAG_WALK] %s: campione vuoto\n", label); return; }
    long long stride = (windows > 0) ? count / windows : 0;
    size_t tot_walked = 0, tot_bad = 0;

    for (int w = 0; w < windows; w++) {
        size_t walked = 0, bad = 0;
        int t0 = -1, t1 = -1;
        for (int j = 0; j < per_win; j++) {
            size_t i = (size_t)w * per_win + j;
            if (i >= n) break;
            int ty = (int)(before[i].is_wild & 0x03);
            bool ok = want_wild ? (ty == 1 || ty == 2) : (ty == 0);
            if (!ok) bad++;
            if (t0 < 0) t0 = ty; else if (ty != t0 && t1 < 0) t1 = ty;
            bool moved = false;
            for (int L = 0; L < 3; L++)
                if (before[i].distance.limbs[L] != after[i].distance.limbs[L]) moved = true;
            if (moved) walked++;
        }
        long long start = first + (long long)w * stride;
        if (start + per_win > first + count) start = first + count - per_win;
        fprintf(stderr, "[DIAG_WALK]   %s w%d  indici %lld..%lld  camminati %zu/%d (%5.1f%%)  "
                        "tipi visti %d%s%d  fuori tipo %zu\n",
                label, w, start, start + per_win - 1, walked, per_win,
                100.0*walked/per_win, t0, (t1 >= 0 ? "/" : ""), (t1 >= 0 ? t1 : t0), bad);
        tot_walked += walked; tot_bad += bad;
    }
    fprintf(stderr, "[DIAG_WALK] %-6s TOTALE campione=%zu  camminati=%zu (%.2f%%)  fuori tipo=%zu\n",
            label, n, tot_walked, 100.0*tot_walked/n, tot_bad);
}

// =============================================================
//  MAIN
// =============================================================
int main(int argc, char* argv[]) {
    if (system("clear && printf \"\033[3J\"")) {}

    // Acid green banner (color 46) — 13 lines, content starts at row 14
    draw_banner();

    // Version stamp: every log must be traceable to the build that made it.
    printf("\033[1;36m  LIGHTSPEED v%s\033[0m  —  %s\n\n",
           LIGHTSPEED_VERSION, LIGHTSPEED_VERSION_NOTE);
    fprintf(stderr, "[VERSION] Lightspeed v%s\n", LIGHTSPEED_VERSION);

    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <config_file.txt>" << std::endl;
        return 1;
    }

    // =====================================================================
    // Configuration & initialization
    // =====================================================================
    Config config = parse_config(argv[1]);

    // =====================================================================
    // NETWORK MODE (SERVER_ADDRESS=host:port): the server owns range, public
    // key, DP modulus and jump table; this process only walks and streams DPs.
    // Without SERVER_ADDRESS nothing below runs and the solver is standalone.
    // =====================================================================
    bool network_mode = !config.server_address.empty();
    NetClient* net_client = nullptr;
    std::vector<DPExportNetEntry> net_buf;
    bool net_fatal = false;
    if (network_mode) {
        std::string host; uint16_t port = 0;
        if (!parse_address(config.server_address, host, port)) {
            fprintf(stderr, "[NET] Invalid SERVER_ADDRESS: %s\n", config.server_address.c_str());
            return 1;
        }
        net_client = new NetClient();
        // The server may still be allocating its table: retry for up to 2 minutes.
        bool connected = false;
        for (int attempt = 0; attempt < 40 && !connected; attempt++) {
            connected = net_client->connect_to_server(host, port, 3);
            if (!connected) std::this_thread::sleep_for(std::chrono::seconds(3));
        }
        if (!connected) {
            fprintf(stderr, "[NET] Cannot connect to server %s:%u\n", host.c_str(), port);
            return 1;
        }
        char hostname[64] = {};
        gethostname(hostname, sizeof(hostname) - 1);
        int gpu_count = 0;
        cudaGetDeviceCount(&gpu_count);
        if (!net_client->handshake(gpu_count, hostname)) {
            fprintf(stderr, "[NET] Handshake failed (wrong solver version?)\n");
            return 1;
        }
        const PayloadServerConfig& srv = net_client->get_server_config();
        config.range_start          = srv.range_start;
        config.range_end            = srv.range_end;
        config.public_key_hex       = srv.public_key_hex;
        config.dp_modulus           = srv.dp_modulus;
        config.dp_auto              = false;     // the server's modulus is law
        config.max_hops             = (int)srv.max_hops;
        config.jump_table_size      = (int)srv.jump_table_size;
        config.jump_table_seed      = srv.jump_table_seed;   // must be identical on every client
        config.kangaroos_per_thread = (int)srv.kangaroos_per_thread;
        config.steps_per_cycle      = (int)srv.steps_per_cycle;
        config.dp_check_interval    = srv.dp_check_interval;
        config.dp_overhead_target   = srv.dp_overhead_target;
        config.use_cpu_hash_only    = true;      // DPs go to the server
        config.checkpoint_interval  = 0;         // the server checkpoints, not the client
        config.client_id            = net_client->get_client_id();
        net_buf.reserve(config.net_batch_size);
        printf("[NET] Client #%u connected to %s  range=0x%s-0x%s  dp_mod=%lu\n",
               config.client_id, config.server_address.c_str(),
               uint256_to_hex(config.range_start).c_str(), uint256_to_hex(config.range_end).c_str(),
               (unsigned long)config.dp_modulus);
    }

    // Batch K: each thread handles K kangaroos via Montgomery batch inversion.
    // The user sets the ACTUAL kangaroo counts (not divided by K).
    // Total threads = (num_tame + num_wild) / K, so the user should ensure
    // total kangaroos = desired_threads * K for full GPU occupancy.
    // For optimal collision detection, use more tame than wild (e.g., 3:1)
    // because wild kangaroos converge from their shared start point.
    int batch_K = config.kangaroos_per_thread;

    // Partition 1/3-1/3-1/3 is applied AFTER auto-detect (see below)
    // Skip partition here if values are 0 (auto-detect will set them)
    if (config.num_tame > 0 && config.num_wild > 0) {
        int total = config.num_tame + config.num_wild;
        int n_tame = total / 3;
        int n_wild = total - n_tame;
        if (batch_K > 1) {
            n_tame = (n_tame / batch_K) * batch_K;
            n_wild = (n_wild / (2 * batch_K)) * (2 * batch_K);
            if (n_tame == 0) n_tame = batch_K;
            if (n_wild == 0) n_wild = 2 * batch_K;
        }
        config.num_tame = n_tame;
        config.num_wild = n_wild;
        printf("[PARTITION] 1/3-1/3-1/3: tame=%d  wild=%d (wild+=%d wild-=%d)  total=%d\n",
               n_tame, n_wild, n_wild / 2, n_wild - n_wild / 2, n_tame + n_wild);
    }

    api_initialize_math_engine();

    uint256_t total_range_width = cpu_uint256_sub(config.range_end, config.range_start);

    // DP_MODULUS and hash capacity validation deferred to after VRAM auto-detect
    bool dp_auto = (config.dp_modulus == 0);

    // =====================================================================
    // Multi-GPU detection & initialization
    // =====================================================================
    int num_gpus = multi_gpu_detect(config);
    printf("[MULTI-GPU] Using %d GPU(s)\n", num_gpus);

    // =====================================================================
    // Auto-detect GPU hardware and size all parameters to fit VRAM
    // Supports: RTX 3080 (10GB) to RTX 5090 (32GB), 1x to 20x GPUs
    // =====================================================================
    {
        // --- Find smallest GPU VRAM (bottleneck) ---
        size_t min_vram = (size_t)-1;
        int hw_sm_count = 0;
        for (int g = 0; g < num_gpus; g++) {
            cudaDeviceProp prop;
            CHECK_CUDA(cudaGetDeviceProperties(&prop, g));
            if (prop.totalGlobalMem < min_vram)
                min_vram = prop.totalGlobalMem;
            if (g == 0)
                hw_sm_count = prop.multiProcessorCount;
            printf("[GPU %d] %s (%d SMs, %zu MB VRAM)\n",
                   g, prop.name, prop.multiProcessorCount,
                   prop.totalGlobalMem / (1024 * 1024));
        }

        // --- SM_COUNT auto-detect ---
        if (config.sm_count <= 0) {
            cudaDeviceProp prop;
            CHECK_CUDA(cudaGetDeviceProperties(&prop, 0));
            config.sm_count = prop.multiProcessorCount;
            printf("[AUTO-DETECT] SM_COUNT = %d (from GPU 0: %s)\n",
                   config.sm_count, prop.name);
        }

        // --- NUM_BLOCKS auto-detect ---
        int max_blocks_per_sm = 0;
        cudaOccupancyMaxActiveBlocksPerMultiprocessor(
            &max_blocks_per_sm, launch_kangaroo_mega_kernel,
            config.block_size, 0);
        if (max_blocks_per_sm < 1) max_blocks_per_sm = 2;

        int optimal_blocks = max_blocks_per_sm * hw_sm_count;
        if (config.num_blocks <= 0 || config.num_blocks == 32) {
            config.num_blocks = optimal_blocks;
            printf("[AUTO-DETECT] NUM_BLOCKS = %d (%d blocks/SM x %d SMs)\n",
                   optimal_blocks, max_blocks_per_sm, hw_sm_count);
        }

        // --- VRAM-based auto-sizing (when TAME_SEEDS=0 or HASH_CAPACITY=0) ---
        bool auto_kangaroos = (config.num_tame <= 0 || config.num_wild <= 0);
        bool auto_hash      = (config.hash_capacity <= 0);

        if (auto_kangaroos || auto_hash) {
            // Available VRAM budget: 70% of smallest GPU
            // (leave 30% for CUDA runtime, tame seed computation, SoA buffers, etc.)
            size_t vram_budget = (size_t)(min_vram * 0.70);

            // Fixed overhead per GPU (jump tables ×3, DP export, collision buffers, misc)
            size_t fixed_overhead = (size_t)config.jump_table_size * sizeof(Point_Device_Affine) * 3
                                  + (size_t)config.jump_table_size * sizeof(uint256_t) * 3
                                  + (size_t)GPUContext::DP_EXPORT_CAPACITY * sizeof(DPExportEntry)
                                  + 16 * 1024 * 1024;  // 16 MB misc headroom

            size_t available = vram_budget - fixed_overhead;

            // Per-kangaroo memory cost depends on kernel path:
            // rcstyle (K >= 8): only Kangaroo struct + tame seeds (no split buffers)
            // split (K < 8): also jumps_log, dp_staging, pos_x/y, etc.
            size_t per_kang;
            if (batch_K >= 8) {
                // rcstyle: no split-kernel buffers allocated.
                // Must account for PEAK VRAM during init (temp wild seed arrays):
                //   Kangaroo (144) + tame_seeds (56) + wild_seed_temps (112) + safety (38)
                per_kang = sizeof(Kangaroo)  // 144
                         + 56                // ~1/3 tame seeds (168/3)
                         + 112               // ~2/3 wild seed temps (168×2/3)
                         + 38;               // alignment/overhead safety
            } else {
                // split path: include all buffers
                per_kang = sizeof(Kangaroo)
                         + (size_t)config.steps_per_cycle * sizeof(uint16_t)
                         + (size_t)GPUContext::MAX_DP_PER_KANG * sizeof(uint256_t)
                         + 1 + 4 + 1
                         + sizeof(uint256_t) * 2
                         + 46;
            }

            // Split available VRAM: 60% hash table, 40% kangaroos.
            //
            // The hash table is the binding constraint, not the kangaroo
            // count. A bigger table allows a SMALLER DP_MODULUS, which lowers
            // the overhead ratio, which in turn allows MORE kangaroos — so
            // spending VRAM on the table buys parallelism twice over. The
            // kangaroo count is capped by the overhead ratio further down
            // anyway, so a 70% kangaroo share just left memory idle.
            size_t hash_budget = (size_t)(available * 0.60);
            size_t kang_budget = available - hash_budget;

            if (auto_hash) {
                // Hash capacity from budget (sizeof(HashEntry) is 56 since the
                // 128-bit fingerprint / 256-bit distance fix)
                long long auto_cap = (long long)(hash_budget / sizeof(HashEntry));
                // Round down to power of 2 for efficient hashing
                long long pow2 = 1;
                while (pow2 * 2 <= auto_cap) pow2 *= 2;

                // v11.24: cap it. Filling the VRAM with hash table is not free.
                // Measured on puzzle #60, everything else identical (DP=2^16
                // auto, herd 1M): 67,108,864 entries (3584 MB) took 74-82 s,
                // 16,777,216 entries (896 MB) took 36-48 s. Same key, same
                // hops-per-second policy — the big table just thrashes L2 and
                // memory, and at solve it sits at 0.1% fill either way. The
                // VRAM it frees goes to kangaroos, which is where it helps.
                const long long HASH_CAP_MAX = 16777216;
                bool capped = (pow2 > HASH_CAP_MAX);
                if (capped) pow2 = HASH_CAP_MAX;
                config.hash_capacity = pow2;
                printf("[AUTO-DETECT] HASH_CAPACITY = %lld (%.0f MB, %s)\n",
                       config.hash_capacity,
                       (double)config.hash_capacity * sizeof(HashEntry) / (1024.0 * 1024.0),
                       capped ? "capped: a bigger table measured SLOWER" : "from VRAM budget");
            } else {
                // User set explicit hash capacity — subtract from kang budget
                kang_budget = available - (size_t)config.hash_capacity * sizeof(HashEntry);
            }

            if (auto_kangaroos) {
                int total_kangaroos = (int)(kang_budget / per_kang);
                // Round down to multiple of batch_K × 3 (for 1/3 split)
                int align = batch_K * 3;
                total_kangaroos = (total_kangaroos / align) * align;
                if (total_kangaroos < align) total_kangaroos = align;

                int n_tame = total_kangaroos / 3;
                int n_wild = total_kangaroos - n_tame;
                if (batch_K > 1) {
                    n_tame = (n_tame / batch_K) * batch_K;
                    n_wild = (n_wild / (2 * batch_K)) * (2 * batch_K);
                }
                config.num_tame = n_tame;
                config.num_wild = n_wild;

                printf("[AUTO-DETECT] TAME_SEEDS = %d, WILD_KANGAROOS = %d, total = %d\n",
                       n_tame, n_wild, n_tame + n_wild);
                printf("[AUTO-DETECT] VRAM per GPU: kangaroos %.0f MB + hash %.0f MB + fixed %.0f MB = %.0f MB / %zu MB\n",
                       (double)(n_tame + n_wild) * per_kang / (1024.0 * 1024.0),
                       (double)config.hash_capacity * sizeof(HashEntry) / (1024.0 * 1024.0),
                       (double)fixed_overhead / (1024.0 * 1024.0),
                       (double)((size_t)(n_tame + n_wild) * per_kang
                                + (size_t)config.hash_capacity * sizeof(HashEntry)
                                + fixed_overhead) / (1024.0 * 1024.0),
                       min_vram / (1024 * 1024));
            }
        }
    }

    // Finalize kangaroo count after auto-detect
    api_compute_total_kangaroos(config);

    // DP_MODULUS auto-calculation (needs hash_capacity to be set).
    // Also caps the kangaroo count: past a point, MORE kangaroos means MORE
    // total work, because the DP overhead ratio scales linearly with them.
    if (dp_auto && config.hash_capacity > 0) {
        long long max_kang = config.kangaroos;
        config.dp_modulus = calculate_optimal_dp_modulus(total_range_width,
                                                         config.dp_check_interval,
                                                         config.hash_capacity,
                                                         config.kangaroos,
                                                         &max_kang);
        printf("[DP_AUTO] DP_MODULUS auto-calculated: %lu (2^%.1f)\n",
               (unsigned long)config.dp_modulus, log2((double)config.dp_modulus));

        if (max_kang > 0 && max_kang < (long long)config.kangaroos) {
            // Re-partition 1:2 tame:wild at the capped total, keeping the
            // batch_K alignment the kernels require.
            int total = (int)max_kang;
            int n_tame = total / 3;
            int n_wild = total - n_tame;
            if (batch_K > 1) {
                n_tame = (n_tame / batch_K) * batch_K;
                n_wild = (n_wild / (2 * batch_K)) * (2 * batch_K);
                if (n_tame == 0) n_tame = batch_K;
                if (n_wild == 0) n_wild = 2 * batch_K;
            }
            printf("[DP_AUTO] Kangaroos reduced %d -> %d (tame=%d wild=%d)\n",
                   config.kangaroos, n_tame + n_wild, n_tame, n_wild);
            config.num_tame = n_tame;
            config.num_wild = n_wild;
            api_compute_total_kangaroos(config);
        }
    }

    // Safety valve: warn if DP_MODULUS would cause hash table saturation
    if (config.hash_capacity > 0 && config.dp_modulus > 0) {
        int bit_length = 0;
        for (int i = 3; i >= 0; i--) {
            if (total_range_width.limbs[i] != 0) {
                bit_length = i * 64 + (64 - __builtin_clzll(total_range_width.limbs[i]));
                break;
            }
        }
        double sqrt_range = pow(2.0, (bit_length - 1) / 2.0);
        double expected_dps = 1.15 * sqrt_range /
            ((double)config.dp_modulus * (double)config.dp_check_interval);
        double fill_ratio = expected_dps / (double)config.hash_capacity;

        // Report the overhead the user is actually paying, auto or manual.
        double ratio_now = (double)config.kangaroos *
                           (double)config.dp_modulus / sqrt_range;
        printf("[DP_CHECK] fill=%.1f%%  overhead ratio=%.3f  ->  K_effective=%.2f  (SOTA=1.15)\n",
               100.0 * fill_ratio, ratio_now, 1.15 + ratio_now);
        if (ratio_now > 1.0) {
            printf("[WARNING] overhead ratio %.1f means ~%.0fx more work than SOTA.\n",
                   ratio_now, (1.15 + ratio_now) / 1.15);
            printf("          Lower DP_MODULUS, or use fewer kangaroos.\n");
        }

        // Only intervene when the table would actually overflow (past the
        // 0.85 refresh threshold that discards DPs).
        if (fill_ratio > 0.85) {
            long long dummy_max = config.kangaroos;
            uint64_t safe_dp = calculate_optimal_dp_modulus(total_range_width,
                                                            config.dp_check_interval,
                                                            config.hash_capacity,
                                                            config.kangaroos,
                                                            &dummy_max);
            if (dp_auto) {
                config.dp_modulus = safe_dp;
            } else {
                double days_to_fill = (double)config.hash_capacity /
                    (710e6 / (double)config.dp_modulus * 86400.0);
                printf("[WARNING] DP_MODULUS=%lu: hash table fills in ~%.0f days (optimal: %lu = 2^%.0f)\n",
                       (unsigned long)config.dp_modulus, days_to_fill,
                       (unsigned long)safe_dp, log2((double)safe_dp));
            }
        }
    }

    if (!api_run_validations(config)) {
        api_shutdown_math_engine();
        return 1;
    }
    printf("[CONFIG] tame=%d wild=%d total=%d  hash_capacity=%lld  blocks=%d×%d\n",
           config.num_tame, config.num_wild, config.kangaroos,
           config.hash_capacity, config.num_blocks, config.block_size);

    std::vector<GPUContext> gpus;
    multi_gpu_init(gpus, num_gpus, config);

    // Common data computed on GPU 0
    CHECK_CUDA(cudaSetDevice(0));

    uint256_t h_n = hex_to_uint256(SECP256K1_N_HEX);
    Point_Device_Jacobian g_jac = get_secp256k1_generator_jac();

    // =====================================================================
    // Range and stride (computed once, shared)
    // =====================================================================
    uint256_t range_min   = config.range_start;
    uint256_t range_max   = config.range_end;
    uint256_t range_size  = cpu_uint256_sub(range_max, range_min);

    // =====================================================================
    // SYMMETRY METHOD: halve the search range
    // Q' = Q - mid_key*G searches [0, N/2], -Q' searches [0, N/2] mirrored
    // =====================================================================
    uint256_t half_range;
    half_range.limbs[3] = range_size.limbs[3] >> 1;
    half_range.limbs[2] = (range_size.limbs[2] >> 1) | (range_size.limbs[3] << 63);
    half_range.limbs[1] = (range_size.limbs[1] >> 1) | (range_size.limbs[2] << 63);
    half_range.limbs[0] = (range_size.limbs[0] >> 1) | (range_size.limbs[1] << 63);

    // mid_key = range_start + half_range (safe: result << n so mod is identity)
    uint256_t mid_key = cpu_mod_add(config.range_start, half_range, h_n);

    // Effective search range is half_range (full 256-bit, no truncation)
    int half_range_bits = 0;
    for (int i = 3; i >= 0; i--) {
        if (half_range.limbs[i] != 0) {
            half_range_bits = i * 64 + (64 - __builtin_clzll(half_range.limbs[i]));
            break;
        }
    }

    printf("[SYMMETRY] mid_key  = 0x%s\n", uint256_to_hex(mid_key).c_str());
    printf("[SYMMETRY] half_range = 0x%s (%d bits)\n",
           uint256_to_hex(half_range).c_str(), half_range_bits);

    // Apply RCKangaroo adaptive DP formula if DP_AUTO=1 OR use_cpu_hash_only for >64-bit
    if (config.dp_auto || (config.use_cpu_hash_only && half_range_bits >= 64)) {
        int total_kangaroos = config.num_tame + config.num_wild;
        uint64_t computed_dp = compute_dp_modulus_auto(total_kangaroos, half_range_bits,
                                                        config.dp_overhead_target);

        // Also respect MAX_HOPS constraint (lesson #10)
        if (computed_dp > (uint64_t)config.max_hops) {
            fprintf(stderr, "[DP_AUTO] Clamping DP_MODULUS from %lu to MAX_HOPS=%d\n",
                    computed_dp, config.max_hops);
            computed_dp = config.max_hops;
        }

        fprintf(stderr, "[DP_AUTO] Overriding config DP_MODULUS %lu → %lu (cpu_hash_only=%d)\n",
                config.dp_modulus, computed_dp, config.use_cpu_hash_only);
        config.dp_modulus = computed_dp;
    }

    if (batch_K > 1) {
        int total_kang = config.num_tame + config.num_wild;
        int total_threads = total_kang / batch_K;
        printf("[BATCH] K=%d  kangaroos=%d (tame=%d wild=%d)  threads=%d\n",
               batch_K, total_kang, config.num_tame, config.num_wild, total_threads);
        printf("[BATCH] tame:wild ratio = %.1f:1  (1 field_inv per %d hops)\n",
               (double)config.num_tame / config.num_wild, batch_K);
    }

    // =====================================================================
    // Jump table (built on GPU 0, copied to all GPUs)
    // =====================================================================
    int step_base = (half_range_bits + 1) / 2;  // ceil(log2(sqrt(half_range)))

    // Taratura dei salti — BLOCCO G, 3 settembre 2026. La formula sopra
    // sotto-dimensiona i salti di esattamente un bit. Disegno appaiato, 30 chiavi
    // casuali a 47 bit x 5 tarature x 2 bracci, stesse chiavi nelle stesse finestre
    // (K mediano, CAMPAGNA_7/dati/blocco_G.csv):
    //
    //   delta    ON      OFF
    //    -2    26,20    3,16
    //    -1     6,89    2,16
    //     0     3,20    1,77   <- taratura fino alla 11.19
    //    +1     1,73    1,72   <- ottimo: i due bracci pareggiano
    //    +2     1,88    1,94
    //
    // Non era la negation map a danneggiare K, erano i salti mal tarati per lei.
    // Guadagno sul tempo: 1,85x sulla mediana, 1,53x sulla media.
    //
    // LS_STEP_DELTA resta come override ASSOLUTO (non additivo): LS_STEP_DELTA=0
    // riproduce esattamente la taratura pre-11.20, e i delta conservano lo stesso
    // significato che hanno nel CSV del Blocco G.
    int step_delta = 1;
    if (const char* _sd = getenv("LS_STEP_DELTA")) {
        step_delta = atoi(_sd);
        fprintf(stderr, "[STEP_DELTA] override da ambiente: delta=%d\n", step_delta);
    }
    step_base += step_delta;
    fprintf(stderr, "[STEP_DELTA] step_base %d -> %d (delta=%+d)\n",
            step_base - step_delta, step_base, step_delta);
    if (step_base < 1) step_base = 1;

    // Jump table seed: 0 = time-based (different each run)
    uint64_t jt_seed = config.jump_table_seed;
    if (jt_seed == 0) {
        jt_seed = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
    }
    fprintf(stderr, "[JUMP_SEED] seed=%lu\n", (unsigned long)jt_seed);

    // Build on GPU 0
    dim3 blockDimJT(128);
    dim3 gridDimJT((config.jump_table_size + blockDimJT.x - 1) / blockDimJT.x);

    build_jump_table_kernel<<<gridDimJT, blockDimJT>>>(
        gpus[0].d_jump_table, gpus[0].d_jump_distances, g_jac, h_n,
        step_base, config.jump_table_size, jt_seed);
    CHECK_CUDA(cudaDeviceSynchronize());

    // Copy jump table from GPU 0 to host, then to all GPUs
    Point_Device_Affine* h_jump_table_tmp = new Point_Device_Affine[config.jump_table_size];
    uint256_t* h_jump_dist_tmp = new uint256_t[config.jump_table_size];

    CHECK_CUDA(cudaMemcpy(h_jump_table_tmp, gpus[0].d_jump_table,
        sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyDeviceToHost));
    CHECK_CUDA(cudaMemcpy(h_jump_dist_tmp, gpus[0].d_jump_distances,
        sizeof(uint256_t) * config.jump_table_size, cudaMemcpyDeviceToHost));

    // Print jump table stats to stderr (supports >64-bit distances)
    {
        double min_log2 = 1e30, max_log2 = 0, sum_log2 = 0;
        for (int j = 0; j < config.jump_table_size; j++) {
            const uint256_t& d = h_jump_dist_tmp[j];
            // Compute log2 of the 256-bit distance
            double dval = 0;
            for (int i = 3; i >= 0; i--)
                dval = dval * 18446744073709551616.0 + (double)d.limbs[i];
            double l2 = (dval > 0) ? log2(dval) : 0;
            if (l2 < min_log2) min_log2 = l2;
            if (l2 > max_log2) max_log2 = l2;
            sum_log2 += l2;
        }
        double avg_log2 = sum_log2 / config.jump_table_size;
        fprintf(stderr, "[JUMP_TABLE] step_base=%d  entries=%d  avg=2^%.1f  min=2^%.1f  max=2^%.1f\n",
                step_base, config.jump_table_size, avg_log2, min_log2, max_log2);
    }

    // VERIFY jump table: check first 3 entries (point[j] == dist[j]*G ?)
    {
        secp256k1_context* jctx = secp256k1_context_create(SECP256K1_CONTEXT_SIGN | SECP256K1_CONTEXT_VERIFY);
        int bad = 0;
        for (int j = 0; j < 3 && j < config.jump_table_size; j++) {
            const uint256_t& dist_j = h_jump_dist_tmp[j];
            // Convert uint256_t to big-endian 32-byte scalar
            unsigned char sec[32] = {};
            for (int L = 0; L < 4; L++)
                for (int b = 0; b < 8; b++)
                    sec[31 - (L * 8 + b)] = (dist_j.limbs[L] >> (b * 8)) & 0xFF;
            secp256k1_pubkey pk;
            [[maybe_unused]] int rc_pk = secp256k1_ec_pubkey_create(jctx, &pk, sec);
            unsigned char out[65]; size_t olen = 65;
            secp256k1_ec_pubkey_serialize(jctx, out, &olen, &pk, SECP256K1_EC_UNCOMPRESSED);
            uint64_t exp_x0 = 0;
            for (int b = 0; b < 8; b++) exp_x0 |= ((uint64_t)out[32 - b]) << (b * 8);
            uint64_t act_x0 = h_jump_table_tmp[j].x.limbs[0];
            bool match = (exp_x0 == act_x0);
            // Compute log2 for display
            double dval = 0;
            for (int i = 3; i >= 0; i--)
                dval = dval * 18446744073709551616.0 + (double)dist_j.limbs[i];
            fprintf(stderr, "[JMP_VERIFY] j=%d dist=2^%.1f  x_lo: act=0x%016lx exp=0x%016lx %s\n",
                    j, log2(dval), (unsigned long)act_x0, (unsigned long)exp_x0,
                    match ? "OK" : "MISMATCH!!");
            if (!match) bad++;
        }
        secp256k1_context_destroy(jctx);
        if (bad) fprintf(stderr, "[JMP_VERIFY] WARNING: %d entries mismatched!\n", bad);
    }

    // Copy jump table data to all GPUs (device memory + constant memory)
    for (int g = 0; g < num_gpus; g++) {
        CHECK_CUDA(cudaSetDevice(g));

        if (g > 0) {
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jump_table, h_jump_table_tmp,
                sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyHostToDevice));
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jump_distances, h_jump_dist_tmp,
                sizeof(uint256_t) * config.jump_table_size, cudaMemcpyHostToDevice));
        }

        // Initialize constant memory on each GPU
        init_constant_jump_table(h_jump_table_tmp, h_jump_dist_tmp, config.jump_table_size);
        CHECK_CUDA(cudaGetLastError());

        init_constant_n(&h_n);
        CHECK_CUDA(cudaGetLastError());

        init_constant_dp(&config.dp_modulus);
        CHECK_CUDA(cudaGetLastError());
        init_constant_dp_check_interval(&config.dp_check_interval);
        CHECK_CUDA(cudaGetLastError());
        {
            uint32_t auto_flag = config.affine_auto ? 1u : 0u;
            init_constant_affine_params(&auto_flag, &config.affine_interval);
            CHECK_CUDA(cudaGetLastError());
        }

        // Init CPU-only hash flag
        {
            int cpu_hash_flag = config.use_cpu_hash_only ? 1 : 0;
            CHECK_CUDA(cudaMemcpyToSymbol(c_use_cpu_hash_only, &cpu_hash_flag, sizeof(int)));
            fprintf(stderr, "[CONST_MEM] c_use_cpu_hash_only=%d\n", cpu_hash_flag);
        }
    }

    // Configure shared memory carve-out for rcstyle kernels.
    // With JTS=512: s_jump (32KB) + s_jdist (8KB compact) = 40KB/block × 2 blocks = 80KB
    // → 100KB partition → 28KB L1. MaxShared ensures partition fits 2 blocks.
    {
        CHECK_CUDA(cudaSetDevice(0));
        cudaFuncSetAttribute(kernelA_rcstyle8,  cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_rcstyle12, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_rcstyle16, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_rcstyle24, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_rcstyle32, cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        cudaFuncSetAttribute(kernelA_rcstyle,   cudaFuncAttributePreferredSharedMemoryCarveout, cudaSharedmemCarveoutMaxShared);
        fprintf(stderr, "[SHARED_MEM] Configured MaxShared carve-out for rcstyle kernels (JTS=%d)\n",
                config.jump_table_size);
    }

    // Initialize jmp2 and jmp3 tables from the regular jump table.
    // Only needed for split-kernel path (K < 8); mega kernel doesn't use these buffers.
    if (batch_K < 8) {
        for (int g = 0; g < num_gpus; g++) {
            CHECK_CUDA(cudaSetDevice(g));
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp2_points, h_jump_table_tmp,
                sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyHostToDevice));
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp2_distances, h_jump_dist_tmp,
                sizeof(uint256_t) * config.jump_table_size, cudaMemcpyHostToDevice));
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp3_points, h_jump_table_tmp,
                sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyHostToDevice));
            CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp3_distances, h_jump_dist_tmp,
                sizeof(uint256_t) * config.jump_table_size, cudaMemcpyHostToDevice));
        }
        fprintf(stderr, "[JMP_TABLES] jmp2/jmp3 initialized from regular jump table\n");
    }

    delete[] h_jump_table_tmp;
    delete[] h_jump_dist_tmp;

    // =====================================================================
    // Build jmp2 and jmp3 tables for loop detection (Phase 2)
    // jmp2/jmp3: DISABLED (loop detection buffers not allocated to save VRAM)
    // =====================================================================
    // {
    //     uint64_t jt_seed2 = jt_seed ^ 0x1234567890ABCDEFULL;
    //     uint64_t jt_seed3 = jt_seed ^ 0xFEDCBA0987654321ULL;
    //
    //     // Build jmp2 on GPU 0 (same step_base, different seed)
    //     CHECK_CUDA(cudaSetDevice(0));
    //     build_jump_table_kernel<<<gridDimJT, blockDimJT>>>(
    //         gpus[0].d_jmp2_points, gpus[0].d_jmp2_distances, g_jac, h_n,
    //         step_base, config.jump_table_size, jt_seed2);
    //     CHECK_CUDA(cudaDeviceSynchronize());
    //
    //     // Build jmp3 on GPU 0 (larger jumps for loop escape: step_base + 10)
    //     build_jump_table_kernel<<<gridDimJT, blockDimJT>>>(
    //         gpus[0].d_jmp3_points, gpus[0].d_jmp3_distances, g_jac, h_n,
    //         step_base + 10, config.jump_table_size, jt_seed3);
    //     CHECK_CUDA(cudaDeviceSynchronize());
    //
    //     // Copy jmp2/jmp3 from GPU 0 to other GPUs
    //     if (num_gpus > 1) {
    //         Point_Device_Affine* h_jmp2_tmp = new Point_Device_Affine[config.jump_table_size];
    //         uint256_t* h_jd2_tmp = new uint256_t[config.jump_table_size];
    //         Point_Device_Affine* h_jmp3_tmp = new Point_Device_Affine[config.jump_table_size];
    //         uint256_t* h_jd3_tmp = new uint256_t[config.jump_table_size];
    //
    //         CHECK_CUDA(cudaMemcpy(h_jmp2_tmp, gpus[0].d_jmp2_points,
    //             sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyDeviceToHost));
    //         CHECK_CUDA(cudaMemcpy(h_jd2_tmp, gpus[0].d_jmp2_distances,
    //             sizeof(uint256_t) * config.jump_table_size, cudaMemcpyDeviceToHost));
    //         CHECK_CUDA(cudaMemcpy(h_jmp3_tmp, gpus[0].d_jmp3_points,
    //             sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyDeviceToHost));
    //         CHECK_CUDA(cudaMemcpy(h_jd3_tmp, gpus[0].d_jmp3_distances,
    //             sizeof(uint256_t) * config.jump_table_size, cudaMemcpyDeviceToHost));
    //
    //         for (int g = 1; g < num_gpus; g++) {
    //             CHECK_CUDA(cudaSetDevice(g));
    //             CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp2_points, h_jmp2_tmp,
    //                 sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyHostToDevice));
    //             CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp2_distances, h_jd2_tmp,
    //                 sizeof(uint256_t) * config.jump_table_size, cudaMemcpyHostToDevice));
    //             CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp3_points, h_jmp3_tmp,
    //                 sizeof(Point_Device_Affine) * config.jump_table_size, cudaMemcpyHostToDevice));
    //             CHECK_CUDA(cudaMemcpy(gpus[g].d_jmp3_distances, h_jd3_tmp,
    //                 sizeof(uint256_t) * config.jump_table_size, cudaMemcpyHostToDevice));
    //         }
    //         delete[] h_jmp2_tmp;
    //         delete[] h_jd2_tmp;
    //         delete[] h_jmp3_tmp;
    //         delete[] h_jd3_tmp;
    //     }
    //
    //     fprintf(stderr, "[JMP_TABLES] Built jmp2 (seed=%lu) and jmp3 (step_base=%d, seed=%lu)\n",
    //             (unsigned long)jt_seed2, step_base + 10, (unsigned long)jt_seed3);
    // }

    // Stride for symmetry: covers [0, half_range] with num_tame seeds
    uint256_t stride = resolve_stride(config, half_range, half_range);

    // =====================================================================
    // Tame seeds: cover [0, half_range] uniformly
    // =====================================================================
    {
        int tame_offset = 0;
        for (int g = 0; g < num_gpus; g++) {
            GPUContext& ctx = gpus[g];
            if (ctx.num_tame <= 0) continue;

            CHECK_CUDA(cudaSetDevice(g));

            // Tame seeds span [0, half_range], starting at stride/2 offset
            // FIX: Use full 256-bit arithmetic to avoid truncation for >64-bit ranges
            uint256_t stride_div2 = cpu_uint256_div2(stride);

            // Compute tame_offset * stride using 256-bit modular multiplication
            // (we use n as modulus since all operations are mod n anyway)
            uint256_t offset_mul_stride = cpu_mod_mul((uint256_t){(uint64_t)tame_offset, 0, 0, 0}, stride, h_n);

            uint256_t d0_gpu = cpu_uint256_add(stride_div2, offset_mul_stride);
            // Network mode: shift this client's lattice by client_id/1024 of a
            // stride, so two clients never start a kangaroo on the same point.
            if (config.client_id != 0) {
                uint256_t ph = cpu_mod_mul((uint256_t){(uint64_t)(config.client_id % 1024), 0, 0, 0}, stride, h_n);
                for (int sh = 0; sh < 10; sh++) ph = cpu_uint256_div2(ph);
                d0_gpu = cpu_mod_add(d0_gpu, ph, h_n);
            }

            dim3 blockDimTS(64);
            dim3 gridDimTS((ctx.num_tame + blockDimTS.x - 1) / blockDimTS.x);

            build_tame_seeds_kernel<<<gridDimTS, blockDimTS>>>(
                ctx.d_tame_seeds, ctx.d_tame_seed_dist, ctx.num_tame,
                d0_gpu, stride, g_jac, h_n);
            CHECK_CUDA(cudaDeviceSynchronize());

            tame_offset += ctx.num_tame;
        }
    }

    // =====================================================================
    // Wild start points: Q' = Q - mid*G, -Q' = mid*G - Q (symmetry)
    // =====================================================================
    Point_Device_Jacobian h_wild_start_point_gpu;  // original Q (for verification)
    api_get_wild_start_point(config.public_key_hex, &h_wild_start_point_gpu);

    Point_Device_Jacobian h_Q_prime, h_neg_Q_prime;
    api_compute_symmetry_points(config.public_key_hex, mid_key, &h_Q_prime, &h_neg_Q_prime);

    // =====================================================================
    // Init hash tables on all GPUs
    // =====================================================================
    int block_size = config.block_size;
    for (int g = 0; g < num_gpus; g++) {
        CHECK_CUDA(cudaSetDevice(g));
        int init_blocks = (config.hash_capacity + block_size - 1) / block_size;
        init_hash_table_kernel<<<init_blocks, block_size>>>(gpus[g].d_hash_table);
        CHECK_CUDA(cudaDeviceSynchronize());
    }

    // =====================================================================
    // Build wild seeds (uniform spacing — eliminates convergence)
    // Wild+: Q' + offset*G,  Wild-: -Q' + offset*G
    // =====================================================================
    uint256_t wild_stride;
    {
        int n_wild_per_group = config.num_wild / 2;
        if (n_wild_per_group < 1) n_wild_per_group = 1;
        uint64_t divisor = (uint64_t)n_wild_per_group;
        wild_stride = {0, 0, 0, 0};
        uint64_t remainder = 0;
        for (int i = 3; i >= 0; i--) {
            __uint128_t current = ((__uint128_t)remainder << 64) | half_range.limbs[i];
            wild_stride.limbs[i] = (uint64_t)(current / divisor);
            remainder = (uint64_t)(current % divisor);
        }
        if (wild_stride.limbs[0] == 0 && wild_stride.limbs[1] == 0 &&
            wild_stride.limbs[2] == 0 && wild_stride.limbs[3] == 0)
            wild_stride.limbs[0] = 1;

        printf("[WILD SEEDS] wild_stride = 0x%s  (uniform spacing, no decorrelation)\n",
               uint256_to_hex(wild_stride).c_str());
    }

    // d0_wild = wild_stride / 2  (center offset)
    uint256_t d0_wild_base;
    d0_wild_base.limbs[3] = wild_stride.limbs[3] >> 1;
    d0_wild_base.limbs[2] = (wild_stride.limbs[2] >> 1) | (wild_stride.limbs[3] << 63);
    d0_wild_base.limbs[1] = (wild_stride.limbs[1] >> 1) | (wild_stride.limbs[2] << 63);
    d0_wild_base.limbs[0] = (wild_stride.limbs[0] >> 1) | (wild_stride.limbs[1] << 63);
    if (config.client_id != 0) {   // same per-client lattice shift as the tame seeds
        uint256_t ph = cpu_mod_mul((uint256_t){(uint64_t)(config.client_id % 1024), 0, 0, 0}, wild_stride, h_n);
        for (int sh = 0; sh < 10; sh++) ph = cpu_uint256_div2(ph);
        d0_wild_base = cpu_mod_add(d0_wild_base, ph, h_n);
    }

    // =====================================================================
    // Initialize kangaroos on each GPU (tame seeds already built above)
    // =====================================================================
    int num_blocks = config.num_blocks;
    int wild_plus_offset = 0;
    int wild_minus_offset = 0;

    for (int g = 0; g < num_gpus; g++) {
        GPUContext& ctx = gpus[g];
        CHECK_CUDA(cudaSetDevice(g));

        // Test del doppio ripiegamento (4 set 2026). Se la negation map ripiega
        // davvero lo spazio di ricerca, la classe {P,-P} rende il gruppo wild-
        // (partito da -Q') ridondante, e i soli wild+ devono trovare ANCHE le
        // chiavi con k' negativo. Se non ci riescono, i due gruppi servono
        // davvero e l'ipotesi del doppio ripiegamento e' falsa.
#if WILD_SINGLE_GROUP
        int n_wp = ctx.num_wild;          // tutti i wild da Q'
        int n_wm = 0;                     // nessun gruppo da -Q'
#else
        int n_wp = ctx.num_wild / 2;      // wild+ count on this GPU
        int n_wm = ctx.num_wild - n_wp;   // wild- count on this GPU
#endif

        // Allocate temporary GPU buffers for wild seeds
        Point_Device_Jacobian* d_wp_seeds = nullptr;
        uint256_t* d_wp_dist = nullptr;
        Point_Device_Jacobian* d_wm_seeds = nullptr;
        uint256_t* d_wm_dist = nullptr;

        if (n_wp > 0) {
            CHECK_CUDA(cudaMalloc(&d_wp_seeds, (size_t)n_wp * sizeof(Point_Device_Jacobian)));
            CHECK_CUDA(cudaMalloc(&d_wp_dist,  (size_t)n_wp * sizeof(uint256_t)));
        }
        if (n_wm > 0) {
            CHECK_CUDA(cudaMalloc(&d_wm_seeds, (size_t)n_wm * sizeof(Point_Device_Jacobian)));
            CHECK_CUDA(cudaMalloc(&d_wm_dist,  (size_t)n_wm * sizeof(uint256_t)));
        }

        // Build wild+ seeds (from Q')
        if (n_wp > 0) {
            uint256_t d0_wp = d0_wild_base;
            if (wild_plus_offset > 0) {
                uint256_t off_idx = {(uint64_t)wild_plus_offset, 0, 0, 0};
                uint256_t off_val = cpu_mod_mul(off_idx, wild_stride, h_n);
                d0_wp = cpu_mod_add(d0_wp, off_val, h_n);
            }
            dim3 bWS(64);
            dim3 gWS((n_wp + bWS.x - 1) / bWS.x);
            build_wild_seeds_kernel<<<gWS, bWS>>>(
                d_wp_seeds, d_wp_dist, n_wp,
                d0_wp, wild_stride, h_Q_prime, g_jac, h_n);
            CHECK_CUDA(cudaDeviceSynchronize());
        }

        // Build wild- seeds (from -Q')
        if (n_wm > 0) {
            uint256_t d0_wm = d0_wild_base;
            if (wild_minus_offset > 0) {
                uint256_t off_idx = {(uint64_t)wild_minus_offset, 0, 0, 0};
                uint256_t off_val = cpu_mod_mul(off_idx, wild_stride, h_n);
                d0_wm = cpu_mod_add(d0_wm, off_val, h_n);
            }
            dim3 bWS(64);
            dim3 gWS((n_wm + bWS.x - 1) / bWS.x);
            build_wild_seeds_kernel<<<gWS, bWS>>>(
                d_wm_seeds, d_wm_dist, n_wm,
                d0_wm, wild_stride, h_neg_Q_prime, g_jac, h_n);
            CHECK_CUDA(cudaDeviceSynchronize());
        }

        // Initialize all kangaroos from pre-computed seeds
        int kang_blocks_init = (ctx.kangaroos + block_size - 1) / block_size;
        launch_initialize_kangaroos_kernel<<<kang_blocks_init, block_size>>>(
            ctx.d_kangaroos, ctx.d_tame_seeds, ctx.d_tame_seed_dist, ctx.num_tame,
            d_wp_seeds, d_wp_dist, d_wm_seeds, d_wm_dist,
            n_wp, ctx.kangaroos);
        CHECK_CUDA(cudaDeviceSynchronize());

        // Free temporary wild seed buffers
        if (d_wp_seeds) CHECK_CUDA(cudaFree(d_wp_seeds));
        if (d_wp_dist)  CHECK_CUDA(cudaFree(d_wp_dist));
        if (d_wm_seeds) CHECK_CUDA(cudaFree(d_wm_seeds));
        if (d_wm_dist)  CHECK_CUDA(cudaFree(d_wm_dist));

        wild_plus_offset  += n_wp;
        wild_minus_offset += n_wm;
    }

    // Initialize SoA position buffers (AoS -> SoA conversion for coalesced memory access)
    // Only needed for split-kernel path where kernelA_soa uses d_pos_x/d_pos_y.
    // K=8..64 use rcstyle (inline kernel), so SoA init is skipped for them.
    if (batch_K > 1 && batch_K < 8) {
        fprintf(stderr, "[SoA_INIT] Initializing SoA position buffers (K=%d, split path)...\n", batch_K);
        for (int g = 0; g < num_gpus; g++) {
            GPUContext& ctx = gpus[g];
            CHECK_CUDA(cudaSetDevice(g));
            int total_threads = ctx.kangaroos / batch_K;
            int soa_blocks = (total_threads + block_size - 1) / block_size;
            launch_init_soa_positions(
                batch_K,
                dim3(soa_blocks), dim3(block_size),
                ctx.d_kangaroos,
                ctx.d_pos_x,
                ctx.d_pos_y,
                ctx.kangaroos);
            CHECK_CUDA(cudaDeviceSynchronize());
        }
        fprintf(stderr, "[SoA_INIT] Complete (positions copied from d_kangaroos to d_pos_x/d_pos_y)\n");
    }

    // PRE-WALK VERIFICATION: check kangaroo #0 BEFORE any walking
    {
        CHECK_CUDA(cudaSetDevice(0));
        Kangaroo k0;
        CHECK_CUDA(cudaMemcpy(&k0, gpus[0].d_kangaroos, sizeof(Kangaroo), cudaMemcpyDeviceToHost));
        fprintf(stderr, "[PRE-WALK] Kang #0: type=%d inv=%d prev_jump=%d\n",
                k0.is_wild, k0.inv_flag, k0.prev_jump);
        fprintf(stderr, "[PRE-WALK]   point.x[0]=0x%016lx  point.z[0]=0x%016lx\n",
                (unsigned long)k0.current_point.x.limbs[0], (unsigned long)k0.current_point.z.limbs[0]);
        fprintf(stderr, "[PRE-WALK]   dist=0x%016lx%016lx%016lx%016lx\n",
                (unsigned long)k0.distance.limbs[3], (unsigned long)k0.distance.limbs[2],
                (unsigned long)k0.distance.limbs[1], (unsigned long)k0.distance.limbs[0]);

        // Verify: dist * G should match point (using libsecp256k1)
        secp256k1_context* vctx2 = secp256k1_context_create(SECP256K1_CONTEXT_SIGN | SECP256K1_CONTEXT_VERIFY);
        unsigned char seckey2[32] = {};
        for (int li = 0; li < 4; li++)
            for (int bi = 0; bi < 8; bi++)
                seckey2[31 - (li*8+bi)] = (k0.distance.limbs[li] >> (bi*8)) & 0xFF;
        secp256k1_pubkey dG2;
        if (secp256k1_ec_pubkey_create(vctx2, &dG2, seckey2)) {
            unsigned char pubout2[65]; size_t publen2 = 65;
            secp256k1_ec_pubkey_serialize(vctx2, pubout2, &publen2, &dG2, SECP256K1_EC_UNCOMPRESSED);
            uint64_t expected_x0 = 0;
            for (int b = 0; b < 8; b++)
                expected_x0 |= ((uint64_t)pubout2[32 - b]) << (b * 8);
            // Convert Jacobian to affine if Z != 1
            uint64_t actual_x0 = k0.current_point.x.limbs[0];
            uint64_t z0 = k0.current_point.z.limbs[0];
            fprintf(stderr, "[PRE-WALK]   actual_x_lo=0x%016lx  expected_x_lo=0x%016lx  Z=%lu  %s\n",
                    (unsigned long)actual_x0, (unsigned long)expected_x0, (unsigned long)z0,
                    (actual_x0 == expected_x0) ? "MATCH" : "MISMATCH (note: Z may not be 1)");
        }
        secp256k1_context_destroy(vctx2);
    }

    // Position cursor below banner (row 15) and clear from there down
    std::cout << "\033[15;1H";
    std::cout << "\033[J";

    // =====================================================================
    // SM occupancy (use GPU 0 for display)
    // =====================================================================
    double sm_occupancy_static = compute_sm_occupancy(0, block_size, batch_K);
    for (int g = 0; g < num_gpus; g++) {
        gpus[g].sm_occupancy = compute_sm_occupancy(g, block_size, batch_K);
    }

    // =====================================================================
    // Kangaroo probe from GPU 0 (for info display / tests) — 2 elements
    // =====================================================================
    Kangaroo* h_kang_probe = nullptr;
    CHECK_CUDA(cudaMallocHost(&h_kang_probe, 2 * sizeof(Kangaroo)));
    CHECK_CUDA(cudaSetDevice(0));
    copy_kangaroo_probe(h_kang_probe, gpus[0].d_kangaroos, gpus[0].num_tame);

    // =====================================================================
    // Startup tests (GPU 0 only)
    // =====================================================================
    CHECK_CUDA(cudaSetDevice(0));
    test_tame_seeds_gpu(gpus[0].d_tame_seeds, gpus[0].d_tame_seed_dist, g_jac, gpus[0].num_tame);
    run_all_tests(h_kang_probe, gpus[0].num_tame, gpus[0].num_wild, stride, config.range_start, range_size);

    // =====================================================================
    // CPU hash table for cross-GPU collision detection (or ALL DPs if use_cpu_hash_only)
    // =====================================================================
    size_t cpu_ht_capacity;
    if (config.use_cpu_hash_only) {
        // RCKangaroo-style: CPU handles ALL DPs, allocate large capacity
        // For 65-bit: expect ~8M DPs per round with DP_MODULUS=2048
        // Use 4x safety margin: 32M entries = ~1GB RAM
        cpu_ht_capacity = 1ULL << 25;  // 32M entries
        if (network_mode) cpu_ht_capacity = 1ULL << 10;   // unused: the server holds the table
        if (half_range_bits >= 68) cpu_ht_capacity = 1ULL << 26;  // 64M for 68-bit+
        if (half_range_bits >= 72) cpu_ht_capacity = 1ULL << 27;  // 128M for 72-bit+
        fprintf(stderr, "[CPU_HASH] RCKangaroo mode: capacity=%zu (%.1f MB)\n",
                cpu_ht_capacity, (cpu_ht_capacity * sizeof(CPUDPEntry)) / (1024.0 * 1024.0));
    } else {
        // Classic mode: CPU only for cross-GPU collisions
        cpu_ht_capacity = (size_t)config.hash_capacity * num_gpus * 2;
    }
    CPUHashTable cpu_hash_table(cpu_ht_capacity);

    // ---- DP sink: local table in standalone mode, server in network mode ----
    uint256_t net_remote_key = {{0, 0, 0, 0}};
    bool      net_remote_solved = false;
    auto net_flush = [&]() {
        if (!network_mode || net_buf.empty()) return;
        if (!net_client->send_dp_batch(net_buf, (uint32_t)0)) {
            if (net_client->solution_found()) return;   // server solved and hung up
            fprintf(stderr, "[NET] DP batch failed, reconnecting...\n");
            if (!net_client->reconnect()) { net_fatal = true; return; }
            if (!net_client->send_dp_batch(net_buf, (uint32_t)0)) { net_fatal = true; return; }
        }
        net_buf.clear();
    };
    auto dp_insert = [&](const DPExportEntry& e) -> int {
        if (!network_mode) return cpu_hash_table.insert_and_check(e);
        static_assert(sizeof(DPExportEntry) == sizeof(DPExportNetEntry), "DP wire layout drift");
        DPExportNetEntry n;
        memcpy(&n, &e, sizeof(n));
        n.gpu_id = (int32_t)(config.client_id * 1000 + (e.gpu_id % 1000));
        net_buf.push_back(n);
        if ((int)net_buf.size() >= config.net_batch_size) net_flush();
        return -1;   // collisions are the server's business
    };

    // =====================================================================
    // Hash table self-test: verifies the 128-bit fingerprint and the
    // 256-bit distance round-trip before burning any GPU time.
    // =====================================================================
    CHECK_CUDA(cudaSetDevice(0));
    if (!run_hash_table_selftest()) {
        fprintf(stderr, "\n[FATAL] Hash table self-test FAILED — aborting.\n");
        fprintf(stderr, "        Collisions from this build cannot be trusted.\n");
        multi_gpu_cleanup(gpus);
        api_shutdown_math_engine();
        return 1;
    }

    // =====================================================================
    // Checkpoint: check for existing checkpoint and restore if compatible
    // =====================================================================
    std::string ckpt_path = checkpoint_filepath(config);
    // =====================================================================
    // Search loop
    // =====================================================================
    int* d_tame_count = nullptr;
    int* d_wild_count = nullptr;
    CHECK_CUDA(cudaSetDevice(0));
    CHECK_CUDA(cudaMallocManaged(&d_tame_count, sizeof(int)));
    CHECK_CUDA(cudaMallocManaged(&d_wild_count, sizeof(int)));

    if (network_mode) {
        uint32_t tk = 0, tt = 0;
        for (int g = 0; g < num_gpus; g++) { tk += gpus[g].kangaroos; tt += gpus[g].num_tame; }
        net_client->send_ready(tk, tt, tk - tt);
    }

    std::cout << "Starting search on " << num_gpus << " GPU(s)...\n";
    auto      start_time        = std::chrono::high_resolution_clock::now();
    int       rounds            = 0;
    int       h_collision_found = 0;
    uint256_t h_solution        = {0,0,0,0};
    double    total_hops        = 0.0;
    double    total_time_ms     = 0.0;
    int       display_rounds    = 0;

    // Attempt checkpoint restore
    if (config.checkpoint_interval > 0 && checkpoint_exists(ckpt_path, config)) {
        CheckpointGlobalState gs;
        if (checkpoint_load(ckpt_path, gpus, config, gs, &cpu_hash_table)) {
            rounds         = gs.rounds;
            total_hops     = gs.total_hops;
            total_time_ms  = gs.total_time_ms;
            display_rounds = gs.display_rounds;
            // Adjust start_time backwards so elapsed_seconds display is cumulative
            auto offset = std::chrono::duration_cast<
                std::chrono::high_resolution_clock::duration>(
                    std::chrono::duration<double>(gs.elapsed_seconds));
            start_time = std::chrono::high_resolution_clock::now() - offset;

            printf("[CHECKPOINT] Resuming from round %d (%.0f hops, %.1fs elapsed)\n",
                   rounds, total_hops, gs.elapsed_seconds);
        }
    } else if (config.checkpoint_interval > 0) {
        printf("[CHECKPOINT] No checkpoint found — starting fresh (save every %ds)\n",
               config.checkpoint_interval);
    }

    // Checkpoint timer
    auto last_checkpoint_time = std::chrono::steady_clock::now();

    // Host buffer for DP export
    std::vector<DPExportEntry> h_dp_buffer(GPUContext::DP_EXPORT_CAPACITY);

    // Cumulative fingerprint sets for cross-type collision diagnostic.
    // Keyed on the full 128-bit fingerprint: a 64-bit key here would report
    // spurious "matches" that the table itself no longer makes.
    struct FpKey {
        uint64_t lo, hi;
        bool operator==(const FpKey& o) const { return lo == o.lo && hi == o.hi; }
    };
    struct FpKeyHash {
        size_t operator()(const FpKey& k) const {
            return (size_t)((k.lo ^ (k.hi * 0x9E3779B97F4A7C15ULL)) * 0x9E3779B97F4A7C15ULL);
        }
    };
    std::unordered_set<FpKey, FpKeyHash> cum_tame_fps, cum_wild_fps;
    int fp_match_total = 0;

    // Collision bookkeeping, kept apart so the log stops conflating three
    // very different events:
    //   useless_collisions  = WILD+/WILD- mirror merges (expected, no info)
    //   false_positives     = resolved to no valid key (genuine anomaly)
    long long useless_collisions = 0;
    long long false_positives    = 0;

    // Kangaroos to re-seed after a mirror merge (see reseed_kangaroo_kernel).
    //
    // ENABLE_MIRROR_RESEED = 0 records and reports mirror merges but does NOT
    // move any kangaroo. Use 0 for the first build after the fingerprint /
    // distance / collision-record changes: it keeps the run free of the one
    // code path that has never been executed, so the [COLL_CNT] numbers
    // measure those fixes and nothing else. Set to 1 once the baseline looks
    // right — the only thing that changes is that merged pairs get broken up.
    #define ENABLE_MIRROR_RESEED 0

    struct ReseedRequest { int gpu; int kang_id; int type; };
    std::vector<ReseedRequest> reseed_pending;
    long long reseed_total = 0;

    // Print actual linked register counts
    print_kernel_register_counts();

    // Verify constant memory values on GPU
    debug_constant_memory_kernel<<<1, 1>>>();
    CHECK_CUDA(cudaDeviceSynchronize());

    // Pause so the user can read the initialization/debug output
    sleep(3);

    // Clear all init output and redraw clean banner before search begins
    if (system("clear && printf \"\033[3J\"")) {}
    draw_banner();
    std::cout << "\033[15;1H" << std::flush;

    // Campiona potenza/clock/temperatura DURANTE i round: il pannello leggeva
    // NVML a kernel fermo e riportava un consumo da riposo come se fosse quello
    // del solver (135 W contro i 268 reali su 3080).
    gpu_load_sampler_start(0);

    while (h_collision_found == 0) {
        if (network_mode) {
            // Solution check FIRST: flushing DPs to a server that already solved
            // could get the connection reset and lose the unread key.
            if (net_client->solution_found()) {
                net_remote_solved = true;
                net_remote_key = net_client->get_solution();
                break;
            }
            net_flush();
            if (net_client->solution_found()) {
                net_remote_solved = true;
                net_remote_key = net_client->get_solution();
                break;
            }
            if (net_fatal) { fprintf(stderr, "[NET] Lost the server for good — stopping.\n"); break; }
        }
        rounds++;
        g_round_dp_attempts = 0.0;          // v11.18: contapassi del round
        for (int _g = 0; _g < G_MAX_GPUS_DP; _g++)   // v11.19: e per GPU
            g_round_dp_attempts_gpu[_g] = 0.0;
        // v11.19: audit della tabella hash catturato PRIMA del refresh che la
        // svuota. -1 = non campionato in questo round.
        int    audit_tame_pre = -1, audit_wild_pre = -1;
        double audit_fill_pre = -1.0;
        bool   audit_cleared  = false;
        auto t0 = std::chrono::high_resolution_clock::now();
        int collision_gpu = -1;

        // TIMING INSTRUMENTATION
        auto _tA = std::chrono::high_resolution_clock::now();

        // CUDA events for detailed kernel profiling
        cudaEvent_t start_kernel, stop_kernel;
        cudaEventCreate(&start_kernel);
        cudaEventCreate(&stop_kernel);
        cudaEventRecord(start_kernel, 0);

        // ============================================================
        // Launch kernels on ALL GPUs
        // ============================================================
        if (batch_K == 64) {
            // RCKangaroo-style unified kernel: K=64, 512 threads, no split
            // Distance, hash, DP, and GLV are all done inline — no KernelB/KernelC needed.
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 64;  // K=64
                int kang_blocks = (total_threads + 511) / 512;  // 512 threads/block
                kernelA_rcstyle<<<kang_blocks, 512>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }

            // CPU-Only Hash: Stream DPs to CPU after rcstyle kernel
            if (config.use_cpu_hash_only) {
                for (int g = 0; g < num_gpus && !h_collision_found; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));

                    int dp_gen_tame = 0, dp_gen_wild = 0;
                    int dp_count = read_dp_export_counts(ctx.d_dp_export_count,
                        GPUContext::DP_EXPORT_CAPACITY, g, &dp_gen_tame, &dp_gen_wild);

                    fprintf(stderr, "[DEBUG_DP] GPU %d: dp_count=%d\n", g, dp_count);

                    if (dp_count > 0) {
                        std::vector<DPExportEntry> h_dp_stream(dp_count);
                        CHECK_CUDA(cudaMemcpy(h_dp_stream.data(), ctx.d_dp_export,
                                              dp_count * sizeof(DPExportEntry), cudaMemcpyDeviceToHost));

                        fprintf(stderr, "[DEBUG_DP] Copied %d DPs, starting insert loop...\n", dp_count);
                        int inserted = 0;
                        for (int i = 0; i < dp_count && !h_collision_found; i++) {
                            int result = dp_insert(h_dp_stream[i]);
                            if (result >= 0) {
                                h_collision_found = 1;
                                collision_gpu = g;
                            }
                            inserted++;
                        }
                        fprintf(stderr, "[DEBUG_DP] Inserted %d DPs into CPU hash table\n", inserted);
                        CHECK_CUDA(cudaMemset(ctx.d_dp_export_count, 0, 3 * sizeof(int)));
                    }
                }
            }

            // Record kernel completion time
            cudaEventRecord(stop_kernel, 0);
            cudaEventSynchronize(stop_kernel);
            float kernel_ms = 0;
            cudaEventElapsedTime(&kernel_ms, start_kernel, stop_kernel);
            fprintf(stderr, "[CUDA_PROFILE] kernelA_rcstyle: %.2f ms (pure kernel time)\n", kernel_ms);
            cudaEventDestroy(start_kernel);
            cudaEventDestroy(stop_kernel);

        } else if (batch_K == 32) {
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 32;
                int kang_blocks = (total_threads + 255) / 256;
                kernelA_rcstyle32<<<kang_blocks, 256>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }
        } else if (batch_K == 24) {
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 24;
                int kang_blocks = (total_threads + 255) / 256;
                kernelA_rcstyle24<<<kang_blocks, 256>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }
        } else if (batch_K == 12) {
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 12;
                int kang_blocks = (total_threads + 255) / 256;
                kernelA_rcstyle12<<<kang_blocks, 256>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }
        } else if (batch_K == 16) {
            // DIAG v11.16: fotografia PRIMA del round (solo round 1, solo GPU 0)
            std::vector<Kangaroo> diag_t0, diag_w0, diag_t1, diag_w1;
            const int DIAG_WIN = 8, DIAG_PER = 256;
            if (rounds == 1) {
                CHECK_CUDA(cudaSetDevice(0));
                diag_snapshot(gpus[0].d_kangaroos, 0, gpus[0].num_tame,
                              DIAG_WIN, DIAG_PER, diag_t0);
                diag_snapshot(gpus[0].d_kangaroos, gpus[0].num_tame, gpus[0].num_wild,
                              DIAG_WIN, DIAG_PER, diag_w0);
            }
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 16;
                int kang_blocks = (total_threads + 255) / 256;
                kernelA_rcstyle16<<<kang_blocks, 256>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }
            // DIAG v11.16: fotografia DOPO il round e confronto
            if (rounds == 1) {
                CHECK_CUDA(cudaSetDevice(0));
                diag_snapshot(gpus[0].d_kangaroos, 0, gpus[0].num_tame,
                              DIAG_WIN, DIAG_PER, diag_t1);
                diag_snapshot(gpus[0].d_kangaroos, gpus[0].num_tame, gpus[0].num_wild,
                              DIAG_WIN, DIAG_PER, diag_w1);
                fprintf(stderr, "[DIAG_WALK] --- round 1, GPU 0, num_tame=%d num_wild=%d, "
                                "%d finestre x %d canguri per tipo ---\n",
                        gpus[0].num_tame, gpus[0].num_wild, DIAG_WIN, DIAG_PER);
                diag_report("TAME", false, 0, gpus[0].num_tame,
                            DIAG_WIN, DIAG_PER, diag_t0, diag_t1);
                diag_report("WILD", true, gpus[0].num_tame, gpus[0].num_wild,
                            DIAG_WIN, DIAG_PER, diag_w0, diag_w1);
            }
        } else if (batch_K == 8) {
            // RCKangaroo-style unified K=8 kernel
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));
                int total_threads = ctx.kangaroos / 8;
                int kang_blocks = (total_threads + 255) / 256;
                kernelA_rcstyle8<<<kang_blocks, 256>>>(
                    ctx.d_kangaroos,
                    ctx.d_collision_found, ctx.d_solution,
                    ctx.d_hash_table,
                    ctx.kangaroos, config.max_hops,
                    ctx.d_dp_export, ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g);
            }
            for (int g = 0; g < num_gpus; g++) {
                CHECK_CUDA(cudaSetDevice(g));
                CHECK_CUDA(cudaDeviceSynchronize());
            }

            // CPU-Only Hash: Stream DPs to CPU after unified kernel
            if (config.use_cpu_hash_only) {
                for (int g = 0; g < num_gpus && !h_collision_found; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));

                    int dp_gen_tame = 0, dp_gen_wild = 0;
                    int dp_count = read_dp_export_counts(ctx.d_dp_export_count,
                        GPUContext::DP_EXPORT_CAPACITY, g, &dp_gen_tame, &dp_gen_wild);

                    fprintf(stderr, "[DEBUG_DP] GPU %d: dp_count=%d\n", g, dp_count);

                    if (dp_count > 0) {
                        std::vector<DPExportEntry> h_dp_stream(dp_count);
                        CHECK_CUDA(cudaMemcpy(h_dp_stream.data(), ctx.d_dp_export,
                                              dp_count * sizeof(DPExportEntry), cudaMemcpyDeviceToHost));

                        fprintf(stderr, "[DEBUG_DP] Copied %d DPs, starting insert loop...\n", dp_count);
                        int inserted = 0;
                        for (int i = 0; i < dp_count && !h_collision_found; i++) {
                            int result = dp_insert(h_dp_stream[i]);
                            if (result >= 0) {
                                h_collision_found = 1;
                                collision_gpu = g;
                            }
                            inserted++;
                        }
                        fprintf(stderr, "[DEBUG_DP] Inserted %d DPs into CPU hash table\n", inserted);
                        CHECK_CUDA(cudaMemset(ctx.d_dp_export_count, 0, 3 * sizeof(int)));
                    }
                }
            }
        } else if (batch_K > 1) {
            // Split KernelA + KernelB + KernelC path
            int cycles = config.max_hops / config.steps_per_cycle;
            if (cycles < 1) cycles = 1;

            // Kernel timing (first round only)
            cudaEvent_t tA0, tA1, tB0, tB1;
            bool do_timing = (rounds == 1);
            if (do_timing) {
                cudaEventCreate(&tA0); cudaEventCreate(&tA1);
                cudaEventCreate(&tB0); cudaEventCreate(&tB1);
            }
            float sum_tA = 0, sum_tB = 0;

            for (int c = 0; c < cycles; c++) {
                fprintf(stderr, "[C_LOOP_DBG] c=%d rounds=%d batch_K=%d\n", c, rounds, batch_K);
                // Reset DP staging counters and looped_kangs counter
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaMemset(gpus[g].d_dp_kang_count, 0, (size_t)gpus[g].kangaroos));
                    CHECK_CUDA(cudaMemset(gpus[g].d_looped_kangs, 0, 2 * sizeof(uint32_t)));
                }
                // KernelA: walk only (K kangaroos per thread, log jumps)
                // K<16: use AoS (register-resident, K=8 fits in 255 regs)
                // K≥16: use SoA (coalesced global memory — K=16/24 cause register spilling in AoS)
                if (do_timing) cudaEventRecord(tA0);
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    int total_threads = ctx.kangaroos / batch_K;
                    int kang_blocks = (total_threads + block_size - 1) / block_size;

                    if (batch_K >= 8) {
                        // Use SoA for K≥8 (debug: was >=16; K=8 used to test SoA path)
                        launch_kernelA_soa(
                            batch_K,
                            dim3(kang_blocks), dim3(block_size),
                            ctx.d_kangaroos,
                            ctx.d_jumps_log,
                            ctx.d_dp_staging,
                            ctx.d_dp_kang_count,
                            ctx.d_jmp2_points,
                            ctx.d_L1S2,
                            ctx.d_pos_x,
                            ctx.d_pos_y,
                            ctx.kangaroos,
                            config.steps_per_cycle);
                    } else {
                        // Use AoS only for K<16 (register-resident, K=8 fits in 255 regs)
                        launch_kernelA(
                            batch_K,
                            dim3(kang_blocks), dim3(block_size),
                            ctx.d_kangaroos,
                            ctx.d_jumps_log,
                            ctx.d_dp_staging,
                            ctx.d_dp_kang_count,
                            ctx.d_jmp2_points,
                            ctx.d_L1S2,
                            ctx.kangaroos,
                            config.steps_per_cycle);
                    }
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
                if (do_timing) { cudaEventRecord(tA1); cudaEventSynchronize(tA1); float ms; cudaEventElapsedTime(&ms, tA0, tA1); sum_tA += ms; }

                // JUMP LOG DIAGNOSTIC: dump step-by-step jumps for kang_id 0 and 5
                if (rounds == 1 && c == 0 && num_gpus > 0) {
                    CHECK_CUDA(cudaSetDevice(0));
                    int spc = config.steps_per_cycle;
                    int dump_ids[] = {0, 5};
                    for (int kid : dump_ids) {
                        std::vector<uint16_t> h_log(spc);
                        CHECK_CUDA(cudaMemcpy(h_log.data(),
                            gpus[0].d_jumps_log + (size_t)kid * spc,
                            spc * sizeof(uint16_t), cudaMemcpyDeviceToHost));
                        fprintf(stderr, "[JLOG K=%d] kang_id=%d: ", batch_K, kid);
                        for (int s = 0; s < std::min(spc, 32); s++) {
                            uint16_t e = h_log[s];
                            fprintf(stderr, "%3d%s ", e & 0x1FF, (e >> 9 & 1) ? "n" : " ");
                        }
                        fprintf(stderr, "\n");
                    }
                }

                // DP diagnostic: sum d_dp_kang_count after first cycle of round 1
                if (rounds == 1 && c == 0) {
                    CHECK_CUDA(cudaSetDevice(0));
                    std::vector<uint8_t> h_dpk(gpus[0].kangaroos);
                    CHECK_CUDA(cudaMemcpy(h_dpk.data(), gpus[0].d_dp_kang_count,
                        (size_t)gpus[0].kangaroos, cudaMemcpyDeviceToHost));
                    int total_dp_hits = 0;
                    int kang_with_dp = 0;
                    int max_dp = 0;
                    for (int i = 0; i < gpus[0].kangaroos; i++) {
                        total_dp_hits += h_dpk[i];
                        if (h_dpk[i] > 0) kang_with_dp++;
                        if (h_dpk[i] > max_dp) max_dp = h_dpk[i];
                    }
                    fprintf(stderr, "[DP_DIAG] After cycle 0: total_dp_hits=%d kangs_with_dp=%d/%d max_dp=%d "
                        "expected=%.0f (steps=%d dp_mod=%lu mask=0x%lx)\n",
                        total_dp_hits, kang_with_dp, gpus[0].kangaroos, max_dp,
                        (double)gpus[0].kangaroos * config.steps_per_cycle / config.dp_modulus,
                        config.steps_per_cycle, (unsigned long)config.dp_modulus,
                        (unsigned long)(config.dp_modulus - 1));
                }

                // KernelB: distance accumulation + DP export + hash insert + loop detection
                if (do_timing) cudaEventRecord(tB0);
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    int kB_blocks = (ctx.kangaroos + block_size - 1) / block_size;
                    kernelB_distance_dp<<<kB_blocks, block_size>>>(
                        ctx.d_kangaroos,
                        ctx.d_jumps_log,
                        ctx.d_dp_staging,
                        ctx.d_dp_kang_count,
                        ctx.d_hash_table,
                        ctx.d_collision_found,
                        ctx.d_solution,
                        ctx.d_dp_export,
                        ctx.d_dp_export_count,
                        GPUContext::DP_EXPORT_CAPACITY,
                        g,
                        ctx.kangaroos,
                        config.steps_per_cycle,
                        ctx.d_jmp2_distances,
                        ctx.d_loop_table,
                        ctx.d_looped_kangs);
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
                if (do_timing) { cudaEventRecord(tB1); cudaEventSynchronize(tB1); float ms; cudaEventElapsedTime(&ms, tB0, tB1); sum_tB += ms; }

                // ========================================================
                // CPU-Only Hash: Stream DPs to CPU every N cycles
                // ========================================================
                if (config.use_cpu_hash_only && ((c+1) % config.dp_stream_interval == 0 || (c+1) == cycles)) {
                    for (int g = 0; g < num_gpus && !h_collision_found; g++) {
                        GPUContext& ctx = gpus[g];
                        CHECK_CUDA(cudaSetDevice(g));

                        int dp_gen_tame = 0, dp_gen_wild = 0;
                        int dp_count = read_dp_export_counts(ctx.d_dp_export_count,
                            GPUContext::DP_EXPORT_CAPACITY, g, &dp_gen_tame, &dp_gen_wild);

                        if (dp_count > 0) {
                            std::vector<DPExportEntry> h_dp_stream(dp_count);
                            CHECK_CUDA(cudaMemcpy(h_dp_stream.data(), ctx.d_dp_export,
                                                  dp_count * sizeof(DPExportEntry), cudaMemcpyDeviceToHost));

                            for (int i = 0; i < dp_count && !h_collision_found; i++) {
                                int result = dp_insert(h_dp_stream[i]);
                                if (result >= 0) {
                                    h_collision_found = 1;
                                    collision_gpu = g;
                                }
                            }

                            CHECK_CUDA(cudaMemset(ctx.d_dp_export_count, 0, 3 * sizeof(int)));
                        }
                    }

                    if (h_collision_found) {
                        fprintf(stderr, "[CPU_HASH_STREAM] Solution found, breaking cycle loop\n");
                        break;
                    }
                }

                // KernelC: loop escape for detected cycles
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    uint32_t looped_count = 0;
                    CHECK_CUDA(cudaMemcpy(&looped_count, ctx.d_looped_kangs,
                        sizeof(uint32_t), cudaMemcpyDeviceToHost));
                    if (looped_count > 0) {
                        fprintf(stderr, "[LOOP_DETECT GPU %d cycle %d] %u kangaroos in loops (L1S2/L1S4..L1S10)\n",
                                g, c, looped_count);
                        int kC_blocks = (looped_count + 255) / 256;
                        int stride = ctx.kangaroos / batch_K;
                        kernelC_loop_escape<<<kC_blocks, 256>>>(
                            ctx.d_kangaroos,
                            ctx.d_looped_kangs,
                            ctx.d_jmp3_points,
                            ctx.d_jmp3_distances,
                            ctx.d_L1S2,
                            config.jump_table_size,
                            ctx.d_pos_x, ctx.d_pos_y, batch_K, stride);
                    }
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
            }

            if (do_timing) {
                printf("[TIMING R1] KernelA total: %.1f ms (%.1f ms/cycle), KernelB total: %.1f ms (%.1f ms/cycle), ratio A/B: %.2f\n",
                    sum_tA, sum_tA/cycles, sum_tB, sum_tB/cycles, sum_tA/sum_tB);
                cudaEventDestroy(tA0); cudaEventDestroy(tA1);
                cudaEventDestroy(tB0); cudaEventDestroy(tB1);
            }
        } else {
            // Register-wave path: 1 kangaroo/thread, warp-level batch inversion
            int cycles = config.max_hops / config.steps_per_cycle;
            if (cycles < 1) cycles = 1;

            for (int c = 0; c < cycles; c++) {
                // Reset DP staging + looped_kangs
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaMemset(gpus[g].d_dp_kang_count, 0, (size_t)gpus[g].kangaroos));
                    CHECK_CUDA(cudaMemset(gpus[g].d_looped_kangs, 0, 2 * sizeof(uint32_t)));
                }
                // KernelA_regwave
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    int kang_blocks = (ctx.kangaroos + block_size - 1) / block_size;
                    kernelA_regwave<<<kang_blocks, block_size>>>(
                        ctx.d_kangaroos, ctx.d_jumps_log,
                        ctx.d_dp_staging, ctx.d_dp_kang_count,
                        ctx.d_jmp2_points, ctx.d_L1S2,
                        ctx.kangaroos, config.steps_per_cycle);
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
                // KernelB
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    int kB_blocks = (ctx.kangaroos + block_size - 1) / block_size;
                    kernelB_distance_dp<<<kB_blocks, block_size>>>(
                        ctx.d_kangaroos, ctx.d_jumps_log,
                        ctx.d_dp_staging, ctx.d_dp_kang_count,
                        ctx.d_hash_table, ctx.d_collision_found,
                        ctx.d_solution, ctx.d_dp_export,
                        ctx.d_dp_export_count, GPUContext::DP_EXPORT_CAPACITY,
                        g, ctx.kangaroos, config.steps_per_cycle,
                        ctx.d_jmp2_distances, ctx.d_loop_table,
                        ctx.d_looped_kangs);
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
                // KernelC
                for (int g = 0; g < num_gpus; g++) {
                    GPUContext& ctx = gpus[g];
                    CHECK_CUDA(cudaSetDevice(g));
                    uint32_t looped_count = 0;
                    CHECK_CUDA(cudaMemcpy(&looped_count, ctx.d_looped_kangs,
                        sizeof(uint32_t), cudaMemcpyDeviceToHost));
                    if (looped_count > 0) {
                        fprintf(stderr, "[LOOP_DETECT GPU %d] %u kangaroos in loops (end-of-round)\n",
                                g, looped_count);
                        int kC_blocks = (looped_count + 255) / 256;
                        int stride = ctx.kangaroos / batch_K;
                        kernelC_loop_escape<<<kC_blocks, 256>>>(
                            ctx.d_kangaroos, ctx.d_looped_kangs,
                            ctx.d_jmp3_points, ctx.d_jmp3_distances,
                            ctx.d_L1S2, config.jump_table_size,
                            ctx.d_pos_x, ctx.d_pos_y, batch_K, stride);
                    }
                }
                for (int g = 0; g < num_gpus; g++) {
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaDeviceSynchronize());
                }
            }
        }

        // TIMING: after kernel sync
        auto _tB = std::chrono::high_resolution_clock::now();
        fprintf(stderr, "[TIMING] kernel+sync: %.1f ms\n",
            std::chrono::duration<double, std::milli>(_tB - _tA).count());

        // ============================================================
        // Hash table refresh at 85% fill (per-GPU)
        // ============================================================
        // v11.19: l'audit dei tipi girava DOPO questo blocco, quindi ogni volta
        // che il refresh scattava trovava la tabella vuota e stampava "nothing
        // to audit" — cioe' taceva proprio nei round in cui serviva. Stessa
        // classe di errore del conteggio hop di v11.18: si misurava il momento
        // sbagliato. Ora si campiona qui, prima che qualcosa venga cancellato.
        if ((rounds % 5 == 0 || rounds == 1) && !config.use_cpu_hash_only) {
            CHECK_CUDA(cudaSetDevice(0));
            *d_tame_count = 0;
            *d_wild_count = 0;
            CHECK_CUDA(cudaDeviceSynchronize());
            audit_hash_table_types<<<256, 256>>>(gpus[0].d_hash_table, d_tame_count, d_wild_count);
            CHECK_CUDA(cudaDeviceSynchronize());
            audit_tame_pre = *d_tame_count;
            audit_wild_pre = *d_wild_count;
        }

        for (int g = 0; g < num_gpus; g++) {
            GPUContext& ctx = gpus[g];
            CHECK_CUDA(cudaSetDevice(g));

            unsigned long long hash_used_check = 0;
            CHECK_CUDA(cudaMemcpy(&hash_used_check, ctx.h_hash_table.size,
                                  sizeof(unsigned long long), cudaMemcpyDeviceToHost));
            if (g == 0) audit_fill_pre = 100.0 * (double)hash_used_check / (double)ctx.h_hash_table.capacity;
            if ((double)hash_used_check / (double)ctx.h_hash_table.capacity > 0.85) {
                if (g == 0) audit_cleared = true;
                ctx.cum_dps += hash_used_check;
                ctx.hash_epoch++;
                printf("\n[GPU %d][HASH REFRESH] Table at %.1f%% (%llu / %llu) — clearing (epoch %d)\n",
                       g, 100.0 * (double)hash_used_check / (double)ctx.h_hash_table.capacity,
                       hash_used_check, (unsigned long long)ctx.h_hash_table.capacity, ctx.hash_epoch);
                int init_blocks_ht = (ctx.h_hash_table.capacity + block_size - 1) / block_size;
                init_hash_table_kernel<<<init_blocks_ht, block_size>>>(ctx.d_hash_table);
                CHECK_CUDA(cudaDeviceSynchronize());
            }
        }

        // TIMING: after hash refresh
        auto _tC = std::chrono::high_resolution_clock::now();

        // ============================================================
        // Checkpoint save (periodic, based on checkpoint_interval)
        // ============================================================
        if (config.checkpoint_interval > 0) {
            auto now_ckpt = std::chrono::steady_clock::now();
            double since_ckpt = std::chrono::duration<double>(now_ckpt - last_checkpoint_time).count();
            if (since_ckpt >= (double)config.checkpoint_interval) {
                auto now_wall = std::chrono::high_resolution_clock::now();
                double elapsed_wall = std::chrono::duration<double>(now_wall - start_time).count();

                CheckpointGlobalState gs;
                gs.rounds          = rounds;
                gs.total_hops      = total_hops;
                gs.total_time_ms   = total_time_ms;
                gs.display_rounds  = display_rounds;
                gs.elapsed_seconds = elapsed_wall;

                checkpoint_save(ckpt_path, gpus, config, gs, &cpu_hash_table);
                last_checkpoint_time = now_ckpt;
            }
        }

        // TIMING: after checkpoint
        auto _tD = std::chrono::high_resolution_clock::now();

        // ============================================================
        // Hash table growth diagnostic (first 10 rounds + every 50th)
        // ============================================================
        if (rounds <= 10 || rounds % 50 == 0) {
            unsigned long long ht_sz = 0;
            CHECK_CUDA(cudaSetDevice(0));
            CHECK_CUDA(cudaMemcpy(&ht_sz, gpus[0].h_hash_table.size,
                sizeof(unsigned long long), cudaMemcpyDeviceToHost));

            // Read hash insert diagnostic counters
            unsigned long long h_new=0, h_dup=0, h_coll=0, h_exh=0, h_total=0;
            cudaMemcpyFromSymbol(&h_new,   g_ht_new_insert,        sizeof(unsigned long long));
            cudaMemcpyFromSymbol(&h_dup,   g_ht_dup_same,          sizeof(unsigned long long));
            cudaMemcpyFromSymbol(&h_coll,  g_ht_dup_diff_collision, sizeof(unsigned long long));
            cudaMemcpyFromSymbol(&h_exh,   g_ht_probe_exhausted,   sizeof(unsigned long long));
            cudaMemcpyFromSymbol(&h_total, g_ht_total_calls,       sizeof(unsigned long long));

            fprintf(stderr, "[HT_DIAG r%d] entries=%llu fill=%.4f%% | calls=%llu new=%llu dup_same=%llu coll=%llu exhausted=%llu\n",
                rounds, ht_sz,
                100.0 * (double)ht_sz / (double)gpus[0].h_hash_table.capacity,
                h_total, h_new, h_dup, h_coll, h_exh);
        }

        // TIMING: after HT diag
        auto _tE = std::chrono::high_resolution_clock::now();

        // ============================================================
        // Check intra-GPU collisions
        // ============================================================
        for (int g = 0; g < num_gpus; g++) {
            int flag = 0;
            CHECK_CUDA(cudaSetDevice(g));
            CHECK_CUDA(cudaMemcpy(&flag, gpus[g].d_collision_found, sizeof(int), cudaMemcpyDeviceToHost));
            if (flag) {
                h_collision_found = 1;
                collision_gpu = g;
                printf("[GPU %d] Intra-GPU collision detected!\n", g);
                break;
            }
        }

        // ============================================================
        // ============================================================
        if (!h_collision_found && (num_gpus > 1 || network_mode)) {
            for (int g = 0; g < num_gpus && !h_collision_found; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));

                int dp_gen_tame = 0, dp_gen_wild = 0;
                int dp_count = read_dp_export_counts(ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g, &dp_gen_tame, &dp_gen_wild);

                if (dp_count > 0) {

                    CHECK_CUDA(cudaMemcpy(h_dp_buffer.data(), ctx.d_dp_export,
                        (size_t)dp_count * sizeof(DPExportEntry), cudaMemcpyDeviceToHost));

                    for (int i = 0; i < dp_count; i++) {
                        int result = dp_insert(h_dp_buffer[i]);
                        if (result >= 0) {
                            // Cross-GPU collision!
                            const CPUDPEntry& existing = cpu_hash_table.get_collision_entry();
                            const DPExportEntry& incoming = h_dp_buffer[i];

                            // Extract type (bits 0-1) and inv_flag (bit 2) from packed is_wild
                            int ex_type = existing.is_wild & 0x03;
                            int ex_inv  = (existing.is_wild >> 2) & 1;
                            int in_type = incoming.is_wild & 0x03;
                            int in_inv  = (incoming.is_wild >> 2) & 1;

                            const char* xgpu_type_names[] = {"TAME", "WILD+", "WILD-"};
                            printf("\n[CROSS-GPU] Collision! GPU %d (%s, inv=%d) vs GPU %d (%s, inv=%d)\n",
                                   incoming.gpu_id, xgpu_type_names[in_type], in_inv,
                                   existing.gpu_id, xgpu_type_names[ex_type], ex_inv);

                            // Store distances + type pair + inv flags
                            uint256_t h_dist_ex = {existing.dist[0], existing.dist[1],
                                                   existing.dist[2], existing.dist[3]};
                            uint256_t h_dist_in = {incoming.dist[0], incoming.dist[1],
                                                   incoming.dist[2], incoming.dist[3]};
                            uint256_t h_types   = {(uint64_t)ex_type, (uint64_t)in_type,
                                                    (uint64_t)ex_inv,  (uint64_t)in_inv};

                            // Use GPU 0 for GLV resolution
                            CHECK_CUDA(cudaSetDevice(0));
                            CHECK_CUDA(cudaMemcpy(&gpus[0].d_solution[0], &h_dist_ex, sizeof(uint256_t), cudaMemcpyHostToDevice));
                            CHECK_CUDA(cudaMemcpy(&gpus[0].d_solution[1], &h_dist_in, sizeof(uint256_t), cudaMemcpyHostToDevice));
                            CHECK_CUDA(cudaMemcpy(&gpus[0].d_solution[2], &h_types,   sizeof(uint256_t), cudaMemcpyHostToDevice));
                            // Cross-GPU matches go through the host table, which
                            // only ever stores identity-orbit X values.
                            uint256_t h_orbit = {0, 0, 0, 0};
                            CHECK_CUDA(cudaMemcpy(&gpus[0].d_solution[3], &h_orbit,  sizeof(uint256_t), cudaMemcpyHostToDevice));

                            h_collision_found = 1;
                            collision_gpu = 0;  // resolve on GPU 0
                            break;
                        }
                    }
                }

                // Reset DP export counter for next round
                CHECK_CUDA(cudaMemset(ctx.d_dp_export_count, 0, 3 * sizeof(int)));
            }
        } else {
            // Single GPU: read DP export buffer, check fingerprint matches, reset
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));

                int dp_gen_tame = 0, dp_gen_wild = 0;
                int dp_count = read_dp_export_counts(ctx.d_dp_export_count,
                    GPUContext::DP_EXPORT_CAPACITY, g, &dp_gen_tame, &dp_gen_wild);
                if (dp_count > 0) {
                    CHECK_CUDA(cudaMemcpy(h_dp_buffer.data(), ctx.d_dp_export,
                        (size_t)dp_count * sizeof(DPExportEntry), cudaMemcpyDeviceToHost));
                    int out_tame = 0, out_wild = 0;   // presenti NEL BUFFER (v11.15)
                    int round_matches = 0;
                    for (int i = 0; i < dp_count; i++) {
                        FpKey fp{ h_dp_buffer[i].fp_lo, h_dp_buffer[i].fp_hi };
                        int dp_type = h_dp_buffer[i].is_wild & 0x03;  // extract type bits only
                        if (dp_type == 0) {
                            out_tame++;
                            if (cum_wild_fps.count(fp)) {
                                round_matches++;
                                fprintf(stderr, "[FP_MATCH r%d] TAME fp=0x%016lx%016lx matches accumulated WILD! dist=0x%016lx%016lx%016lx%016lx\n",
                                        rounds, (unsigned long)fp.hi, (unsigned long)fp.lo,
                                        (unsigned long)h_dp_buffer[i].dist[3],
                                        (unsigned long)h_dp_buffer[i].dist[2],
                                        (unsigned long)h_dp_buffer[i].dist[1],
                                        (unsigned long)h_dp_buffer[i].dist[0]);
                            }
                            cum_tame_fps.insert(fp);
                        } else {
                            out_wild++;
                            if (cum_tame_fps.count(fp)) {
                                round_matches++;
                                fprintf(stderr, "[FP_MATCH r%d] WILD fp=0x%016lx%016lx matches accumulated TAME! dist=0x%016lx%016lx%016lx%016lx\n",
                                        rounds, (unsigned long)fp.hi, (unsigned long)fp.lo,
                                        (unsigned long)h_dp_buffer[i].dist[3],
                                        (unsigned long)h_dp_buffer[i].dist[2],
                                        (unsigned long)h_dp_buffer[i].dist[1],
                                        (unsigned long)h_dp_buffer[i].dist[0]);
                            }
                            cum_wild_fps.insert(fp);
                        }
                    }
                    fp_match_total += round_matches;
                    if (rounds == 1 || rounds % 5 == 0) {
                        // 64-bit math: num_tame*max_hops overflows int32
                        // (e.g. 6.4M * 8192 = 52.6e9), which made "expected wild"
                        // print negative.
                        long long exp_tame = (long long)config.num_tame * (long long)config.max_hops
                                             / (long long)config.dp_modulus;
                        long long exp_wild = (long long)config.num_wild * (long long)config.max_hops
                                             / (long long)config.dp_modulus;
                        // v11.15: "generated" ora viene dai contatori di tentativi
                        // del device; "exported" e' cio' che e' davvero finito nel buffer.
                        // Prima le due cose erano confuse e la seconda era spacciata per la prima.
                        fprintf(stderr, "[DP_GEN r%d] generated: tame=%d wild=%d | exported: tame=%d wild=%d total=%d (expected tame=%lld wild=%lld)\n",
                                rounds, dp_gen_tame, dp_gen_wild,
                                out_tame, out_wild, dp_count, exp_tame, exp_wild);
                        fprintf(stderr, "[FP_DIAG r%d] cum_tame=%zu cum_wild=%zu matches_total=%d\n",
                                rounds, cum_tame_fps.size(), cum_wild_fps.size(), fp_match_total);
                    }
                }

                CHECK_CUDA(cudaMemset(ctx.d_dp_export_count, 0, 3 * sizeof(int)));
            }
        }

        // TIMING: after DP export
        auto _tF = std::chrono::high_resolution_clock::now();

        // Walk consistency check after round 1 (GPU 0 only)
        // Note: wild kangaroos now start from Q' (not original Q)
        if (rounds == 1) {
            CHECK_CUDA(cudaSetDevice(0));
            verify_kangaroo_walk_consistency<<<1, 1>>>(
                gpus[0].d_kangaroos, g_jac, h_Q_prime,
                0, gpus[0].num_tame);
            CHECK_CUDA(cudaDeviceSynchronize());

            // HOST-SIDE KANGAROO VERIFICATION using libsecp256k1
            // Read kangaroo structs directly and verify position vs distance
            {
                GPUContext& ctx0 = gpus[0];
                const int N_CHECK = 10;  // check first 10 tame and 10 wild

                // Read kangaroo structs
                int n_read = std::min(ctx0.kangaroos, ctx0.num_tame + N_CHECK);
                std::vector<Kangaroo> h_kangs(n_read);
                CHECK_CUDA(cudaMemcpy(h_kangs.data(), ctx0.d_kangaroos,
                    (size_t)n_read * sizeof(Kangaroo), cudaMemcpyDeviceToHost));

                secp256k1_context* vctx = secp256k1_context_create(SECP256K1_CONTEXT_SIGN | SECP256K1_CONTEXT_VERIFY);

                // Derive Q' as secp256k1_pubkey
                secp256k1_pubkey Q_prime_pk;
                {
                    unsigned char mid_sec[32] = {};
                    for (int i = 0; i < 4; i++)
                        for (int j = 0; j < 8; j++)
                            mid_sec[31 - (i*8+j)] = (mid_key.limbs[i] >> (j*8)) & 0xFF;
                    secp256k1_pubkey mid_G;
                    [[maybe_unused]] int rc1 = secp256k1_ec_pubkey_create(vctx, &mid_G, mid_sec);
                    secp256k1_ec_pubkey_negate(vctx, &mid_G);
                    auto bytes = hex_to_bytes(config.public_key_hex);
                    secp256k1_pubkey Q;
                    [[maybe_unused]] int rc2 = secp256k1_ec_pubkey_parse(vctx, &Q, bytes.data(), bytes.size());
                    const secp256k1_pubkey* pks[2] = {&Q, &mid_G};
                    [[maybe_unused]] int rc3 = secp256k1_ec_pubkey_combine(vctx, &Q_prime_pk, pks, 2);
                }

                fprintf(stderr, "\n[HOST_VERIFY] Checking %d tame + %d wild kangaroos after round 1...\n", N_CHECK, N_CHECK);

                auto verify_kangaroo = [&](int idx, const char* label) {
                    const Kangaroo& k = h_kangs[idx];
                    int inv = k.inv_flag;
                    int type = k.is_wild & 0x03;

                    // Get actual x-coordinate from current_point (Jacobian with Z=1)
                    uint64_t actual_x_lo = k.current_point.x.limbs[0];

                    // Reconstruct expected point from distance.
                    // The walk keeps distance as a SIGNED 192-bit value in
                    // limbs[0..2] (limbs[3] unused); it is only reduced mod n at
                    // DP events (dist192_to_mod_n). A negative distance therefore
                    // reads as 0x...ffff...; feeding it raw to secp256k1 gives the
                    // wrong point (this was the [HOST_VERIFY] MISMATCH noise).
                    // Take the 192-bit magnitude, build d*G from it, and negate
                    // the point afterwards if the distance was negative.
                    bool dist_neg = ((int64_t)k.distance.limbs[2] < 0);
                    uint64_t mag[3];
                    if (dist_neg) {
                        mag[0] = ~k.distance.limbs[0];
                        mag[1] = ~k.distance.limbs[1];
                        mag[2] = ~k.distance.limbs[2];
                        if (++mag[0] == 0 && ++mag[1] == 0) ++mag[2]; // +1 (192-bit)
                    } else {
                        mag[0] = k.distance.limbs[0];
                        mag[1] = k.distance.limbs[1];
                        mag[2] = k.distance.limbs[2];
                    }

                    unsigned char seckey[32] = {};
                    for (int li = 0; li < 3; li++)
                        for (int bi = 0; bi < 8; bi++)
                            seckey[31 - (li*8+bi)] = (mag[li] >> (bi*8)) & 0xFF;

                    // Check for zero distance (invalid key for secp256k1)
                    bool all_zero = true;
                    for (int b = 0; b < 32; b++) if (seckey[b]) { all_zero = false; break; }
                    if (all_zero) {
                        fprintf(stderr, "[HOST_VERIFY] %s[%d]: SKIP (zero distance)\n", label, idx);
                        return;
                    }

                    secp256k1_pubkey dG;
                    if (!secp256k1_ec_pubkey_create(vctx, &dG, seckey)) {
                        fprintf(stderr, "[HOST_VERIFY] %s[%d]: ERROR ec_pubkey_create failed! dist=0x%016lx%016lx\n",
                            label, idx, (unsigned long)k.distance.limbs[1], (unsigned long)k.distance.limbs[0]);
                        return;
                    }
                    // dG now holds |d|*G; for a negative distance d*G = -|d|*G.
                    if (dist_neg) secp256k1_ec_pubkey_negate(vctx, &dG);

                    secp256k1_pubkey expected_pk;
                    if (type == 0) {
                        expected_pk = dG;
                    } else {
                        const secp256k1_pubkey* pks2[2] = {&Q_prime_pk, &dG};
                        if (!secp256k1_ec_pubkey_combine(vctx, &expected_pk, pks2, 2)) {
                            fprintf(stderr, "[HOST_VERIFY] %s[%d]: ERROR combine failed!\n", label, idx);
                            return;
                        }
                    }

                    // If inv: negate expected (changes y, not x)
                    if (inv) secp256k1_ec_pubkey_negate(vctx, &expected_pk);

                    // Serialize to get x-coordinate
                    unsigned char pubout[65];
                    size_t publen = 65;
                    secp256k1_ec_pubkey_serialize(vctx, pubout, &publen, &expected_pk, SECP256K1_EC_UNCOMPRESSED);

                    // Extract x low 64 bits (bytes 25..32 in big-endian)
                    uint64_t expected_x_lo = 0;
                    for (int b = 0; b < 8; b++)
                        expected_x_lo |= ((uint64_t)pubout[32 - b]) << (b * 8);

                    // Also extract y low 64 bits (bytes 57..64 in big-endian)
                    uint64_t actual_y_lo = k.current_point.y.limbs[0];
                    uint64_t expected_y_lo = 0;
                    for (int b = 0; b < 8; b++)
                        expected_y_lo |= ((uint64_t)pubout[64 - b]) << (b * 8);

                    bool x_match = (expected_x_lo == actual_x_lo);
                    bool y_match = (expected_y_lo == actual_y_lo);

                    fprintf(stderr, "[HOST_VERIFY] %s[%d] type=%d inv=%d: X_lo %s  Y_lo %s  dist=0x%016lx%016lx%016lx%016lx\n",
                        label, idx, type, inv,
                        x_match ? "OK" : "MISMATCH!!",
                        y_match ? "OK" : "MISMATCH!!",
                        (unsigned long)k.distance.limbs[3], (unsigned long)k.distance.limbs[2],
                        (unsigned long)k.distance.limbs[1], (unsigned long)k.distance.limbs[0]);
                    if (!x_match) {
                        fprintf(stderr, "  actual_x_lo =0x%016lx  expected_x_lo=0x%016lx\n",
                            (unsigned long)actual_x_lo, (unsigned long)expected_x_lo);
                    }
                    if (!y_match) {
                        fprintf(stderr, "  actual_y_lo =0x%016lx  expected_y_lo=0x%016lx\n",
                            (unsigned long)actual_y_lo, (unsigned long)expected_y_lo);
                    }
                };

                // Check first N_CHECK tame kangaroos
                for (int i = 0; i < N_CHECK && i < ctx0.num_tame; i++)
                    verify_kangaroo(i, "TAME");

                // Check first N_CHECK wild kangaroos
                for (int i = 0; i < N_CHECK && ctx0.num_tame + i < n_read; i++)
                    verify_kangaroo(ctx0.num_tame + i, "WILD");

                secp256k1_context_destroy(vctx);
                fprintf(stderr, "\n");
            }
        }

        // Hash table type audit every 5 rounds
        if (rounds % 5 == 0 || rounds == 1) {
            if (config.use_cpu_hash_only) {
                // CPU hash table audit
                size_t cpu_count = cpu_hash_table.size();
                fprintf(stderr, "[AUDIT_CPU r%d] total_dps=%zu (RAM: %.1f MB)\n",
                        rounds, cpu_count, (cpu_count * sizeof(CPUDPEntry)) / (1024.0 * 1024.0));
            } else {
                // v11.19: valori catturati PRIMA del refresh (vedi sopra), non
                // riletti adesso: a questo punto la tabella potrebbe essere gia'
                // stata azzerata e l'audit direbbe zero senza che sia vero.
                int at = audit_tame_pre, aw = audit_wild_pre;
                if (at < 0 || aw < 0) {
                    fprintf(stderr, "[AUDIT r%d] non campionato in questo round\n", rounds);
                } else {
                    fprintf(stderr, "[AUDIT r%d] tame_dps=%d wild_dps=%d total=%d ratio=%.2f%%"
                                    "  (fill pre-refresh %.2f%%%s)\n",
                            rounds, at, aw, at + aw,
                            (at + aw) > 0 ? 100.0 * at / (at + aw) : 0.0,
                            audit_fill_pre, audit_cleared ? ", tabella AZZERATA questo round" : "");
                    if (at == 0 && aw == 0) {
                        fprintf(stderr, "[AUDIT r%d] tabella davvero vuota PRIMA del refresh — "
                                        "nessun DP e' stato inserito in questo round\n", rounds);
                    } else if (at == 0 || aw == 0) {
                        fprintf(stderr, "[WARNING] Only %s in hash table — no cross-type collision possible!\n",
                               at == 0 ? "WILD" : "TAME");
                    }
                }
            }
        }

        // Collision counter diagnostic (GPU 0)
        {
            CHECK_CUDA(cudaSetDevice(0));
            unsigned long long coll_cnt = 0;
            CHECK_CUDA(cudaMemcpy(&coll_cnt, gpus[0].h_hash_table.collision_count,
                sizeof(unsigned long long), cudaMemcpyDeviceToHost));
            if (coll_cnt > 0) {
                // coll_cnt is the TRUE number of cross-type matches the table
                // has seen. Before the multi-record fix only one per round was
                // ever examined, so this number and the number of logged
                // events could differ by orders of magnitude.
                fprintf(stderr, "[COLL_CNT r%d] cross-type matches=%llu | useless(mirror)=%lld | "
                        "false positives=%lld | reseeded=%lld\n",
                        rounds, coll_cnt, useless_collisions, false_positives, reseed_total);
            }
        }

        // TIMING: after verify + audit + collision counter
        auto _tG = std::chrono::high_resolution_clock::now();
        fprintf(stderr, "[TIMING] hash_refresh: %.1f ms | checkpoint: %.1f ms | ht_diag: %.1f ms | collision_chk: %.1f ms | dp_export: %.1f ms | verify+audit: %.1f ms\n",
            std::chrono::duration<double, std::milli>(_tC - _tB).count(),
            std::chrono::duration<double, std::milli>(_tD - _tC).count(),
            std::chrono::duration<double, std::milli>(_tE - _tD).count(),
            std::chrono::duration<double, std::milli>(_tF - _tE).count(),
            std::chrono::duration<double, std::milli>(_tF - _tE).count(),
            std::chrono::duration<double, std::milli>(_tG - _tF).count());

        // ============================================================
        // Performance metrics
        // ============================================================
        auto   t1       = std::chrono::high_resolution_clock::now();
        double round_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        // ====================================================================
        // Hop del round — MISURATI, non assunti (v11.18)
        // ====================================================================
        // Fino a v11.17 questo era kangaroos * max_hops: un'ASSUNZIONE. Ogni
        // blocco che esce in anticipo su `if (*d_collision_found) goto
        // writeback_rc;` non cammina, ma veniva contato per intero. Sul
        // self-test a 48 bit i tame (indici bassi) girano per primi e
        // completano; appena parte il primo blocco wild la collisione scatta e
        // TUTTI i blocchi wild successivi escono al passo 0. Risultato: hop
        // gonfiati 3,10x, e con loro GH/s e K_effective, in modo invisibile.
        //
        // I contatori di tentativi DP letti da read_dp_export_counts() sono un
        // contapassi onesto: un DP capita in media ogni DP_MODULUS passi, quindi
        //     hop ~= tentativi_DP * DP_MODULUS
        // con errore relativo ~1/sqrt(tentativi) — sotto l'1% gia' da 10.000 DP.
        // Si usa la stima solo se e' plausibile: positiva e non superiore al
        // nominale (non si puo' camminare piu' di max_hops), altrimenti si
        // ricade sul nominale e lo si dichiara.
        double hops_nominal = 0.0;
        for (int g = 0; g < num_gpus; g++) {
            hops_nominal += static_cast<double>(gpus[g].kangaroos) *
                            static_cast<double>(config.max_hops);
        }
        double hops_measured = g_round_dp_attempts * (double)config.dp_modulus;
        bool   hops_are_measured = (hops_measured > 0.0 && hops_measured <= hops_nominal);
        double hops_this_round = hops_are_measured ? hops_measured : hops_nominal;

        if (hops_are_measured && hops_measured < hops_nominal * 0.95) {
            fprintf(stderr,
                "[HOPS r%d] misurati %.3e (%.0f DP x %llu) contro %.3e nominali — "
                "%.0f%% dei canguri non ha camminato (uscita anticipata su collisione)\n",
                rounds, hops_measured, g_round_dp_attempts,
                (unsigned long long)config.dp_modulus, hops_nominal,
                100.0 * (1.0 - hops_measured / hops_nominal));
        } else if (!hops_are_measured) {
            fprintf(stderr,
                "[HOPS r%d] nessuna stima dai DP (tentativi=%.0f) — uso il nominale %.3e, "
                "che e' un limite SUPERIORE, non una misura\n",
                rounds, g_round_dp_attempts, hops_nominal);
        }
        double hops_per_sec    = hops_this_round / (round_ms / 1000.0);
        total_hops    += hops_this_round;
        total_time_ms += round_ms;
        display_rounds++;
        double avg_hops_per_sec = total_hops / (total_time_ms / 1000.0);
        // Honest throughput in GH/s. round_ghs = this round; avg_ghs = since start
        // (includes host-side overhead). Reference (RCKangaroo v4.0 turbo, README §2):
        // RTX 4090 = 14.5 GH/s, RTX 5090 = 19.3 GH/s.
        double round_ghs = hops_per_sec / 1e9;
        double avg_ghs   = avg_hops_per_sec / 1e9;
        fprintf(stderr, "[R%d] %.3f GH/s round | %.3f GH/s avg  hops=%.0f  time=%.1fs\n",
                display_rounds, round_ghs, avg_ghs, total_hops, total_time_ms / 1000.0);
        fprintf(stderr, "[PERF] throughput=%.3f GH/s  (RTX4090 ref=14.5 -> %.1f%%, RTX5090 ref=19.3 -> %.1f%%)\n",
                round_ghs, round_ghs / 14.5 * 100.0, round_ghs / 19.3 * 100.0);
        double rounds_per_sec   = display_rounds / (total_time_ms / 1000.0);

        bool do_display = true;
        if (config.log_n_round > 0) {
            do_display = (display_rounds % config.log_n_round == 0);
        }

        if (do_display) {
            double range_d  = pow(2.0, half_range_bits);
            double hops_d   = total_hops;
            double percent  = 0.0;
            if (range_d > 0.0) {
                percent = (hops_d / range_d) * 100.0;
                if (percent > 100.0) percent = 100.0;
            }

            // Reposition below banner and clear output area
            std::cout << "\033[15;1H";
            std::cout << "\033[J";
            std::cout << "\033[1m\033[93;40m"
                      << "========================================================================= ROUND "
                      << display_rounds
                      << " ======================================================================"
                      << "\033[0m\n";

            // Range/config info (using GPU 0 data for display)
            CHECK_CUDA(cudaSetDevice(0));
            copy_kangaroo_probe(h_kang_probe, gpus[0].d_kangaroos, gpus[0].num_tame);

            uint256_t d0 = config.range_start;
            print_info_range(config, range_size, d0, stride, h_Q_prime, h_kang_probe);
            int total_threads = block_size * num_blocks;
            int sm_count      = config.sm_count;
            int warp_count    = total_threads / 32;
            float warps_per_sm = static_cast<float>(warp_count) / static_cast<float>(sm_count);
            print_info_config(config, block_size, num_blocks, total_threads, sm_count, warp_count, warps_per_sm);

            // Aggregated progress: use GPU 0 hash table for display + sum cum_dps
            auto   now             = std::chrono::high_resolution_clock::now();
            double elapsed_seconds = std::chrono::duration<double>(now - start_time).count();
            unsigned long long total_cum_dps = 0;
            int max_epoch = 0;
            for (int g = 0; g < num_gpus; g++) {
                total_cum_dps += gpus[g].cum_dps;
                if (gpus[g].hash_epoch > max_epoch) max_epoch = gpus[g].hash_epoch;
            }
            print_info_progress(percent, elapsed_seconds, config, &gpus[0].h_hash_table,
                                gpus[0].d_kangaroos, max_epoch, total_cum_dps);

            // Per-GPU performance panels
            for (int g = 0; g < num_gpus; g++) {
                GPUContext& ctx = gpus[g];
                CHECK_CUDA(cudaSetDevice(g));

                std::string gpu_name = multi_gpu_get_name(g);

                unsigned long long hash_used = 0;
                CHECK_CUDA(cudaMemcpy(&hash_used, ctx.h_hash_table.size,
                    sizeof(unsigned long long), cudaMemcpyDeviceToHost));
                double hash_fill = 100.0 * (double)hash_used / (double)ctx.h_hash_table.capacity;

                // Per-GPU hops this round — MISURATI (v11.19).
                // Fino alla v11.18 questa riga era rimasta `kangaroos * max_hops`:
                // il pannello continuava a stampare il nominale (1,58e11) mentre la
                // riga [R] stampava la misura (5,03e10). Due numeri diversi per lo
                // stesso round, sullo stesso schermo. Stessa regola della v11.18:
                // si usa la stima solo se plausibile, altrimenti il nominale e si
                // dichiara che e' un limite superiore.
                double gpu_hops_nominal  = static_cast<double>(ctx.kangaroos) *
                                           static_cast<double>(config.max_hops);
                double gpu_hops_measured = (g < G_MAX_GPUS_DP)
                                         ? g_round_dp_attempts_gpu[g] * (double)config.dp_modulus
                                         : 0.0;
                double gpu_hops = (gpu_hops_measured > 0.0 &&
                                   gpu_hops_measured <= gpu_hops_nominal)
                                ? gpu_hops_measured : gpu_hops_nominal;

                int regs = get_kernel_register_usage();
                print_info_performance_gpu(g, gpu_name, round_ms, gpu_hops, hops_per_sec,
                    avg_hops_per_sec, total_hops, rounds_per_sec,
                    ctx.sm_occupancy, regs, config, rounds, start_time, hash_fill);
            }

            // Read collision flag from all GPUs for display sync
            if (!h_collision_found) {
                for (int g = 0; g < num_gpus; g++) {
                    int flag = 0;
                    CHECK_CUDA(cudaSetDevice(g));
                    CHECK_CUDA(cudaMemcpy(&flag, gpus[g].d_collision_found, sizeof(int), cudaMemcpyDeviceToHost));
                    if (flag) {
                        h_collision_found = 1;
                        collision_gpu = g;
                        break;
                    }
                }
            }

            // =================================================================
            // GLV collision resolution
            // =================================================================
            if (h_collision_found) {
                CHECK_CUDA(cudaSetDevice(collision_gpu));

                // =============================================================
                // How many collisions did this round REALLY produce?
                //
                // d_collision_found is now a slot counter, not a boolean. The
                // old code resolved exactly one collision per round and threw
                // the rest away unexamined — so a genuine solution sitting
                // behind a degenerate mirror merge was silently discarded.
                // =============================================================
                int n_records = 0;
                CHECK_CUDA(cudaMemcpy(&n_records, gpus[collision_gpu].d_collision_found,
                    sizeof(int), cudaMemcpyDeviceToHost));
                if (n_records <= 0) n_records = 1;   // cross-GPU path writes one record

                int n_kept = n_records;
                if (n_kept > MAX_COLLISION_RECORDS) {
                    n_kept = MAX_COLLISION_RECORDS;
                    fprintf(stderr, "[COLLISION r%d] %d collisions this round, only %d recorded "
                            "(raise MAX_COLLISION_RECORDS if this keeps happening)\n",
                            rounds, n_records, MAX_COLLISION_RECORDS);
                }
                if (n_records > 1) {
                    fprintf(stderr, "[COLLISION r%d] examining %d collision records\n",
                            rounds, n_kept);
                }

                bool any_solved = false;
                for (int rec = 0; rec < n_kept && !any_solved; rec++) {

                uint256_t* d_rec = &gpus[collision_gpu].d_solution[rec * COLLISION_RECORD_SLOTS];

                // Read raw distances and type pair from this record
                uint256_t h_dist_existing, h_dist_new, h_type_pair;
                CHECK_CUDA(cudaMemcpy(&h_dist_existing, &d_rec[0],
                    sizeof(uint256_t), cudaMemcpyDeviceToHost));
                CHECK_CUDA(cudaMemcpy(&h_dist_new, &d_rec[1],
                    sizeof(uint256_t), cudaMemcpyDeviceToHost));
                CHECK_CUDA(cudaMemcpy(&h_type_pair, &d_rec[2],
                    sizeof(uint256_t), cudaMemcpyDeviceToHost));

                // GLV orbit of the match: 0 = direct X match (identity),
                // 1 = matched via phi (beta), 2 = matched via phi^2 (beta^2).
                uint256_t h_orbit_raw;
                CHECK_CUDA(cudaMemcpy(&h_orbit_raw, &d_rec[3],
                    sizeof(uint256_t), cudaMemcpyDeviceToHost));
                int glv_orbit = (int)h_orbit_raw.limbs[0];
                if (glv_orbit < 0 || glv_orbit > 2) glv_orbit = 0;
                int kang_existing = (int)(uint32_t)h_orbit_raw.limbs[1];
                int kang_new      = (int)(uint32_t)h_orbit_raw.limbs[2];

                int type_existing = (int)h_type_pair.limbs[0];  // 0=tame, 1=wild+, 2=wild-
                int type_new      = (int)h_type_pair.limbs[1];
                int inv_existing  = (int)h_type_pair.limbs[2];  // inv_flag of existing entry
                int inv_new       = (int)h_type_pair.limbs[3];  // inv_flag of new entry
                bool inv_xor = (inv_existing ^ inv_new) != 0;

                const char* type_names[] = {"TAME", "WILD+", "WILD-"};
                printf("\n[COLLISION] GPU %d: %s (dist=0x%s, inv=%d) vs %s (dist=0x%s, inv=%d) inv_xor=%d\n",
                       collision_gpu,
                       type_names[type_existing], uint256_to_hex(h_dist_existing).c_str(), inv_existing,
                       type_names[type_new], uint256_to_hex(h_dist_new).c_str(), inv_new,
                       (int)inv_xor);

                // SYMMETRY + GLV + NEGATION MAP collision resolution
                // inv_xor=0: canonical distance formula (both same orientation)
                // inv_xor=1: one kangaroo was negated → different formula
                uint256_t h_n_val = hex_to_uint256(SECP256K1_N_HEX);
                uint256_t lambda_val  = {{0xDF02967C1B23BD72ULL, 0x122E22EA20816678ULL,
                                          0xA5261C028812645AULL, 0x5363AD4CC05C30E0ULL}};
                uint256_t lambda2_val = {{0xE0CFC810B51283CEULL, 0xA880B9FC8EC739C2ULL,
                                          0x5AD9E3FD77ED9BA4ULL, 0xAC9C52B33FA3CF1FULL}};

                // Identify collision type and compute diff
                uint256_t diff;
                int type_a = type_existing, type_b = type_new;
                uint256_t dist_a = h_dist_existing, dist_b = h_dist_new;

                // Normalize: ensure type_a <= type_b
                if (type_a > type_b) {
                    int tmp_t = type_a; type_a = type_b; type_b = tmp_t;
                    uint256_t tmp_d = dist_a; dist_a = dist_b; dist_b = tmp_d;
                }

                // =============================================================
                // USELESS COLLISION (negation-map artifact) — not a bug.
                //
                // Under the negation map every kangaroo walks the class
                // {P, -P}. A WILD- at offset b therefore lives in the class of
                // Q' - b*G, i.e. wild- is wild+ with a negated offset: the two
                // are one mirrored family, not two independent ones.
                //
                // A WILD+/WILD- meeting resolves two ways:
                //   Q' + a*G = -Q' + b*G   -> informative, yields 2Q'
                //   Q' + a*G =  Q' - b*G   -> a = -b, carries NO information
                //
                // The second is exact and cheap to detect: a + b == 0 (mod n).
                // The distances are signed inside dist192, so it is reachable
                // mid-walk. Once it happens the two kangaroos have merged as
                // mirror images and emit identical DPs forever — which is why
                // a single such merge produced an endless stream of log lines
                // previously labelled FALSE POSITIVE.
                // =============================================================
                bool useless_mirror = false;
                if (type_a == 1 && type_b == 2) {
                    uint256_t s = cpu_mod_add(dist_a, dist_b, h_n_val);
                    useless_mirror = (s.limbs[0] == 0 && s.limbs[1] == 0 &&
                                      s.limbs[2] == 0 && s.limbs[3] == 0);
                }

                if (useless_mirror) {
                    useless_collisions++;
                    if (useless_collisions <= 10 || useless_collisions % 100 == 0) {
                        fprintf(stderr,
                                "[USELESS r%d] WILD+/WILD- mirror merge (d_wp + d_wm == 0) — "
                                "expected negation-map artifact, no information. total=%lld\n",
                                rounds, useless_collisions);
                    }
                }

                // Without negation map: x-only hash matching can match points P and -P.
                // Compute BOTH diff formulas: inv_xor=0 (same point) and inv_xor=1 (conjugate).
                // Try 12 GLV candidates total (6 for each formula).
                uint256_t diffs[2];
                const char* diff_labels[2];

                // Compute inv_xor=0 diff (same point: d_T - d_W or d_W - d_T depending on type)
                if (type_a == 0 && (type_b == 1 || type_b == 2)) {
                    if (type_b == 1) {
                        diffs[0] = cpu_mod_sub(dist_a, dist_b, h_n_val);  // T-W+: d_T - d_W
                    } else {
                        diffs[0] = cpu_mod_sub(dist_b, dist_a, h_n_val);  // T-W-: d_W - d_T
                    }
                } else {
                    // W+-W-
                    uint256_t inv2 = {{0xDFE92F46681B20A1ULL, 0x5D576E7357A4501DULL,
                                       0xFFFFFFFFFFFFFFFFULL, 0x7FFFFFFFFFFFFFFFULL}};
                    uint256_t d_wp = (type_a == 1) ? dist_a : dist_b;
                    uint256_t d_wm = (type_a == 1) ? dist_b : dist_a;
                    uint256_t wdiff = cpu_mod_sub(d_wm, d_wp, h_n_val);
                    diffs[0] = cpu_mod_mul(wdiff, inv2, h_n_val);
                }
                diff_labels[0] = "same-point";

                // Compute inv_xor=1 diff (conjugate point: -(d_T + d_W) or d_T + d_W)
                if (type_a == 0 && type_b == 1) {
                    uint256_t sum = cpu_mod_add(dist_a, dist_b, h_n_val);
                    diffs[1] = cpu_mod_sub(h_n_val, sum, h_n_val);  // -(d_T + d_W)
                    if (diffs[1] == h_n_val) diffs[1] = {0,0,0,0};
                } else if (type_a == 0 && type_b == 2) {
                    diffs[1] = cpu_mod_add(dist_a, dist_b, h_n_val);  // d_T + d_W
                } else {
                    // W+-W- conjugate: degenerate
                    diffs[1] = {0,0,0,0};
                }
                diff_labels[1] = "conjugate";

                printf("[COLLISION] Type: %s-%s (inv_xor=%d)\n",
                       type_names[type_a], type_names[type_b], (int)inv_xor);

                int* d_verify_ok = nullptr;
                CHECK_CUDA(cudaMallocManaged(&d_verify_ok, sizeof(int)));

                // ---------------------------------------------------------
                // Candidate ordering driven by the recorded metadata.
                //
                // The GLV orbit tells us which endomorphism produced the
                // match, so we know which lambda power inverts it:
                //   orbit 0 (identity) -> plain diff        -> cands 0,1
                //   orbit 1 (phi)      -> lambda^-1 = l^2   -> cands 4,5
                //   orbit 2 (phi^2)    -> lambda^-2 = l     -> cands 2,3
                // and inv_xor tells us which diff formula applies.
                //
                // We try the predicted candidate FIRST but still sweep the
                // rest as a fallback: this resolution path has never yet run
                // on a genuine collision, so we log whether the prediction
                // was right rather than betting the solve on it.
                // ---------------------------------------------------------
                static const int ORBIT_ORDER[3][6] = {
                    {0, 1, 2, 3, 4, 5},   // identity
                    {4, 5, 0, 1, 2, 3},   // phi   -> lambda^2 first
                    {2, 3, 0, 1, 4, 5}    // phi^2 -> lambda   first
                };
                const int* cand_order = ORBIT_ORDER[glv_orbit];
                const int df_order[2] = { inv_xor ? 1 : 0, inv_xor ? 0 : 1 };

                printf("[COLLISION] GLV orbit=%d (%s), inv_xor=%d -> predicted candidate #%d, formula '%s'\n",
                       glv_orbit,
                       glv_orbit == 0 ? "identity" : (glv_orbit == 1 ? "phi" : "phi^2"),
                       (int)inv_xor, cand_order[0],
                       df_order[0] == 0 ? "same-point" : "conjugate");

                // A mirror merge has nothing to solve: skip the 12-candidate
                // sweep entirely (it would cost 12 point multiplications to
                // prove what the a + b == 0 test already proved).
                bool found_valid = useless_mirror;
                for (int dfi = 0; dfi < 2 && !found_valid; dfi++) {
                    int df = df_order[dfi];
                    diff = diffs[df];
                    bool diff_is_zero = (diff.limbs[0]==0 && diff.limbs[1]==0 && diff.limbs[2]==0 && diff.limbs[3]==0);
                    if (diff_is_zero && df > 0) continue;  // skip degenerate

                    uint256_t neg_diff = cpu_mod_sub(h_n_val, diff, h_n_val);
                    if (neg_diff == h_n_val) neg_diff = {0,0,0,0};
                    uint256_t lambda_diff = cpu_mod_mul(lambda_val, diff, h_n_val);
                    uint256_t lambda2_diff = cpu_mod_mul(lambda2_val, diff, h_n_val);

                    uint256_t candidates[6];
                    candidates[0] = cpu_mod_add(mid_key, diff, h_n_val);
                    candidates[1] = cpu_mod_add(mid_key, neg_diff, h_n_val);
                    candidates[2] = cpu_mod_add(mid_key, lambda_diff, h_n_val);
                    candidates[3] = cpu_mod_sub(mid_key, lambda_diff, h_n_val);
                    candidates[4] = cpu_mod_add(mid_key, lambda2_diff, h_n_val);
                    candidates[5] = cpu_mod_sub(mid_key, lambda2_diff, h_n_val);

                    const char* labels[] = {
                        "sym+ (mid + diff)", "sym- (mid - diff)",
                        "sym+phi (mid + lambda*diff)", "sym-phi (mid - lambda*diff)",
                        "sym+phi2 (mid + lambda^2*diff)", "sym-phi2 (mid - lambda^2*diff)"
                    };

                    for (int ci = 0; ci < 6; ci++) {
                        int c = cand_order[ci];
                        *d_verify_ok = 0;
                        CHECK_CUDA(cudaDeviceSynchronize());
                        verify_solution_kernel<<<1, 1>>>(
                            candidates[c], g_jac, h_wild_start_point_gpu, d_verify_ok);
                        CHECK_CUDA(cudaDeviceSynchronize());

                        if (*d_verify_ok == 1) {
                            h_solution = candidates[c];
                            bool predicted = (ci == 0 && dfi == 0);
                            printf("[GLV] VERIFIED via %s formula #%d: %s\n",
                                   diff_labels[df], c, labels[c]);
                            printf("[GLV] metadata prediction: %s (orbit=%d inv_xor=%d, tried %d candidate%s)\n",
                                   predicted ? "CORRECT — resolution is deterministic"
                                             : "WRONG — orbit/inv mapping needs review",
                                   glv_orbit, (int)inv_xor,
                                   dfi * 6 + ci + 1, (dfi * 6 + ci) ? "s" : "");
                            std::cout << "\nPrivate Key Found!" << std::endl;
                            std::cout << "(hex): " << uint256_to_hex(h_solution) << std::endl;
                            fprintf(stderr, "\n[SOLVED] Private Key Found: 0x%s (round %d)\n",
                                    uint256_to_hex(h_solution).c_str(), rounds);
                            // -------------------------------------------------
                            // Effective K: how many sqrt(N) operations this
                            // solve actually cost. RCKangaroo SOTA v2 claims
                            // 1.15; classic 3-way kangaroo is 2.10. This is
                            // the only honest way to know where we stand.
                            // -------------------------------------------------
                            int rw_bits = 0;
                            for (int i = 3; i >= 0; i--) {
                                if (range_size.limbs[i] != 0) {
                                    rw_bits = i * 64 + (64 - __builtin_clzll(range_size.limbs[i]));
                                    break;
                                }
                            }
                            double sqrt_rw = pow(2.0, rw_bits / 2.0);
                            double k_eff   = (sqrt_rw > 0.0) ? (total_hops / sqrt_rw) : 0.0;

                            printf("[K_MEASURE] range=%d bit  sqrt(N)=%.4e  total_hops=%.4e\n",
                                   rw_bits, sqrt_rw, total_hops);
#if NEGMAP_COUNTERS
                            {
                                unsigned long long h_kprev=0, h_fix=0, h_steps=0;
                                cudaMemcpyFromSymbol(&h_kprev, g_nm_kprev, sizeof(h_kprev));
                                cudaMemcpyFromSymbol(&h_fix,   g_nm_fix,   sizeof(h_fix));
                                cudaMemcpyFromSymbol(&h_steps, g_nm_steps, sizeof(h_steps));
                                printf("[NM_COUNT] passi=%llu  toppa kprev=%llu (%.4f%%)  punto fisso=%llu (%.6f%%)\n",
                                       h_steps, h_kprev,
                                       h_steps ? 100.0*(double)h_kprev/(double)h_steps : 0.0,
                                       h_fix,
                                       h_steps ? 100.0*(double)h_fix/(double)h_steps : 0.0);
                            }
#endif
                            printf("[K_MEASURE] K_effective = %.3f   (SOTA v2 = 1.15, classic 3-way = 2.10)\n",
                                   k_eff);

                            {
                                FILE* fout = fopen("success.txt", "w");
                                if (fout) {
                                    fprintf(fout, "Lightspeed:  v%s\n", LIGHTSPEED_VERSION);
                                    fprintf(fout, "Private Key: 0x%s\n", uint256_to_hex(h_solution).c_str());
                                    fprintf(fout, "Public Key:  %s\n", config.public_key_hex.c_str());
                                    fprintf(fout, "Round:       %d\n", rounds);
                                    fprintf(fout, "Total Hops:  %.0f\n", total_hops);
                                    fprintf(fout, "Range bits:  %d\n", rw_bits);
                                    fprintf(fout, "K_effective: %.3f  (SOTA v2 = 1.15, classic = 2.10)\n", k_eff);
                                    fprintf(fout, "GLV orbit:   %d\n", glv_orbit);
                                    fclose(fout);
                                    printf("[SUCCESS] Key saved to success.txt\n");
                                }
                            }
                            if (network_mode) net_client->report_solution(h_solution);
                            found_valid = true;
                            break;
                        }
                    }
                }
                CHECK_CUDA(cudaFree(d_verify_ok));

                if (useless_mirror) {
                    // Expected artifact — nothing to solve, move to the next
                    // record instead of abandoning the whole round.
                    reseed_pending.push_back({collision_gpu, kang_new, type_new});
                } else if (found_valid) {
                    any_solved = true;
                } else {
                    false_positives++;
                    fprintf(stderr, "\n[GLV] FALSE POSITIVE r%d rec %d/%d (total=%lld, useless=%lld): existing=0x%s (type=%d) new=0x%s (type=%d)\n",
                            rounds, rec + 1, n_kept, false_positives, useless_collisions,
                            uint256_to_hex(h_dist_existing).c_str(), type_existing,
                            uint256_to_hex(h_dist_new).c_str(), type_new);
                    fprintf(stderr, "[GLV] diffs[0]=0x%s  diffs[1]=0x%s  mid_key=0x%s\n",
                            uint256_to_hex(diffs[0]).c_str(),
                            uint256_to_hex(diffs[1]).c_str(),
                            uint256_to_hex(mid_key).c_str());
                    fprintf(stderr, "[GLV] orbit=%d (%s)  inv=%d/%d inv_xor=%d  kang=%d/%d  — all 12 candidates rejected by k*G check\n",
                            glv_orbit,
                            glv_orbit == 0 ? "identity" : (glv_orbit == 1 ? "phi" : "phi^2"),
                            inv_existing, inv_new, (int)inv_xor,
                            kang_existing, kang_new);
                }

                }  // end for over collision records

                if (!any_solved) {
                    // Every record in this round was useless or unresolvable.
                    for (int g = 0; g < num_gpus; g++) {
                        CHECK_CUDA(cudaSetDevice(g));
                        *gpus[g].d_collision_found = 0;
                        CHECK_CUDA(cudaDeviceSynchronize());
                    }
                    h_collision_found = 0;
                    collision_gpu = -1;
                }

                // =============================================================
                // Break up mirror-merged pairs. Each merged WILD walks as a
                // duplicate of its mirror, so its throughput is lost until it
                // is moved. New offsets continue the wild seed lattice past
                // the initially allocated ones, so they cannot land on an
                // existing seed.
                // =============================================================
                if (ENABLE_MIRROR_RESEED && !any_solved && !reseed_pending.empty()) {
                    for (size_t ri = 0; ri < reseed_pending.size(); ri++) {
                        const ReseedRequest& r = reseed_pending[ri];
                        if (r.gpu < 0 || r.gpu >= num_gpus) continue;
                        if (r.kang_id < 0 || r.kang_id >= gpus[r.gpu].kangaroos) continue;
                        if (r.type != 1 && r.type != 2) continue;

                        uint256_t idx256 = {(uint64_t)(config.num_wild + reseed_total), 0, 0, 0};
                        uint256_t offset = cpu_mod_mul(idx256, wild_stride, h_n);
                        uint256_t new_dist = cpu_mod_add(d0_wild_base, offset, h_n);

                        CHECK_CUDA(cudaSetDevice(r.gpu));
                        reseed_kangaroo_kernel<<<1, 1>>>(
                            gpus[r.gpu].d_kangaroos, r.kang_id, new_dist,
                            (r.type == 1) ? h_Q_prime : h_neg_Q_prime,
                            g_jac, r.type);
                        CHECK_CUDA(cudaDeviceSynchronize());
                        reseed_total++;
                    }
                    fprintf(stderr, "[RESEED r%d] moved %zu mirror-merged kangaroo(s), total=%lld\n",
                            rounds, reseed_pending.size(), reseed_total);
                }
                reseed_pending.clear();
            }
        }
    }

    if (network_mode && net_remote_solved) {
        printf("\nPrivate Key Found! (solved by the fleet, reported by the server)\n");
        printf("(hex): %s\n", uint256_to_hex(net_remote_key).c_str());
        FILE* fout = fopen("success.txt", "w");
        if (fout) {
            fprintf(fout, "Lightspeed:  v%s (network client #%u)\n", LIGHTSPEED_VERSION, config.client_id);
            fprintf(fout, "Private Key: 0x%s\n", uint256_to_hex(net_remote_key).c_str());
            fprintf(fout, "Public Key:  %s\n", config.public_key_hex.c_str());
            fprintf(fout, "Round:       %d\n", rounds);
            fclose(fout);
            printf("[SUCCESS] Key saved to success.txt\n");
        }
    }

    // =====================================================================
    // Solution found — remove checkpoint (no longer needed)
    // =====================================================================
    if (h_collision_found && config.checkpoint_interval > 0) {
        if (std::remove(ckpt_path.c_str()) == 0)
            printf("[CHECKPOINT] Removed checkpoint (solution found)\n");
    }

    // =====================================================================
    // Cleanup
    // =====================================================================
    // Va fermato prima dell'uscita: un std::thread ancora joinable distrutto a
    // fine programma fa chiamare std::terminate.
    gpu_load_sampler_stop();

    CHECK_CUDA(cudaSetDevice(0));
    CHECK_CUDA(cudaFree(d_tame_count));
    CHECK_CUDA(cudaFree(d_wild_count));

    multi_gpu_cleanup(gpus);

    cudaFreeHost(h_kang_probe);
    api_shutdown_math_engine();

    for (int g = 0; g < num_gpus; g++) {
        cudaSetDevice(g);
        cudaDeviceReset();
    }

    return 0;
}
