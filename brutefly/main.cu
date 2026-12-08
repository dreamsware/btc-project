#include <cuda_runtime.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <chrono>
#include <thread>
#include <pthread.h>
#include <atomic>
#include <algorithm>
#include <cmath>

#include "include/types.h"
#include "include/ecc.cuh"
#include "include/sha256.cuh"
#include "include/ripemd160.cuh"
#include "include/base58.h"

// =============================================================================
// Host-side uint256 utilities
// =============================================================================

static uint256_t uint256_add_host(const uint256_t& a, uint64_t b) {
    uint256_t r = a;
    uint64_t sum = r.limbs[0] + b;
    uint64_t carry = (sum < r.limbs[0]) ? 1ULL : 0ULL;
    r.limbs[0] = sum;
    for (int i = 1; i < 4 && carry; i++) {
        r.limbs[i] += carry;
        carry = (r.limbs[i] == 0) ? 1ULL : 0ULL;
    }
    return r;
}

static uint256_t uint256_sub_host(const uint256_t& a, const uint256_t& b) {
    uint256_t r;
    uint64_t borrow = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t diff = a.limbs[i] - b.limbs[i];
        uint64_t b1 = (a.limbs[i] < b.limbs[i]) ? 1ULL : 0ULL;
        uint64_t result = diff - borrow;
        uint64_t b2 = (diff < borrow) ? 1ULL : 0ULL;
        r.limbs[i] = result;
        borrow = b1 + b2;
    }
    return r;
}

static bool uint256_gt_host(const uint256_t& a, const uint256_t& b) {
    for (int i = 3; i >= 0; i--) {
        if (a.limbs[i] > b.limbs[i]) return true;
        if (a.limbs[i] < b.limbs[i]) return false;
    }
    return false;
}

static const char* format_number(uint64_t n) {
    static char bufs[4][64];
    static int idx = 0;
    char* buf = bufs[idx++ & 3];
    if (n >= 1000000000000ULL)
        sprintf(buf, "%.2fT", (double)n / 1e12);
    else if (n >= 1000000000ULL)
        sprintf(buf, "%.2fG", (double)n / 1e9);
    else if (n >= 1000000ULL)
        sprintf(buf, "%.2fM", (double)n / 1e6);
    else if (n >= 1000ULL)
        sprintf(buf, "%.2fK", (double)n / 1e3);
    else
        sprintf(buf, "%lu", (unsigned long)n);
    return buf;
}

static const char* format_time(double seconds) {
    static char bufs[2][128];
    static int idx = 0;
    char* buf = bufs[idx++ & 1];
    if (seconds < 0 || seconds > 1e15) {
        sprintf(buf, "N/A");
    } else if (seconds < 60) {
        sprintf(buf, "%.1fs", seconds);
    } else if (seconds < 3600) {
        sprintf(buf, "%dm %ds", (int)(seconds / 60), (int)seconds % 60);
    } else if (seconds < 86400) {
        sprintf(buf, "%dh %dm", (int)(seconds / 3600), ((int)seconds % 3600) / 60);
    } else if (seconds < 86400 * 365.25) {
        sprintf(buf, "%.1fd", seconds / 86400.0);
    } else {
        sprintf(buf, "%.2fy", seconds / (86400.0 * 365.25));
    }
    return buf;
}

static void sprint_uint256_hex(char* buf, const uint256_t& v) {
    bool leading = true;
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        if (leading && v.limbs[i] == 0 && i > 0) continue;
        if (leading) {
            pos += sprintf(buf + pos, "%lx", (unsigned long)v.limbs[i]);
            leading = false;
        } else {
            pos += sprintf(buf + pos, "%016lx", (unsigned long)v.limbs[i]);
        }
    }
    if (leading) sprintf(buf, "0");
}

// =============================================================================
// Constants
// =============================================================================

#define ROUNDS_PER_LAUNCH 512
#define BATCH_WINDOW 256

// =============================================================================
// GPU Kernels
// =============================================================================

// Compute a single point: result = scalar * G  (launched <<<1,1>>>)
__global__ void compute_point_kernel(uint64_t scalar_lo, uint64_t scalar_hi,
                                     Point_Affine* result) {
    uint256_t k = { scalar_lo, scalar_hi, 0, 0 };
    Point_Jacobian J = scalar_mult(k, d_G);
    *result = point_to_affine(J);
}

// Compute base point as Jacobian (launched <<<1,1>>>)
__global__ void compute_base_jacobian_kernel(uint256_t start, Point_Jacobian* result) {
    *result = scalar_mult(start, d_G);
}

// Precompute offset table: d_offset[tid] = tid * G (run ONCE at startup)
__global__ void precompute_offset_table(Point_Affine* d_offset, int total_threads) {
    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= total_threads) return;
    if (tid == 0) {
        d_offset[0].x = {0, 0, 0, 0};
        d_offset[0].y = {0, 0, 0, 0};
        return;
    }
    uint256_t k = {(uint64_t)tid, 0, 0, 0};
    Point_Jacobian J = scalar_mult(k, d_G);
    d_offset[tid] = point_to_affine(J);
}

// Fast init: d_points[tid] = (base_point + offset[tid]) as AFFINE
__global__ void init_points_fast_kernel(
    Point_Jacobian base_point,
    const Point_Affine* __restrict__ d_offset,
    Point_Affine* d_points,
    int total_threads)
{
    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= total_threads) return;
    Point_Jacobian J;
    if (tid == 0) {
        J = base_point;
    } else {
        J = point_add_mixed(base_point, d_offset[tid]);
    }
    d_points[tid] = point_to_affine(J);
}

// Compute stride table: stride_table[i] = (i+1) * stride_point (for i=0..count-1)
__global__ void compute_stride_table_kernel(Point_Affine stride_point, Point_Affine* d_table, int count) {
    // Single-thread kernel for stride table (up to 512 entries)
    Point_Jacobian accum = { stride_point.x, stride_point.y, {1,0,0,0} };
    d_table[0] = stride_point;  // 1 * stride
    for (int i = 1; i < count; i++) {
        accum = point_add_mixed(accum, stride_point);
        d_table[i] = point_to_affine(accum);
    }
}

// GLV fixup: compute lambda * k mod n (launched <<<1,1>>> on match)
__global__ void glv_fixup_kernel(uint256_t k, uint256_t* result) {
    *result = uint256_mul_mod_n(k, d_lambda, d_secp256k1_n);
}

// GLV2 fixup: compute lambda^2 * k mod n (launched <<<1,1>>> on match)
__global__ void glv2_fixup_kernel(uint256_t k, uint256_t* result) {
    *result = uint256_mul_mod_n(k, d_lambda2, d_secp256k1_n);
}

// =============================================================================
// Multi-target infrastructure
// =============================================================================
// Max targets in shared memory (binary search path): 2000 entries × 8 bytes = 16 KB
#define MAX_TARGETS 2000

// Bloom filter + hash table for large target sets (> 2000)
#define LARGE_TARGET_THRESHOLD 2000
#define BLOOM_MAX_TARGETS      39200  // max that fits in 48 KB shared (10 bits/elem)
#define BLOOM_BITS_PER_ELEM    10
#define BLOOM_K                7

struct HtEntry {
    uint32_t h0;   // first uint32 of hash160 (LE) — 0xFFFFFFFF = empty sentinel
    uint32_t idx;  // index into full hash160 array
};

// Sorted target array in global memory (uploaded once per search)
// Each entry: {h0_word, original_index} sorted by h0_word for binary search
struct TargetEntry {
    uint32_t h0;       // first uint32 of hash160 (LE) — sort key
    uint16_t idx;      // index into full hash160 array
};

// Full hash160 for confirmation (5 × uint32 per target)
__device__ uint32_t d_target_full[MAX_TARGETS * 5];   // global memory
__device__ TargetEntry d_target_sorted[MAX_TARGETS];   // global memory (copied to shared)
__device__ int d_num_targets;

// Large mode (bloom + hash table) device state
__device__ int d_use_bloom;              // 0=binary search, 1=bloom+ht

// Bloom filter probe: Kirsch-Mitzenmacher double hashing with k=7
// Returns true if element MIGHT be in the set (false = definitely not)
__device__ __forceinline__ bool bloom_probe(
    const uint32_t* s_bloom,   // bloom bit array in shared memory
    uint32_t m_bits,           // total bits in bloom filter
    uint32_t h0, uint32_t h1)  // two independent hash values from RIPEMD160
{
    #pragma unroll
    for (int i = 0; i < BLOOM_K; i++) {
        uint32_t bit_idx = (h0 + (uint32_t)i * h1) % m_bits;
        uint32_t word_idx = bit_idx >> 5;
        uint32_t bit_mask = 1u << (bit_idx & 31u);
        if (!(s_bloom[word_idx] & bit_mask)) return false;
    }
    return true;
}

// Hash table lookup: open addressing with linear probing
// Returns target index or -1
__device__ __forceinline__ int ht_lookup(
    const HtEntry* ht,           // hash table in global memory
    uint32_t ht_mask,            // capacity - 1
    const uint32_t* target_full, // full hash160 array (5 × uint32 per target)
    uint32_t h0, uint32_t h1, uint32_t h2, uint32_t h3, uint32_t h4)
{
    uint32_t slot = h0 & ht_mask;
    for (int probe = 0; probe <= 32; probe++) {
        HtEntry e = ht[slot];
        if (e.h0 == 0xFFFFFFFFu) return -1;  // empty sentinel
        if (e.h0 == h0) {
            const uint32_t* full = &target_full[e.idx * 5];
            if (h1 == full[1] && h2 == full[2] &&
                h3 == full[3] && h4 == full[4]) {
                return (int)e.idx;
            }
        }
        slot = (slot + 1) & ht_mask;
    }
    return -1;
}

