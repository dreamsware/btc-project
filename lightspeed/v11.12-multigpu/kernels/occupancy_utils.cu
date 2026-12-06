#include <cuda_runtime.h>
#include <cstdio>

// Include del mega-kernel per poter interrogare i suoi attributi
#include "kangaroo_kernels.h"

// ============================================================================
// Restituisce il numero di registri per thread usati dal mega-kernel.
// Utile per capire se il kernel è troppo pesante e limita l'occupancy.
// ============================================================================
int get_kernel_register_usage()
{
    cudaFuncAttributes attr{};
    cudaError_t err = cudaFuncGetAttributes(&attr, launch_kangaroo_mega_kernel);

    if (err != cudaSuccess) {
        return -1; // errore nella query
    }

    return attr.numRegs;
}

// ============================================================================
// Calcola l'occupancy teorica dello SM per un dato block size.
// Serve per capire se il kernel è limitato da registri, shared memory o altro.
// ============================================================================
double compute_sm_occupancy(int device_id, int block_size)
{
    cudaDeviceProp prop{};
    cudaGetDeviceProperties(&prop, device_id);

    int maxActiveBlocksPerSM = 0;

    cudaError_t err = cudaOccupancyMaxActiveBlocksPerMultiprocessor(
        &maxActiveBlocksPerSM,
        launch_kangaroo_mega_kernel,
        block_size,
        0 // shared memory dinamica = 0
    );

    if (err != cudaSuccess) {
        printf("[OCCUPANCY] Error: %s\n", cudaGetErrorString(err));
        return 0.0;
    }

    int activeThreads = maxActiveBlocksPerSM * block_size;
    return (double)activeThreads / prop.maxThreadsPerMultiProcessor * 100.0;
}

