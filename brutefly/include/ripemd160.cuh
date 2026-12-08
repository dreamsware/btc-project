#pragma once

#include <cuda_runtime.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// RIPEMD-160  --  CUDA device implementation optimised for 32-byte input
// (i.e. hashing a SHA-256 digest to produce a Bitcoin HASH160).
//
// Reference: "RIPEMD-160: A Strengthened Version of RIPEMD"
//            Hans Dobbertin, Antoon Bosselaers, Bart Preneel, 1996.
// ---------------------------------------------------------------------------

// ---- round boolean functions f1 .. f5 ------------------------------------

__device__ __forceinline__ uint32_t rmd_f1(uint32_t x, uint32_t y, uint32_t z)
{
    return x ^ y ^ z;
}

__device__ __forceinline__ uint32_t rmd_f2(uint32_t x, uint32_t y, uint32_t z)
{
    return (x & y) | (~x & z);
}

__device__ __forceinline__ uint32_t rmd_f3(uint32_t x, uint32_t y, uint32_t z)
{
    return (x | ~y) ^ z;
}

__device__ __forceinline__ uint32_t rmd_f4(uint32_t x, uint32_t y, uint32_t z)
{
    return (x & z) | (y & ~z);
}

__device__ __forceinline__ uint32_t rmd_f5(uint32_t x, uint32_t y, uint32_t z)
{
    return x ^ (y | ~z);
}

// ---- 32-bit left rotate ---------------------------------------------------

__device__ __forceinline__ uint32_t rmd_rol(uint32_t v, uint32_t n)
{
    uint32_t result;
    asm("shf.l.clamp.b32 %0, %1, %1, %2;" : "=r"(result) : "r"(v), "r"(n));
    return result;
}

