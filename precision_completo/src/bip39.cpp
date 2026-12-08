#include "bip39.h"
#include <cstring>
#include <cstdio>
#include <sstream>
#include <fstream>
#include <vector>
#include <set>
#include <algorithm>

// =============================================================================
// SHA-512 (host-side, needed for PBKDF2-HMAC-SHA512)
// =============================================================================
namespace {

static const uint64_t SHA512_K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

static inline uint64_t rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
static inline uint64_t ch64(uint64_t x, uint64_t y, uint64_t z) { return (x & y) ^ (~x & z); }
static inline uint64_t maj64(uint64_t x, uint64_t y, uint64_t z) { return (x & y) ^ (x & z) ^ (y & z); }
static inline uint64_t Sigma0_64(uint64_t x) { return rotr64(x, 28) ^ rotr64(x, 34) ^ rotr64(x, 39); }
static inline uint64_t Sigma1_64(uint64_t x) { return rotr64(x, 14) ^ rotr64(x, 18) ^ rotr64(x, 41); }
static inline uint64_t gamma0_64(uint64_t x) { return rotr64(x, 1) ^ rotr64(x, 8) ^ (x >> 7); }
static inline uint64_t gamma1_64(uint64_t x) { return rotr64(x, 19) ^ rotr64(x, 61) ^ (x >> 6); }

static uint64_t load_be64(const uint8_t* p) {
    return ((uint64_t)p[0]<<56) | ((uint64_t)p[1]<<48) | ((uint64_t)p[2]<<40) | ((uint64_t)p[3]<<32) |
           ((uint64_t)p[4]<<24) | ((uint64_t)p[5]<<16) | ((uint64_t)p[6]<<8)  | ((uint64_t)p[7]);
}

static void store_be64(uint8_t* p, uint64_t v) {
    p[0]=(uint8_t)(v>>56); p[1]=(uint8_t)(v>>48); p[2]=(uint8_t)(v>>40); p[3]=(uint8_t)(v>>32);
    p[4]=(uint8_t)(v>>24); p[5]=(uint8_t)(v>>16); p[6]=(uint8_t)(v>>8);  p[7]=(uint8_t)(v);
}

static void sha512(const uint8_t* data, size_t len, uint8_t out[64]) {
    uint64_t h0=0x6a09e667f3bcc908ULL, h1=0xbb67ae8584caa73bULL;
    uint64_t h2=0x3c6ef372fe94f82bULL, h3=0xa54ff53a5f1d36f1ULL;
    uint64_t h4=0x510e527fade682d1ULL, h5=0x9b05688c2b3e6c1fULL;
    uint64_t h6=0x1f83d9abfb41bd6bULL, h7=0x5be0cd19137e2179ULL;

    size_t padded_len = ((len + 16) / 128 + 1) * 128;
    uint8_t* msg = new uint8_t[padded_len];
    std::memcpy(msg, data, len);
    std::memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;

    // Append length in bits as 128-bit big-endian (we only use low 64 bits)
    uint64_t bit_len = (uint64_t)len * 8;
    store_be64(msg + padded_len - 8, bit_len);

    for (size_t offset = 0; offset < padded_len; offset += 128) {
        uint64_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = load_be64(msg + offset + i * 8);
        for (int i = 16; i < 80; i++)
            w[i] = gamma1_64(w[i-2]) + w[i-7] + gamma0_64(w[i-15]) + w[i-16];

        uint64_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 80; i++) {
            uint64_t t1 = h + Sigma1_64(e) + ch64(e,f,g) + SHA512_K[i] + w[i];
            uint64_t t2 = Sigma0_64(a) + maj64(a,b,c);
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=h;
    }
    delete[] msg;

    store_be64(out+ 0,h0); store_be64(out+ 8,h1);
    store_be64(out+16,h2); store_be64(out+24,h3);
    store_be64(out+32,h4); store_be64(out+40,h5);
    store_be64(out+48,h6); store_be64(out+56,h7);
}

// HMAC-SHA512
static void hmac_sha512(const uint8_t* key, size_t key_len,
                        const uint8_t* data, size_t data_len,
                        uint8_t out[64]) {
    uint8_t k_pad[128];
    std::memset(k_pad, 0, 128);

    if (key_len > 128) {
        sha512(key, key_len, k_pad);
    } else {
        std::memcpy(k_pad, key, key_len);
    }

    // Inner hash: SHA512(k_ipad || data)
    uint8_t ipad[128];
    for (int i = 0; i < 128; i++) ipad[i] = k_pad[i] ^ 0x36;

    size_t inner_len = 128 + data_len;
    uint8_t* inner_msg = new uint8_t[inner_len];
    std::memcpy(inner_msg, ipad, 128);
    std::memcpy(inner_msg + 128, data, data_len);

    uint8_t inner_hash[64];
    sha512(inner_msg, inner_len, inner_hash);
    delete[] inner_msg;

    // Outer hash: SHA512(k_opad || inner_hash)
    uint8_t opad[128];
    for (int i = 0; i < 128; i++) opad[i] = k_pad[i] ^ 0x5c;

    uint8_t outer_msg[128 + 64];
    std::memcpy(outer_msg, opad, 128);
    std::memcpy(outer_msg + 128, inner_hash, 64);

    sha512(outer_msg, 128 + 64, out);
}

// PBKDF2-HMAC-SHA512 with exactly 2048 iterations (BIP39 standard)
static void pbkdf2_hmac_sha512(const uint8_t* password, size_t pass_len,
                               const uint8_t* salt, size_t salt_len,
                               int iterations, uint8_t out[64]) {
    // BIP39 produces exactly 64 bytes = 1 block of PBKDF2
    // U1 = HMAC(password, salt || INT_32_BE(1))
    size_t msg_len = salt_len + 4;
    uint8_t* msg = new uint8_t[msg_len];
    std::memcpy(msg, salt, salt_len);
    msg[salt_len] = 0; msg[salt_len+1] = 0; msg[salt_len+2] = 0; msg[salt_len+3] = 1;

    uint8_t U[64];
    hmac_sha512(password, pass_len, msg, msg_len, U);
    delete[] msg;

    std::memcpy(out, U, 64);

    for (int i = 1; i < iterations; i++) {
        uint8_t U_next[64];
        hmac_sha512(password, pass_len, U, 64, U_next);
        std::memcpy(U, U_next, 64);
        for (int j = 0; j < 64; j++) out[j] ^= U[j];
    }
}

// Simple BIP39 English wordlist (loaded from file or embedded subset)
static std::vector<std::string> g_wordlist;
static bool g_wordlist_loaded = false;

static bool load_wordlist() {
    if (g_wordlist_loaded) return !g_wordlist.empty();

    // Try loading from file
    const char* paths[] = {
        "wordlist/english.txt",
        "../wordlist/english.txt",
        "/usr/share/bip39/english.txt",
        nullptr
    };

    for (int i = 0; paths[i]; i++) {
        std::ifstream f(paths[i]);
        if (f.is_open()) {
            std::string word;
            while (std::getline(f, word)) {
                while (!word.empty() && (word.back() == '\r' || word.back() == '\n'))
                    word.pop_back();
                if (!word.empty()) g_wordlist.push_back(word);
            }
            if (g_wordlist.size() == 2048) {
                g_wordlist_loaded = true;
                return true;
            }
            g_wordlist.clear();
        }
    }

    g_wordlist_loaded = true;
    return false;
}

} // anonymous namespace

