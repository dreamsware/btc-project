#pragma once

#include <cuda_runtime.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// SHA-256 for a 33-byte compressed public key (single-block, optimized)
// - 16-word circular buffer instead of W[64] (saves 192 bytes local mem)
// - PTX funnel-shift for 32-bit rotations
// - Constants inlined into compression rounds
// ---------------------------------------------------------------------------

// PTX-optimized 32-bit right rotate
__device__ __forceinline__ uint32_t rotr(uint32_t x, uint32_t n)
{
    uint32_t result;
    asm("shf.r.clamp.b32 %0, %1, %1, %2;" : "=r"(result) : "r"(x), "r"(n));
    return result;
}

__device__ __forceinline__ uint32_t Ch(uint32_t e, uint32_t f, uint32_t g)
{
    return (e & f) ^ (~e & g);
}

__device__ __forceinline__ uint32_t Maj(uint32_t a, uint32_t b, uint32_t c)
{
    return (a & b) ^ (a & c) ^ (b & c);
}

__device__ __forceinline__ uint32_t Sigma0(uint32_t a)
{
    return rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
}

__device__ __forceinline__ uint32_t Sigma1(uint32_t e)
{
    return rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
}

__device__ __forceinline__ uint32_t sigma0(uint32_t x)
{
    return rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
}

__device__ __forceinline__ uint32_t sigma1(uint32_t x)
{
    return rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10);
}

// One SHA-256 compression round with inlined constant
#define SHA256_ROUND(a,b,c,d,e,f,g,h, Ki, Wi) \
    do { \
        uint32_t T1 = (h) + Sigma1(e) + Ch(e,f,g) + (Ki) + (Wi); \
        uint32_t T2 = Sigma0(a) + Maj(a,b,c); \
        (h) = (g); (g) = (f); (f) = (e); (e) = (d) + T1; \
        (d) = (c); (c) = (b); (b) = (a); (a) = T1 + T2; \
    } while(0)

// Message schedule update for circular buffer
#define SHA256_SCHED(W, i) \
    (W[(i)&15] = sigma1(W[((i)-2)&15]) + W[((i)-7)&15] + sigma0(W[((i)-15)&15]) + W[((i)-16)&15])

