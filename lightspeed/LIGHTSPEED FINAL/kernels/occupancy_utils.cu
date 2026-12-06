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
// Restituisce il kernel che il dispatcher di main.cu lancia davvero per questo
// K, così l'occupancy misura il kernel in esecuzione e non un altro.
//
// Perché serve: fino alla v11.12 questa funzione interrogava sempre
// launch_kangaroo_mega_kernel, che ha SHARED:0 e NON viene mai lanciato con
// K>=8. I kernel rcstyle portano ~40 KB di shared statica, ed è quella — non i
// registri — a fissare il tetto di blocchi per SM. Misurare il kernel sbagliato
// ha già prodotto un tentativo di ottimizzazione senza speranza
// ([EXPERIMENT #3]: launch_bounds(256,3), che per giunta non linka).
// ============================================================================
static const void* kernel_for_K(int batch_K)
{
    switch (batch_K) {
        case 64: return (const void*)kernelA_rcstyle;
        case 32: return (const void*)kernelA_rcstyle32;
        case 24: return (const void*)kernelA_rcstyle24;
        case 16: return (const void*)kernelA_rcstyle16;
        case 12: return (const void*)kernelA_rcstyle12;
        case 8:  return (const void*)kernelA_rcstyle8;
        default: return (const void*)launch_kangaroo_mega_kernel;
    }
}

static const char* kernel_name_for_K(int batch_K)
{
    switch (batch_K) {
        case 64: return "kernelA_rcstyle<64>";
        case 32: return "kernelA_rcstyle32";
        case 24: return "kernelA_rcstyle24";
        case 16: return "kernelA_rcstyle16";
        case 12: return "kernelA_rcstyle12";
        case 8:  return "kernelA_rcstyle8";
        default: return "launch_kangaroo_mega_kernel";
    }
}

// ============================================================================
// Calcola l'occupancy teorica dello SM per il kernel effettivamente lanciato.
// Stampa anche QUALE dei tre vincoli (registri / shared / thread) sta mordendo:
// senza quel dettaglio un 33% non dice se conviene togliere registri o shared.
// ============================================================================
double compute_sm_occupancy(int device_id, int block_size, int batch_K)
{
    cudaDeviceProp prop{};
    cudaGetDeviceProperties(&prop, device_id);

    const void* kern = kernel_for_K(batch_K);

    cudaFuncAttributes attr{};
    if (cudaFuncGetAttributes(&attr, kern) != cudaSuccess) {
        printf("[OCCUPANCY] cudaFuncGetAttributes fallita per %s\n", kernel_name_for_K(batch_K));
        return 0.0;
    }

    int maxActiveBlocksPerSM = 0;
    cudaError_t err = cudaOccupancyMaxActiveBlocksPerMultiprocessor(
        &maxActiveBlocksPerSM, kern, block_size, 0);

    if (err != cudaSuccess) {
        printf("[OCCUPANCY] Error: %s\n", cudaGetErrorString(err));
        return 0.0;
    }

    // Quale vincolo morde: utile quanto il numero finale.
    int regs_pt  = ((attr.numRegs + 7) / 8) * 8;          // granularità 8 su sm_8x
    int by_reg   = regs_pt   ? prop.regsPerMultiprocessor      / (regs_pt * block_size) : 999;
    int by_shm   = attr.sharedSizeBytes
                 ? (int)(prop.sharedMemPerMultiprocessor / attr.sharedSizeBytes) : 999;
    int by_thr   = prop.maxThreadsPerMultiProcessor / block_size;
    const char* binding = (by_shm <= by_reg && by_shm <= by_thr) ? "SHARED"
                        : (by_reg <= by_thr)                     ? "REGISTRI"
                                                                 : "THREAD/SM";

    if (device_id == 0) {
        printf("[OCCUPANCY] kernel misurato: %s  (K=%d, block=%d)\n",
               kernel_name_for_K(batch_K), batch_K, block_size);
        printf("[OCCUPANCY]   %d regs -> %d blocchi | %zu B shared -> %d blocchi | thread -> %d blocchi\n",
               attr.numRegs, by_reg, attr.sharedSizeBytes, by_shm, by_thr);
        printf("[OCCUPANCY]   effettivi: %d blocchi/SM  — vincolo dominante: %s\n",
               maxActiveBlocksPerSM, binding);
    }

    int activeThreads = maxActiveBlocksPerSM * block_size;
    return (double)activeThreads / prop.maxThreadsPerMultiProcessor * 100.0;
}