// Helper: compute hash160 from x-coordinate and prefix, then search targets.
// Binary search path (small target sets). Returns matching target index or -1.
template <bool use_bloom>
__device__ __forceinline__ int hash_and_search(
    const uint256_t& x,
    uint32_t prefix,               // 0x02 or 0x03
    const TargetEntry* s_targets,  // shared memory sorted array (small mode)
    int num_targets,
    // Bloom+HT params (only used when use_bloom=true, ignored otherwise)
    const uint32_t* s_bloom = nullptr,
    uint32_t bloom_m_bits = 0,
    const HtEntry* ht = nullptr,
    uint32_t ht_mask = 0,
    const uint32_t* target_full_large = nullptr)
{
    // --- Build SHA-256 W[0..15] directly from point x-coordinate ---
    // Split each 64-bit limb into two 32-bit halves
    uint32_t hi3 = (uint32_t)(x.limbs[3] >> 32);
    uint32_t lo3 = (uint32_t)(x.limbs[3]);
    uint32_t hi2 = (uint32_t)(x.limbs[2] >> 32);
    uint32_t lo2 = (uint32_t)(x.limbs[2]);
    uint32_t hi1 = (uint32_t)(x.limbs[1] >> 32);
    uint32_t lo1 = (uint32_t)(x.limbs[1]);
    uint32_t hi0 = (uint32_t)(x.limbs[0] >> 32);
    uint32_t lo0 = (uint32_t)(x.limbs[0]);

    // SHA-256 message words with 1-byte shift for prefix
    uint32_t W[16];
    W[0]  = (prefix << 24) | (hi3 >> 8);
    W[1]  = (hi3 << 24) | (lo3 >> 8);
    W[2]  = (lo3 << 24) | (hi2 >> 8);
    W[3]  = (hi2 << 24) | (lo2 >> 8);
    W[4]  = (lo2 << 24) | (hi1 >> 8);
    W[5]  = (hi1 << 24) | (lo1 >> 8);
    W[6]  = (lo1 << 24) | (hi0 >> 8);
    W[7]  = (hi0 << 24) | (lo0 >> 8);
    W[8]  = (lo0 << 24) | 0x00800000u;
    W[9]  = 0u;
    W[10] = 0u;
    W[11] = 0u;
    W[12] = 0u;
    W[13] = 0u;
    W[14] = 0u;
    W[15] = 0x00000108u;  // 33*8 = 264 bits

    // --- SHA-256 compression (64 rounds, circular buffer) ---
    uint32_t a = 0x6a09e667u, b = 0xbb67ae85u, c = 0x3c6ef372u, d = 0xa54ff53au;
    uint32_t e = 0x510e527fu, f = 0x9b05688cu, g = 0x1f83d9abu, h = 0x5be0cd19u;

    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x428a2f98u, W[0]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x71374491u, W[1]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xb5c0fbcfu, W[2]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xe9b5dba5u, W[3]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x3956c25bu, W[4]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x59f111f1u, W[5]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x923f82a4u, W[6]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xab1c5ed5u, W[7]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xd807aa98u, W[8]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x12835b01u, W[9]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x243185beu, W[10]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x550c7dc3u, W[11]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x72be5d74u, W[12]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x80deb1feu, W[13]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x9bdc06a7u, W[14]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xc19bf174u, W[15]);
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xe49b69c1u, SHA256_SCHED(W,16));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xefbe4786u, SHA256_SCHED(W,17));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x0fc19dc6u, SHA256_SCHED(W,18));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x240ca1ccu, SHA256_SCHED(W,19));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x2de92c6fu, SHA256_SCHED(W,20));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x4a7484aau, SHA256_SCHED(W,21));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x5cb0a9dcu, SHA256_SCHED(W,22));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x76f988dau, SHA256_SCHED(W,23));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x983e5152u, SHA256_SCHED(W,24));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xa831c66du, SHA256_SCHED(W,25));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xb00327c8u, SHA256_SCHED(W,26));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xbf597fc7u, SHA256_SCHED(W,27));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xc6e00bf3u, SHA256_SCHED(W,28));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xd5a79147u, SHA256_SCHED(W,29));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x06ca6351u, SHA256_SCHED(W,30));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x14292967u, SHA256_SCHED(W,31));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x27b70a85u, SHA256_SCHED(W,32));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x2e1b2138u, SHA256_SCHED(W,33));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x4d2c6dfcu, SHA256_SCHED(W,34));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x53380d13u, SHA256_SCHED(W,35));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x650a7354u, SHA256_SCHED(W,36));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x766a0abbu, SHA256_SCHED(W,37));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x81c2c92eu, SHA256_SCHED(W,38));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x92722c85u, SHA256_SCHED(W,39));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xa2bfe8a1u, SHA256_SCHED(W,40));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xa81a664bu, SHA256_SCHED(W,41));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xc24b8b70u, SHA256_SCHED(W,42));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xc76c51a3u, SHA256_SCHED(W,43));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xd192e819u, SHA256_SCHED(W,44));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xd6990624u, SHA256_SCHED(W,45));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xf40e3585u, SHA256_SCHED(W,46));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x106aa070u, SHA256_SCHED(W,47));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x19a4c116u, SHA256_SCHED(W,48));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x1e376c08u, SHA256_SCHED(W,49));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x2748774cu, SHA256_SCHED(W,50));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x34b0bcb5u, SHA256_SCHED(W,51));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x391c0cb3u, SHA256_SCHED(W,52));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x4ed8aa4au, SHA256_SCHED(W,53));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x5b9cca4fu, SHA256_SCHED(W,54));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x682e6ff3u, SHA256_SCHED(W,55));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x748f82eeu, SHA256_SCHED(W,56));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x78a5636fu, SHA256_SCHED(W,57));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x84c87814u, SHA256_SCHED(W,58));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x8cc70208u, SHA256_SCHED(W,59));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0x90befffau, SHA256_SCHED(W,60));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xa4506cebu, SHA256_SCHED(W,61));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xbef9a3f7u, SHA256_SCHED(W,62));
    SHA256_ROUND(a,b,c,d,e,f,g,h, 0xc67178f2u, SHA256_SCHED(W,63));

    a += 0x6a09e667u; b += 0xbb67ae85u; c += 0x3c6ef372u; d += 0xa54ff53au;
    e += 0x510e527fu; f += 0x9b05688cu; g += 0x1f83d9abu; h += 0x5be0cd19u;

    // --- RIPEMD-160: feed SHA-256 output directly as LE uint32 words ---
    // SHA-256 output is BE uint32: a,b,c,d,e,f,g,h
    // RIPEMD-160 input needs LE uint32 words → byte-swap each
    uint32_t RW[16];
    RW[0]  = __byte_perm(a, 0, 0x0123);
    RW[1]  = __byte_perm(b, 0, 0x0123);
    RW[2]  = __byte_perm(c, 0, 0x0123);
    RW[3]  = __byte_perm(d, 0, 0x0123);
    RW[4]  = __byte_perm(e, 0, 0x0123);
    RW[5]  = __byte_perm(f, 0, 0x0123);
    RW[6]  = __byte_perm(g, 0, 0x0123);
    RW[7]  = __byte_perm(h, 0, 0x0123);
    RW[8]  = 0x00000080u;
    RW[9]  = 0u; RW[10] = 0u; RW[11] = 0u; RW[12] = 0u; RW[13] = 0u;
    RW[14] = 256u;
    RW[15] = 0u;

    // RIPEMD-160 compression
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu;
    uint32_t h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    uint32_t al = h0, bl = h1, cl = h2, dl = h3, el = h4;
    uint32_t ar = h0, br = h1, cr = h2, dr = h3, er = h4;
    uint32_t T;

    // Left round 0..15 (f1, K=0)
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 0] + 0x00000000u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 1] + 0x00000000u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 2] + 0x00000000u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 3] + 0x00000000u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 4] + 0x00000000u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 5] + 0x00000000u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 6] + 0x00000000u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 7] + 0x00000000u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 8] + 0x00000000u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[ 9] + 0x00000000u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[10] + 0x00000000u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[11] + 0x00000000u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[12] + 0x00000000u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[13] + 0x00000000u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[14] + 0x00000000u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + RW[15] + 0x00000000u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    // Left round 16..31 (f2, K=0x5A827999)
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 7] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 4] + 0x5A827999u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[13] + 0x5A827999u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 1] + 0x5A827999u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[10] + 0x5A827999u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 6] + 0x5A827999u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[15] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 3] + 0x5A827999u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[12] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 0] + 0x5A827999u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 9] + 0x5A827999u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 5] + 0x5A827999u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 2] + 0x5A827999u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[14] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[11] + 0x5A827999u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + RW[ 8] + 0x5A827999u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    // Left round 32..47 (f3, K=0x6ED9EBA1)
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 3] + 0x6ED9EBA1u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[10] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[14] + 0x6ED9EBA1u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 4] + 0x6ED9EBA1u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 9] + 0x6ED9EBA1u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[15] + 0x6ED9EBA1u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 8] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 1] + 0x6ED9EBA1u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 2] + 0x6ED9EBA1u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 7] + 0x6ED9EBA1u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 0] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 6] + 0x6ED9EBA1u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[13] + 0x6ED9EBA1u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[11] + 0x6ED9EBA1u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[ 5] + 0x6ED9EBA1u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + RW[12] + 0x6ED9EBA1u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    // Left round 48..63 (f4, K=0x8F1BBCDC)
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 1] + 0x8F1BBCDCu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 9] + 0x8F1BBCDCu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[11] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[10] + 0x8F1BBCDCu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 0] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 8] + 0x8F1BBCDCu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[12] + 0x8F1BBCDCu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 4] + 0x8F1BBCDCu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[13] + 0x8F1BBCDCu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 3] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 7] + 0x8F1BBCDCu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[15] + 0x8F1BBCDCu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[14] + 0x8F1BBCDCu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 5] + 0x8F1BBCDCu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 6] + 0x8F1BBCDCu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + RW[ 2] + 0x8F1BBCDCu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    // Left round 64..79 (f5, K=0xA953FD4E)
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 4] + 0xA953FD4Eu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 0] + 0xA953FD4Eu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 5] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 9] + 0xA953FD4Eu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 7] + 0xA953FD4Eu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[12] + 0xA953FD4Eu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 2] + 0xA953FD4Eu, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[10] + 0xA953FD4Eu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[14] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 1] + 0xA953FD4Eu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 3] + 0xA953FD4Eu, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 8] + 0xA953FD4Eu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[11] + 0xA953FD4Eu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[ 6] + 0xA953FD4Eu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[15] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + RW[13] + 0xA953FD4Eu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    // Right round 0..15 (f5, K'=0x50A28BE6)
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 5] + 0x50A28BE6u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[14] + 0x50A28BE6u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 7] + 0x50A28BE6u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 0] + 0x50A28BE6u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 9] + 0x50A28BE6u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 2] + 0x50A28BE6u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[11] + 0x50A28BE6u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 4] + 0x50A28BE6u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[13] + 0x50A28BE6u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 6] + 0x50A28BE6u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[15] + 0x50A28BE6u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 8] + 0x50A28BE6u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 1] + 0x50A28BE6u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[10] + 0x50A28BE6u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[ 3] + 0x50A28BE6u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + RW[12] + 0x50A28BE6u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    // Right round 16..31 (f4, K'=0x5C4DD124)
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 6] + 0x5C4DD124u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[11] + 0x5C4DD124u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 3] + 0x5C4DD124u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 7] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 0] + 0x5C4DD124u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[13] + 0x5C4DD124u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 5] + 0x5C4DD124u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[10] + 0x5C4DD124u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[14] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[15] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 8] + 0x5C4DD124u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[12] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 4] + 0x5C4DD124u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 9] + 0x5C4DD124u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 1] + 0x5C4DD124u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + RW[ 2] + 0x5C4DD124u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    // Right round 32..47 (f3, K'=0x6D703EF3)
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[15] + 0x6D703EF3u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 5] + 0x6D703EF3u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 1] + 0x6D703EF3u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 3] + 0x6D703EF3u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 7] + 0x6D703EF3u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[14] + 0x6D703EF3u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 6] + 0x6D703EF3u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 9] + 0x6D703EF3u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[11] + 0x6D703EF3u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 8] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[12] + 0x6D703EF3u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 2] + 0x6D703EF3u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[10] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 0] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[ 4] + 0x6D703EF3u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + RW[13] + 0x6D703EF3u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    // Right round 48..63 (f2, K'=0x7A6D76E9)
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 8] + 0x7A6D76E9u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 6] + 0x7A6D76E9u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 4] + 0x7A6D76E9u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 1] + 0x7A6D76E9u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 3] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[11] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[15] + 0x7A6D76E9u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 0] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 5] + 0x7A6D76E9u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[12] + 0x7A6D76E9u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 2] + 0x7A6D76E9u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[13] + 0x7A6D76E9u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 9] + 0x7A6D76E9u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[ 7] + 0x7A6D76E9u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[10] + 0x7A6D76E9u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + RW[14] + 0x7A6D76E9u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    // Right round 64..79 (f1, K'=0)
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[12], 8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[15], 5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[10], 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 4], 9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 1], 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 5], 5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 8], 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 7], 6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 6], 8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 2], 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[13], 6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[14], 5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 0], 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 3], 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[ 9], 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + RW[11], 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Final combination
    T  = h1 + cl + dr;
    h1 = h2 + dl + er;
    h2 = h3 + el + ar;
    h3 = h4 + al + br;
    h4 = h0 + bl + cr;
    h0 = T;

    // --- Search: dispatch based on template parameter ---
    if constexpr (use_bloom) {
        // Bloom filter fast-reject (shared memory), then hash table confirm (global)
        if (!bloom_probe(s_bloom, bloom_m_bits, h0, h1)) return -1;
        return ht_lookup(ht, ht_mask, target_full_large, h0, h1, h2, h3, h4);
    } else {
        // Binary search in sorted shared memory target list
        int lo = 0, hi_idx = num_targets - 1;
        while (lo <= hi_idx) {
            int mid = (lo + hi_idx) >> 1;
            uint32_t mval = s_targets[mid].h0;
            if (mval < h0) lo = mid + 1;
            else if (mval > h0) hi_idx = mid - 1;
            else {
                int start = mid;
                while (start > 0 && s_targets[start - 1].h0 == h0) start--;
                for (int k = start; k < num_targets && s_targets[k].h0 == h0; k++) {
                    int tidx = s_targets[k].idx;
                    const uint32_t* full = &d_target_full[tidx * 5];
                    if (h1 == full[1] && h2 == full[2] &&
                        h3 == full[3] && h4 == full[4]) {
                        return tidx;
                    }
                }
                return -1;
            }
        }
        return -1;
    }
}

