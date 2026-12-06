/**
 * hash_functions_direct_u256_64.cuh - Optimization #10
 *
 * PROBLEM:
 * --------
 * Current flow for each of 6 variations:
 * 1. Calculate px in u256_64 format (4 × uint64)
 * 2. Convert px → pubkey bytes (33 bytes total):
 *    - pubkey[0] = version byte (0x02 or 0x03)
 *    - pubkey[1..32] = px converted byte-by-byte with 8 × shift/mask per limb
 *    - Total: 4 limbs × 8 shifts = 32 shift operations + 32 mask + 32 stores
 * 3. Call SHA256_33(pubkey_bytes, ...) which re-reads the bytes
 * 4. Inside SHA256, convert bytes back to uint32 for computation
 * 5. This happens 6 times per key check → 6 × ~100 ops = ~600 operations
 *
 * SOLUTION:
 * ---------
 * Skip step 2 entirely. Pass px (u256_64) directly to SHA256, eliminating:
 * - byte extraction from u256_64
 * - byte store to pubkey array
 * - byte read from pubkey array in SHA256
 * - re-conversion of bytes to uint32 inside SHA256
 *
 * New flow:
 * 1. Calculate px in u256_64
 * 2. Call SHA256_direct_u256_64(0x02, px, sha_out)  ← skip pubkey array entirely
 * 3. Continue to RIPEMD160 and address check
 * 4. Only on match: convert to bytes for output (happens rarely)
 *
 * SAVINGS:
 * - Per key: 32 shifts + 32 masks + 32 stores + 32 loads = ~128 ops saved × 6 = 768 ops
 * - Estimated speedup: +3-8% (128 ops * 6 = 768 / 256 threads = 3 ops per thread)
 */

#ifndef HASH_FUNCTIONS_DIRECT_U256_64_CUH
#define HASH_FUNCTIONS_DIRECT_U256_64_CUH

#include "modular_arithmetic_64bit.cuh"


/**
 * Compute SHA256 of 33-byte public key (version + x-coordinate) directly from u256_64
 *
 * PARAMETERS:
 * - version: byte (0x02 or 0x03) indicating compressed point format
 * - px_u256_64: x-coordinate as u256_64 (4 × uint64, big-endian)
 * - sha_out: output array uint32_t[8] for SHA256 hash
 *
 * OPTIMIZATION:
 * - Skips intermediate pubkey byte array
 * - Converts u256_64 → uint32 on-the-fly during SHA256 processing
 * - 32 fewer shift/mask/store operations per call
 *
 * OPERATION:
 * The SHA256 process normally works with uint32 words. We directly
 * interpret px_u256_64 as uint32 big-endian without storing to bytes:
 *
 *   u256_64 format: px[3] px[2] px[1] px[0]  (limbs, big-endian)
 *   Extract as uint32: w[0..7] directly from px[3] >> 32, px[3], px[2] >> 32, px[2], ...
 *
 * This is mathematically equivalent but avoids the intermediate byte buffer.
 */
