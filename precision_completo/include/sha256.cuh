#pragma once
#include <cuda_runtime.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// SHA-256 CUDA device implementation
// ---------------------------------------------------------------------------

__device__ __forceinline__ uint32_t sha_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

__device__ __forceinline__ uint32_t sha_Ch(uint32_t e, uint32_t f, uint32_t g) {
    return (e & f) ^ (~e & g);
}

__device__ __forceinline__ uint32_t sha_Maj(uint32_t a, uint32_t b, uint32_t c) {
    return (a & b) ^ (a & c) ^ (b & c);
}

__device__ __forceinline__ uint32_t sha_Sigma0(uint32_t a) {
    return sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
}

__device__ __forceinline__ uint32_t sha_Sigma1(uint32_t e) {
    return sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
}

__device__ __forceinline__ uint32_t sha_sigma0(uint32_t x) {
    return sha_rotr(x, 7) ^ sha_rotr(x, 18) ^ (x >> 3);
}

__device__ __forceinline__ uint32_t sha_sigma1(uint32_t x) {
    return sha_rotr(x, 17) ^ sha_rotr(x, 19) ^ (x >> 10);
}

__device__ __forceinline__ uint32_t sha_load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] <<  8) | ((uint32_t)p[3]);
}

__device__ __forceinline__ void sha_store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >>  8); p[3] = (uint8_t)(v);
}

// SHA-256 for exactly 33 bytes (compressed pubkey)
__device__ __forceinline__ void sha256_33(const uint8_t input[33], uint8_t output[32]) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
        0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };

    uint32_t W[64];
    W[0] = sha_load_be32(input +  0); W[1] = sha_load_be32(input +  4);
    W[2] = sha_load_be32(input +  8); W[3] = sha_load_be32(input + 12);
    W[4] = sha_load_be32(input + 16); W[5] = sha_load_be32(input + 20);
    W[6] = sha_load_be32(input + 24); W[7] = sha_load_be32(input + 28);
    W[8] = ((uint32_t)input[32] << 24) | 0x00800000u;
    W[9]  = 0; W[10] = 0; W[11] = 0; W[12] = 0; W[13] = 0;
    W[14] = 0; W[15] = 0x00000108u;  // 33*8 = 264 bits

    #pragma unroll
    for (int i = 16; i < 64; i++)
        W[i] = sha_sigma1(W[i-2]) + W[i-7] + sha_sigma0(W[i-15]) + W[i-16];

    uint32_t a = 0x6a09e667u, b = 0xbb67ae85u, c = 0x3c6ef372u, d = 0xa54ff53au;
    uint32_t e = 0x510e527fu, f = 0x9b05688cu, g = 0x1f83d9abu, h = 0x5be0cd19u;

    #pragma unroll
    for (int i = 0; i < 64; i++) {
        uint32_t T1 = h + sha_Sigma1(e) + sha_Ch(e,f,g) + K[i] + W[i];
        uint32_t T2 = sha_Sigma0(a) + sha_Maj(a,b,c);
        h = g; g = f; f = e; e = d + T1;
        d = c; c = b; b = a; a = T1 + T2;
    }

    a += 0x6a09e667u; b += 0xbb67ae85u; c += 0x3c6ef372u; d += 0xa54ff53au;
    e += 0x510e527fu; f += 0x9b05688cu; g += 0x1f83d9abu; h += 0x5be0cd19u;

    sha_store_be32(output +  0, a); sha_store_be32(output +  4, b);
    sha_store_be32(output +  8, c); sha_store_be32(output + 12, d);
    sha_store_be32(output + 16, e); sha_store_be32(output + 20, f);
    sha_store_be32(output + 24, g); sha_store_be32(output + 28, h);
}

// SHA-256 for exactly 32 bytes (used for tagged hashes in Taproot)
__device__ __forceinline__ void sha256_32(const uint8_t input[32], uint8_t output[32]) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
        0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };

    uint32_t W[64];
    for (int i = 0; i < 8; i++) W[i] = sha_load_be32(input + i*4);
    W[8]  = 0x80000000u;
    W[9]  = 0; W[10] = 0; W[11] = 0; W[12] = 0; W[13] = 0;
    W[14] = 0; W[15] = 0x00000100u;  // 32*8 = 256 bits

    #pragma unroll
    for (int i = 16; i < 64; i++)
        W[i] = sha_sigma1(W[i-2]) + W[i-7] + sha_sigma0(W[i-15]) + W[i-16];

    uint32_t a = 0x6a09e667u, b = 0xbb67ae85u, c = 0x3c6ef372u, d = 0xa54ff53au;
    uint32_t e = 0x510e527fu, f = 0x9b05688cu, g = 0x1f83d9abu, h = 0x5be0cd19u;

    #pragma unroll
    for (int i = 0; i < 64; i++) {
        uint32_t T1 = h + sha_Sigma1(e) + sha_Ch(e,f,g) + K[i] + W[i];
        uint32_t T2 = sha_Sigma0(a) + sha_Maj(a,b,c);
        h = g; g = f; f = e; e = d + T1;
        d = c; c = b; b = a; a = T1 + T2;
    }

    a += 0x6a09e667u; b += 0xbb67ae85u; c += 0x3c6ef372u; d += 0xa54ff53au;
    e += 0x510e527fu; f += 0x9b05688cu; g += 0x1f83d9abu; h += 0x5be0cd19u;

    sha_store_be32(output +  0, a); sha_store_be32(output +  4, b);
    sha_store_be32(output +  8, c); sha_store_be32(output + 12, d);
    sha_store_be32(output + 16, e); sha_store_be32(output + 20, f);
    sha_store_be32(output + 24, g); sha_store_be32(output + 28, h);
}
