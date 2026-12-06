/**
 * hash_functions.cuh - Cryptographic hash functions for Bitcoin addresses
 *
 * Extracted from vanity_btc_batch_complete.cu for modularity
 * Implements:
 *  - SHA-256 (double hash for checksums)
 *  - RIPEMD-160 (for public key hashing)
 *  - Base58 encoding (Bitcoin address format)
 */

#ifndef HASH_FUNCTIONS_CUH
#define HASH_FUNCTIONS_CUH

#include <cstdint>

/* ====================================================================
 *  SHA-256 CONSTANTS
 * ==================================================================== */

__constant__ uint32_t SHA256_K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,
    0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,
    0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,
    0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,
    0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,
    0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,
    0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,
    0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,
    0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

/* ====================================================================
 *  RIPEMD-160 CONSTANTS
 * ==================================================================== */

__constant__ int RIPEMD_RL[80] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
    7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8,
    3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12,
    1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2,
    4,0,5,9,7,12,2,10,14,1,3,8,11,6,15,13
};

__constant__ int RIPEMD_SL[80] = {
    11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8,
    7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12,
    11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5,
    11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12,
    9,15,5,11,6,8,13,12,5,12,13,14,11,8,5,6
};

__constant__ int RIPEMD_RR[80] = {
    5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12,
    6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2,
    15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13,
    8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14,
    12,15,10,4,1,5,8,7,6,2,13,14,0,3,9,11
};

__constant__ int RIPEMD_SR[80] = {
    8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6,
    9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11,
    9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5,
    15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8,
    8,5,12,9,12,5,14,6,8,13,6,5,15,13,11,11
};

__constant__ uint32_t RIPEMD_KL[5] = {0x00000000u,0x5A827999u,0x6ED9EBA1u,0x8F1BBCDCu,0xA953FD4Eu};
__constant__ uint32_t RIPEMD_KR[5] = {0x50A28BE6u,0x5C4DD124u,0x6D703EF3u,0x7A6D76E9u,0x00000000u};

/* ====================================================================
 *  BASE58 ALPHABET
 * ==================================================================== */

__constant__ char BASE58_ALPHABET[] = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

/* ====================================================================
 *  SHA-256 IMPLEMENTATION
 * ==================================================================== */

__device__ __forceinline__ uint32_t rotr32(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

/* SHA256 compression core — shared by specialized functions */
#define SHA256_COMPRESS(w, h0,h1,h2,h3,h4,h5,h6,h7) \
{ \
    uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,hh=h7; \
    _Pragma("unroll") \
    for (int _i = 0; _i < 64; _i++) { \
        uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25); \
        uint32_t ch = (e&f)^(~e&g); \
        uint32_t t1 = hh+S1+ch+SHA256_K[_i]+(w)[_i]; \
        uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22); \
        uint32_t maj = (a&b)^(a&c)^(b&c); \
        uint32_t t2 = S0+maj; \
        hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2; \
    } \
    h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=hh; \
}

/* Message schedule expansion w[16..63] — same for all SHA256 variants */
#define SHA256_SCHEDULE(w) \
    _Pragma("unroll") \
    for (int _i = 16; _i < 64; _i++) { \
        uint32_t s0 = rotr32((w)[_i-15],7)^rotr32((w)[_i-15],18)^((w)[_i-15]>>3); \
        uint32_t s1 = rotr32((w)[_i-2],17)^rotr32((w)[_i-2],19)^((w)[_i-2]>>10); \
        (w)[_i] = (w)[_i-16]+s0+(w)[_i-7]+s1; \
    }

/* Helper: pack 4 bytes big-endian into uint32 */
#define BE4(d,i) (((uint32_t)(d)[i]<<24)|((uint32_t)(d)[(i)+1]<<16)|((uint32_t)(d)[(i)+2]<<8)|(d)[(i)+3])