__device__ __forceinline__ void sha256_direct_u256_64(
    uint8_t version,
    const uint64_t *px_u256_64,
    uint32_t *sha_out
) {
    uint32_t h0 = 0x6a09e667u, h1 = 0xbb67ae85u, h2 = 0x3c6ef372u, h3 = 0xa54ff53au;
    uint32_t h4 = 0x510e527fu, h5 = 0x9b05688cu, h6 = 0x1f83d9abu, h7 = 0x5be0cd19u;

    // Extract uint32 halves from u256_64 limbs (px[3]=MSB, px[0]=LSB)
    uint32_t p3h = (uint32_t)(px_u256_64[3] >> 32);
    uint32_t p3l = (uint32_t)px_u256_64[3];
    uint32_t p2h = (uint32_t)(px_u256_64[2] >> 32);
    uint32_t p2l = (uint32_t)px_u256_64[2];
    uint32_t p1h = (uint32_t)(px_u256_64[1] >> 32);
    uint32_t p1l = (uint32_t)px_u256_64[1];
    uint32_t p0h = (uint32_t)(px_u256_64[0] >> 32);
    uint32_t p0l = (uint32_t)px_u256_64[0];

    // Build w[0..8] with __byte_perm: 1 PTX instruction per word (was 2 shifts + 1 OR)
    // Pattern: w[i] = [prev_byte0, cur_byte3, cur_byte2, cur_byte1]
    //        = __byte_perm(cur, prev, 0x4321)
    uint32_t w[16];
    w[0] = __byte_perm(p3h, (uint32_t)version, 0x4321);  // [ver, p3h_b3, p3h_b2, p3h_b1]
    w[1] = __byte_perm(p3l, p3h, 0x4321);
    w[2] = __byte_perm(p2h, p3l, 0x4321);
    w[3] = __byte_perm(p2l, p2h, 0x4321);
    w[4] = __byte_perm(p1h, p2l, 0x4321);
    w[5] = __byte_perm(p1l, p1h, 0x4321);
    w[6] = __byte_perm(p0h, p1l, 0x4321);
    w[7] = __byte_perm(p0l, p0h, 0x4321);
    w[8] = (p0l << 24) | 0x00800000u;    // last px byte + 0x80 padding
    w[9] = 0u; w[10] = 0u; w[11] = 0u; w[12] = 0u; w[13] = 0u; w[14] = 0u;
    w[15] = 33 * 8;  // 264 bits

    #if USE_OPTIMIZED_HASH
    SHA256_COMPRESS_SLIDING(w, h0, h1, h2, h3, h4, h5, h6, h7);
    #endif

    sha_out[0] = h0; sha_out[1] = h1; sha_out[2] = h2; sha_out[3] = h3;
    sha_out[4] = h4; sha_out[5] = h5; sha_out[6] = h6; sha_out[7] = h7;
}

/**
 * Compute RIPEMD160(SHA256(pubkey)) directly from u256_64
 * 
 * This combines SHA256 + RIPEMD160 in one function, taking u256_64 and
 * returning the final 160-bit hash (20 bytes) needed for Bitcoin address.
 *
 * PARAMETERS:
 * - version: byte (0x02 or 0x03)
 * - px_u256_64: x-coordinate as u256_64
 * - h160_out: output array uint32_t[5] for RIPEMD160(SHA256(...)) (5 × uint32 = 20 bytes)
 */
__device__ __forceinline__ void hash160_direct_u256_64(
    uint8_t version,
    const uint64_t *px_u256_64,
    uint32_t *h160_out
) {
    // Step 1: SHA256 of (version || px) → BE uint32[8]
    uint32_t sha_hash[8];
    sha256_direct_u256_64(version, px_u256_64, sha_hash);

    // Step 2: RIPEMD160 directly from SHA256 uint32 output
    // Uses ripemd160_from_sha256_u32: handles bswap internally, outputs BE uint32[5]
    // Eliminates: 8 bswap + 32 byte-pack + 20 byte-unpack = ~60 ops saved
    ripemd160_from_sha256_u32(sha_hash, h160_out);
}

/**
 * Fused SHA256 + RIPEMD160 + prefix check with EARLY EXIT
 *
 * After 160 RIPEMD rounds, checks h0 (first 4 bytes) immediately.
 * 99.99999998% of keys fail here → skip h1-h4 computation entirely.
 * Only on 4-byte match: compute h1, check full 8 bytes.
 * Only on 8-byte match: compute h2-h4 and write output.
 *
 * Returns: true if prefix matches (h160_out filled), false otherwise
 */