bool is_likely_mnemonic(const std::string& input) {
    // A mnemonic has at least 12 words separated by spaces
    int spaces = 0;
    for (char c : input)
        if (c == ' ') spaces++;

    // 12 words = 11 spaces, 24 words = 23 spaces
    return (spaces >= 11);
}

bool bip39_validate(const std::string& mnemonic) {
    if (!load_wordlist()) return false;

    std::set<std::string> wordset(g_wordlist.begin(), g_wordlist.end());

    std::istringstream iss(mnemonic);
    std::string word;
    int count = 0;
    while (iss >> word) {
        if (wordset.find(word) == wordset.end()) return false;
        count++;
    }

    return (count == 12 || count == 15 || count == 18 || count == 21 || count == 24);
}

bool bip39_mnemonic_to_seed(const std::string& mnemonic, const std::string& passphrase,
                            uint8_t seed[64]) {
    // Password = mnemonic (UTF-8 NFKD normalized - we assume ASCII)
    // Salt = "mnemonic" + passphrase
    std::string salt_str = "mnemonic" + passphrase;

    pbkdf2_hmac_sha512(
        (const uint8_t*)mnemonic.c_str(), mnemonic.size(),
        (const uint8_t*)salt_str.c_str(), salt_str.size(),
        2048, seed);

    return true;
}

bool bip39_seed_to_master_key(const uint8_t seed[64], uint8_t privkey[32]) {
    // BIP32: master key = HMAC-SHA512(key="Bitcoin seed", data=seed)
    const char* key_str = "Bitcoin seed";
    uint8_t result[64];
    hmac_sha512((const uint8_t*)key_str, 12, seed, 64, result);

    // First 32 bytes = master private key
    // Last 32 bytes = master chain code (not needed for simple derivation)
    std::memcpy(privkey, result, 32);
    return true;
}