/* ── sha256_33: specialized for 33-byte input (compressed pubkey) ── */
__device__ __noinline__ void sha256_33(const uint8_t data[33], uint8_t hash[32]) {
    uint32_t h0=0x6a09e667u,h1=0xbb67ae85u,h2=0x3c6ef372u,h3=0xa54ff53au;
    uint32_t h4=0x510e527fu,h5=0x9b05688cu,h6=0x1f83d9abu,h7=0x5be0cd19u;
    uint32_t w[64];
    /* Hardcoded padding for 33-byte input (one 64-byte block):
     * w[0..7] = data[0..31] big-endian, w[8] = data[32]|0x80 pad,
     * w[9..14] = 0, w[15] = 264 (=33*8 bits) */
    w[0]=BE4(data,0); w[1]=BE4(data,4); w[2]=BE4(data,8);  w[3]=BE4(data,12);
    w[4]=BE4(data,16);w[5]=BE4(data,20);w[6]=BE4(data,24); w[7]=BE4(data,28);
    w[8]=((uint32_t)data[32]<<24)|0x00800000u;
    w[9]=0u;w[10]=0u;w[11]=0u;w[12]=0u;w[13]=0u;w[14]=0u;w[15]=264u;
    SHA256_SCHEDULE(w);
    SHA256_COMPRESS(w, h0,h1,h2,h3,h4,h5,h6,h7);
    /* Store result big-endian */
    uint32_t hv[8]={h0,h1,h2,h3,h4,h5,h6,h7};
    #pragma unroll
    for (int i=0;i<8;i++){hash[i*4]=(uint8_t)(hv[i]>>24);hash[i*4+1]=(uint8_t)(hv[i]>>16);hash[i*4+2]=(uint8_t)(hv[i]>>8);hash[i*4+3]=(uint8_t)hv[i];}
}

/* ── sha256_32: specialized for 32-byte input (SHA256 output, hash chain) ── */
__device__ __noinline__ void sha256_32(const uint8_t data[32], uint8_t hash[32]) {
    uint32_t h0=0x6a09e667u,h1=0xbb67ae85u,h2=0x3c6ef372u,h3=0xa54ff53au;
    uint32_t h4=0x510e527fu,h5=0x9b05688cu,h6=0x1f83d9abu,h7=0x5be0cd19u;
    uint32_t w[64];
    /* Hardcoded padding for 32-byte input:
     * w[0..7] = data[0..31] big-endian, w[8] = 0x80000000,
     * w[9..14] = 0, w[15] = 256 (=32*8 bits) */
    w[0]=BE4(data,0);w[1]=BE4(data,4);w[2]=BE4(data,8);w[3]=BE4(data,12);
    w[4]=BE4(data,16);w[5]=BE4(data,20);w[6]=BE4(data,24);w[7]=BE4(data,28);
    w[8]=0x80000000u;
    w[9]=0u;w[10]=0u;w[11]=0u;w[12]=0u;w[13]=0u;w[14]=0u;w[15]=256u;
    SHA256_SCHEDULE(w);
    SHA256_COMPRESS(w, h0,h1,h2,h3,h4,h5,h6,h7);
    uint32_t hv[8]={h0,h1,h2,h3,h4,h5,h6,h7};
    #pragma unroll
    for (int i=0;i<8;i++){hash[i*4]=(uint8_t)(hv[i]>>24);hash[i*4+1]=(uint8_t)(hv[i]>>16);hash[i*4+2]=(uint8_t)(hv[i]>>8);hash[i*4+3]=(uint8_t)hv[i];}
}