// Affine batch addition kernel with GLV endomorphism + multi-target search.
// - Points stored in AFFINE (no Jacobian overhead in global memory)
// - Precomputed stride_table: Q[r] = P + stride_table[r-1], all diffs batched
// - GLV: for each point, check 6 variations (P, -P, beta*P, -beta*P, beta2*P, -beta2*P)
// - Montgomery batch inversion over all affine addition denominators
// - Multi-target: sorted h0 words in shared memory, binary search per hash
__global__ __launch_bounds__(256, 2) void brute_search_kernel(
    Point_Affine* d_points,           // AFFINE per-thread point state
    int total_threads,
    int* d_found,
    uint256_t* d_result_key,
    int* d_result_glv,                // 0-5: GLV variation index
    int* d_result_target_idx,         // which target was found
    uint256_t current_key_base,
    int rounds_this_launch,
    // Bloom+HT params (nullptr = small/binary search mode)
    const uint32_t* d_bloom_arr,      // bloom bit array (global → shared)
    uint32_t bloom_m_words,           // bloom array size in uint32 words
    const HtEntry* ht_ptr,            // hash table (global memory)
    uint32_t ht_mask,                 // hash table capacity - 1
    const uint32_t* target_full_large,// full hash160 for large mode
    int use_glv)                      // 1=GLV 6× checks, 0=2× (both parities only)
{
    // --- Load data into shared memory (once per block) ---
    extern __shared__ uint32_t s_smem[];
    int nt = d_num_targets;
    bool is_large = (ht_ptr != nullptr);

    if (is_large) {
        // Large mode: load bloom filter bit array into shared memory
        for (int i = threadIdx.x; i < (int)bloom_m_words; i += blockDim.x) {
            s_smem[i] = d_bloom_arr[i];
        }
    } else {
        // Small mode: load sorted target entries into shared memory
        TargetEntry* s_targets = (TargetEntry*)s_smem;
        for (int i = threadIdx.x; i < nt; i += blockDim.x) {
            s_targets[i] = d_target_sorted[i];
        }
    }
    __syncthreads();

    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= total_threads) return;

    Point_Affine P = d_points[tid];   // read ONCE from global (affine)

    // Shared memory pointers (only one is valid per mode)
    const TargetEntry* s_targets = (const TargetEntry*)s_smem;
    const uint32_t* s_bloom = s_smem;
    uint32_t bloom_m_bits = bloom_m_words * 32;

    // Helper macro: hash + search + store result on match
    // Warp-uniform branch on is_large (all threads in warp take same path)
    #define CHECK_AND_STORE(x_val, pfx_val, key_val, glv_val) do { \
        int _tidx; \
        if (is_large) \
            _tidx = hash_and_search<true>((x_val), (pfx_val), nullptr, nt, \
                        s_bloom, bloom_m_bits, ht_ptr, ht_mask, target_full_large); \
        else \
            _tidx = hash_and_search<false>((x_val), (pfx_val), s_targets, nt); \
        if (_tidx >= 0) { \
            atomicExch(d_found, 1); \
            *d_result_key = (key_val); \
            *d_result_glv = (glv_val); \
            *d_result_target_idx = _tidx; \
        } \
    } while(0)

    // =========================================================================
    // Phase 0 — Hash round 0 (P itself, no addition needed)
    // =========================================================================
    if (!(*d_found)) {
        uint256_t key0 = current_key_base;
        uint64_t s0 = key0.limbs[0] + (uint64_t)tid;
        uint64_t c0 = (s0 < key0.limbs[0]) ? 1ULL : 0ULL;
        key0.limbs[0] = s0;
        for (int i = 1; i < 4 && c0; i++) {
            key0.limbs[i] += c0;
            c0 = (key0.limbs[i] == 0) ? 1ULL : 0ULL;
        }

        uint32_t pfx0 = (P.y.limbs[0] & 1) ? 0x03u : 0x02u;
        uint32_t npfx0 = pfx0 ^ 0x01u;

        CHECK_AND_STORE(P.x, pfx0, key0, 0);
        CHECK_AND_STORE(P.x, npfx0, key0, 3);

        if (use_glv) {
            uint256_t bx0 = field_mul(P.x, d_beta);
            CHECK_AND_STORE(bx0, pfx0, key0, 1);
            CHECK_AND_STORE(bx0, npfx0, key0, 4);

            uint256_t b2x0 = field_mul(P.x, d_beta2);
            CHECK_AND_STORE(b2x0, pfx0, key0, 2);
            CHECK_AND_STORE(b2x0, npfx0, key0, 5);
        }
    }

    if (rounds_this_launch <= 1) {
        Point_Jacobian Pj = point_add_mixed(
            (Point_Jacobian){ P.x, P.y, {1,0,0,0} }, d_stride_table[0]);
        d_points[tid] = point_to_affine(Pj);
        return;
    }

    // =========================================================================
    // Windowed batch inversion — only stores prod_arr[] (no dx[]), halving
    // stack vs the original dx[]+prod[] approach.
    // =========================================================================
    int search_rounds = rounds_this_launch - 1;  // rounds 1..search_rounds to hash

    // Always compute P_next first (standalone field_inv) so d_points is
    // updated even if a match is found during hashing
    {
        int pn_idx = rounds_this_launch - 1;
        uint256_t pn_dx = field_sub(d_stride_table[pn_idx].x, P.x);
        uint256_t pn_inv = field_inv(pn_dx);
        uint256_t pn_dy = field_sub(d_stride_table[pn_idx].y, P.y);
        uint256_t pn_lam = field_mul(pn_dy, pn_inv);
        uint256_t pn_lam2 = field_sqr(pn_lam);
        uint256_t pn_x = field_sub(pn_lam2, P.x);
        pn_x = field_sub(pn_x, d_stride_table[pn_idx].x);
        uint256_t pn_ytmp = field_sub(P.x, pn_x);
        uint256_t pn_y = field_mul(pn_lam, pn_ytmp);
        pn_y = field_sub(pn_y, P.y);
        d_points[tid] = {pn_x, pn_y};
    }

    // Process hash rounds in windows
    for (int win_start = 0; win_start < search_rounds; win_start += BATCH_WINDOW) {
        if (*d_found) break;

        int win_end = (win_start + BATCH_WINDOW < search_rounds)
                    ? (win_start + BATCH_WINDOW) : search_rounds;
        int W = win_end - win_start;

        // Forward pass: accumulate prefix products (only array needed)
        uint256_t prod_arr[BATCH_WINDOW];
        uint256_t running;
        for (int j = 0; j < W; j++) {
            uint256_t dx = field_sub(d_stride_table[win_start + j].x, P.x);
            running = (j == 0) ? dx : field_mul(running, dx);
            prod_arr[j] = running;
        }

        // Single inversion for this window
        uint256_t inv = field_inv(prod_arr[W - 1]);

        // Backward pass: recover 1/dx, affine add, hash+GLV
        for (int j = W - 1; j >= 0; j--) {
            if (*d_found) break;

            int stride_idx = win_start + j;

            // Recompute dx from constant memory (saves storing dx[] array)
            uint256_t dx = field_sub(d_stride_table[stride_idx].x, P.x);
            uint256_t inv_dx = (j > 0) ? field_mul(inv, prod_arr[j - 1]) : inv;
            if (j > 0) inv = field_mul(inv, dx);

            // Affine addition: Q = P + stride_table[stride_idx]
            uint256_t dy = field_sub(d_stride_table[stride_idx].y, P.y);
            uint256_t lam = field_mul(dy, inv_dx);
            uint256_t lam2 = field_sqr(lam);
            uint256_t Qx = field_sub(lam2, P.x);
            Qx = field_sub(Qx, d_stride_table[stride_idx].x);
            uint256_t tmp = field_sub(P.x, Qx);
            uint256_t Qy = field_mul(lam, tmp);
            Qy = field_sub(Qy, P.y);

            uint32_t pfx  = (Qy.limbs[0] & 1) ? 0x03u : 0x02u;
            uint32_t npfx = pfx ^ 0x01u;

            int r = stride_idx + 1;

            // Compute key for this round
            uint256_t key = current_key_base;
            uint64_t offset = (uint64_t)r * (uint64_t)total_threads + (uint64_t)tid;
            uint64_t sk = key.limbs[0] + offset;
            uint64_t ck = (sk < key.limbs[0]) ? 1ULL : 0ULL;
            key.limbs[0] = sk;
            for (int kk = 1; kk < 4 && ck; kk++) {
                key.limbs[kk] += ck;
                ck = (key.limbs[kk] == 0) ? 1ULL : 0ULL;
            }

            CHECK_AND_STORE(Qx, pfx, key, 0);
            CHECK_AND_STORE(Qx, npfx, key, 3);

            if (use_glv) {
                uint256_t bx = field_mul(Qx, d_beta);
                CHECK_AND_STORE(bx, pfx, key, 1);
                CHECK_AND_STORE(bx, npfx, key, 4);

                uint256_t b2x = field_mul(Qx, d_beta2);
                CHECK_AND_STORE(b2x, pfx, key, 2);
                CHECK_AND_STORE(b2x, npfx, key, 5);
            }
        }
    }

    #undef CHECK_AND_STORE
}

