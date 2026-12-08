#include "base58.h"
#include <cstring>
#include <cstdio>

// ---------------------------------------------------------------------------
// Minimal host-side SHA-256 implementation (FIPS 180-4)
// ---------------------------------------------------------------------------
namespace {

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

static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static inline uint32_t ch(uint32_t x, uint32_t y, uint32_t z) { return (x & y) ^ (~x & z); }
static inline uint32_t maj(uint32_t x, uint32_t y, uint32_t z) { return (x & y) ^ (x & z) ^ (y & z); }
static inline uint32_t sigma0(uint32_t x) { return rotr(x, 2) ^ rotr(x, 13) ^ rotr(x, 22); }
static inline uint32_t sigma1(uint32_t x) { return rotr(x, 6) ^ rotr(x, 11) ^ rotr(x, 25); }
static inline uint32_t gamma0(uint32_t x) { return rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3); }
static inline uint32_t gamma1(uint32_t x) { return rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10); }

static void sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint32_t h0 = 0x6a09e667, h1 = 0xbb67ae85, h2 = 0x3c6ef372, h3 = 0xa54ff53a;
    uint32_t h4 = 0x510e527f, h5 = 0x9b05688c, h6 = 0x1f83d9ab, h7 = 0x5be0cd19;

    // Pre-processing: pad message to multiple of 64 bytes
    size_t padded_len = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded_len];
    std::memcpy(msg, data, len);
    std::memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;

    // Append original length in bits as 64-bit big-endian
    uint64_t bit_len = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++)
        msg[padded_len - 1 - i] = (uint8_t)(bit_len >> (i * 8));

    // Process each 64-byte block
    for (size_t offset = 0; offset < padded_len; offset += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)msg[offset + i * 4] << 24) |
                    ((uint32_t)msg[offset + i * 4 + 1] << 16) |
                    ((uint32_t)msg[offset + i * 4 + 2] << 8) |
                    ((uint32_t)msg[offset + i * 4 + 3]);

        for (int i = 16; i < 64; i++)
            w[i] = gamma1(w[i - 2]) + w[i - 7] + gamma0(w[i - 15]) + w[i - 16];

        uint32_t a = h0, b = h1, c = h2, d = h3;
        uint32_t e = h4, f = h5, g = h6, h = h7;

        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h + sigma1(e) + ch(e, f, g) + K[i] + w[i];
            uint32_t t2 = sigma0(a) + maj(a, b, c);
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }

        h0 += a; h1 += b; h2 += c; h3 += d;
        h4 += e; h5 += f; h6 += g; h7 += h;
    }

    delete[] msg;

    // Write hash as big-endian bytes
    uint32_t hh[8] = { h0, h1, h2, h3, h4, h5, h6, h7 };
    for (int i = 0; i < 8; i++) {
        out[i * 4 + 0] = (uint8_t)(hh[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(hh[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(hh[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(hh[i]);
    }
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Base58Check -> hash160
// ---------------------------------------------------------------------------

static const char* BASE58_ALPHABET = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

bool base58check_to_hash160(const std::string& address, uint8_t hash160[20]) {
    // Build reverse lookup table
    int8_t b58_map[256];
    std::memset(b58_map, -1, sizeof(b58_map));
    for (int i = 0; i < 58; i++)
        b58_map[(unsigned char)BASE58_ALPHABET[i]] = (int8_t)i;

    // Validate characters and decode base58 -> big integer in byte array
    // A Bitcoin P2PKH address is 25 bytes when decoded
    uint8_t decoded[25];
    std::memset(decoded, 0, sizeof(decoded));

    for (size_t i = 0; i < address.size(); i++) {
        int8_t digit = b58_map[(unsigned char)address[i]];
        if (digit < 0)
            return false; // invalid character

        // Multiply decoded[] by 58 and add digit (big-endian arithmetic)
        uint32_t carry = (uint32_t)digit;
        for (int j = 24; j >= 0; j--) {
            uint32_t val = (uint32_t)decoded[j] * 58 + carry;
            decoded[j] = (uint8_t)(val & 0xFF);
            carry = val >> 8;
        }
        if (carry != 0)
            return false; // overflow, address too long
    }

    // Count leading '1' characters -> leading zero bytes
    int leading_zeros = 0;
    for (size_t i = 0; i < address.size() && address[i] == '1'; i++)
        leading_zeros++;

    // Verify leading zeros match decoded leading zero bytes
    int decoded_zeros = 0;
    for (int i = 0; i < 25 && decoded[i] == 0; i++)
        decoded_zeros++;

    if (decoded_zeros < leading_zeros)
        return false;

    // Verify version byte is 0x00 (mainnet P2PKH)
    if (decoded[0] != 0x00)
        return false;

    // Verify checksum: SHA256(SHA256(decoded[0..20])) first 4 bytes == decoded[21..24]
    uint8_t first_hash[32];
    uint8_t second_hash[32];
    sha256(decoded, 21, first_hash);
    sha256(first_hash, 32, second_hash);

    if (std::memcmp(second_hash, decoded + 21, 4) != 0)
        return false; // checksum mismatch

    // Extract hash160 (bytes 1..20)
    std::memcpy(hash160, decoded + 1, 20);
    return true;
}