/* ── sha256_21: specialized for 21-byte input (version + hash160 for checksum) ── */
__device__ __noinline__ void sha256_21(const uint8_t data[21], uint8_t hash[32]) {
    uint32_t h0=0x6a09e667u,h1=0xbb67ae85u,h2=0x3c6ef372u,h3=0xa54ff53au;
    uint32_t h4=0x510e527fu,h5=0x9b05688cu,h6=0x1f83d9abu,h7=0x5be0cd19u;
    uint32_t w[64];
    /* Hardcoded padding for 21-byte input:
     * w[0..4] = data[0..19] big-endian, w[5] = data[20]|0x80 pad,
     * w[6..14] = 0, w[15] = 168 (=21*8 bits) */
    w[0]=BE4(data,0);w[1]=BE4(data,4);w[2]=BE4(data,8);w[3]=BE4(data,12);
    w[4]=BE4(data,16);
    w[5]=((uint32_t)data[20]<<24)|0x00800000u;
    w[6]=0u;w[7]=0u;w[8]=0u;w[9]=0u;w[10]=0u;w[11]=0u;w[12]=0u;w[13]=0u;w[14]=0u;w[15]=168u;
    SHA256_SCHEDULE(w);
    SHA256_COMPRESS(w, h0,h1,h2,h3,h4,h5,h6,h7);
    uint32_t hv[8]={h0,h1,h2,h3,h4,h5,h6,h7};
    #pragma unroll
    for (int i=0;i<8;i++){hash[i*4]=(uint8_t)(hv[i]>>24);hash[i*4+1]=(uint8_t)(hv[i]>>16);hash[i*4+2]=(uint8_t)(hv[i]>>8);hash[i*4+3]=(uint8_t)hv[i];}
}

__device__ void sha256(const uint8_t *data, uint32_t len, uint8_t hash[32]) {
    uint32_t h0=0x6a09e667u, h1=0xbb67ae85u, h2=0x3c6ef372u, h3=0xa54ff53au;
    uint32_t h4=0x510e527fu, h5=0x9b05688cu, h6=0x1f83d9abu, h7=0x5be0cd19u;

    uint64_t total_bits = (uint64_t)len * 8;
    uint32_t padded_len = ((len + 9 + 63) / 64) * 64;

    for (uint32_t offset = 0; offset < padded_len; offset += 64) {
        uint32_t w[64];
        #pragma unroll
        for (int i = 0; i < 16; i++) {
            uint32_t idx = offset + i * 4;
            uint8_t b[4];
            #pragma unroll
            for (int j = 0; j < 4; j++) {
                uint32_t pos = idx + j;
                if (pos < len) b[j] = data[pos];
                else if (pos == len) b[j] = 0x80;
                else b[j] = 0;
            }
            if (offset + 64 == padded_len) {
                uint32_t tail_pos = padded_len - 8;
                if (idx >= tail_pos) {
                    int byte_in_len = idx - tail_pos;
                    #pragma unroll
                    for (int j = 0; j < 4; j++) {
                        uint32_t p2 = byte_in_len + j;
                        uint8_t len_byte = (uint8_t)(total_bits >> (56 - p2 * 8));
                        if (idx + j > len) b[j] = len_byte;
                    }
                }
            }
            w[i] = ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
        }
        #pragma unroll
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
            uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
            w[i] = w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,hh=h7;
        #pragma unroll
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
            uint32_t ch = (e&f)^(~e&g);
            uint32_t temp1 = hh+S1+ch+SHA256_K[i]+w[i];
            uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
            uint32_t maj = (a&b)^(a&c)^(b&c);
            uint32_t temp2 = S0+maj;
            hh=g; g=f; f=e; e=d+temp1; d=c; c=b; b=a; a=temp1+temp2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=hh;
    }
    uint32_t hv[8] = {h0,h1,h2,h3,h4,h5,h6,h7};
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        hash[i*4+0] = (uint8_t)(hv[i]>>24);
        hash[i*4+1] = (uint8_t)(hv[i]>>16);
        hash[i*4+2] = (uint8_t)(hv[i]>>8);
        hash[i*4+3] = (uint8_t)(hv[i]);
    }
}

/* ====================================================================
 *  RIPEMD-160 IMPLEMENTATION
 * ==================================================================== */

