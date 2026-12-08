#pragma once
#include <cuda_runtime.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// RIPEMD-160 CUDA device implementation for 32-byte input
// ---------------------------------------------------------------------------

__device__ __forceinline__ uint32_t rmd_f1(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }
__device__ __forceinline__ uint32_t rmd_f2(uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); }
__device__ __forceinline__ uint32_t rmd_f3(uint32_t x, uint32_t y, uint32_t z) { return (x | ~y) ^ z; }
__device__ __forceinline__ uint32_t rmd_f4(uint32_t x, uint32_t y, uint32_t z) { return (x & z) | (y & ~z); }
__device__ __forceinline__ uint32_t rmd_f5(uint32_t x, uint32_t y, uint32_t z) { return x ^ (y | ~z); }

__device__ __forceinline__ uint32_t rmd_rol(uint32_t v, uint32_t n) {
    return (v << n) | (v >> (32u - n));
}

__device__ __forceinline__ void ripemd160_32(const uint8_t input[32], uint8_t output[20]) {
    uint32_t W[16];

    #pragma unroll
    for (int i = 0; i < 8; i++) {
        W[i] = (uint32_t)input[i*4]
             | ((uint32_t)input[i*4+1] << 8)
             | ((uint32_t)input[i*4+2] << 16)
             | ((uint32_t)input[i*4+3] << 24);
    }
    W[8] = 0x00000080u;
    W[9] = 0; W[10] = 0; W[11] = 0; W[12] = 0; W[13] = 0;
    W[14] = 256u; W[15] = 0u;

    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu;
    uint32_t h3 = 0x10325476u, h4 = 0xC3D2E1F0u;

    uint32_t al = h0, bl = h1, cl = h2, dl = h3, el = h4;
    uint32_t ar = h0, br = h1, cr = h2, dr = h3, er = h4;
    uint32_t T;

    // Left round 0..15: f1, K = 0x00000000
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 0] + 0x00000000u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 1] + 0x00000000u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 2] + 0x00000000u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 3] + 0x00000000u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 4] + 0x00000000u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 5] + 0x00000000u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 6] + 0x00000000u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 7] + 0x00000000u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 8] + 0x00000000u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[ 9] + 0x00000000u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[10] + 0x00000000u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[11] + 0x00000000u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[12] + 0x00000000u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[13] + 0x00000000u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[14] + 0x00000000u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f1(bl,cl,dl) + W[15] + 0x00000000u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;

    // Left round 16..31: f2, K = 0x5A827999
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 7] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 4] + 0x5A827999u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[13] + 0x5A827999u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 1] + 0x5A827999u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[10] + 0x5A827999u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 6] + 0x5A827999u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[15] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 3] + 0x5A827999u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[12] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 0] + 0x5A827999u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 9] + 0x5A827999u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 5] + 0x5A827999u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 2] + 0x5A827999u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[14] + 0x5A827999u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[11] + 0x5A827999u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f2(bl,cl,dl) + W[ 8] + 0x5A827999u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;

    // Left round 32..47: f3, K = 0x6ED9EBA1
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 3] + 0x6ED9EBA1u, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[10] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[14] + 0x6ED9EBA1u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 4] + 0x6ED9EBA1u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 9] + 0x6ED9EBA1u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[15] + 0x6ED9EBA1u,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 8] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 1] + 0x6ED9EBA1u, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 2] + 0x6ED9EBA1u, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 7] + 0x6ED9EBA1u,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 0] + 0x6ED9EBA1u, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 6] + 0x6ED9EBA1u,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[13] + 0x6ED9EBA1u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[11] + 0x6ED9EBA1u, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[ 5] + 0x6ED9EBA1u,  7u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f3(bl,cl,dl) + W[12] + 0x6ED9EBA1u,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;

    // Left round 48..63: f4, K = 0x8F1BBCDC
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 1] + 0x8F1BBCDCu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 9] + 0x8F1BBCDCu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[11] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[10] + 0x8F1BBCDCu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 0] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 8] + 0x8F1BBCDCu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[12] + 0x8F1BBCDCu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 4] + 0x8F1BBCDCu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[13] + 0x8F1BBCDCu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 3] + 0x8F1BBCDCu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 7] + 0x8F1BBCDCu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[15] + 0x8F1BBCDCu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[14] + 0x8F1BBCDCu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 5] + 0x8F1BBCDCu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 6] + 0x8F1BBCDCu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f4(bl,cl,dl) + W[ 2] + 0x8F1BBCDCu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;

    // Left round 64..79: f5, K = 0xA953FD4E
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 4] + 0xA953FD4Eu,  9u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 0] + 0xA953FD4Eu, 15u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 5] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 9] + 0xA953FD4Eu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 7] + 0xA953FD4Eu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[12] + 0xA953FD4Eu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 2] + 0xA953FD4Eu, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[10] + 0xA953FD4Eu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[14] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 1] + 0xA953FD4Eu, 12u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 3] + 0xA953FD4Eu, 13u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 8] + 0xA953FD4Eu, 14u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[11] + 0xA953FD4Eu, 11u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[ 6] + 0xA953FD4Eu,  8u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[15] + 0xA953FD4Eu,  5u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;
    T = rmd_rol(al + rmd_f5(bl,cl,dl) + W[13] + 0xA953FD4Eu,  6u) + el; al=el; el=dl; dl=rmd_rol(cl,10u); cl=bl; bl=T;

    // Right round 0..15: f5, K' = 0x50A28BE6
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 5] + 0x50A28BE6u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[14] + 0x50A28BE6u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 7] + 0x50A28BE6u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 0] + 0x50A28BE6u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 9] + 0x50A28BE6u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 2] + 0x50A28BE6u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[11] + 0x50A28BE6u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 4] + 0x50A28BE6u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[13] + 0x50A28BE6u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 6] + 0x50A28BE6u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[15] + 0x50A28BE6u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 8] + 0x50A28BE6u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 1] + 0x50A28BE6u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[10] + 0x50A28BE6u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[ 3] + 0x50A28BE6u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f5(br,cr,dr) + W[12] + 0x50A28BE6u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Right round 16..31: f4, K' = 0x5C4DD124
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 6] + 0x5C4DD124u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[11] + 0x5C4DD124u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 3] + 0x5C4DD124u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 7] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 0] + 0x5C4DD124u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[13] + 0x5C4DD124u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 5] + 0x5C4DD124u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[10] + 0x5C4DD124u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[14] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[15] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 8] + 0x5C4DD124u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[12] + 0x5C4DD124u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 4] + 0x5C4DD124u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 9] + 0x5C4DD124u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 1] + 0x5C4DD124u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f4(br,cr,dr) + W[ 2] + 0x5C4DD124u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Right round 32..47: f3, K' = 0x6D703EF3
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[15] + 0x6D703EF3u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 5] + 0x6D703EF3u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 1] + 0x6D703EF3u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 3] + 0x6D703EF3u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 7] + 0x6D703EF3u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[14] + 0x6D703EF3u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 6] + 0x6D703EF3u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 9] + 0x6D703EF3u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[11] + 0x6D703EF3u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 8] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[12] + 0x6D703EF3u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 2] + 0x6D703EF3u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[10] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 0] + 0x6D703EF3u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[ 4] + 0x6D703EF3u,  7u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f3(br,cr,dr) + W[13] + 0x6D703EF3u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Right round 48..63: f2, K' = 0x7A6D76E9
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 8] + 0x7A6D76E9u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 6] + 0x7A6D76E9u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 4] + 0x7A6D76E9u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 1] + 0x7A6D76E9u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 3] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[11] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[15] + 0x7A6D76E9u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 0] + 0x7A6D76E9u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 5] + 0x7A6D76E9u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[12] + 0x7A6D76E9u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 2] + 0x7A6D76E9u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[13] + 0x7A6D76E9u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 9] + 0x7A6D76E9u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[ 7] + 0x7A6D76E9u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[10] + 0x7A6D76E9u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f2(br,cr,dr) + W[14] + 0x7A6D76E9u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Right round 64..79: f1, K' = 0x00000000
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[12] + 0x00000000u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[15] + 0x00000000u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[10] + 0x00000000u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 4] + 0x00000000u,  9u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 1] + 0x00000000u, 12u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 5] + 0x00000000u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 8] + 0x00000000u, 14u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 7] + 0x00000000u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 6] + 0x00000000u,  8u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 2] + 0x00000000u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[13] + 0x00000000u,  6u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[14] + 0x00000000u,  5u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 0] + 0x00000000u, 15u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 3] + 0x00000000u, 13u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[ 9] + 0x00000000u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;
    T = rmd_rol(ar + rmd_f1(br,cr,dr) + W[11] + 0x00000000u, 11u) + er; ar=er; er=dr; dr=rmd_rol(cr,10u); cr=br; br=T;

    // Final addition
    T  = h1 + cl + dr;
    h1 = h2 + dl + er;
    h2 = h3 + el + ar;
    h3 = h4 + al + br;
    h4 = h0 + bl + cr;
    h0 = T;

    output[ 0]=(uint8_t)(h0); output[ 1]=(uint8_t)(h0>>8); output[ 2]=(uint8_t)(h0>>16); output[ 3]=(uint8_t)(h0>>24);
    output[ 4]=(uint8_t)(h1); output[ 5]=(uint8_t)(h1>>8); output[ 6]=(uint8_t)(h1>>16); output[ 7]=(uint8_t)(h1>>24);
    output[ 8]=(uint8_t)(h2); output[ 9]=(uint8_t)(h2>>8); output[10]=(uint8_t)(h2>>16); output[11]=(uint8_t)(h2>>24);
    output[12]=(uint8_t)(h3); output[13]=(uint8_t)(h3>>8); output[14]=(uint8_t)(h3>>16); output[15]=(uint8_t)(h3>>24);
    output[16]=(uint8_t)(h4); output[17]=(uint8_t)(h4>>8); output[18]=(uint8_t)(h4>>16); output[19]=(uint8_t)(h4>>24);
}
