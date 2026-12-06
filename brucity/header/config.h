/**
 * config.h - Build-time configuration switches for Brucity optimizations
 */

#ifndef BRUCITY_CONFIG_H
#define BRUCITY_CONFIG_H

/* ── Feature flags (all disabled by default; Makefile enables as needed) ── */

#ifndef USE_MONTGOMERY_LADDER
#define USE_MONTGOMERY_LADDER 0
#endif

#ifndef USE_WARP_PRIMITIVES
#define USE_WARP_PRIMITIVES 0
#endif

#ifndef USE_WINDOWED_MULTIPLY
#define USE_WINDOWED_MULTIPLY 0
#endif

#ifndef USE_GLV_ENDOMORPHISM
#define USE_GLV_ENDOMORPHISM 0
#endif

#ifndef USE_POINT_SYMMETRY
#define USE_POINT_SYMMETRY 0
#endif

/* ── Batch / tuning ── */

#ifndef BATCH_KEYS
#define BATCH_KEYS 128                 // Keys per thread (batch inversion)
#endif

#ifndef BATCHED_THREADS_PER_BLOCK
#define BATCHED_THREADS_PER_BLOCK 128  // Threads per block
#endif

#ifndef WINDOW_SIZE
#define WINDOW_SIZE 4
#endif

#ifndef MAX_RESULTS_PER_BATCH
#define MAX_RESULTS_PER_BATCH 256
#endif

#ifndef NUM_STREAMS
#define NUM_STREAMS 4
#endif

#ifndef MAX_GPUS
#define MAX_GPUS 16
#endif

/* ── Debug / profiling ── */

#ifndef DEBUG_MODE
#define DEBUG_MODE 0
#endif

#ifndef ENABLE_PROFILING
#define ENABLE_PROFILING 0
#endif

#endif /* BRUCITY_CONFIG_H */