__device__ __forceinline__ bool hash160_check_prefix_direct_u256_64(
    uint8_t version,
    const uint64_t *px_u256_64,
    uint32_t *h160_out
) {
    // Step 1: SHA256
    uint32_t sha_hash[8];
    sha256_direct_u256_64(version, px_u256_64, sha_hash);

    // Step 2: RIPEMD160 with early exit on prefix check
    uint32_t h0=0x67452301u,h1=0xEFCDAB89u,h2=0x98BADCFEu,h3=0x10325476u,h4=0xC3D2E1F0u;

    uint32_t w[16];
    #pragma unroll
    for (int i = 0; i < 8; i++) {
        w[i] = __byte_perm(sha_hash[i], 0, 0x0123);
    }
    w[8]=0x00000080u; w[9]=0u; w[10]=0u; w[11]=0u; w[12]=0u; w[13]=0u;
    w[14]=256u; w[15]=0u;

    uint32_t al=h0,bl=h1,cl=h2,dl=h3,el=h4;
    uint32_t ar=h0,br=h1,cr=h2,dr=h3,er=h4;

    #define RMDO3(a,b,c,d,e,f,msg,s,K) { \
        uint32_t _T=rotl32((a)+(f)+w[msg]+(K),(s))+(e); \
        (a)=(e);(e)=(d);(d)=rotl32((c),10);(c)=(b);(b)=_T; }

    /* All 160 rounds (identical to ripemd160_from_sha256_u32) */
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  0,11,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  1,14,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  2,15,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  3,12,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  4, 5,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  5, 8,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  6, 7,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  7, 9,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  8,11,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl),  9,13,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 10,14,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 11,15,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 12, 6,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 13, 7,0u)
    RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 14, 9,0u) RMDO3(al,bl,cl,dl,el, lop3_xor3(bl,cl,dl), 15, 8,0u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  7, 7,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  4, 6,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 13, 8,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  1,13,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 10,11,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  6, 9,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 15, 7,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  3,15,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 12, 7,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  0,12,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  9,15,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  5, 9,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  2,11,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 14, 7,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl), 11,13,0x5A827999u) RMDO3(al,bl,cl,dl,el, lop3_ch(bl,cl,dl),  8,12,0x5A827999u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  3,11,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 10,13,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 14, 6,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  4, 7,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  9,14,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 15, 9,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  8,13,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  1,15,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  2,14,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  7, 8,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  0,13,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  6, 6,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 13, 5,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 11,12,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl),  5, 7,0x6ED9EBA1u) RMDO3(al,bl,cl,dl,el, lop3_f3(bl,cl,dl), 12, 5,0x6ED9EBA1u)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  1,11,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  9,12,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 11,14,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 10,15,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  0,14,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  8,15,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 12, 9,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  4, 8,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 13, 9,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  3,14,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  7, 5,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 15, 6,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl), 14, 8,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  5, 6,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  6, 5,0x8F1BBCDCu) RMDO3(al,bl,cl,dl,el, lop3_f4(bl,cl,dl),  2,12,0x8F1BBCDCu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  4, 9,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  0,15,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  5, 5,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  9,11,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  7, 6,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 12, 8,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  2,13,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 10,12,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 14, 5,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  1,12,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  3,13,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  8,14,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 11,11,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl),  6, 8,0xA953FD4Eu)
    RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 15, 5,0xA953FD4Eu) RMDO3(al,bl,cl,dl,el, lop3_f5(bl,cl,dl), 13, 6,0xA953FD4Eu)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  5, 8,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 14, 9,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  7, 9,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  0,11,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  9,13,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  2,15,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 11,15,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  4, 5,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 13, 7,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  6, 7,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 15, 8,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  8,11,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  1,14,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 10,14,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr),  3,12,0x50A28BE6u) RMDO3(ar,br,cr,dr,er, lop3_f5(br,cr,dr), 12, 6,0x50A28BE6u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  6, 9,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 11,13,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  3,15,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  7, 7,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  0,12,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 13, 8,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  5, 9,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 10,11,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 14, 7,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 15, 7,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  8,12,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr), 12, 7,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  4, 6,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  9,15,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  1,13,0x5C4DD124u) RMDO3(ar,br,cr,dr,er, lop3_f4(br,cr,dr),  2,11,0x5C4DD124u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 15, 9,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  5, 7,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  1,15,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  3,11,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  7, 8,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 14, 6,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  6, 6,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  9,14,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 11,12,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  8,13,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 12, 5,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  2,14,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 10,13,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  0,13,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr),  4, 7,0x6D703EF3u) RMDO3(ar,br,cr,dr,er, lop3_f3(br,cr,dr), 13, 5,0x6D703EF3u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  8,15,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  6, 5,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  4, 8,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  1,11,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  3,14,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 11,14,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 15, 6,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  0,14,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  5, 6,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 12, 9,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  2,12,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 13, 9,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  9,12,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr),  7, 5,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 10,15,0x7A6D76E9u) RMDO3(ar,br,cr,dr,er, lop3_ch(br,cr,dr), 14, 8,0x7A6D76E9u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 12, 8,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 15, 5,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 10,12,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  4, 9,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  1,12,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  5, 5,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  8,14,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  7, 6,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  6, 8,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  2,13,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 13, 6,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 14, 5,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  0,15,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  3,13,0u)
    RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr),  9,11,0u) RMDO3(ar,br,cr,dr,er, lop3_xor3(br,cr,dr), 11,11,0u)

    #undef RMDO3

    // === EARLY EXIT: check h0 (first 4 bytes) before computing h1-h4 ===
    // h0 = h1_init + cl + dr
    h0 = 0xEFCDAB89u + cl + dr;
    uint32_t h0_be = __byte_perm(h0, 0, 0x0123);

    // Quick 4-byte check: compare against upper 32 bits of prefix range
    uint32_t prefix_hi_lo = (uint32_t)(H160_PREFIX_LOW >> 32);
    uint32_t prefix_hi_hi = (uint32_t)(H160_PREFIX_HIGH >> 32);
    if (h0_be < prefix_hi_lo || h0_be > prefix_hi_hi) return false;

    // h0 matched first 4 bytes — compute h1 for full 8-byte check
    h1 = 0x98BADCFEu + dl + er;
    uint32_t h1_be = __byte_perm(h1, 0, 0x0123);

    uint64_t h = ((uint64_t)h0_be << 32) | (uint64_t)h1_be;
    if (h < H160_PREFIX_LOW || h > H160_PREFIX_HIGH) return false;

    // Full match — compute remaining h2-h4 and write output
    h160_out[0] = h0_be;
    h160_out[1] = h1_be;
    h160_out[2] = __byte_perm(0x10325476u + el + ar, 0, 0x0123);
    h160_out[3] = __byte_perm(0xC3D2E1F0u + al + br, 0, 0x0123);
    h160_out[4] = __byte_perm(0x67452301u + bl + cr, 0, 0x0123);
    return true;
}

/**
 * INTEGRATION MACRO: Use this in the kernel to skip pubkey byte array
 *
 * OLD CODE:
 *   uint8_t pubkey[33];
 *   pubkey[0] = (py[0] & 1) ? 0x03 : 0x02;
 *   for (int j = 0; j < 4; j++) {
 *       int idx = 3 - j;
 *       pubkey[1 + j*8 + 0] = (px[idx] >> 56) & 0xFF;
 *       ... (8 shift/mask per limb)
 *   }
 *   sha256_33_opt(pubkey, sha_out);
 *   ripemd160_32(sha_out, h160_out);
 *
 * NEW CODE:
 *   uint8_t version = (py[0] & 1) ? 0x03 : 0x02;
 *   hash160_direct_u256_64(version, px, h160_out);
 *   // Skip 32 shift + 32 mask + 32 store operations!
 */

#endif /* HASH_FUNCTIONS_DIRECT_U256_64_CUH */
