#include "base58.h"
#include <cstring>
#include <cstdio>

// ---------------------------------------------------------------------------
// Host-side SHA-256 (needed for Base58Check checksum)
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

static void host_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint32_t h0=0x6a09e667, h1=0xbb67ae85, h2=0x3c6ef372, h3=0xa54ff53a;
    uint32_t h4=0x510e527f, h5=0x9b05688c, h6=0x1f83d9ab, h7=0x5be0cd19;

    size_t padded_len = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded_len];
    std::memcpy(msg, data, len);
    std::memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;

    uint64_t bit_len = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++)
        msg[padded_len - 1 - i] = (uint8_t)(bit_len >> (i * 8));

    for (size_t offset = 0; offset < padded_len; offset += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)msg[offset+i*4]<<24) | ((uint32_t)msg[offset+i*4+1]<<16) |
                   ((uint32_t)msg[offset+i*4+2]<<8) | ((uint32_t)msg[offset+i*4+3]);
        for (int i = 16; i < 64; i++)
            w[i] = gamma1(w[i-2]) + w[i-7] + gamma0(w[i-15]) + w[i-16];

        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h + sigma1(e) + ch(e,f,g) + K[i] + w[i];
            uint32_t t2 = sigma0(a) + maj(a,b,c);
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=h;
    }
    delete[] msg;

    uint32_t hh[8] = {h0,h1,h2,h3,h4,h5,h6,h7};
    for (int i = 0; i < 8; i++) {
        out[i*4+0]=(uint8_t)(hh[i]>>24); out[i*4+1]=(uint8_t)(hh[i]>>16);
        out[i*4+2]=(uint8_t)(hh[i]>>8);  out[i*4+3]=(uint8_t)(hh[i]);
    }
}

static void double_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint8_t first[32];
    host_sha256(data, len, first);
    host_sha256(first, 32, out);
}

static const char* BASE58_ALPHABET = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

} // anonymous namespace

// ---------------------------------------------------------------------------
// Base58Check encode
// ---------------------------------------------------------------------------
std::string base58check_encode(const uint8_t* data, size_t len) {
    // Compute checksum
    uint8_t checksum[32];
    double_sha256(data, len, checksum);

    // Append 4-byte checksum
    size_t total = len + 4;
    uint8_t* buf = new uint8_t[total];
    std::memcpy(buf, data, len);
    std::memcpy(buf + len, checksum, 4);

    // Count leading zero bytes
    int leading_zeros = 0;
    for (size_t i = 0; i < total && buf[i] == 0; i++)
        leading_zeros++;

    // Base58 encode (big number division)
    std::string result;
    // Over-allocate: base58 ≈ len * 138/100 + 1
    size_t max_result = total * 138 / 100 + 2;
    char* encoded = new char[max_result];
    int encoded_len = 0;

    // Simple base conversion
    while (true) {
        bool all_zero = true;
        uint32_t remainder = 0;
        for (size_t i = 0; i < total; i++) {
            uint32_t val = (uint32_t)remainder * 256 + buf[i];
            buf[i] = (uint8_t)(val / 58);
            remainder = val % 58;
            if (buf[i] != 0) all_zero = false;
        }
        encoded[encoded_len++] = BASE58_ALPHABET[remainder];
        if (all_zero) break;
    }

    // Add leading '1' characters for leading zero bytes
    for (int i = 0; i < leading_zeros; i++)
        result += '1';

    // Reverse the encoded string
    for (int i = encoded_len - 1; i >= 0; i--)
        result += encoded[i];

    delete[] buf;
    delete[] encoded;
    return result;
}

std::string hash160_to_base58check(const uint8_t hash160[20], uint8_t version) {
    uint8_t versioned[21];
    versioned[0] = version;
    std::memcpy(versioned + 1, hash160, 20);
    return base58check_encode(versioned, 21);
}

// ---------------------------------------------------------------------------
// Base58Check decode
// ---------------------------------------------------------------------------
size_t base58check_decode(const std::string& encoded, uint8_t* output, size_t max_len) {
    int8_t b58_map[256];
    std::memset(b58_map, -1, sizeof(b58_map));
    for (int i = 0; i < 58; i++)
        b58_map[(unsigned char)BASE58_ALPHABET[i]] = (int8_t)i;

    // Allocate decode buffer (max 25 bytes for address, up to 38 for WIF)
    size_t alloc = encoded.size() * 733 / 1000 + 2;
    if (alloc > 256) alloc = 256;
    uint8_t* decoded = new uint8_t[alloc];
    std::memset(decoded, 0, alloc);

    for (size_t i = 0; i < encoded.size(); i++) {
        int8_t digit = b58_map[(unsigned char)encoded[i]];
        if (digit < 0) { delete[] decoded; return 0; }

        uint32_t carry = (uint32_t)digit;
        for (int j = (int)alloc - 1; j >= 0; j--) {
            uint32_t val = (uint32_t)decoded[j] * 58 + carry;
            decoded[j] = (uint8_t)(val & 0xFF);
            carry = val >> 8;
        }
        if (carry != 0) { delete[] decoded; return 0; }
    }

    // Find first non-zero byte
    size_t start = 0;
    while (start < alloc && decoded[start] == 0) start++;

    // Count leading '1' chars -> leading zero bytes
    int leading_ones = 0;
    for (size_t i = 0; i < encoded.size() && encoded[i] == '1'; i++)
        leading_ones++;

    // Total decoded length
    size_t data_len = alloc - start + leading_ones;
    if (data_len < 4) { delete[] decoded; return 0; }

    // Assemble with leading zeros
    size_t payload_len = data_len - 4;
    if (payload_len > max_len) { delete[] decoded; return 0; }

    std::memset(output, 0, leading_ones);
    std::memcpy(output + leading_ones, decoded + start, alloc - start - 4);

    // Verify checksum
    uint8_t checksum[32];
    double_sha256(output, payload_len, checksum);

    uint8_t* expected_checksum = decoded + alloc - 4;
    // The checksum should come from decoded + (start + data_without_checksum)
    // Actually let's recalculate properly
    uint8_t* full_decoded = new uint8_t[data_len];
    std::memset(full_decoded, 0, leading_ones);
    std::memcpy(full_decoded + leading_ones, decoded + start, alloc - start);

    double_sha256(full_decoded, payload_len, checksum);

    if (std::memcmp(checksum, full_decoded + payload_len, 4) != 0) {
        delete[] decoded;
        delete[] full_decoded;
        return 0;
    }

    std::memcpy(output, full_decoded, payload_len);
    delete[] decoded;
    delete[] full_decoded;
    return payload_len;
}

bool base58check_to_hash160(const std::string& address, uint8_t hash160[20], uint8_t* version) {
    uint8_t decoded[64];
    size_t len = base58check_decode(address, decoded, sizeof(decoded));
    if (len != 21) return false;

    if (version) *version = decoded[0];
    std::memcpy(hash160, decoded + 1, 20);
    return true;
}
