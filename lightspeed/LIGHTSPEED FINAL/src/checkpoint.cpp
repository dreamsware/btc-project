#include "checkpoint.h"
#include <cuda_runtime.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <chrono>
#include <string>
#include <vector>

static const char CKPT_MAGIC[4] = {'L', 'S', 'C', 'K'};
// v2: DPExportEntry layout changed (128-bit fingerprint + 256-bit distance).
// Old v1 files hold truncated distances and limbs[0]-based fingerprints, so
// they must be rejected rather than loaded.
static const uint32_t CKPT_VERSION = 2;

// ============================================================================
// I/O helpers
// ============================================================================
static bool write_exact(FILE* f, const void* data, size_t size) {
    return fwrite(data, 1, size, f) == size;
}
static bool read_exact(FILE* f, void* data, size_t size) {
    return fread(data, 1, size, f) == size;
}

// ============================================================================
// Format file size for display
// ============================================================================
static std::string format_size(size_t bytes) {
    char buf[64];
    if (bytes >= 1024ULL * 1024 * 1024)
        snprintf(buf, sizeof(buf), "%.1f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024)
        snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024)
        snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
    else
        snprintf(buf, sizeof(buf), "%zu B", bytes);
    return std::string(buf);
}

// ============================================================================
// Format hops count for display
// ============================================================================
static std::string format_hops(double hops) {
    char buf[64];
    if (hops >= 1e12)
        snprintf(buf, sizeof(buf), "%.2fT", hops / 1e12);
    else if (hops >= 1e9)
        snprintf(buf, sizeof(buf), "%.2fB", hops / 1e9);
    else if (hops >= 1e6)
        snprintf(buf, sizeof(buf), "%.2fM", hops / 1e6);
    else
        snprintf(buf, sizeof(buf), "%.0f", hops);
    return std::string(buf);
}

// ============================================================================
// Generate checkpoint file path
// ============================================================================
std::string checkpoint_filepath(const Config& config)
{
    // Use first 16 hex chars of public key for uniqueness
    std::string key_prefix = config.public_key_hex;
    // Strip "04"/"02"/"03" prefix if present
    if (key_prefix.size() > 2 && (key_prefix[0] == '0' &&
        (key_prefix[1] == '4' || key_prefix[1] == '2' || key_prefix[1] == '3'))) {
        key_prefix = key_prefix.substr(2);
    }
    if (key_prefix.size() > 16)
        key_prefix = key_prefix.substr(0, 16);

    return "lightspeed_ckpt_" + key_prefix + ".bin";
}