// =============================================================================
// Config parsing
// =============================================================================

static bool parse_hex_uint256(const std::string& hex_str, uint256_t& out) {
    std::string val = hex_str;
    if (val.size() >= 2 && (val.substr(0, 2) == "0x" || val.substr(0, 2) == "0X"))
        val = val.substr(2);

    memset(&out, 0, sizeof(uint256_t));
    size_t len = val.size();
    if (len == 0 || len > 64) return false;

    for (size_t i = 0; i < len; i++) {
        char c = val[len - 1 - i];
        int nibble = 0;
        if (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = 10 + c - 'a';
        else if (c >= 'A' && c <= 'F') nibble = 10 + c - 'A';
        else return false;
        int limb_idx = (int)(i / 16);
        int shift = (int)((i % 16) * 4);
        out.limbs[limb_idx] |= ((uint64_t)nibble << shift);
    }
    return true;
}

static bool parse_config(const char* filename, BruteConfig& cfg) {
    std::ifstream f(filename);
    if (!f.is_open()) {
        fprintf(stderr, "Error: cannot open config file '%s'\n", filename);
        return false;
    }

    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);

        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val = val.substr(1);
        while (!val.empty() && (val.back() == ' ' || val.back() == '\t' || val.back() == '\r')) val.pop_back();

        if (key == "ADDRESS") cfg.target_address = val;
        else if (key == "RANGE_START") {
            if (!parse_hex_uint256(val, cfg.range_start)) {
                fprintf(stderr, "Error: invalid RANGE_START: %s\n", val.c_str());
                return false;
            }
        }
        else if (key == "RANGE_END") {
            if (!parse_hex_uint256(val, cfg.range_end)) {
                fprintf(stderr, "Error: invalid RANGE_END: %s\n", val.c_str());
                return false;
            }
        }
        else if (key == "BLOCK_SIZE") cfg.block_size = std::stoi(val);
        else if (key == "NUM_BLOCKS") cfg.num_blocks = std::stoi(val);
        else if (key == "NUM_GPUS") cfg.num_gpus = std::stoi(val);
        else if (key == "PUZZLE_FILE") cfg.puzzle_file = val;
        else if (key == "MAX_TIME") cfg.max_time = std::stoi(val);
        else if (key == "GLV") {
            if (val == "true" || val == "1" || val == "yes" || val == "on")
                cfg.use_glv = true;
            else if (val == "false" || val == "0" || val == "no" || val == "off")
                cfg.use_glv = false;
            else {
                fprintf(stderr, "Error: invalid GLV '%s' (use: true/false)\n", val.c_str());
                return false;
            }
        }
        else if (key == "MODE") {
            if (val == "single")     cfg.mode = MODE_SINGLE;
            else if (val == "multi") cfg.mode = MODE_MULTI;
            else if (val == "auto")  cfg.mode = MODE_AUTO;
            else {
                fprintf(stderr, "Error: invalid MODE '%s' (use: single, multi, auto)\n", val.c_str());
                return false;
            }
        }
    }

    return true;
}

// =============================================================================
// CSV Reader — returns pairs of (address, original_line)
// =============================================================================

struct CsvEntry {
    std::string address;
    std::string original_line;  // full line from file (for non-address lines)
    bool        is_address;     // true if valid P2PKH address row
};

static std::vector<CsvEntry> read_csv_entries(const std::string& path) {
    std::vector<CsvEntry> entries;
    std::ifstream f(path);
    if (!f.is_open()) {
        fprintf(stderr, "Error: cannot open puzzle file '%s'\n", path.c_str());
        return entries;
    }

    std::string line;
    while (std::getline(f, line)) {
        // Trim trailing \r
        while (!line.empty() && line.back() == '\r')
            line.pop_back();

        CsvEntry entry;
        entry.original_line = line;
        entry.is_address = false;

        if (line.empty()) {
            entries.push_back(entry);
            continue;
        }

        // Extract first field (before comma or end of line)
        size_t comma = line.find(',');
        std::string addr = (comma != std::string::npos) ? line.substr(0, comma) : line;

        // Trim whitespace
        while (!addr.empty() && (addr.front() == ' ' || addr.front() == '\t'))
            addr = addr.substr(1);
        while (!addr.empty() && (addr.back() == ' ' || addr.back() == '\t'))
            addr.pop_back();

        // P2PKH addresses start with '1'
        if (!addr.empty() && addr[0] == '1') {
            entry.address = addr;
            entry.is_address = true;
        }
        entries.push_back(entry);
    }
    return entries;
}

// =============================================================================
// Search function (used by both single and batch mode)
// =============================================================================

struct SearchResult {
    bool    found;
    uint256_t key;
    int     target_idx;    // which target was found (-1 if none)
    double  elapsed;
    uint64_t keys_checked;
};

// Global stop signal for multi-GPU: when any GPU finds, all stop
static std::atomic<int> g_found_signal{0};

// Per-GPU worker state
struct GpuWorker {
    int gpu_id;
    BruteConfig cfg;              // copy with adjusted range
    uint8_t target_hash160[20];
    // Per-GPU device memory
    Point_Affine* d_points;
    Point_Affine* d_offset_table;
    int* d_found;
    uint256_t* d_result_key;
    int* d_result_glv;
    int* d_result_target_idx;
    // Precomputed stride table (host copy, shared across GPUs)
    Point_Affine* h_stride_table;
    // Large mode (bloom + hash table) per-GPU device memory
    uint32_t* d_bloom_large = nullptr;
    HtEntry*  d_ht_large = nullptr;
    uint32_t* d_target_full_lg = nullptr;
    uint32_t  bloom_m_words = 0;
    uint32_t  ht_mask_val = 0;
    bool      use_bloom_mode = false;
    // Result
    SearchResult result;
};

// Upload multi-target data to GPU: sorted h0 array + full hash160 array
// targets_flat: concatenated hash160 bytes (20 bytes per target)
static void upload_targets(const uint8_t* targets_flat, int n) {
    if (n > MAX_TARGETS) n = MAX_TARGETS;

    // Convert each hash160 to 5 LE uint32 words
    std::vector<uint32_t> full_words(n * 5);
    std::vector<TargetEntry> sorted(n);
    for (int i = 0; i < n; i++) {
        const uint8_t* h = targets_flat + i * 20;
        for (int j = 0; j < 5; j++) {
            full_words[i * 5 + j] = (uint32_t)h[j*4]
                                   | ((uint32_t)h[j*4+1] << 8)
                                   | ((uint32_t)h[j*4+2] << 16)
                                   | ((uint32_t)h[j*4+3] << 24);
        }
        sorted[i].h0  = full_words[i * 5];  // first word
        sorted[i].idx = (uint16_t)i;
    }

    // Sort by h0 for binary search
    std::sort(sorted.begin(), sorted.end(),
        [](const TargetEntry& a, const TargetEntry& b) { return a.h0 < b.h0; });

    // Upload to GPU
    cudaMemcpyToSymbol(d_target_full, full_words.data(), n * 5 * sizeof(uint32_t));
    cudaMemcpyToSymbol(d_target_sorted, sorted.data(), n * sizeof(TargetEntry));
    cudaMemcpyToSymbol(d_num_targets, &n, sizeof(int));
}