__device__ __forceinline__ uint32_t rotl32(uint32_t x, int n) {
    return __funnelshift_l(x, x, n);
}

/* ── ripemd160_32: specialized for 32-byte input, 5 explicit round sections.
 * Eliminates j/16 division, switch statement, and constant memory table reads.
 * Each of 5 rounds uses a hardcoded round function + hardcoded message indices. ── */
__device__ __noinline__ void ripemd160_32(const uint8_t data[32], uint8_t hash[20]) {
    uint32_t h0=0x67452301u,h1=0xEFCDAB89u,h2=0x98BADCFEu,h3=0x10325476u,h4=0xC3D2E1F0u;

    /* Load 32 bytes as 8 little-endian uint32 words + hardcoded padding */
    uint32_t w[16];
    #pragma unroll
    for (int i=0;i<8;i++) w[i]=(uint32_t)data[i*4]|((uint32_t)data[i*4+1]<<8)|((uint32_t)data[i*4+2]<<16)|((uint32_t)data[i*4+3]<<24);
    w[8]=0x00000080u; w[9]=0u; w[10]=0u; w[11]=0u; w[12]=0u; w[13]=0u;
    w[14]=256u; w[15]=0u;  /* 32*8=256 bits, little-endian 64-bit length */

    uint32_t al=h0,bl=h1,cl=h2,dl=h3,el=h4;
    uint32_t ar=h0,br=h1,cr=h2,dr=h3,er=h4;

    /* Round step macro: rotates (a,b,c,d,e) using T = ROTL(a+f+w[msg]+K, s)+e */
    #define RMD(a,b,c,d,e,f,msg,s,K) { \
        uint32_t _T=rotl32((a)+(f)+w[msg]+(K),(s))+(e); \
        (a)=(e);(e)=(d);(d)=rotl32((c),10);(c)=(b);(b)=_T; }

    /* ── Round 1 Left: F1=x^y^z, KL=0x00000000 ── */
    /* RL: 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15  SL: 11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8 */
    RMD(al,bl,cl,dl,el, bl^cl^dl,  0,11,0u) RMD(al,bl,cl,dl,el, bl^cl^dl,  1,14,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl,  2,15,0u) RMD(al,bl,cl,dl,el, bl^cl^dl,  3,12,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl,  4, 5,0u) RMD(al,bl,cl,dl,el, bl^cl^dl,  5, 8,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl,  6, 7,0u) RMD(al,bl,cl,dl,el, bl^cl^dl,  7, 9,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl,  8,11,0u) RMD(al,bl,cl,dl,el, bl^cl^dl,  9,13,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl, 10,14,0u) RMD(al,bl,cl,dl,el, bl^cl^dl, 11,15,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl, 12, 6,0u) RMD(al,bl,cl,dl,el, bl^cl^dl, 13, 7,0u)
    RMD(al,bl,cl,dl,el, bl^cl^dl, 14, 9,0u) RMD(al,bl,cl,dl,el, bl^cl^dl, 15, 8,0u)

    /* ── Round 2 Left: F2=(x&y)|(~x&z), KL=0x5A827999 ── */
    /* RL: 7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8  SL: 7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12 */
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  7, 7,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  4, 6,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 13, 8,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  1,13,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 10,11,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  6, 9,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 15, 7,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  3,15,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 12, 7,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  0,12,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  9,15,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  5, 9,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  2,11,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 14, 7,0x5A827999u)
    RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl), 11,13,0x5A827999u) RMD(al,bl,cl,dl,el, (bl&cl)|(~bl&dl),  8,12,0x5A827999u)

    /* ── Round 3 Left: F3=(x|~y)^z, KL=0x6ED9EBA1 ── */
    /* RL: 3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12  SL: 11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5 */
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  3,11,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 10,13,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 14, 6,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  4, 7,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  9,14,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 15, 9,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  8,13,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  1,15,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  2,14,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  7, 8,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  0,13,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  6, 6,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 13, 5,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 11,12,0x6ED9EBA1u)
    RMD(al,bl,cl,dl,el, (bl|~cl)^dl,  5, 7,0x6ED9EBA1u) RMD(al,bl,cl,dl,el, (bl|~cl)^dl, 12, 5,0x6ED9EBA1u)

    /* ── Round 4 Left: F4=(x&z)|(y&~z), KL=0x8F1BBCDCu ── */
    /* RL: 1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2  SL: 11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12 */
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  1,11,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  9,12,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 11,14,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 10,15,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  0,14,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  8,15,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 12, 9,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  4, 8,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 13, 9,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  3,14,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  7, 5,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 15, 6,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl), 14, 8,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  5, 6,0x8F1BBCDCu)
    RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  6, 5,0x8F1BBCDCu) RMD(al,bl,cl,dl,el, (bl&dl)|(cl&~dl),  2,12,0x8F1BBCDCu)

    /* ── Round 5 Left: F5=x^(y|~z), KL=0xA953FD4Eu ── */
    /* RL: 4,0,5,9,7,12,2,10,14,1,3,8,11,6,15,13  SL: 9,15,5,11,6,8,13,12,5,12,13,14,11,8,5,6 */
    RMD(al,bl,cl,dl,el, bl^(cl|~dl),  4, 9,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl),  0,15,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl),  5, 5,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl),  9,11,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl),  7, 6,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl), 12, 8,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl),  2,13,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl), 10,12,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl), 14, 5,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl),  1,12,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl),  3,13,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl),  8,14,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl), 11,11,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl),  6, 8,0xA953FD4Eu)
    RMD(al,bl,cl,dl,el, bl^(cl|~dl), 15, 5,0xA953FD4Eu) RMD(al,bl,cl,dl,el, bl^(cl|~dl), 13, 6,0xA953FD4Eu)

    /* ── Round 1 Right: F5=x^(y|~z), KR=0x50A28BE6 ── */
    /* RR: 5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12  SR: 8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6 */
    RMD(ar,br,cr,dr,er, br^(cr|~dr),  5, 8,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr), 14, 9,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr),  7, 9,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr),  0,11,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr),  9,13,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr),  2,15,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr), 11,15,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr),  4, 5,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr), 13, 7,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr),  6, 7,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr), 15, 8,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr),  8,11,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr),  1,14,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr), 10,14,0x50A28BE6u)
    RMD(ar,br,cr,dr,er, br^(cr|~dr),  3,12,0x50A28BE6u) RMD(ar,br,cr,dr,er, br^(cr|~dr), 12, 6,0x50A28BE6u)

    /* ── Round 2 Right: F4=(x&z)|(y&~z), KR=0x5C4DD124 ── */
    /* RR: 6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2  SR: 9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11 */
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  6, 9,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 11,13,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  3,15,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  7, 7,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  0,12,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 13, 8,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  5, 9,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 10,11,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 14, 7,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 15, 7,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  8,12,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr), 12, 7,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  4, 6,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  9,15,0x5C4DD124u)
    RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  1,13,0x5C4DD124u) RMD(ar,br,cr,dr,er, (br&dr)|(cr&~dr),  2,11,0x5C4DD124u)

    /* ── Round 3 Right: F3=(x|~y)^z, KR=0x6D703EF3 ── */
    /* RR: 15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13  SR: 9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5 */
    RMD(ar,br,cr,dr,er, (br|~cr)^dr, 15, 9,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  5, 7,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr,  1,15,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  3,11,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr,  7, 8,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr, 14, 6,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr,  6, 6,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  9,14,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr, 11,12,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  8,13,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr, 12, 5,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  2,14,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr, 10,13,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr,  0,13,0x6D703EF3u)
    RMD(ar,br,cr,dr,er, (br|~cr)^dr,  4, 7,0x6D703EF3u) RMD(ar,br,cr,dr,er, (br|~cr)^dr, 13, 5,0x6D703EF3u)

    /* ── Round 4 Right: F2=(x&y)|(~x&z), KR=0x7A6D76E9 ── */
    /* RR: 8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14  SR: 15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8 */
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  8,15,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  6, 5,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  4, 8,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  1,11,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  3,14,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 11,14,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 15, 6,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  0,14,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  5, 6,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 12, 9,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  2,12,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 13, 9,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  9,12,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr),  7, 5,0x7A6D76E9u)
    RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 10,15,0x7A6D76E9u) RMD(ar,br,cr,dr,er, (br&cr)|(~br&dr), 14, 8,0x7A6D76E9u)

    /* ── Round 5 Right: F1=x^y^z, KR=0x00000000 ── */
    /* RR: 12,15,10,4,1,5,8,7,6,2,13,14,0,3,9,11  SR: 8,5,12,9,12,5,14,6,8,13,6,5,15,13,11,11 */
    RMD(ar,br,cr,dr,er, br^cr^dr, 12, 8,0u) RMD(ar,br,cr,dr,er, br^cr^dr, 15, 5,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr, 10,12,0u) RMD(ar,br,cr,dr,er, br^cr^dr,  4, 9,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr,  1,12,0u) RMD(ar,br,cr,dr,er, br^cr^dr,  5, 5,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr,  8,14,0u) RMD(ar,br,cr,dr,er, br^cr^dr,  7, 6,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr,  6, 8,0u) RMD(ar,br,cr,dr,er, br^cr^dr,  2,13,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr, 13, 6,0u) RMD(ar,br,cr,dr,er, br^cr^dr, 14, 5,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr,  0,15,0u) RMD(ar,br,cr,dr,er, br^cr^dr,  3,13,0u)
    RMD(ar,br,cr,dr,er, br^cr^dr,  9,11,0u) RMD(ar,br,cr,dr,er, br^cr^dr, 11,11,0u)

    #undef RMD

    /* Combine */
    uint32_t t = h1+cl+dr;
    h1 = h2+dl+er; h2 = h3+el+ar; h3 = h4+al+br; h4 = h0+bl+cr; h0 = t;

    /* Store result little-endian */
    uint32_t hv[5]={h0,h1,h2,h3,h4};
    #pragma unroll
    for (int i=0;i<5;i++){hash[i*4]=(uint8_t)hv[i];hash[i*4+1]=(uint8_t)(hv[i]>>8);hash[i*4+2]=(uint8_t)(hv[i]>>16);hash[i*4+3]=(uint8_t)(hv[i]>>24);}
}