// ============================================================================
// SAVE CHECKPOINT
// ============================================================================
bool checkpoint_save(const std::string& filepath,
                     const std::vector<GPUContext>& gpus,
                     const Config& config,
                     const CheckpointGlobalState& global_state,
                     const CPUHashTable* cpu_ht)
{
    auto t_start = std::chrono::high_resolution_clock::now();

    std::string tmp_path = filepath + ".tmp";
    FILE* f = fopen(tmp_path.c_str(), "wb");
    if (!f) {
        fprintf(stderr, "[CHECKPOINT] ERROR: Cannot open %s for writing\n", tmp_path.c_str());
        return false;
    }

    int num_gpus = (int)gpus.size();

    // Build header
    CheckpointFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, CKPT_MAGIC, 4);
    hdr.version         = CKPT_VERSION;
    hdr.num_gpus        = num_gpus;
    hdr.rounds          = global_state.rounds;
    hdr.total_hops      = global_state.total_hops;
    hdr.total_time_ms   = global_state.total_time_ms;
    hdr.display_rounds  = global_state.display_rounds;
    hdr.elapsed_seconds = global_state.elapsed_seconds;
    hdr.timestamp       = (int64_t)time(NULL);
    hdr.range_start     = config.range_start;
    hdr.range_end       = config.range_end;
    hdr.dp_modulus      = config.dp_modulus;
    hdr.hash_capacity   = config.hash_capacity;
    hdr.total_num_tame  = config.num_tame;
    hdr.total_num_wild  = config.num_wild;

    size_t total_bytes = sizeof(hdr);

    if (!write_exact(f, &hdr, sizeof(hdr))) goto fail;

    // Per-GPU sections
    for (int g = 0; g < num_gpus; g++) {
        const GPUContext& ctx = gpus[g];

        CheckpointGPUSection sec;
        memset(&sec, 0, sizeof(sec));
        sec.device_id       = ctx.device_id;
        sec.kangaroos_count = ctx.kangaroos;
        sec.num_tame        = ctx.num_tame;
        sec.num_wild        = ctx.num_wild;
        sec.hash_epoch      = ctx.hash_epoch;
        sec.cum_dps         = ctx.cum_dps;

        if (!write_exact(f, &sec, sizeof(sec))) goto fail;
        total_bytes += sizeof(sec);

        // Copy kangaroo states from device to host, then to file
        size_t kang_bytes = (size_t)ctx.kangaroos * sizeof(Kangaroo);
        Kangaroo* h_buf = new Kangaroo[ctx.kangaroos];

        cudaSetDevice(ctx.device_id);
        cudaError_t err = cudaMemcpy(h_buf, ctx.d_kangaroos, kang_bytes, cudaMemcpyDeviceToHost);
        if (err != cudaSuccess) {
            fprintf(stderr, "[CHECKPOINT] ERROR: cudaMemcpy failed for GPU %d: %s\n",
                    g, cudaGetErrorString(err));
            delete[] h_buf;
            goto fail;
        }

        if (!write_exact(f, h_buf, kang_bytes)) {
            delete[] h_buf;
            goto fail;
        }
        total_bytes += kang_bytes;

        delete[] h_buf;
    }

    // CPU hash table (cross-GPU DPs)
    {
        std::vector<DPExportEntry> occupied;
        if (cpu_ht && num_gpus > 1) {
            cpu_ht->get_occupied_entries(occupied);
        }

        int32_t n_entries = (int32_t)occupied.size();
        int32_t _pad = 0;
        if (!write_exact(f, &n_entries, sizeof(n_entries))) goto fail;
        if (!write_exact(f, &_pad, sizeof(_pad))) goto fail;
        total_bytes += 8;

        if (n_entries > 0) {
            size_t ht_bytes = (size_t)n_entries * sizeof(DPExportEntry);
            if (!write_exact(f, occupied.data(), ht_bytes)) goto fail;
            total_bytes += ht_bytes;
        }
    }

    fclose(f);

    // Atomic rename: tmp -> final
    if (rename(tmp_path.c_str(), filepath.c_str()) != 0) {
        fprintf(stderr, "[CHECKPOINT] ERROR: rename %s -> %s failed\n",
                tmp_path.c_str(), filepath.c_str());
        remove(tmp_path.c_str());
        return false;
    }

    {
        auto t_end = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();

        printf("[CHECKPOINT] Saved: %d GPU(s) | round %d | %s hops | %s (%.0f ms)\n",
               num_gpus, global_state.rounds,
               format_hops(global_state.total_hops).c_str(),
               format_size(total_bytes).c_str(), ms);
    }

    return true;

fail:
    fprintf(stderr, "[CHECKPOINT] ERROR: Write failed\n");
    fclose(f);
    remove(tmp_path.c_str());
    return false;
}

// ============================================================================
// CHECK IF COMPATIBLE CHECKPOINT EXISTS
// ============================================================================
bool checkpoint_exists(const std::string& filepath, const Config& config)
{
    FILE* f = fopen(filepath.c_str(), "rb");
    if (!f) return false;

    CheckpointFileHeader hdr;
    if (!read_exact(f, &hdr, sizeof(hdr))) {
        fclose(f);
        return false;
    }
    fclose(f);

    // Verify magic
    if (memcmp(hdr.magic, CKPT_MAGIC, 4) != 0) {
        printf("[CHECKPOINT] File %s has invalid magic — ignoring\n", filepath.c_str());
        return false;
    }

    // Verify version
    if (hdr.version != CKPT_VERSION) {
        printf("[CHECKPOINT] File %s has version %u (expected %u) — ignoring\n",
               filepath.c_str(), hdr.version, CKPT_VERSION);
        return false;
    }

    // Verify range compatibility
    if (hdr.range_start != config.range_start || hdr.range_end != config.range_end) {
        printf("[CHECKPOINT] Found checkpoint but range mismatch — starting fresh\n");
        return false;
    }

    // Verify GPU count
    int current_gpus = config.num_gpus;
    if (current_gpus == 0) {
        int count = 0;
        cudaGetDeviceCount(&count);
        current_gpus = count;
    }
    if (hdr.num_gpus != current_gpus) {
        printf("[CHECKPOINT] Found checkpoint with %d GPU(s), but current run uses %d — starting fresh\n",
               hdr.num_gpus, current_gpus);
        return false;
    }

    // Verify kangaroo counts
    if (hdr.total_num_tame != config.num_tame || hdr.total_num_wild != config.num_wild) {
        printf("[CHECKPOINT] Found checkpoint but kangaroo count mismatch (tame: %d vs %d, wild: %d vs %d) — starting fresh\n",
               hdr.total_num_tame, config.num_tame, hdr.total_num_wild, config.num_wild);
        return false;
    }

    // Print info about the checkpoint
    {
        time_t ts = (time_t)hdr.timestamp;
        char time_buf[64];
        struct tm* tm_info = localtime(&ts);
        strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", tm_info);

        printf("[CHECKPOINT] Found: %s\n", filepath.c_str());
        printf("[CHECKPOINT]   Saved: %s | %d GPU(s) | round %d | %s hops | elapsed %.1fs\n",
               time_buf, hdr.num_gpus, hdr.rounds,
               format_hops(hdr.total_hops).c_str(), hdr.elapsed_seconds);
    }

    return true;
}