// Convenience: upload a single target
static void upload_single_target(const uint8_t hash160[20]) {
    uint32_t full_words[5];
    for (int i = 0; i < 5; i++) {
        full_words[i] = (uint32_t)hash160[i*4]
                       | ((uint32_t)hash160[i*4+1] << 8)
                       | ((uint32_t)hash160[i*4+2] << 16)
                       | ((uint32_t)hash160[i*4+3] << 24);
    }
    TargetEntry entry;
    entry.h0  = full_words[0];
    entry.idx = 0;
    int n = 1;

    cudaMemcpyToSymbol(d_target_full, full_words, sizeof(full_words));
    cudaMemcpyToSymbol(d_target_sorted, &entry, sizeof(TargetEntry));
    cudaMemcpyToSymbol(d_num_targets, &n, sizeof(int));
    int zero = 0;
    cudaMemcpyToSymbol(d_use_bloom, &zero, sizeof(int));
}

// =============================================================================
// Bloom filter + Hash table: host-side construction (for large target sets)
// =============================================================================

// Convert hash160 flat array to LE uint32 words (5 per target)
static std::vector<uint32_t> hash160_to_words(const uint8_t* flat, int n) {
    std::vector<uint32_t> words(n * 5);
    for (int i = 0; i < n; i++) {
        const uint8_t* h = flat + i * 20;
        for (int j = 0; j < 5; j++) {
            words[i * 5 + j] = (uint32_t)h[j*4]
                              | ((uint32_t)h[j*4+1] << 8)
                              | ((uint32_t)h[j*4+2] << 16)
                              | ((uint32_t)h[j*4+3] << 24);
        }
    }
    return words;
}

static std::vector<uint32_t> build_bloom_host(const uint32_t* full_words, int n) {
    uint32_t m_bits = (uint32_t)n * BLOOM_BITS_PER_ELEM;
    uint32_t m_words = (m_bits + 31) / 32;
    m_bits = m_words * 32;  // round up to word boundary
    std::vector<uint32_t> bloom(m_words, 0);

    for (int i = 0; i < n; i++) {
        uint32_t h0 = full_words[i * 5];
        uint32_t h1 = full_words[i * 5 + 1];
        for (int k = 0; k < BLOOM_K; k++) {
            uint32_t bit_idx = (h0 + (uint32_t)k * h1) % m_bits;
            bloom[bit_idx >> 5] |= (1u << (bit_idx & 31u));
        }
    }
    return bloom;
}

static uint32_t next_pow2(uint32_t v) {
    v--;
    v |= v >> 1; v |= v >> 2; v |= v >> 4;
    v |= v >> 8; v |= v >> 16;
    return v + 1;
}

static std::vector<HtEntry> build_hashtable_host(const uint32_t* full_words, int n) {
    uint32_t cap = next_pow2((uint32_t)(n * 2));
    if (cap < 64) cap = 64;
    uint32_t mask = cap - 1;
    std::vector<HtEntry> ht(cap);
    for (uint32_t i = 0; i < cap; i++) {
        ht[i].h0 = 0xFFFFFFFFu;  // empty sentinel
        ht[i].idx = 0;
    }

    for (int i = 0; i < n; i++) {
        uint32_t h0 = full_words[i * 5];
        uint32_t slot = h0 & mask;
        while (ht[slot].h0 != 0xFFFFFFFFu) {
            slot = (slot + 1) & mask;
        }
        ht[slot].h0 = h0;
        ht[slot].idx = (uint32_t)i;
    }
    return ht;
}

// Upload large target set (bloom + hash table) to current GPU
static void upload_targets_large(const uint8_t* targets_flat, int n, GpuWorker& w) {
    std::vector<uint32_t> full_words = hash160_to_words(targets_flat, n);
    std::vector<uint32_t> bloom = build_bloom_host(full_words.data(), n);
    std::vector<HtEntry> ht = build_hashtable_host(full_words.data(), n);

    w.bloom_m_words = (uint32_t)bloom.size();
    w.ht_mask_val = (uint32_t)ht.size() - 1;
    w.use_bloom_mode = true;

    // Allocate + upload bloom filter
    cudaMalloc(&w.d_bloom_large, bloom.size() * sizeof(uint32_t));
    cudaMemcpy(w.d_bloom_large, bloom.data(), bloom.size() * sizeof(uint32_t), cudaMemcpyHostToDevice);

    // Allocate + upload hash table
    cudaMalloc(&w.d_ht_large, ht.size() * sizeof(HtEntry));
    cudaMemcpy(w.d_ht_large, ht.data(), ht.size() * sizeof(HtEntry), cudaMemcpyHostToDevice);

    // Allocate + upload full hash160 words
    cudaMalloc(&w.d_target_full_lg, n * 5 * sizeof(uint32_t));
    cudaMemcpy(w.d_target_full_lg, full_words.data(), n * 5 * sizeof(uint32_t), cudaMemcpyHostToDevice);

    // Set d_num_targets and d_use_bloom
    int one = 1;
    cudaMemcpyToSymbol(d_num_targets, &n, sizeof(int));
    cudaMemcpyToSymbol(d_use_bloom, &one, sizeof(int));
}

// Auto-dispatch: small → binary search, large → bloom+ht
static void upload_targets_auto(const uint8_t* targets_flat, int n, GpuWorker& w) {
    if (n <= LARGE_TARGET_THRESHOLD) {
        upload_targets(targets_flat, n);
        w.use_bloom_mode = false;
    } else {
        upload_targets_large(targets_flat, n, w);
    }
}

// Core search function.
// Targets must already be uploaded via upload_single_target() or upload_targets().
// num_targets_host = number of targets (for shared memory sizing).
static SearchResult run_search(
    const BruteConfig& cfg,
    int total_threads,
    int num_targets_host,
    Point_Affine* d_points,
    const Point_Affine* d_offset_table,
    int* d_found,
    uint256_t* d_result_key,
    int* d_result_glv,
    int* d_result_target_idx,
    // Bloom+HT params (nullptr = binary search mode)
    const uint32_t* d_bloom_arr = nullptr,
    uint32_t bloom_m_words = 0,
    const HtEntry* ht_ptr = nullptr,
    uint32_t ht_mask = 0,
    const uint32_t* target_full_large = nullptr)
{
    SearchResult result;
    result.found = false;
    memset(&result.key, 0, sizeof(uint256_t));
    result.target_idx = -1;
    result.elapsed = 0.0;
    result.keys_checked = 0;

    cudaMemset(d_found, 0, sizeof(int));
    cudaMemset(d_result_glv, 0, sizeof(int));
    cudaMemset(d_result_target_idx, 0, sizeof(int));

    int d_num_targets_host_local = num_targets_host;

    // Compute base_point = range_start * G  (single-thread kernel)
    Point_Jacobian* d_base_jac;
    cudaMalloc(&d_base_jac, sizeof(Point_Jacobian));
    compute_base_jacobian_kernel<<<1, 1>>>(cfg.range_start, d_base_jac);
    cudaDeviceSynchronize();

    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "CUDA error (base point): %s\n", cudaGetErrorString(err));
        cudaFree(d_base_jac);
        return result;
    }

    Point_Jacobian h_base_jac;
    cudaMemcpy(&h_base_jac, d_base_jac, sizeof(Point_Jacobian), cudaMemcpyDeviceToHost);
    cudaFree(d_base_jac);

    // Fast init: d_points[tid] = affine(base_point + offset[tid])
    init_points_fast_kernel<<<cfg.num_blocks, cfg.block_size>>>(
        h_base_jac, d_offset_table, d_points, total_threads
    );
    cudaDeviceSynchronize();

    err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "CUDA error (fast init): %s\n", cudaGetErrorString(err));
        return result;
    }

    // Range info
    uint256_t range_size = uint256_sub_host(cfg.range_end, cfg.range_start);
    double range_total = (double)range_size.limbs[0] +
                         (double)range_size.limbs[1] * 1.8446744073709552e19 +
                         (double)range_size.limbs[2] * 3.4028236692093846e38 +
                         (double)range_size.limbs[3] * 6.2771017353866808e57;

    auto search_start = std::chrono::high_resolution_clock::now();
    uint64_t total_keys_checked = 0;
    uint64_t total_points_checked = 0;  // EC points (without GLV ×6)
    uint64_t round = 0;
    int h_found = 0;
    uint256_t current_base = cfg.range_start;
    while (!h_found) {
        // Check global stop signal (another GPU may have found the key)
        if (g_found_signal.load(std::memory_order_relaxed)) break;

        if (uint256_gt_host(current_base, cfg.range_end)) {
            printf("\n  Range exhausted. Key not found.\n");
            break;
        }

        // Determine rounds: don't overshoot range_end
        int rounds_this_launch = ROUNDS_PER_LAUNCH;
        uint256_t remaining = uint256_sub_host(cfg.range_end, current_base);
        if (remaining.limbs[1] == 0 && remaining.limbs[2] == 0 && remaining.limbs[3] == 0) {
            uint64_t rem64 = remaining.limbs[0];
            uint64_t needed = (rem64 + (uint64_t)total_threads - 1) / (uint64_t)total_threads;
            if (needed < (uint64_t)ROUNDS_PER_LAUNCH)
                rounds_this_launch = (int)needed;
            if (rounds_this_launch < 1)
                rounds_this_launch = 1;
        }

        // Dynamic shared memory size depends on mode
        size_t smem_bytes;
        if (ht_ptr != nullptr) {
            // Large mode: bloom filter in shared memory
            smem_bytes = bloom_m_words * sizeof(uint32_t);
        } else {
            // Small mode: TargetEntry array in shared memory
            smem_bytes = d_num_targets_host_local * sizeof(TargetEntry);
        }
        brute_search_kernel<<<cfg.num_blocks, cfg.block_size, smem_bytes>>>(
            d_points,
            total_threads,
            d_found, d_result_key, d_result_glv, d_result_target_idx,
            current_base,
            rounds_this_launch,
            d_bloom_arr, bloom_m_words,
            ht_ptr, ht_mask, target_full_large,
            cfg.use_glv ? 1 : 0
        );
        cudaDeviceSynchronize();

        err = cudaGetLastError();
        if (err != cudaSuccess) {
            fprintf(stderr, "\n  CUDA error: %s\n", cudaGetErrorString(err));
            break;
        }

        cudaMemcpy(&h_found, d_found, sizeof(int), cudaMemcpyDeviceToHost);

        // GLV: 6 effective keys per EC point (3 GLV × 2 y-parity)
        // No GLV: 2 keys per EC point (1 × 2 y-parity)
        int glv_mult = cfg.use_glv ? 6 : 2;
        uint64_t strides_this = (uint64_t)total_threads * rounds_this_launch;
        uint64_t keys_this = strides_this * glv_mult;
        total_keys_checked += keys_this;
        total_points_checked += strides_this;
        round++;
        // Advance by actual strides (not GLV-multiplied count)
        current_base = uint256_add_host(current_base, strides_this);

        // Time limit check
        if (cfg.max_time > 0) {
            auto now = std::chrono::high_resolution_clock::now();
            double elapsed = std::chrono::duration<double>(now - search_start).count();
            if (elapsed >= cfg.max_time) {
                printf("\n  Time limit reached (%ds). Moving on.\n", cfg.max_time);
                break;
            }
        }

        // Progress every 4 rounds (each round now does ROUNDS_PER_LAUNCH keys/thread)
        if (round % 4 == 0) {
            auto now = std::chrono::high_resolution_clock::now();
            double elapsed = std::chrono::duration<double>(now - search_start).count();
            double mhs = total_keys_checked / elapsed / 1e6;
            double mps = total_points_checked / elapsed / 1e6;
            // eMK/s: effective keys = EC points × useful checks (2 = both parities)
            double emks = mps * 2.0;
            double progress = (total_points_checked / range_total) * 100.0;
            if (progress > 100.0) progress = 100.0;
            double points_ps = total_points_checked / elapsed;
            double eta = (range_total - total_points_checked) / points_ps;

            printf("\r  Round: %-8lu | %.0f MH/s | %.0f MP/s | %.0f eMK/s | "
                   "Progress: %.4f%% | ETA: %s     ",
                   (unsigned long)round,
                   mhs, mps, emks,
                   progress,
                   format_time(eta));
            fflush(stdout);
        }
    }

    auto end = std::chrono::high_resolution_clock::now();
    result.elapsed = std::chrono::duration<double>(end - search_start).count();
    result.keys_checked = total_keys_checked;

    if (h_found) {
        result.found = true;
        g_found_signal.store(1, std::memory_order_relaxed);
        cudaMemcpy(&result.key, d_result_key, sizeof(uint256_t), cudaMemcpyDeviceToHost);
        cudaMemcpy(&result.target_idx, d_result_target_idx, sizeof(int), cudaMemcpyDeviceToHost);
        int h_glv = 0;
        cudaMemcpy(&h_glv, d_result_glv, sizeof(int), cudaMemcpyDeviceToHost);

        // secp256k1 order n (for negation: n - k)
        static const uint256_t secp256k1_n = {
            0xBFD25E8CD0364141ULL, 0xBAAEDCE6AF48A03BULL,
            0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL
        };

        // Apply GLV fixup: h_glv 0-2 = normal/lambda/lambda2, 3-5 = negated versions
        int glv_type = h_glv % 3;   // 0=normal, 1=lambda, 2=lambda2
        bool negated = (h_glv >= 3); // opposite y-parity → key = n - (actual)

        if (glv_type == 1) {
            // GLV match: key = lambda * k mod n
            uint256_t* d_glv_out;
            cudaMalloc(&d_glv_out, sizeof(uint256_t));
            glv_fixup_kernel<<<1, 1>>>(result.key, d_glv_out);
            cudaDeviceSynchronize();
            cudaMemcpy(&result.key, d_glv_out, sizeof(uint256_t), cudaMemcpyDeviceToHost);
            cudaFree(d_glv_out);
        } else if (glv_type == 2) {
            // GLV2 match: key = lambda^2 * k mod n
            uint256_t* d_glv_out;
            cudaMalloc(&d_glv_out, sizeof(uint256_t));
            glv2_fixup_kernel<<<1, 1>>>(result.key, d_glv_out);
            cudaDeviceSynchronize();
            cudaMemcpy(&result.key, d_glv_out, sizeof(uint256_t), cudaMemcpyDeviceToHost);
            cudaFree(d_glv_out);
        }

        if (negated) {
            // Opposite y-parity: actual key = n - key
            result.key = uint256_sub_host(secp256k1_n, result.key);
        }
    }

    return result;
}

