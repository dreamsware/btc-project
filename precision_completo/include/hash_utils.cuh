#pragma once
#include "sha256.cuh"
#include "ripemd160.cuh"

// SHA-256 for exactly 65 bytes (uncompressed pubkey)
// 65 bytes → padded to 128 bytes (2 blocks of 64)
__device__ __forceinline__ void sha256_65(const uint8_t input[65], uint8_t output[32]) {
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

    uint32_t h0 = 0x6a09e667u, h1 = 0xbb67ae85u, h2 = 0x3c6ef372u, h3 = 0xa54ff53au;
    uint32_t h4 = 0x510e527fu, h5 = 0x9b05688cu, h6 = 0x1f83d9abu, h7 = 0x5be0cd19u;

    // Block 1: bytes 0..63 (first 64 bytes of input)
    {
        uint32_t W[64];
        for (int i = 0; i < 16; i++) W[i] = sha_load_be32(input + i * 4);

        #pragma unroll
        for (int i = 16; i < 64; i++)
            W[i] = sha_sigma1(W[i-2]) + W[i-7] + sha_sigma0(W[i-15]) + W[i-16];

        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        #pragma unroll
        for (int i = 0; i < 64; i++) {
            uint32_t T1 = h + sha_Sigma1(e) + sha_Ch(e,f,g) + K[i] + W[i];
            uint32_t T2 = sha_Sigma0(a) + sha_Maj(a,b,c);
            h=g;g=f;f=e;e=d+T1;d=c;c=b;b=a;a=T1+T2;
        }
        h0+=a;h1+=b;h2+=c;h3+=d;h4+=e;h5+=f;h6+=g;h7+=h;
    }

    // Block 2: byte 64 + padding
    // input[64] is the last data byte, then 0x80, then zeros, then length
    {
        uint32_t W[64];
        W[0] = ((uint32_t)input[64] << 24) | 0x00800000u;  // last byte + 0x80
        W[1] = 0; W[2] = 0; W[3] = 0; W[4] = 0; W[5] = 0; W[6] = 0; W[7] = 0;
        W[8] = 0; W[9] = 0; W[10] = 0; W[11] = 0; W[12] = 0; W[13] = 0;
        W[14] = 0; W[15] = 0x00000208u;  // 65*8 = 520 bits

        #pragma unroll
        for (int i = 16; i < 64; i++)
            W[i] = sha_sigma1(W[i-2]) + W[i-7] + sha_sigma0(W[i-15]) + W[i-16];

        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        #pragma unroll
        for (int i = 0; i < 64; i++) {
            uint32_t T1 = h + sha_Sigma1(e) + sha_Ch(e,f,g) + K[i] + W[i];
            uint32_t T2 = sha_Sigma0(a) + sha_Maj(a,b,c);
            h=g;g=f;f=e;e=d+T1;d=c;c=b;b=a;a=T1+T2;
        }
        h0+=a;h1+=b;h2+=c;h3+=d;h4+=e;h5+=f;h6+=g;h7+=h;
    }

    sha_store_be32(output +  0, h0); sha_store_be32(output +  4, h1);
    sha_store_be32(output +  8, h2); sha_store_be32(output + 12, h3);
    sha_store_be32(output + 16, h4); sha_store_be32(output + 20, h5);
    sha_store_be32(output + 24, h6); sha_store_be32(output + 28, h7);
}

// hash160 = RIPEMD160(SHA256(data))
// For compressed pubkey (33 bytes) — also saves SHA256 intermediate
__device__ __forceinline__ void hash160_compressed_full(const uint8_t pubkey[33],
                                                        uint8_t hash160_out[20],
                                                        uint8_t sha256_out[32]) {
    sha256_33(pubkey, sha256_out);
    ripemd160_32(sha256_out, hash160_out);
}

// hash160 = RIPEMD160(SHA256(data))
// For compressed pubkey (33 bytes)
__device__ __forceinline__ void hash160_compressed(const uint8_t pubkey[33], uint8_t output[20]) {
    uint8_t sha_out[32];
    sha256_33(pubkey, sha_out);
    ripemd160_32(sha_out, output);
}

// hash160 = RIPEMD160(SHA256(data))
// For uncompressed pubkey (65 bytes)
__device__ __forceinline__ void hash160_uncompressed(const uint8_t pubkey[65], uint8_t output[20]) {
    uint8_t sha_out[32];
    sha256_65(pubkey, sha_out);
    ripemd160_32(sha_out, output);
}
