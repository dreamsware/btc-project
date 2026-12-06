#include "multi_gpu.h"
#include <cuda_runtime.h>
#include <nvml.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#define CHECK_CUDA_MG(err) do { \
    cudaError_t e = (err); \
    if (e != cudaSuccess) { \
        fprintf(stderr, "[multi_gpu] CUDA error %s at %s:%d\n", \
                cudaGetErrorString(e), __FILE__, __LINE__); \
        throw std::runtime_error("CUDA error in multi_gpu"); \
    } \
} while(0)

int multi_gpu_detect(const Config& config)
{
    if (config.num_gpus > 0)
        return config.num_gpus;

    int count = 0;
    CHECK_CUDA_MG(cudaGetDeviceCount(&count));
    if (count < 1) {
        fprintf(stderr, "[multi_gpu] No CUDA devices found\n");
        throw std::runtime_error("No CUDA devices");
    }
    return count;
}

void multi_gpu_init(std::vector<GPUContext>& gpus, int num_gpus, const Config& config)
{
    gpus.resize(num_gpus);

    // Partition tame and wild kangaroos across GPUs
    int tame_per_gpu = config.num_tame / num_gpus;
    int wild_per_gpu = config.num_wild / num_gpus;
    int tame_remainder = config.num_tame % num_gpus;
    int wild_remainder = config.num_wild % num_gpus;

    for (int g = 0; g < num_gpus; g++) {
        GPUContext& ctx = gpus[g];
        memset(&ctx, 0, sizeof(GPUContext));

        ctx.device_id = g;

        // Partition: distribute remainder to first GPUs
        ctx.num_tame  = tame_per_gpu + (g < tame_remainder ? 1 : 0);
        ctx.num_wild  = wild_per_gpu + (g < wild_remainder ? 1 : 0);
        ctx.kangaroos = ctx.num_tame + ctx.num_wild;

        // Stats
        ctx.total_hops   = 0.0;
        ctx.total_time_ms = 0.0;
        ctx.rounds       = 0;
        ctx.hash_epoch   = 0;
        ctx.cum_dps      = 0;
        ctx.sm_occupancy = 0.0;

        CHECK_CUDA_MG(cudaSetDevice(g));

        // Kangaroos
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_kangaroos,
            (size_t)ctx.kangaroos * sizeof(Kangaroo)));

        // Jump table (same size on all GPUs)
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_jump_table,
            config.jump_table_size * sizeof(Point_Device_Affine)));
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_jump_distances,
            config.jump_table_size * sizeof(uint256_t)));

        // Collision detection (managed memory)
        CHECK_CUDA_MG(cudaMallocManaged(&ctx.d_collision_found, sizeof(int)));
        CHECK_CUDA_MG(cudaMallocManaged(&ctx.d_solution, 3 * sizeof(uint256_t)));
        *ctx.d_collision_found = 0;

        // Tame seeds
        ctx.d_tame_seeds     = nullptr;
        ctx.d_tame_seed_dist = nullptr;
        if (ctx.num_tame > 0) {
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_tame_seeds,
                ctx.num_tame * sizeof(Point_Device_Jacobian)));
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_tame_seed_dist,
                ctx.num_tame * sizeof(uint256_t)));
        }

        // Hash table (minimal if using CPU-only hash)
        int hash_capacity;
        if (config.use_cpu_hash_only) {
            // Allocate tiny GPU hash table (unused but prevents null pointer)
            hash_capacity = 1024;  // minimal token allocation
            fprintf(stderr, "[GPU %d] CPU-only hash mode: GPU hash table disabled (1K token)\n", g);
        } else {
            hash_capacity = config.hash_capacity;
        }

        CHECK_CUDA_MG(cudaMalloc(&ctx.d_hash_table, sizeof(GPUHashTable)));
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_entries,
            (size_t)hash_capacity * sizeof(HashEntry)));
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_size, sizeof(unsigned long long)));
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_collision_count, sizeof(unsigned long long)));
        CHECK_CUDA_MG(cudaMemset(ctx.d_size, 0, sizeof(unsigned long long)));
        CHECK_CUDA_MG(cudaMemset(ctx.d_collision_count, 0, sizeof(unsigned long long)));

        ctx.h_hash_table.entries         = ctx.d_entries;
        ctx.h_hash_table.size            = ctx.d_size;
        ctx.h_hash_table.collision_count = ctx.d_collision_count;
        ctx.h_hash_table.dp_modulus      = config.dp_modulus;
        ctx.h_hash_table.capacity        = hash_capacity;

        CHECK_CUDA_MG(cudaMemcpy(ctx.d_hash_table, &ctx.h_hash_table,
            sizeof(GPUHashTable), cudaMemcpyHostToDevice));

        // DP export buffer
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_export,
            (size_t)GPUContext::DP_EXPORT_CAPACITY * sizeof(DPExportEntry)));
        CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_export_count, sizeof(int)));
        CHECK_CUDA_MG(cudaMemset(ctx.d_dp_export_count, 0, sizeof(int)));

        // Full affine X buffer for network mode (server-side GLV needs full 256-bit X)
        ctx.d_dp_export_x = nullptr;
        if (!config.server_address.empty()) {
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_export_x,
                (size_t)GPUContext::DP_EXPORT_CAPACITY * sizeof(uint256_t)));
            fprintf(stderr, "[GPU %d] Allocated d_dp_export_x (%.1f MB) for network mode\n",
                    g, GPUContext::DP_EXPORT_CAPACITY * sizeof(uint256_t) / (1024.0 * 1024.0));
        }

        // Split-kernel buffers: only needed for K < 8 (split KernelA/B/C path)
        // For K >= 8, the mega kernel (kernelA_rcstyle) handles everything inline,
        // so these buffers are unused. Skipping saves ~1 GB VRAM per GPU.
        if (config.kangaroos_per_thread < 8) {
            // Two-kernel split buffers (KernelA -> KernelB communication)
            size_t jumps_log_size = (size_t)ctx.kangaroos * config.steps_per_cycle * sizeof(uint16_t);
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_jumps_log, jumps_log_size));

            size_t dp_staging_size = (size_t)ctx.kangaroos * GPUContext::MAX_DP_PER_KANG * sizeof(uint256_t);
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_staging, dp_staging_size));

            CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_kang_count, (size_t)ctx.kangaroos));
            CHECK_CUDA_MG(cudaMemset(ctx.d_dp_kang_count, 0, (size_t)ctx.kangaroos));

            CHECK_CUDA_MG(cudaMalloc(&ctx.d_dp_overflow_count, sizeof(int)));
            CHECK_CUDA_MG(cudaMemset(ctx.d_dp_overflow_count, 0, sizeof(int)));

            // Loop detection buffers
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_looped_kangs, (2 + ctx.kangaroos) * sizeof(uint32_t)));
            CHECK_CUDA_MG(cudaMemset(ctx.d_looped_kangs, 0, 2 * sizeof(uint32_t)));

            // jmp2 buffers (KernelB accesses d_jmp2_distances for JMP2_FLAG hops)
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_jmp2_points,
                config.jump_table_size * sizeof(Point_Device_Affine)));
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_jmp2_distances,
                config.jump_table_size * sizeof(uint256_t)));
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_L1S2, (size_t)ctx.kangaroos * sizeof(uint8_t)));
            CHECK_CUDA_MG(cudaMemset(ctx.d_L1S2, 0, (size_t)ctx.kangaroos * sizeof(uint8_t)));

            // SoA position buffers for kernelA_soa
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_pos_x, (size_t)ctx.kangaroos * sizeof(uint256_t)));
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_pos_y, (size_t)ctx.kangaroos * sizeof(uint256_t)));

            // jmp3 buffers for KernelC loop escape
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_jmp3_points,
                config.jump_table_size * sizeof(Point_Device_Affine)));
            CHECK_CUDA_MG(cudaMalloc(&ctx.d_jmp3_distances,
                config.jump_table_size * sizeof(uint256_t)));

            fprintf(stderr, "[GPU %d] Split-kernel buffers allocated (K=%d < 8)\n",
                    g, config.kangaroos_per_thread);
        } else {
            // Mega kernel path: split buffers not needed — save ~1 GB VRAM per GPU
            ctx.d_jumps_log = nullptr;
            ctx.d_dp_staging = nullptr;
            ctx.d_dp_kang_count = nullptr;
            ctx.d_dp_overflow_count = nullptr;
            ctx.d_looped_kangs = nullptr;
            ctx.d_L1S2 = nullptr;
            ctx.d_jmp2_points = nullptr;
            ctx.d_jmp2_distances = nullptr;
            ctx.d_jmp3_points = nullptr;
            ctx.d_jmp3_distances = nullptr;
            ctx.d_pos_x = nullptr;
            ctx.d_pos_y = nullptr;

            fprintf(stderr, "[GPU %d] Mega kernel path (K=%d >= 8): split buffers skipped, ~1 GB VRAM saved\n",
                    g, config.kangaroos_per_thread);
        }

        // Rolling buffer cycle detection (global loop table disabled)
        ctx.d_loop_table = nullptr;

        CHECK_CUDA_MG(cudaDeviceSynchronize());
    }
}