__device__ void ripemd160(const uint8_t *data, uint32_t len, uint8_t hash[20]) {
    uint32_t h0=0x67452301u, h1=0xEFCDAB89u, h2=0x98BADCFEu, h3=0x10325476u, h4=0xC3D2E1F0u;

    uint64_t total_bits = (uint64_t)len * 8;
    uint32_t padded_len = ((len + 9 + 63) / 64) * 64;

    for (uint32_t offset = 0; offset < padded_len; offset += 64) {
        uint32_t w[16];
        #pragma unroll
        for (int i = 0; i < 16; i++) {
            uint32_t idx = offset + i * 4;
            uint8_t b[4];
            #pragma unroll
            for (int j = 0; j < 4; j++) {
                uint32_t pos = idx + j;
                if (pos < len) b[j] = data[pos];
                else if (pos == len) b[j] = 0x80;
                else b[j] = 0;
            }
            if (offset + 64 == padded_len) {
                uint32_t tail_pos = padded_len - 8;
                if (idx >= tail_pos) {
                    int byte_in_len = idx - tail_pos;
                    #pragma unroll
                    for (int j = 0; j < 4; j++) {
                        uint32_t p2 = byte_in_len + j;
                        uint8_t len_byte = (uint8_t)(total_bits >> (p2 * 8));
                        if (idx + j > len) b[j] = len_byte;
                    }
                }
            }
            w[i] = (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
        }

        uint32_t al=h0, bl=h1, cl=h2, dl=h3, el=h4;
        uint32_t ar=h0, br=h1, cr=h2, dr=h3, er=h4;

        #pragma unroll 1
        for (int j = 0; j < 80; j++) {
            uint32_t f, t;
            int round = j / 16;

            switch(round) {
                case 0: f = bl ^ cl ^ dl; break;
                case 1: f = (bl & cl) | (~bl & dl); break;
                case 2: f = (bl | ~cl) ^ dl; break;
                case 3: f = (bl & dl) | (cl & ~dl); break;
                default: f = bl ^ (cl | ~dl); break;
            }
            t = al + f + w[RIPEMD_RL[j]] + RIPEMD_KL[round];
            t = rotl32(t, RIPEMD_SL[j]) + el;
            al = el; el = dl; dl = rotl32(cl, 10); cl = bl; bl = t;

            switch(round) {
                case 0: f = br ^ (cr | ~dr); break;
                case 1: f = (br & dr) | (cr & ~dr); break;
                case 2: f = (br | ~cr) ^ dr; break;
                case 3: f = (br & cr) | (~br & dr); break;
                default: f = br ^ cr ^ dr; break;
            }
            t = ar + f + w[RIPEMD_RR[j]] + RIPEMD_KR[round];
            t = rotl32(t, RIPEMD_SR[j]) + er;
            ar = er; er = dr; dr = rotl32(cr, 10); cr = br; br = t;
        }

        uint32_t t = h1 + cl + dr;
        h1 = h2 + dl + er;
        h2 = h3 + el + ar;
        h3 = h4 + al + br;
        h4 = h0 + bl + cr;
        h0 = t;
    }

    uint32_t hv[5] = {h0,h1,h2,h3,h4};
    #pragma unroll
    for (int i = 0; i < 5; i++) {
        hash[i*4+0] = (uint8_t)(hv[i]);
        hash[i*4+1] = (uint8_t)(hv[i]>>8);
        hash[i*4+2] = (uint8_t)(hv[i]>>16);
        hash[i*4+3] = (uint8_t)(hv[i]>>24);
    }
}

/* ====================================================================
 *  BASE58 ENCODING (Optimized for Bitcoin addresses)
 *
 *  Bitcoin addresses are 25 bytes → ~34 Base58 characters
 * ==================================================================== */

__device__ int base58_encode(const uint8_t *input, int in_len, char *out, int out_max) {
    int zeros = 0;
    while (zeros < in_len && input[zeros] == 0) zeros++;

    uint8_t buf[64];
    #pragma unroll
    for (int i = 0; i < in_len; i++) buf[i] = input[i];

    char tmp[64];
    int tmp_len = 0;

    // For 25-byte input, max ~35 iterations
    #pragma unroll 1
    for (int iter = 0; iter < 40 && tmp_len < out_max; iter++) {
        int all_zero = 1;
        for (int i = zeros; i < in_len; i++) {
            if (buf[i]) { all_zero = 0; break; }
        }
        if (all_zero) break;

        uint32_t remainder = 0;
        #pragma unroll
        for (int i = zeros; i < in_len; i++) {
            uint32_t val = (remainder << 8) | buf[i];
            buf[i] = (uint8_t)(val / 58);
            remainder = val % 58;
        }
        tmp[tmp_len++] = BASE58_ALPHABET[remainder];
    }

    int pos = 0;
    #pragma unroll
    for (int i = 0; i < zeros && pos < out_max; i++) out[pos++] = '1';
    for (int i = tmp_len - 1; i >= 0 && pos < out_max; i--) out[pos++] = tmp[i];
    if (pos < out_max) out[pos] = '\0';
    return pos;
}

#endif /* HASH_FUNCTIONS_CUH */