// Convenience: search for a single target address
static SearchResult search_single_address(
    const uint8_t target_hash160[20],
    const BruteConfig& cfg,
    int total_threads,
    Point_Affine* d_points,
    const Point_Affine* d_offset_table,
    int* d_found,
    uint256_t* d_result_key,
    int* d_result_glv,
    int* d_result_target_idx)
{
    upload_single_target(target_hash160);
    return run_search(cfg, total_threads, 1,
                      d_points, d_offset_table,
                      d_found, d_result_key, d_result_glv, d_result_target_idx);
}

// =============================================================================
// Main
// =============================================================================

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printf("Usage: %s <config.txt>\n", argv[0]);
        return 1;
    }

    BruteConfig cfg;
    if (!parse_config(argv[1], cfg)) return 1;

    // Resolve MODE=auto → deduce from config fields
    if (cfg.mode == MODE_AUTO) {
        if (!cfg.puzzle_file.empty())
            cfg.mode = MODE_MULTI;
        else if (!cfg.target_address.empty())
            cfg.mode = MODE_SINGLE;
        else {
            fprintf(stderr, "Error: ADDRESS or PUZZLE_FILE not specified in config\n");
            return 1;
        }
    }

    // Validate required fields for the chosen mode
    if (cfg.mode == MODE_SINGLE && cfg.target_address.empty()) {
        fprintf(stderr, "Error: MODE=single requires ADDRESS\n");
        return 1;
    }
    if (cfg.mode == MODE_MULTI && cfg.puzzle_file.empty()) {
        fprintf(stderr, "Error: MODE=multi requires PUZZLE_FILE\n");
        return 1;
    }

    bool batch_mode = (cfg.mode == MODE_MULTI);

    // --- Banner ---
    char hex_buf[128];

    // Detect GPUs for banner
    int device_count = 0;
    cudaGetDeviceCount(&device_count);
    if (device_count == 0) {
        fprintf(stderr, "Error: no CUDA devices found\n");
        return 1;
    }

    // ANSI color codes
    #define C_CYAN   "\033[38;5;51m"
    #define C_GOLD   "\033[38;5;220m"
    #define C_WHITE  "\033[38;5;255m"
    #define C_DIM    "\033[38;5;243m"
    #define C_GREEN  "\033[38;5;46m"
    #define C_RESET  "\033[0m"

    printf("\033[2J\033[H");  // clear screen
    printf(C_DIM);
    printf("  *    .        .    *   .       .         *       .    .       *    .        .    *   .       .    . *\n");
    printf(C_CYAN);
    printf("  ▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄\n");
    printf("  █                                                                                                           █\n");
    printf("  █" C_GOLD "    ███████  ███████  ██     ██ ██████████ ████████ █████████ ██       ██    ██                            " C_CYAN "█\n");
    printf("  █" C_GOLD "    ██    ██ ██    ██ ██     ██     ██     ██       ██        ██        ██  ██                             " C_CYAN "█\n");
    printf("  █" C_GOLD "    ███████  ███████  ██     ██     ██     ██████   ██████    ██         ████   " C_WHITE "      secp256k1        " C_CYAN "    █\n");
    printf("  █" C_GOLD "    ██    ██ ██    ██ ██     ██     ██     ██       ██        ██          ██    " C_WHITE "      Scanner          " C_CYAN "    █\n");
    printf("  █" C_GOLD "    ███████  ██    ██  ███████      ██     ████████ ██        ████████    ██    " C_WHITE "      v 2.3            " C_CYAN "    █\n");
    printf("  █                                                                                                           █\n");
    printf("  ▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀\n");
    printf(C_DIM);
    printf("  *    .        .    *   .       .         *       .    .       *    .        .    *   .       .    . *\n");
    printf(C_RESET "\n");

    // GPU info
    int num_gpus_active = (cfg.num_gpus > 0) ? ((cfg.num_gpus < device_count) ? cfg.num_gpus : device_count) : device_count;
    printf(C_CYAN "  ═══════════════════════════════════════════════════\n" C_RESET);
    for (int g = 0; g < num_gpus_active; g++) {
        cudaDeviceProp prop;
        cudaGetDeviceProperties(&prop, g);
        printf(C_GREEN "  GPU %d: " C_WHITE "%s " C_DIM "(%d SMs)\n" C_RESET, g, prop.name, prop.multiProcessorCount);
    }
    printf(C_CYAN "  ═══════════════════════════════════════════════════\n" C_RESET);

    if (batch_mode) {
        printf("  Mode:    " C_GOLD "MULTI-TARGET" C_RESET " (%s)\n", cfg.puzzle_file.c_str());
        if (cfg.max_time > 0)
            printf("  Timeout: %d seconds\n", cfg.max_time);
        else
            printf("  Timeout: unlimited\n");
    } else {
        if (!base58check_to_hash160(cfg.target_address, cfg.target_hash160)) {
            fprintf(stderr, "Error: invalid Bitcoin address '%s'\n", cfg.target_address.c_str());
            return 1;
        }
        printf("  Target:  " C_GOLD "%s" C_RESET "\n", cfg.target_address.c_str());
        printf("  Hash160: " C_DIM);
        for (int i = 0; i < 20; i++) printf("%02x", cfg.target_hash160[i]);
        printf(C_RESET "\n");
    }
    sprint_uint256_hex(hex_buf, cfg.range_start);
    printf("  Start:   " C_WHITE "0x%s" C_RESET "\n", hex_buf);
    sprint_uint256_hex(hex_buf, cfg.range_end);
    printf("  End:     " C_WHITE "0x%s" C_RESET "\n", hex_buf);

    // Compute range bits
    uint256_t range_size = uint256_sub_host(cfg.range_end, cfg.range_start);
    double range_total = (double)range_size.limbs[0] +
                         (double)range_size.limbs[1] * 1.8446744073709552e19 +
                         (double)range_size.limbs[2] * 3.4028236692093846e38 +
                         (double)range_size.limbs[3] * 6.2771017353866808e57;
    int range_bits = (range_total > 0) ? (int)(log2(range_total) + 0.5) : 0;
    printf("  Range:   " C_GOLD "%d bits" C_RESET " (%.2e keys)\n", range_bits, range_total);
    printf("  GLV:     " C_GOLD "%s" C_RESET " (%s checks/point)\n",
           cfg.use_glv ? "ON" : "OFF", cfg.use_glv ? "6" : "2");
    printf(C_CYAN "  ═══════════════════════════════════════════════════\n" C_RESET "\n");

    int total_threads = cfg.block_size * cfg.num_blocks;
    printf("[GPU]  Grid: %d blocks x %d threads = %d threads total\n",
           cfg.num_blocks, cfg.block_size, total_threads);
    printf("[GPU]  Active GPUs: %d\n\n", num_gpus_active);

    // =========================================================================
    // Compute stride table on GPU 0 (shared by all GPUs)
    // =========================================================================
    cudaSetDevice(0);

    // Prefer L1 cache for the main search kernel
    cudaFuncSetCacheConfig(brute_search_kernel, cudaFuncCachePreferL1);

    printf("[INIT] Computing stride point (%d * G)...\n", total_threads);
    Point_Affine* d_stride_tmp;
    cudaMalloc(&d_stride_tmp, sizeof(Point_Affine));
    compute_point_kernel<<<1, 1>>>((uint64_t)total_threads, 0ULL, d_stride_tmp);
    cudaDeviceSynchronize();

    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "CUDA error (stride): %s\n", cudaGetErrorString(err));
        return 1;
    }

    Point_Affine h_stride;
    cudaMemcpy(&h_stride, d_stride_tmp, sizeof(Point_Affine), cudaMemcpyDeviceToHost);
    cudaFree(d_stride_tmp);

    printf("[INIT] Computing stride table (%d entries)...\n", ROUNDS_PER_LAUNCH);
    Point_Affine* d_stride_table_tmp;
    cudaMalloc(&d_stride_table_tmp, ROUNDS_PER_LAUNCH * sizeof(Point_Affine));
    compute_stride_table_kernel<<<1, 1>>>(h_stride, d_stride_table_tmp, ROUNDS_PER_LAUNCH);
    cudaDeviceSynchronize();
    err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "CUDA error (stride table): %s\n", cudaGetErrorString(err));
        return 1;
    }
    Point_Affine h_stride_table[ROUNDS_PER_LAUNCH];
    cudaMemcpy(h_stride_table, d_stride_table_tmp, ROUNDS_PER_LAUNCH * sizeof(Point_Affine), cudaMemcpyDeviceToHost);
    cudaFree(d_stride_table_tmp);

    // Upload stride table to GPU 0 constant memory
    cudaMemcpyToSymbol(d_stride_table, h_stride_table, ROUNDS_PER_LAUNCH * sizeof(Point_Affine));
    printf("[INIT] Stride table ready.\n");

    // =========================================================================
    // Per-GPU initialization helper (called per GPU)
    // =========================================================================
    auto init_gpu = [&](int gpu_id, GpuWorker& w) -> bool {
        cudaSetDevice(gpu_id);
        cudaFuncSetCacheConfig(brute_search_kernel, cudaFuncCachePreferL1);

        cudaMalloc(&w.d_points, (size_t)total_threads * sizeof(Point_Affine));
        cudaMalloc(&w.d_found, sizeof(int));
        cudaMalloc(&w.d_result_key, sizeof(uint256_t));
        cudaMalloc(&w.d_result_glv, sizeof(int));
        cudaMalloc(&w.d_result_target_idx, sizeof(int));

        // Upload stride table to this GPU's constant memory
        if (gpu_id != 0) {
            cudaMemcpyToSymbol(d_stride_table, h_stride_table, ROUNDS_PER_LAUNCH * sizeof(Point_Affine));
        }

        // Precompute offset table on this GPU
        cudaMalloc(&w.d_offset_table, (size_t)total_threads * sizeof(Point_Affine));
        precompute_offset_table<<<cfg.num_blocks, cfg.block_size>>>(w.d_offset_table, total_threads);
        cudaDeviceSynchronize();

        cudaError_t e = cudaGetLastError();
        if (e != cudaSuccess) {
            fprintf(stderr, "CUDA error (GPU %d offset table): %s\n", gpu_id, cudaGetErrorString(e));
            return false;
        }
        return true;
    };

    auto cleanup_gpu = [](GpuWorker& w) {
        cudaSetDevice(w.gpu_id);
        cudaFree(w.d_points);
        cudaFree(w.d_offset_table);
        cudaFree(w.d_found);
        cudaFree(w.d_result_key);
        cudaFree(w.d_result_glv);
        cudaFree(w.d_result_target_idx);
        if (w.d_bloom_large) cudaFree(w.d_bloom_large);
        if (w.d_ht_large) cudaFree(w.d_ht_large);
        if (w.d_target_full_lg) cudaFree(w.d_target_full_lg);
    };

    // =========================================================================
    // Initialize all GPUs
    // =========================================================================
    printf("[INIT] Precomputing offset tables (%d entries per GPU)...\n", total_threads);
    auto offset_start = std::chrono::high_resolution_clock::now();

    std::vector<GpuWorker> workers(num_gpus_active);
    for (int g = 0; g < num_gpus_active; g++) {
        workers[g].gpu_id = g;
        workers[g].h_stride_table = h_stride_table;
        if (!init_gpu(g, workers[g])) {
            for (int j = 0; j < g; j++) cleanup_gpu(workers[j]);
            return 1;
        }
    }

    auto offset_end = std::chrono::high_resolution_clock::now();
    double offset_time = std::chrono::duration<double>(offset_end - offset_start).count();
    printf("[INIT] All GPUs ready (%.3fs, %.1f MB per GPU).\n\n",
           offset_time, (double)total_threads * sizeof(Point_Affine) / (1024.0 * 1024.0));

    // =========================================================================
    // Keyspace partitioning helper
    // =========================================================================
    auto partition_range = [&](const uint256_t& start, const uint256_t& end, int n_gpus,
                               std::vector<uint256_t>& starts, std::vector<uint256_t>& ends) {
        starts.resize(n_gpus);
        ends.resize(n_gpus);
        uint256_t range = uint256_sub_host(end, start);

        // Divide range by n_gpus (64-bit path for small ranges, general for large)
        uint256_t chunk;
        if (range.limbs[1] == 0 && range.limbs[2] == 0 && range.limbs[3] == 0) {
            uint64_t r64 = range.limbs[0];
            uint64_t c64 = r64 / (uint64_t)n_gpus;
            chunk = {c64, 0, 0, 0};
        } else {
            // Simple shift-based division for power-of-2 GPU counts,
            // or approximate for others: chunk = range / n_gpus
            // Use double approximation (good enough for partitioning)
            double range_d = (double)range.limbs[0] +
                             (double)range.limbs[1] * 1.8446744073709552e19 +
                             (double)range.limbs[2] * 3.4028236692093846e38 +
                             (double)range.limbs[3] * 6.2771017353866808e57;
            double chunk_d = range_d / n_gpus;
            // Convert back to uint256 (approximate, but fine for partitioning)
            chunk = {0, 0, 0, 0};
            if (chunk_d < 1.8446744073709552e19) {
                chunk.limbs[0] = (uint64_t)chunk_d;
            } else if (chunk_d < 3.4028236692093846e38) {
                chunk.limbs[1] = (uint64_t)(chunk_d / 1.8446744073709552e19);
                chunk.limbs[0] = (uint64_t)(chunk_d - (double)chunk.limbs[1] * 1.8446744073709552e19);
            } else {
                chunk.limbs[2] = (uint64_t)(chunk_d / 3.4028236692093846e38);
                double rem = chunk_d - (double)chunk.limbs[2] * 3.4028236692093846e38;
                chunk.limbs[1] = (uint64_t)(rem / 1.8446744073709552e19);
                chunk.limbs[0] = (uint64_t)(rem - (double)chunk.limbs[1] * 1.8446744073709552e19);
            }
        }

        uint256_t cursor = start;
        for (int i = 0; i < n_gpus; i++) {
            starts[i] = cursor;
            if (i == n_gpus - 1) {
                ends[i] = end;  // last GPU gets remainder
            } else {
                // ends[i] = cursor + chunk - 1, then cursor = cursor + chunk
                uint256_t next = cursor;
                // Add chunk to cursor
                uint64_t carry = 0;
                for (int j = 0; j < 4; j++) {
                    uint64_t sum = next.limbs[j] + chunk.limbs[j] + carry;
                    carry = (sum < next.limbs[j] || (carry && sum == next.limbs[j])) ? 1 : 0;
                    next.limbs[j] = sum;
                }
                ends[i] = uint256_sub_host(next, {1, 0, 0, 0});
                cursor = next;
            }
        }
    };

    // =========================================================================
    // Multi-GPU search wrapper
    // =========================================================================
    auto multi_gpu_search = [&](const uint8_t target_hash160[20], const BruteConfig& base_cfg) -> SearchResult {
        g_found_signal.store(0, std::memory_order_relaxed);

        // Partition keyspace
        std::vector<uint256_t> starts, ends;
        partition_range(base_cfg.range_start, base_cfg.range_end, num_gpus_active, starts, ends);

        // Set up workers
        for (int g = 0; g < num_gpus_active; g++) {
            workers[g].cfg = base_cfg;
            workers[g].cfg.range_start = starts[g];
            workers[g].cfg.range_end = ends[g];
            memcpy(workers[g].target_hash160, target_hash160, 20);
        }

        if (num_gpus_active > 1) {
            for (int g = 0; g < num_gpus_active; g++) {
                char hex1[128], hex2[128];
                sprint_uint256_hex(hex1, starts[g]);
                sprint_uint256_hex(hex2, ends[g]);
                printf("  GPU %d: 0x%s .. 0x%s\n", g, hex1, hex2);
            }
        }

        // Launch threads
        std::vector<pthread_t> threads(num_gpus_active);
        for (int g = 0; g < num_gpus_active; g++) {
            pthread_create(&threads[g], nullptr,
                [](void* arg) -> void* {
                    GpuWorker* w = (GpuWorker*)arg;
                    cudaSetDevice(w->gpu_id);
                    w->result = search_single_address(
                        w->target_hash160, w->cfg,
                        w->cfg.block_size * w->cfg.num_blocks,
                        w->d_points, w->d_offset_table,
                        w->d_found, w->d_result_key, w->d_result_glv,
                        w->d_result_target_idx
                    );
                    return nullptr;
                }, &workers[g]);
        }

        // Wait for all threads
        for (int g = 0; g < num_gpus_active; g++) {
            pthread_join(threads[g], nullptr);
        }

        // Collect results
        SearchResult best;
        best.found = false;
        best.keys_checked = 0;
        best.elapsed = 0;
        best.target_idx = -1;
        memset(&best.key, 0, sizeof(uint256_t));

        for (int g = 0; g < num_gpus_active; g++) {
            best.keys_checked += workers[g].result.keys_checked;
            if (workers[g].result.elapsed > best.elapsed)
                best.elapsed = workers[g].result.elapsed;
            if (workers[g].result.found) {
                best.found = true;
                best.key = workers[g].result.key;
                best.target_idx = workers[g].result.target_idx;
            }
        }
        return best;
    };

    // =========================================================================
    // BATCH MODE — multi-target: load ALL addresses, search range ONCE
    // =========================================================================
    if (batch_mode) {
        std::vector<CsvEntry> entries = read_csv_entries(cfg.puzzle_file);

        // Decode all valid addresses into hash160 array
        std::vector<uint8_t> all_hash160;    // flat: 20 bytes per target
        std::vector<size_t> target_to_entry;  // target idx → entries[] idx
        std::vector<std::string> results(entries.size());

        for (size_t i = 0; i < entries.size(); i++) {
            if (!entries[i].is_address) continue;
            uint8_t h160[20];
            if (!base58check_to_hash160(entries[i].address, h160)) {
                fprintf(stderr, "  WARNING: invalid address '%s', skipping.\n",
                        entries[i].address.c_str());
                results[i] = "INVALID";
                continue;
            }
            all_hash160.insert(all_hash160.end(), h160, h160 + 20);
            target_to_entry.push_back(i);
        }

        int num_targets = (int)target_to_entry.size();
        if (num_targets == 0) {
            fprintf(stderr, "Error: no valid addresses found in '%s'\n", cfg.puzzle_file.c_str());
            for (int g = 0; g < num_gpus_active; g++) cleanup_gpu(workers[g]);
            return 1;
        }
        if (num_targets > BLOOM_MAX_TARGETS) {
            fprintf(stderr, "Warning: %d targets exceeds BLOOM_MAX_TARGETS (%d), using first %d\n",
                    num_targets, BLOOM_MAX_TARGETS, BLOOM_MAX_TARGETS);
            num_targets = BLOOM_MAX_TARGETS;
        }

        const char* search_method = (num_targets > LARGE_TARGET_THRESHOLD)
                                     ? "BLOOM+HASHTABLE" : "BINARY SEARCH";
        printf("[BATCH] %d target addresses loaded from %s\n", num_targets, cfg.puzzle_file.c_str());
        printf("[BATCH] Search method: %s\n", search_method);
        printf("[BATCH] Multi-target: searching ALL %d addresses simultaneously\n\n", num_targets);

        auto batch_start = std::chrono::high_resolution_clock::now();

        // Upload all targets to all GPUs (auto-selects binary search or bloom+ht)
        for (int g = 0; g < num_gpus_active; g++) {
            cudaSetDevice(g);
            upload_targets_auto(all_hash160.data(), num_targets, workers[g]);
        }

        // Partition keyspace and launch
        g_found_signal.store(0, std::memory_order_relaxed);
        std::vector<uint256_t> starts, ends;
        partition_range(cfg.range_start, cfg.range_end, num_gpus_active, starts, ends);

        for (int g = 0; g < num_gpus_active; g++) {
            workers[g].cfg = cfg;
            workers[g].cfg.range_start = starts[g];
            workers[g].cfg.range_end = ends[g];
        }

        if (num_gpus_active > 1) {
            for (int g = 0; g < num_gpus_active; g++) {
                char hex1[128], hex2[128];
                sprint_uint256_hex(hex1, starts[g]);
                sprint_uint256_hex(hex2, ends[g]);
                printf("  GPU %d: 0x%s .. 0x%s\n", g, hex1, hex2);
            }
        }

        // Launch worker threads
        struct BatchWorkerArg { GpuWorker* w; int nt; };
        std::vector<pthread_t> threads(num_gpus_active);
        std::vector<BatchWorkerArg*> args(num_gpus_active);

        for (int g = 0; g < num_gpus_active; g++) {
            args[g] = new BatchWorkerArg{&workers[g], num_targets};
            pthread_create(&threads[g], nullptr,
                [](void* arg) -> void* {
                    auto* a = (BatchWorkerArg*)arg;
                    GpuWorker* w = a->w;
                    int nt = a->nt;
                    delete a;
                    cudaSetDevice(w->gpu_id);
                    w->result = run_search(
                        w->cfg,
                        w->cfg.block_size * w->cfg.num_blocks,
                        nt,
                        w->d_points, w->d_offset_table,
                        w->d_found, w->d_result_key, w->d_result_glv,
                        w->d_result_target_idx,
                        w->d_bloom_large, w->bloom_m_words,
                        w->d_ht_large, w->ht_mask_val,
                        w->d_target_full_lg
                    );
                    return nullptr;
                }, args[g]);
        }

        for (int g = 0; g < num_gpus_active; g++)
            pthread_join(threads[g], nullptr);

        // Collect results
        SearchResult best;
        best.found = false;
        best.keys_checked = 0;
        best.elapsed = 0;
        best.target_idx = -1;
        memset(&best.key, 0, sizeof(uint256_t));

        for (int g = 0; g < num_gpus_active; g++) {
            best.keys_checked += workers[g].result.keys_checked;
            if (workers[g].result.elapsed > best.elapsed)
                best.elapsed = workers[g].result.elapsed;
            if (workers[g].result.found) {
                best.found = true;
                best.key = workers[g].result.key;
                best.target_idx = workers[g].result.target_idx;
            }
        }

        auto batch_end = std::chrono::high_resolution_clock::now();
        double batch_time = std::chrono::duration<double>(batch_end - batch_start).count();

        int found_count = 0;
        if (best.found && best.target_idx >= 0 && best.target_idx < num_targets) {
            size_t entry_idx = target_to_entry[best.target_idx];
            char key_hex[128];
            sprint_uint256_hex(key_hex, best.key);
            found_count = 1;
            results[entry_idx] = std::string("0x") + key_hex;

            // Print below progress line (newline clears \r line)
            printf("\n\n");
            printf("  *** FOUND! ***\n");
            printf("  Address:     %s\n", entries[entry_idx].address.c_str());
            printf("  Private Key: 0x%s\n", key_hex);
            printf("  Time: %.2fs | Keys checked: %s\n",
                   best.elapsed, format_number(best.keys_checked));
            fflush(stdout);

            // Save to found.txt (append mode)
            FILE* fp = fopen("found.txt", "a");
            if (fp) {
                time_t now = time(NULL);
                struct tm *t = localtime(&now);
                char timebuf[64];
                strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", t);
                fprintf(fp, "[%s]\n", timebuf);
                fprintf(fp, "Address:     %s\n", entries[entry_idx].address.c_str());
                fprintf(fp, "Private Key: 0x%s\n", key_hex);
                fprintf(fp, "Time: %.2fs | Keys checked: %s\n\n",
                        best.elapsed, format_number(best.keys_checked));
                fclose(fp);
                printf("  Saved to found.txt\n");
            }
        } else {
            printf("\n  No match found in range.\n");
            printf("  Time: %.2fs | Keys checked: %s\n",
                   best.elapsed, format_number(best.keys_checked));
        }

        // Mark remaining as NOT_FOUND
        for (int t = 0; t < num_targets; t++) {
            size_t ei = target_to_entry[t];
            if (results[ei].empty()) results[ei] = "NOT_FOUND";
        }

        // Save CSV
        FILE* out_fp = fopen(cfg.puzzle_file.c_str(), "w");
        if (out_fp) {
            for (size_t j = 0; j < entries.size(); j++) {
                if (entries[j].is_address)
                    fprintf(out_fp, "%s,%s\n", entries[j].address.c_str(), results[j].c_str());
                else
                    fprintf(out_fp, "%s\n", entries[j].original_line.c_str());
            }
            fclose(out_fp);
        }

        printf("\n========================================================================\n");
        printf("  BATCH COMPLETE\n");
        printf("========================================================================\n");
        printf("  Targets loaded:    %d\n", num_targets);
        printf("  Keys found:        %d\n", found_count);
        printf("  Total time:        %s\n", format_time(batch_time));
        if (batch_time > 0)
            printf("  Avg speed:         %s keys/s\n", format_number((uint64_t)(best.keys_checked / batch_time)));
        printf("  Results saved to:  %s\n", cfg.puzzle_file.c_str());
        printf("========================================================================\n");
    }
    // =========================================================================
    // SINGLE ADDRESS MODE
    // =========================================================================
    else {
        printf("[SEARCH] Starting brute force...\n\n");

        SearchResult res = multi_gpu_search(cfg.target_hash160, cfg);

        if (res.found) {
            double kps = res.keys_checked / res.elapsed;
            char key_hex[128];
            sprint_uint256_hex(key_hex, res.key);

            // Print below progress line (newline clears \r line)
            printf("\n\n");
            printf("****************************************************************\n");
            printf("*                      KEY FOUND!                              *\n");
            printf("****************************************************************\n");
            printf("  Private Key:  0x%s\n", key_hex);
            printf("  Address:      %s\n", cfg.target_address.c_str());
            printf("  Time:         %s\n", format_time(res.elapsed));
            printf("  Keys checked: %s\n", format_number(res.keys_checked));
            printf("  Avg speed:    %s keys/s\n", format_number((uint64_t)kps));
            printf("****************************************************************\n");
            fflush(stdout);

            // Save to found.txt (append mode)
            FILE* fp = fopen("found.txt", "a");
            if (fp) {
                time_t now = time(NULL);
                struct tm *t = localtime(&now);
                char timebuf[64];
                strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", t);
                fprintf(fp, "[%s]\n", timebuf);
                fprintf(fp, "Address:     %s\n", cfg.target_address.c_str());
                fprintf(fp, "Private Key: 0x%s\n", key_hex);
                fprintf(fp, "Time: %.3f seconds | Keys checked: %s | Speed: %s keys/s\n\n",
                        res.elapsed, format_number(res.keys_checked), format_number((uint64_t)kps));
                fclose(fp);
                printf("\n  Result saved to found.txt\n");
            }
        }
    }

    // Cleanup all GPUs
    for (int g = 0; g < num_gpus_active; g++) cleanup_gpu(workers[g]);

    return 0;
}