void multi_gpu_cleanup(std::vector<GPUContext>& gpus)
{
    for (auto& ctx : gpus) {
        cudaSetDevice(ctx.device_id);

        if (ctx.d_kangaroos)       cudaFree(ctx.d_kangaroos);
        if (ctx.d_jump_table)      cudaFree(ctx.d_jump_table);
        if (ctx.d_jump_distances)  cudaFree(ctx.d_jump_distances);
        if (ctx.d_collision_found) cudaFree(ctx.d_collision_found);
        if (ctx.d_solution)        cudaFree(ctx.d_solution);
        if (ctx.d_tame_seeds)      cudaFree(ctx.d_tame_seeds);
        if (ctx.d_tame_seed_dist)  cudaFree(ctx.d_tame_seed_dist);

        // Hash table
        if (ctx.d_entries)         cudaFree(ctx.d_entries);
        if (ctx.d_size)            cudaFree(ctx.d_size);
        if (ctx.d_collision_count) cudaFree(ctx.d_collision_count);
        if (ctx.d_hash_table)      cudaFree(ctx.d_hash_table);

        // DP export
        if (ctx.d_dp_export)       cudaFree(ctx.d_dp_export);
        if (ctx.d_dp_export_count) cudaFree(ctx.d_dp_export_count);
        if (ctx.d_dp_export_x)    cudaFree(ctx.d_dp_export_x);

        // Two-kernel split buffers (null-safe: nullptr skips cudaFree)
        if (ctx.d_jumps_log)         cudaFree(ctx.d_jumps_log);
        if (ctx.d_dp_staging)        cudaFree(ctx.d_dp_staging);
        if (ctx.d_dp_kang_count)     cudaFree(ctx.d_dp_kang_count);
        if (ctx.d_dp_overflow_count) cudaFree(ctx.d_dp_overflow_count);

        // SoA position buffers
        if (ctx.d_pos_x)            cudaFree(ctx.d_pos_x);
        if (ctx.d_pos_y)            cudaFree(ctx.d_pos_y);

        // L1S2 loop detection
        if (ctx.d_L1S2)              cudaFree(ctx.d_L1S2);
        if (ctx.d_jmp2_points)       cudaFree(ctx.d_jmp2_points);
        if (ctx.d_jmp2_distances)    cudaFree(ctx.d_jmp2_distances);

        // Rolling buffer + KernelC
        if (ctx.d_loop_table)        cudaFree(ctx.d_loop_table);
        if (ctx.d_looped_kangs)      cudaFree(ctx.d_looped_kangs);
        if (ctx.d_jmp3_points)       cudaFree(ctx.d_jmp3_points);
        if (ctx.d_jmp3_distances)    cudaFree(ctx.d_jmp3_distances);
    }
    gpus.clear();
}

std::string multi_gpu_get_name(int device_id)
{
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, device_id);
    return std::string(prop.name);
}