// ============================================================================
// LOAD CHECKPOINT
// ============================================================================
bool checkpoint_load(const std::string& filepath,
                     std::vector<GPUContext>& gpus,
                     const Config& config,
                     CheckpointGlobalState& global_state,
                     CPUHashTable* cpu_ht)
{
    auto t_start = std::chrono::high_resolution_clock::now();

    FILE* f = fopen(filepath.c_str(), "rb");
    if (!f) {
        fprintf(stderr, "[CHECKPOINT] ERROR: Cannot open %s for reading\n", filepath.c_str());
        return false;
    }

    // Read and verify header
    CheckpointFileHeader hdr;
    if (!read_exact(f, &hdr, sizeof(hdr))) goto fail;

    if (memcmp(hdr.magic, CKPT_MAGIC, 4) != 0 || hdr.version != CKPT_VERSION) {
        fprintf(stderr, "[CHECKPOINT] ERROR: Invalid header\n");
        goto fail;
    }

    if (hdr.num_gpus != (int)gpus.size()) {
        fprintf(stderr, "[CHECKPOINT] ERROR: GPU count mismatch (%d in file, %d active)\n",
                hdr.num_gpus, (int)gpus.size());
        goto fail;
    }

    // Restore global state
    global_state.rounds          = hdr.rounds;
    global_state.total_hops      = hdr.total_hops;
    global_state.total_time_ms   = hdr.total_time_ms;
    global_state.display_rounds  = hdr.display_rounds;
    global_state.elapsed_seconds = hdr.elapsed_seconds;

    // Per-GPU sections
    for (int g = 0; g < hdr.num_gpus; g++) {
        GPUContext& ctx = gpus[g];

        CheckpointGPUSection sec;
        if (!read_exact(f, &sec, sizeof(sec))) goto fail;

        // Verify kangaroo count matches
        if (sec.kangaroos_count != ctx.kangaroos) {
            fprintf(stderr, "[CHECKPOINT] ERROR: GPU %d kangaroo count mismatch (%d in file, %d allocated)\n",
                    g, sec.kangaroos_count, ctx.kangaroos);
            goto fail;
        }

        // Restore per-GPU stats
        ctx.hash_epoch = sec.hash_epoch;
        ctx.cum_dps    = sec.cum_dps;

        // Read kangaroo states and copy to device
        size_t kang_bytes = (size_t)ctx.kangaroos * sizeof(Kangaroo);
        Kangaroo* h_buf = new Kangaroo[ctx.kangaroos];

        if (!read_exact(f, h_buf, kang_bytes)) {
            delete[] h_buf;
            goto fail;
        }

        cudaSetDevice(ctx.device_id);
        cudaError_t err = cudaMemcpy(ctx.d_kangaroos, h_buf, kang_bytes, cudaMemcpyHostToDevice);
        if (err != cudaSuccess) {
            fprintf(stderr, "[CHECKPOINT] ERROR: cudaMemcpy to GPU %d failed: %s\n",
                    g, cudaGetErrorString(err));
            delete[] h_buf;
            goto fail;
        }

        delete[] h_buf;
    }

    // CPU hash table
    {
        int32_t n_entries = 0;
        int32_t _pad = 0;
        if (!read_exact(f, &n_entries, sizeof(n_entries))) goto fail;
        if (!read_exact(f, &_pad, sizeof(_pad))) goto fail;

        if (n_entries > 0 && cpu_ht) {
            cpu_ht->clear();
            std::vector<DPExportEntry> entries(n_entries);
            size_t ht_bytes = (size_t)n_entries * sizeof(DPExportEntry);
            if (!read_exact(f, entries.data(), ht_bytes)) goto fail;

            for (int i = 0; i < n_entries; i++) {
                cpu_ht->insert_and_check(entries[i]);
            }
            printf("[CHECKPOINT] Restored %d cross-GPU DP entries\n", n_entries);
        }
    }

    fclose(f);

    {
        auto t_end = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();

        printf("[CHECKPOINT] Restored: %d GPU(s) | round %d | %s hops (%.0f ms)\n",
               hdr.num_gpus, hdr.rounds,
               format_hops(hdr.total_hops).c_str(), ms);
    }

    return true;

fail:
    fprintf(stderr, "[CHECKPOINT] ERROR: Load failed from %s\n", filepath.c_str());
    fclose(f);
    return false;
}
