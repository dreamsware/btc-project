/**
 * vanity_btc_ultra.cu — Bitcoin Vanity Address Finder
 *
 * Architecture: Grouped algo + Triple GLV + Point Symmetry → 6 variants/key
 * Performance:  ~3,000 MKeys/sec (6 variations per key)
 *
 * Build:  make
 * Usage:  ./brucity config.txt
 */

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <csignal>
#include <unistd.h>
#include <sys/stat.h>
#include <pthread.h>
#include <time.h>
#include <cuda_runtime.h>

#include "../header/config.h"
#include "modular_arithmetic.cuh"
#include "secp256k1_core.cuh"

#if USE_GLV_ENDOMORPHISM
#include "secp256k1_glv.cuh"
#endif

#if USE_WINDOWED_MULTIPLY || USE_MONTGOMERY_LADDER
#include "secp256k1_optimized.cuh"
#endif

#if USE_WARP_PRIMITIVES
#include "warp_primitives.cuh"
#endif

#include "hash_functions.cuh"

// Optimization #8: SHA256/RIPEMD160 Register-Optimized
#define USE_OPTIMIZED_HASH 1
#if USE_OPTIMIZED_HASH
#include "hash_functions_optimized.cuh"
#endif


// Hash160 prefix filter bounds (must be declared before hash_functions_direct_u256_64.cuh)
__constant__ uint64_t H160_PREFIX_LOW;
__constant__ uint64_t H160_PREFIX_HIGH;
__constant__ int SEARCH_MODE;  // 0 = prefix search, 1 = suffix search

// Optimization #10: Direct u256_64 hashing (skip pubkey byte conversion)
#define USE_DIRECT_U256_64_HASH 1
#if USE_DIRECT_U256_64_HASH
#include "hash_functions_direct_u256_64.cuh"
#endif


/* ── Banner ──────────────────────────────────────────────────────── */
static const char* BRUCITY_BANNER = R"BANNER(
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄
█                                                                                                      █
█         ██████  ██████  ██    ██  ██████ ██ ████████ ██    ██                                        █
█         ██   ██ ██   ██ ██    ██ ██      ██    ██     ██  ██                                         █
█         ██████  ██████  ██    ██ ██      ██    ██      ████           Bitcoin Address Finder         █
█         ██   ██ ██   ██ ██    ██ ██      ██    ██       ██        ⚡ ULTRA OPTIMIZED ALL GPU ⚡      █
█         ██████  ██   ██  ██████   ██████ ██    ██       ██                3300 MKeys/s               █
█                                                                             multigpu       v 4.5     █
▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
)BANNER";

static void draw_banner() {
    printf("\033[2J\033[H");
    printf("\033[38;5;51m%s\033[0m\n", BRUCITY_BANNER);
    fflush(stdout);
}

/* ── Result structure ─────────────────────────────────────────────── */
#define MAX_RESULTS 8192

// variation codes — needed to reconstruct the correct private key
// 0 = direct P        → privkey = k
// 1 = symmetry -P     → privkey = n - k
// 2 = GLV  φ(P)       → privkey = λ·k mod n
// 3 = GLV  -φ(P)      → privkey = n - λ·k mod n
// 4 = GLV2 φ²(P)      → privkey = λ²·k mod n
// 5 = GLV2 -φ²(P)     → privkey = n - λ²·k mod n
struct FoundResult {
    uint8_t privkey[32];
    uint8_t pubkey[33];  // compressed public key (02/03 + 32 bytes)
    char address[35];
    uint8_t valid;
    uint8_t variation;   // which of the 6 variants matched
};

__device__ FoundResult g_results[MAX_RESULTS];
__device__ int g_result_count = 0;


/* ── secp256k1 group constants (CPU-side, for private key correction) ─*/
// Group order n (little-endian uint64_t[4])
static const uint64_t SECP256K1_N[4] = {
    0xBFD25E8CD0364141ULL, 0xBAAEDCE6AF48A03BULL,
    0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL
};
// GLV eigenvalue λ₁ (little-endian uint64_t[4]): φ(k·G) = (λ₁·k mod n)·G
static const uint64_t SECP256K1_LAMBDA1[4] = {
    0xDF02967C1B23BD72ULL, 0x122E22EA20816678ULL,
    0xA5261C028812645AULL, 0x5363AD4CC05C30E0ULL
};
// GLV eigenvalue λ₂ = λ₁² mod n = n - λ₁ - 1
static const uint64_t SECP256K1_LAMBDA2[4] = {
    0xE0CFC810B51283CEULL, 0xA880B9FC8EC739C2ULL,
    0x5AD9E3FD77ED9BA4ULL, 0xAC9C52B33FA3CF1FULL
};

/* ── 256-bit host helpers for key range management ────────────────── */

// Parse hex string → uint64_t[4] little-endian (LSB first)
static void parse_hex256(uint64_t *limbs, const char *hex_str) {
    memset(limbs, 0, 4 * sizeof(uint64_t));
    int len = (int)strlen(hex_str);
    // Walk right-to-left, filling bytes LE
    int byte_idx = 0;
    int nibble   = 0;
    for (int i = len - 1; i >= 0 && byte_idx < 32; i--) {
        char c = hex_str[i];
        uint8_t v = (c >= '0' && c <= '9') ? (uint8_t)(c - '0') :
                    (c >= 'a' && c <= 'f') ? (uint8_t)(c - 'a' + 10) :
                    (c >= 'A' && c <= 'F') ? (uint8_t)(c - 'A' + 10) : 0xFF;
        if (v == 0xFF) continue;
        int limb = byte_idx / 8;
        int shift = (byte_idx % 8) * 8 + nibble * 4;
        limbs[limb] |= ((uint64_t)v) << shift;
        nibble++;
        if (nibble == 2) { nibble = 0; byte_idx++; }
    }
}

// key += val  (256-bit in-place, little-endian)
static void u256_add_u64_ip(uint64_t *key, uint64_t val) {
    for (int i = 0; i < 4; i++) {
        uint64_t old = key[i];
        key[i] += val;
        val = (key[i] < old) ? 1ULL : 0ULL;
        if (!val) break;
    }
}

// returns 1 if a >= b (both uint64_t[4] LE)
static int u256_cmp_gte(const uint64_t *a, const uint64_t *b) {
    for (int i = 3; i >= 0; i--) {
        if (a[i] > b[i]) return 1;
        if (a[i] < b[i]) return 0;
    }
    return 1;
}

// returns 1 if a is all-zero (host helper — avoids macro conflict with device u256_is_zero)
static int key256_is_zero(const uint64_t *a) {
    return !a[0] && !a[1] && !a[2] && !a[3];
}

// Format 256-bit key as hex string (big-endian display)
static void format_hex256(char *buf, const uint64_t *limbs) {
    // Strip leading zeroes but always show at least 1 digit
    int start = 0;
    char tmp[65];
    for (int i = 3; i >= 0; i--)
        sprintf(tmp + (3-i)*16, "%016llx", (unsigned long long)limbs[i]);
    tmp[64] = 0;
    while (tmp[start] == '0' && start < 63) start++;
    strcpy(buf, tmp + start);
}

// a = (a * 2) mod n  (in-place, little-endian)
static void u256_double_mod_n(uint64_t *a) {
    uint64_t carry = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t nc = a[i] >> 63;
        a[i] = (a[i] << 1) | carry;
        carry = nc;
    }
    if (carry || u256_cmp_gte(a, SECP256K1_N)) {
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t prev = a[i];
            uint64_t sub1 = prev - borrow;
            uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
            a[i] = sub1 - SECP256K1_N[i];
            uint64_t b2 = (a[i] > sub1) ? 1ULL : 0ULL;
            borrow = b1 | b2;
        }
    }
}

// a = (a + b) mod n  (in-place, little-endian)
static void u256_add_mod_n(uint64_t *a, const uint64_t *b) {
    unsigned __int128 carry = 0;
    for (int i = 0; i < 4; i++) {
        unsigned __int128 t = (unsigned __int128)a[i] + b[i] + carry;
        a[i] = (uint64_t)t;
        carry = t >> 64;
    }
    if (carry || u256_cmp_gte(a, SECP256K1_N)) {
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t prev = a[i];
            uint64_t sub1 = prev - borrow;
            uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
            a[i] = sub1 - SECP256K1_N[i];
            uint64_t b2 = (a[i] > sub1) ? 1ULL : 0ULL;
            borrow = b1 | b2;
        }
    }
}

// result = lambda * k mod n   (k and lambda are 256-bit LE)
static void lambda_mul_k(uint64_t *result, const uint64_t *lambda, const uint64_t *k) {
    uint64_t acc[4] = {0, 0, 0, 0};
    for (int limb = 3; limb >= 0; limb--) {
        for (int bit = 63; bit >= 0; bit--) {
            u256_double_mod_n(acc);
            if ((k[limb] >> bit) & 1)
                u256_add_mod_n(acc, lambda);
        }
    }
    for (int i = 0; i < 4; i++) result[i] = acc[i];
}

// result = n - a mod n  (negation)
static void negate_mod_n(uint64_t *result, const uint64_t *a) {
    if (!a[0] && !a[1] && !a[2] && !a[3]) {
        for (int i = 0; i < 4; i++) result[i] = 0;
        return;
    }
    uint64_t borrow = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t prev = SECP256K1_N[i];
        uint64_t sub1 = prev - borrow;
        uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
        result[i] = sub1 - a[i];
        uint64_t b2 = (result[i] > sub1) ? 1ULL : 0ULL;
        borrow = b1 | b2;
    }
}

// Re-randomization interval: every N batches, jump to a new random starting key.
// Cost: NUM_STREAMS batches of full ec_mul_G every RERANDOM_INTERVAL → ~0.4% overhead.
#define RERANDOM_INTERVAL 1000

// Generate a random 256-bit key within [start_key, end_key] if has_range, else full 256-bit.
// Uses /dev/urandom for cryptographic quality randomness.
static void generate_random_base_key(uint64_t *out,
                                      const uint64_t *range_start,
                                      const uint64_t *range_end,
                                      bool has_range) {
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) {
        // Fallback: time-based seed
        srand48((long)time(NULL) ^ (long)getpid());
        for (int i = 0; i < 4; i++)
            out[i] = ((uint64_t)lrand48() << 32) | (uint64_t)lrand48();
    } else {
        if (fread(out, sizeof(uint64_t), 4, f) != 4) {
            // Fallback on read failure
            for (int i = 0; i < 4; i++)
                out[i] = ((uint64_t)lrand48() << 32) | (uint64_t)lrand48();
        }
        fclose(f);
    }

    if (has_range) {
        // Compute range_size = end - start
        uint64_t range_size[4];
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            range_size[i] = range_end[i] - range_start[i] - borrow;
            borrow = (range_end[i] < range_start[i] + borrow) ? 1ULL : 0ULL;
        }
        // Mask random value to fit within range, then add start
        // Find highest set bit in range_size to build mask
        int top_limb = 3;
        while (top_limb > 0 && range_size[top_limb] == 0) top_limb--;
        int top_bit = 63;
        while (top_bit > 0 && !((range_size[top_limb] >> top_bit) & 1)) top_bit--;

        // Apply mask
        for (int i = 0; i < 4; i++) {
            if (i > top_limb) out[i] = 0;
            else if (i == top_limb) {
                uint64_t mask = (top_bit == 63) ? 0xFFFFFFFFFFFFFFFFULL
                                                : ((1ULL << (top_bit + 1)) - 1);
                out[i] &= mask;
            }
        }
        // If out > range_size, retry with simple modular reduction
        if (u256_cmp_gte(out, range_size)) {
            // Simple: out = out % range_size (approximate via masking + rejection)
            // Just halve the top limb
            out[top_limb] >>= 1;
        }
        // out = out + start
        unsigned __int128 carry = 0;
        for (int i = 0; i < 4; i++) {
            unsigned __int128 t = (unsigned __int128)out[i] + range_start[i] + carry;
            out[i] = (uint64_t)t;
            carry = t >> 64;
        }
    }

    // Ensure key is at least 0x102 to avoid dx=0 issues
    if (!out[1] && !out[2] && !out[3] && out[0] < 0x102)
        out[0] = 0x102;
}

/* ── CPU-side y-parity from x-coordinate (for compressed skip-py results) ── */
// secp256k1 field prime P (LE limbs)
static const uint64_t SECP256K1_P[4] = {
    0xFFFFFFFEFFFFFC2FULL, 0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL
};

// CPU 256-bit modular multiplication: r = a * b mod p
// Uses schoolbook 512-bit multiply + Barrett-style reduction
static void cpu_mod_mul(uint64_t r[4], const uint64_t a[4], const uint64_t b[4]) {
    // Full 512-bit product in 8 limbs with proper carry propagation
    uint64_t w[8] = {0};
    for (int i = 0; i < 4; i++) {
        __uint128_t carry_mul = 0;
        for (int j = 0; j < 4; j++) {
            __uint128_t uv = (__uint128_t)a[i] * b[j] + w[i+j] + carry_mul;
            w[i+j] = (uint64_t)uv;
            carry_mul = uv >> 64;
        }
        w[i+4] += (uint64_t)carry_mul;
    }
    // Reduce mod P using: P = 2^256 - 0x1000003D1
    // w[0..3] + w[4..7] * 2^256 = w[0..3] + w[4..7] * (P + 0x1000003D1)
    // ≡ w[0..3] + w[4..7] * 0x1000003D1 (mod P)
    const uint64_t C = 0x1000003D1ULL;
    __uint128_t carry = 0;
    for (int i = 0; i < 4; i++) {
        __uint128_t s = (__uint128_t)w[i] + (__uint128_t)w[i+4] * C + carry;
        r[i] = (uint64_t)s;
        carry = s >> 64;
    }
    // Handle remaining carry: carry * 2^256 ≡ carry * C
    while (carry) {
        uint64_t c_val = (uint64_t)carry;
        carry = 0;
        __uint128_t s = (__uint128_t)r[0] + (__uint128_t)c_val * C;
        r[0] = (uint64_t)s;
        carry = s >> 64;
        for (int i = 1; i < 4; i++) {
            s = (__uint128_t)r[i] + carry;
            r[i] = (uint64_t)s;
            carry = s >> 64;
        }
    }
    // Final reduction if r >= P
    if (u256_cmp_gte(r, SECP256K1_P)) {
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t prev = r[i];
            uint64_t sub1 = prev - borrow;
            uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;  // borrow from first sub
            r[i] = sub1 - SECP256K1_P[i];
            uint64_t b2 = (r[i] > sub1) ? 1ULL : 0ULL;  // borrow from second sub
            borrow = b1 | b2;
        }
    }
}

// CPU 256-bit modular squaring: r = a² mod p
static void cpu_mod_sqr(uint64_t r[4], const uint64_t a[4]) {
    cpu_mod_mul(r, a, a);
}

// CPU modular exponentiation: r = base^exp mod P
// exp is (P+1)/4 for sqrt, which is 254 bits
static void cpu_mod_exp(uint64_t r[4], const uint64_t base[4], const uint64_t exp[4]) {
    // Square-and-multiply (right-to-left)
    uint64_t result[4] = {1, 0, 0, 0};
    uint64_t b[4];
    memcpy(b, base, 32);

    for (int limb = 0; limb < 4; limb++) {
        uint64_t e = exp[limb];
        for (int bit = 0; bit < 64; bit++) {
            if (e & 1ULL) {
                cpu_mod_mul(result, result, b);
            }
            cpu_mod_sqr(b, b);
            e >>= 1;
        }
    }
    memcpy(r, result, 32);
}

// CPU modular subtraction: r = (a - b) mod P
static void cpu_mod_sub(uint64_t r[4], const uint64_t a[4], const uint64_t b[4]) {
    uint64_t borrow = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t prev = a[i];
        uint64_t sub1 = prev - borrow;
        uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
        r[i] = sub1 - b[i];
        uint64_t b2 = (r[i] > sub1) ? 1ULL : 0ULL;
        borrow = b1 | b2;
    }
    if (borrow) {
        // r += P
        uint64_t carry = 0;
        for (int i = 0; i < 4; i++) {
            __uint128_t s = (__uint128_t)r[i] + SECP256K1_P[i] + carry;
            r[i] = (uint64_t)s;
            carry = (uint64_t)(s >> 64);
        }
    }
}

// CPU modular addition: r = (a + b) mod P
static void cpu_mod_add(uint64_t r[4], const uint64_t a[4], const uint64_t b[4]) {
    uint64_t carry = 0;
    for (int i = 0; i < 4; i++) {
        __uint128_t s = (__uint128_t)a[i] + b[i] + carry;
        r[i] = (uint64_t)s;
        carry = (uint64_t)(s >> 64);
    }
    if (carry || u256_cmp_gte(r, SECP256K1_P)) {
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t prev = r[i];
            uint64_t sub1 = prev - borrow;
            uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
            r[i] = sub1 - SECP256K1_P[i];
            uint64_t b2 = (r[i] > sub1) ? 1ULL : 0ULL;
            borrow = b1 | b2;
        }
    }
}

// CPU modular inverse: r = a^(P-2) mod P (Fermat's little theorem)
static void cpu_mod_inv(uint64_t r[4], const uint64_t a[4]) {
    // P-2 in LE limbs
    static const uint64_t EXP_P2[4] = {
        0xFFFFFFFEFFFFFC2DULL, 0xFFFFFFFFFFFFFFFFULL,
        0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL
    };
    cpu_mod_exp(r, a, EXP_P2);
}

// secp256k1 generator point G (LE limbs)
static const uint64_t CPU_GX[4] = {
    0x59F2815B16F81798ULL, 0x029BFCDB2DCE28D9ULL,
    0x55A06295CE870B07ULL, 0x79BE667EF9DCBBACULL
};
static const uint64_t CPU_GY[4] = {
    0x9C47D08FFB10D4B8ULL, 0xFD17B448A6855419ULL,
    0x5DA4FBFC0E1108A8ULL, 0x483ADA7726A3C465ULL
};

// EC point doubling: (rx, ry) = 2*(px, py)
static void cpu_ec_double(uint64_t rx[4], uint64_t ry[4],
                          const uint64_t px[4], const uint64_t py[4]) {
    // s = (3*px² + a) / (2*py)  [a=0 for secp256k1]
    uint64_t px2[4], num[4], den[4], s[4], s2[4];
    cpu_mod_sqr(px2, px);                     // px²
    cpu_mod_add(num, px2, px2);               // 2*px²
    cpu_mod_add(num, num, px2);               // 3*px²
    cpu_mod_add(den, py, py);                 // 2*py
    uint64_t den_inv[4];
    cpu_mod_inv(den_inv, den);
    cpu_mod_mul(s, num, den_inv);             // s = 3*px² / (2*py)
    cpu_mod_sqr(s2, s);                       // s²
    uint64_t tmp[4];
    cpu_mod_sub(tmp, s2, px);
    cpu_mod_sub(rx, tmp, px);                 // rx = s² - 2*px
    cpu_mod_sub(tmp, px, rx);
    cpu_mod_mul(tmp, s, tmp);
    cpu_mod_sub(ry, tmp, py);                 // ry = s*(px - rx) - py
}

// EC point addition: (rx, ry) = (px, py) + (qx, qy)
// Assumes px != qx (no doubling/infinity handling needed here)
static void cpu_ec_add(uint64_t rx[4], uint64_t ry[4],
                       const uint64_t px[4], const uint64_t py[4],
                       const uint64_t qx[4], const uint64_t qy[4]) {
    uint64_t dx[4], dy[4], dx_inv[4], s[4], s2[4], tmp[4];
    cpu_mod_sub(dx, qx, px);                 // dx = qx - px
    cpu_mod_sub(dy, qy, py);                 // dy = qy - py
    cpu_mod_inv(dx_inv, dx);
    cpu_mod_mul(s, dy, dx_inv);              // s = dy/dx
    cpu_mod_sqr(s2, s);
    cpu_mod_sub(tmp, s2, px);
    cpu_mod_sub(rx, tmp, qx);                // rx = s² - px - qx
    cpu_mod_sub(tmp, px, rx);
    cpu_mod_mul(tmp, s, tmp);
    cpu_mod_sub(ry, tmp, py);                // ry = s*(px - rx) - py
}

// EC scalar multiplication: (rx, ry) = k * G
// Double-and-add, k is uint64_t[4] LE
static void cpu_ec_mul_G(uint64_t rx[4], uint64_t ry[4], const uint64_t k[4]) {
    // Start with identity (represented as all zeros — we handle it specially)
    int result_set = 0;
    uint64_t ax[4], ay[4];  // accumulator
    uint64_t gx[4], gy[4];  // current 2^i * G
    memcpy(gx, CPU_GX, 32);
    memcpy(gy, CPU_GY, 32);

    for (int limb = 0; limb < 4; limb++) {
        uint64_t bits = k[limb];
        for (int bit = 0; bit < 64; bit++) {
            if (bits & 1ULL) {
                if (!result_set) {
                    memcpy(ax, gx, 32);
                    memcpy(ay, gy, 32);
                    result_set = 1;
                } else {
                    uint64_t tmpx[4], tmpy[4];
                    cpu_ec_add(tmpx, tmpy, ax, ay, gx, gy);
                    memcpy(ax, tmpx, 32);
                    memcpy(ay, tmpy, 32);
                }
            }
            // Double the generator multiple
            uint64_t tmpx[4], tmpy[4];
            cpu_ec_double(tmpx, tmpy, gx, gy);
            memcpy(gx, tmpx, 32);
            memcpy(gy, tmpy, 32);
            bits >>= 1;
        }
    }
    memcpy(rx, ax, 32);
    memcpy(ry, ay, 32);
}

/* ====================================================================
 *  CPU JACOBIAN ARITHMETIC (for batch center-point computation)
 *
 *  GPU's ec_mul_G is unreliable (~1.2% error rate due to NVCC miscompilation).
 *  Instead, compute one center point with cpu_ec_mul_G, then chain
 *  Jacobian mixed additions (no per-point mod_inv!) and batch-convert at end.
 * ==================================================================== */

struct CpuJacPoint { uint64_t x[4], y[4], z[4]; };

// Mixed addition: R(Jacobian) = P(Jacobian) + Q(affine)
// Cost: 7 mul + 4 sqr + 9 add/sub (no inversion!)
static void cpu_ec_add_mixed_jac(CpuJacPoint &r, const CpuJacPoint &p,
                                 const uint64_t qx[4], const uint64_t qy[4]) {
    uint64_t z1sq[4], u2[4], z1cu[4], s2[4], h[4], hh[4], i4[4], j[4], rr[4], v[4], tmp[4];

    cpu_mod_sqr(z1sq, p.z);              // Z1²
    cpu_mod_mul(u2, qx, z1sq);           // U2 = Qx * Z1²
    cpu_mod_mul(z1cu, z1sq, p.z);        // Z1³
    cpu_mod_mul(s2, qy, z1cu);           // S2 = Qy * Z1³

    cpu_mod_sub(h, u2, p.x);             // H = U2 - X1
    cpu_mod_sqr(hh, h);                  // HH = H²
    cpu_mod_add(i4, hh, hh);
    cpu_mod_add(i4, i4, i4);             // I = 4*HH
    cpu_mod_mul(j, h, i4);               // J = H*I

    cpu_mod_sub(rr, s2, p.y);
    cpu_mod_add(rr, rr, rr);             // r = 2*(S2 - Y1)

    cpu_mod_mul(v, p.x, i4);             // V = X1*I

    // X3 = r² - J - 2*V
    cpu_mod_sqr(r.x, rr);
    cpu_mod_sub(r.x, r.x, j);
    cpu_mod_sub(r.x, r.x, v);
    cpu_mod_sub(r.x, r.x, v);

    // Y3 = r*(V - X3) - 2*Y1*J
    cpu_mod_sub(tmp, v, r.x);
    cpu_mod_mul(tmp, rr, tmp);
    uint64_t y1j[4];
    cpu_mod_mul(y1j, p.y, j);
    cpu_mod_add(y1j, y1j, y1j);
    cpu_mod_sub(r.y, tmp, y1j);

    // Z3 = (Z1 + H)² - Z1² - HH = 2*Z1*H
    cpu_mod_mul(r.z, p.z, h);
    cpu_mod_add(r.z, r.z, r.z);
}

// Batch compute center points: first_point + i*stride_G for i=0..count-1
// Uses Jacobian arithmetic (no per-point inversion), then Montgomery batch conversion.
static void cpu_compute_center_points(
    uint64_t *out_x, uint64_t *out_y,       // output: affine x,y arrays [count*4]
    const uint64_t first_x[4], const uint64_t first_y[4],  // first center (affine)
    const uint64_t stride_gx[4], const uint64_t stride_gy[4],  // stride*G (affine)
    int count)
{
    if (count <= 0) return;

    // Allocate Jacobian Z-coordinates and intermediate X,Y
    // We store X,Y in output arrays temporarily, Z separately
    size_t n = (size_t)count;
    uint64_t *z_arr = (uint64_t*)malloc(n * 4 * sizeof(uint64_t));

    // Point 0: affine → Jacobian (Z=1)
    memcpy(&out_x[0], first_x, 32);
    memcpy(&out_y[0], first_y, 32);
    z_arr[0] = 1; z_arr[1] = 0; z_arr[2] = 0; z_arr[3] = 0;

    // Chain: point[i] = point[i-1] + stride_G (mixed Jacobian + affine)
    for (int i = 1; i < count; i++) {
        CpuJacPoint prev;
        memcpy(prev.x, &out_x[(i-1)*4], 32);
        memcpy(prev.y, &out_y[(i-1)*4], 32);
        memcpy(prev.z, &z_arr[(i-1)*4], 32);

        CpuJacPoint cur;
        cpu_ec_add_mixed_jac(cur, prev, stride_gx, stride_gy);

        memcpy(&out_x[i*4], cur.x, 32);
        memcpy(&out_y[i*4], cur.y, 32);
        memcpy(&z_arr[i*4], cur.z, 32);
    }

    // Montgomery batch inversion: convert all Jacobian Z to Z_inv
    // products[i] = Z[0] * Z[1] * ... * Z[i-1]
    uint64_t *products = (uint64_t*)malloc((n + 1) * 4 * sizeof(uint64_t));
    products[0] = 1; products[1] = 0; products[2] = 0; products[3] = 0;
    for (int i = 0; i < count; i++) {
        cpu_mod_mul(&products[(i+1)*4], &products[i*4], &z_arr[i*4]);
    }

    // Single inversion
    uint64_t inv[4];
    cpu_mod_inv(inv, &products[count*4]);

    // Backward pass: extract individual Z_inv
    uint64_t *z_inv = (uint64_t*)malloc(count * 4 * sizeof(uint64_t));
    for (int i = count - 1; i >= 0; i--) {
        // z_inv[i] = inv * products[i]
        cpu_mod_mul(&z_inv[i*4], inv, &products[i*4]);
        // inv = inv * z[i]
        uint64_t new_inv[4];
        cpu_mod_mul(new_inv, inv, &z_arr[i*4]);
        memcpy(inv, new_inv, 32);
    }

    // Convert: affine_x = X * Z_inv², affine_y = Y * Z_inv³
    for (int i = 0; i < count; i++) {
        uint64_t zinv2[4], zinv3[4], ax[4], ay[4];
        cpu_mod_sqr(zinv2, &z_inv[i*4]);
        cpu_mod_mul(zinv3, zinv2, &z_inv[i*4]);
        cpu_mod_mul(ax, &out_x[i*4], zinv2);
        cpu_mod_mul(ay, &out_y[i*4], zinv3);
        memcpy(&out_x[i*4], ax, 32);
        memcpy(&out_y[i*4], ay, 32);
    }

    free(z_arr);
    free(products);
    free(z_inv);
}

// Correct privkey bytes (little-endian in privkey_bytes[32]) based on GLV variation
// Returns the corrected key in corrected[32] (big-endian, ready for hex output)
static void correct_privkey(uint8_t *corrected, const uint8_t *privkey_bytes, uint8_t variation) {
    // Reconstruct full 256-bit k from little-endian bytes
    uint64_t k[4] = {0, 0, 0, 0};
    for (int limb = 0; limb < 4; limb++)
        for (int b = 0; b < 8; b++)
            k[limb] |= ((uint64_t)privkey_bytes[limb*8 + b]) << (b * 8);

    uint64_t key[4] = {0, 0, 0, 0};

    switch (variation) {
        case 0:  // direct P        → key = k
            for (int i = 0; i < 4; i++) key[i] = k[i];
            break;
        case 1:  // symmetry -P     → key = n - k
            negate_mod_n(key, k);
            break;
        case 2:  // φ(P)            → key = λ₁·k mod n
            lambda_mul_k(key, SECP256K1_LAMBDA1, k);
            break;
        case 3:  // -φ(P)           → key = n - λ₁·k mod n
        {
            uint64_t tmp[4];
            lambda_mul_k(tmp, SECP256K1_LAMBDA1, k);
            negate_mod_n(key, tmp);
            break;
        }
        case 4:  // φ²(P)           → key = λ₂·k mod n
            lambda_mul_k(key, SECP256K1_LAMBDA2, k);
            break;
        case 5:  // -φ²(P)          → key = n - λ₂·k mod n
        {
            uint64_t tmp[4];
            lambda_mul_k(tmp, SECP256K1_LAMBDA2, k);
            negate_mod_n(key, tmp);
            break;
        }
        default:
            for (int i = 0; i < 4; i++) key[i] = k[i];
    }

    // Convert little-endian uint64_t[4] → big-endian bytes[32] for hex output
    for (int limb = 0; limb < 4; limb++) {
        int base = (3 - limb) * 8;
        for (int b = 0; b < 8; b++)
            corrected[base + (7 - b)] = (uint8_t)((key[limb] >> (b * 8)) & 0xFF);
    }
}

#define CUDA_CHECK(call) do {                                           \
    cudaError_t e = (call);                                             \
    if (e != cudaSuccess) {                                             \
        fprintf(stderr, "CUDA error %s:%d: %s\n",                      \
                __FILE__, __LINE__, cudaGetErrorString(e));             \
        exit(1);                                                        \
    }                                                                   \
} while (0)

/* ====================================================================
 *  TABLE CACHE — save/load precomputed i*G table to/from disk
 * ==================================================================== */

#define TABLE_CACHE_FILE "brucity_tables.cache"
#define TABLE_CACHE_MAGIC 0x00545242  /* "BRT\0" */
#define TABLE_CACHE_VERSION 1

struct TableCacheHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t grp_size;
    uint32_t half_grp_table;
};

static bool load_table_cache(uint64_t *gx, uint64_t *gy, int half_grp) {
    FILE *f = fopen(TABLE_CACHE_FILE, "rb");
    if (!f) return false;
    TableCacheHeader hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1) { fclose(f); return false; }
    if (hdr.magic != TABLE_CACHE_MAGIC || hdr.version != TABLE_CACHE_VERSION ||
        (int)hdr.half_grp_table != half_grp) {
        fclose(f);
        return false;
    }
    size_t table_bytes = (size_t)half_grp * 4 * sizeof(uint64_t);
    bool ok = (fread(gx, 1, table_bytes, f) == table_bytes) &&
              (fread(gy, 1, table_bytes, f) == table_bytes);
    fclose(f);
    return ok;
}

static void save_table_cache(const uint64_t *gx, const uint64_t *gy, int half_grp) {
    FILE *f = fopen(TABLE_CACHE_FILE, "wb");
    if (!f) return;
    TableCacheHeader hdr = { TABLE_CACHE_MAGIC, TABLE_CACHE_VERSION,
                             (uint32_t)(half_grp * 2), (uint32_t)half_grp };
    fwrite(&hdr, sizeof(hdr), 1, f);
    size_t table_bytes = (size_t)half_grp * 4 * sizeof(uint64_t);
    fwrite(gx, 1, table_bytes, f);
    fwrite(gy, 1, table_bytes, f);
    fclose(f);
}

/* ====================================================================
 *  PRECOMPUTED TABLES (VanitySearch-style Grouped Algorithm)
 * ==================================================================== */

#define GRP_SIZE 1024  // Total keys per thread = GRP_SIZE (HALF_GRP×2 + center)
#define HALF_GRP_TABLE (GRP_SIZE / 2)  // Table entries needed: i*G for i=1..HALF_GRP

// Precomputed multiples of generator G: i*G for i=1..HALF_GRP
// Only HALF_GRP entries needed (kernel uses symmetry: +i and -i share same table point)
__constant__ uint64_t Gx_table[HALF_GRP_TABLE][4];  // x-coordinates of i*G
__constant__ uint64_t Gy_table[HALF_GRP_TABLE][4];  // y-coordinates of i*G

// Precomputed advance point: G_advance = (NUM_STREAMS * blocks * GRP_SIZE) * G
// Used to incrementally update start points between batches (avoiding full ec_mul_G).
__constant__ u256_64 G_ADVANCE_X_64;
__constant__ u256_64 G_ADVANCE_Y_64;

// H160_PREFIX_LOW/HIGH declared earlier (before hash includes)

// Random mode range: constrain random keys to [start, end]
__constant__ int      RANDOM_HAS_RANGE;
__constant__ uint64_t RANDOM_START_KEY[4];
__constant__ uint64_t RANDOM_END_KEY[4];
__constant__ uint64_t RANDOM_RANGE_MASK[4];

static volatile sig_atomic_t g_stop = 0;
static void sigint_handler(int) { g_stop = 1; }

static pthread_mutex_t csv_mutex = PTHREAD_MUTEX_INITIALIZER;

/* ====================================================================
 *  CHECKPOINT / RESUME
 * ==================================================================== */

#define CKPT_FILE "brucity_checkpoint.dat"
#define CKPT_MAGIC 0x504B4342  /* "BCKP" */
#define CKPT_VERSION 1
#define CKPT_INTERVAL_SEC 30

#pragma pack(push, 1)
struct CheckpointHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t num_gpus;
    uint32_t search_mode;
    uint32_t use_random;
    uint32_t has_range;
    uint64_t start_key[4];
    uint64_t end_key[4];
    uint32_t prefix_len;
    char     prefix[64];
    double   elapsed_secs;
    uint32_t num_cpu_threads;
};

struct CheckpointWorker {
    uint64_t cur_key[4];
    uint64_t batch;
    uint64_t total_checked;
    uint32_t total_found;
    uint32_t total_csv_saved;
    uint64_t part_start[4];
    uint64_t part_end[4];
};
#pragma pack(pop)

static bool load_checkpoint(CheckpointHeader *hdr, CheckpointWorker *workers, int max_workers) {
    FILE *f = fopen(CKPT_FILE, "rb");
    if (!f) return false;
    if (fread(hdr, sizeof(*hdr), 1, f) != 1) { fclose(f); return false; }
    if (hdr->magic != CKPT_MAGIC || hdr->version != CKPT_VERSION) {
        fclose(f);
        return false;
    }
    int total = (int)hdr->num_gpus + (int)hdr->num_cpu_threads;
    if (total > max_workers) total = max_workers;
    for (int i = 0; i < total; i++) {
        if (fread(&workers[i], sizeof(CheckpointWorker), 1, f) != 1) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

static void delete_checkpoint() {
    remove(CKPT_FILE);
}

// save_checkpoint defined after GPUContext/CPUContext structs

/* ====================================================================
 *  RNG
 * ==================================================================== */

struct XorShift128Plus {
    uint64_t s0, s1;
};

__device__ __forceinline__ uint64_t xorshift128plus(XorShift128Plus &state) {
    uint64_t s1 = state.s0;
    uint64_t s0 = state.s1;
    state.s0 = s0;
    s1 ^= s1 << 23;
    state.s1 = s1 ^ s0 ^ (s1 >> 18) ^ (s0 >> 5);
    return state.s1 + s0;
}

__device__ __forceinline__ void xorshift_init(XorShift128Plus &state, uint64_t seed, uint64_t seq) {
    state.s0 = seed ^ (seq * 0x9e3779b97f4a7c15ULL);
    state.s1 = seed + (seq * 0x6a09e667f3bcc909ULL);
    for (int i = 0; i < 8; i++) xorshift128plus(state);
}

/* ====================================================================
 *  PRECOMPUTE TABLES KERNEL
 * ==================================================================== */

/**
 * Kernel to precompute multiples of generator G and endomorphism φ(G)
 * Computes i*G and φ(i*G) for i=1..GRP_SIZE
 * This runs once at startup and fills the constant memory tables
 * Each thread computes one multiple: thread i computes i*G and φ(i*G)
 */
__global__ void precompute_generator_multiples(uint64_t *gx_out, uint64_t *gy_out) {
    int idx = blockIdx.x * blockDim.x + threadIdx.x;

    if (idx >= GRP_SIZE) return;

    // Compute (idx+1)*G using repeated point addition
    // Start with G (the generator point)
    u256_64 result_x, result_y;

    if (idx == 0) {
        // 1*G = G (the generator point)
        result_x[0] = GX_64[0];
        result_x[1] = GX_64[1];
        result_x[2] = GX_64[2];
        result_x[3] = GX_64[3];
        result_y[0] = GY_64[0];
        result_y[1] = GY_64[1];
        result_y[2] = GY_64[2];
        result_y[3] = GY_64[3];
    } else {
        // For i*G, use double-and-add algorithm
        // More efficient than i sequential additions
        u256 k;
        uint64_t scalar = (uint64_t)(idx + 1);
        k[0] = scalar;
        k[1] = 0;
        k[2] = 0;
        k[3] = 0;

        // Use ec_mul_G to compute k*G
        ECPoint result;
        #if USE_WINDOWED_MULTIPLY
        ec_mul_G_windowed(result, k);
        #elif USE_MONTGOMERY_LADDER
        ec_mul_G_montgomery_ladder(result, k);
        #else
        ec_mul_G(result, k);
        #endif

        // Convert from Jacobian to affine coordinates
        u256_64 z_inv, z_inv_2, z_inv_3;
        mod_inv_64(z_inv, result.z);
        mod_mul_64(z_inv_2, z_inv, z_inv);
        mod_mul_64(z_inv_3, z_inv_2, z_inv);

        mod_mul_64(result_x, result.x, z_inv_2);
        mod_mul_64(result_y, result.y, z_inv_3);
    }

    // Store i*G in output arrays
    gx_out[idx * 4 + 0] = result_x[0];
    gx_out[idx * 4 + 1] = result_x[1];
    gx_out[idx * 4 + 2] = result_x[2];
    gx_out[idx * 4 + 3] = result_x[3];

    gy_out[idx * 4 + 0] = result_y[0];
    gy_out[idx * 4 + 1] = result_y[1];
    gy_out[idx * 4 + 2] = result_y[2];
    gy_out[idx * 4 + 3] = result_y[3];

}

/* ====================================================================
 *  START POINT PRECOMPUTE KERNEL
 *  Computes bk*G for every block in parallel, stores as affine coords.
 *  Called once per batch (before the main grouped kernel).
 *  Each thread handles one block's start point → no serialisation.
 * ==================================================================== */

__global__ void precompute_start_points_kernel(
    uint64_t *sp_x, uint64_t *sp_y,
    uint64_t base0, uint64_t base1, uint64_t base2, uint64_t base3,
    int num_blocks, int stride)
{
    int bid = blockIdx.x * blockDim.x + threadIdx.x;
    if (bid >= num_blocks) return;

    // Compute 256-bit block key bk = base + bid * stride
    // stride = BATCH_KEYS (keys per thread in the batched kernel)
    uint64_t delta = (uint64_t)bid * stride;
    uint64_t bk0 = base0 + delta;
    uint64_t carry = (bk0 < base0) ? 1ULL : 0ULL;
    uint64_t bk1 = base1 + carry;
    carry = (bk1 < base1) ? 1ULL : 0ULL;
    uint64_t bk2 = base2 + carry;
    carry = (bk2 < base2) ? 1ULL : 0ULL;
    uint64_t bk3 = base3 + carry;

    // Start point = bk*G (center of symmetry group)
    // Host passes base = cur_key + HALF_GRP, stride = GRP_SIZE
    // So bk = cur_key + HALF_GRP + bid * GRP_SIZE = center key for this thread

    u256 k;
#ifdef USE_64BIT_ARITHMETIC
    // u256 = uint64_t[4]; assign each 64-bit limb directly
    k[0] = bk0;
    k[1] = bk1;
    k[2] = bk2;
    k[3] = bk3;
#else
    // u256 = uint32_t[8]; split each 64-bit word into two 32-bit limbs
    k[0] = (uint32_t)(bk0);     k[1] = (uint32_t)(bk0 >> 32);
    k[2] = (uint32_t)(bk1);     k[3] = (uint32_t)(bk1 >> 32);
    k[4] = (uint32_t)(bk2);     k[5] = (uint32_t)(bk2 >> 32);
    k[6] = (uint32_t)(bk3);     k[7] = (uint32_t)(bk3 >> 32);
#endif

    ECPoint sp;
    // Use baseline double-and-add for start point precomputation.
    // The scalar k can be a full 256-bit number; ec_mul_G is correct for all scalars.
    // Consistency with Gx_table: both use the same G (GX/GY constants), so the
    // group arithmetic is consistent regardless of multiplication algorithm.
    ec_mul_G(sp, k);

    // Jacobian → affine
    u256_64 z_inv, z_inv_2, z_inv_3;
    mod_inv_64(z_inv, sp.z);
    mod_sqr_64(z_inv_2, z_inv);
    mod_mul_64(z_inv_3, z_inv_2, z_inv);

    u256_64 ax, ay;
    mod_mul_64(ax, sp.x, z_inv_2);
    mod_mul_64(ay, sp.y, z_inv_3);

    int base = bid * 4;
    sp_x[base + 0] = ax[0]; sp_x[base + 1] = ax[1];
    sp_x[base + 2] = ax[2]; sp_x[base + 3] = ax[3];
    sp_y[base + 0] = ay[0]; sp_y[base + 1] = ay[1];
    sp_y[base + 2] = ay[2]; sp_y[base + 3] = ay[3];
}

/* ====================================================================
 *  INCREMENTAL START POINT ADVANCE KERNEL
 *  Instead of full ec_mul_G (~3456 mod_muls per thread), each thread
 *  adds the precomputed G_advance point (~410 mod_muls: 1 mod_inv + 8 mod_muls).
 *  Called for batch N >= NUM_STREAMS (after first use of each stream).
 * ==================================================================== */

__global__ void advance_start_points_kernel(
    uint64_t *sp_x, uint64_t *sp_y,
    int num_blocks)
{
    int bid = blockIdx.x * blockDim.x + threadIdx.x;
    if (bid >= num_blocks) return;

    // Load current start point
    int base = bid * 4;
    u256_64 sx, sy;
    sx[0] = sp_x[base + 0]; sx[1] = sp_x[base + 1];
    sx[2] = sp_x[base + 2]; sx[3] = sp_x[base + 3];
    sy[0] = sp_y[base + 0]; sy[1] = sp_y[base + 1];
    sy[2] = sp_y[base + 2]; sy[3] = sp_y[base + 3];

    // Load G_advance from constant memory
    u256_64 gax, gay;
    gax[0] = G_ADVANCE_X_64[0]; gax[1] = G_ADVANCE_X_64[1];
    gax[2] = G_ADVANCE_X_64[2]; gax[3] = G_ADVANCE_X_64[3];
    gay[0] = G_ADVANCE_Y_64[0]; gay[1] = G_ADVANCE_Y_64[1];
    gay[2] = G_ADVANCE_Y_64[2]; gay[3] = G_ADVANCE_Y_64[3];

    // Point addition: (nx, ny) = (sx, sy) + (gax, gay)
    // Using affine formula: s = (gay - sy) / (gax - sx), nx = s^2 - sx - gax, ny = s*(sx - nx) - sy
    u256_64 dx, dy, dx_inv, s, s2, nx, ny, temp;
    mod_sub_64(dx, gax, sx);
    mod_sub_64(dy, gay, sy);
    mod_inv_fermat_64(dx_inv, dx);
    mod_mul_64(s, dy, dx_inv);
    mod_sqr_64(s2, s);
    mod_sub_64(nx, s2, sx);
    mod_sub_64(nx, nx, gax);
    mod_sub_64(temp, sx, nx);
    mod_mul_64(ny, s, temp);
    mod_sub_64(ny, ny, sy);

    // Write back
    sp_x[base + 0] = nx[0]; sp_x[base + 1] = nx[1];
    sp_x[base + 2] = nx[2]; sp_x[base + 3] = nx[3];
    sp_y[base + 0] = ny[0]; sp_y[base + 1] = ny[1];
    sp_y[base + 2] = ny[2]; sp_y[base + 3] = ny[3];
}

/* ====================================================================
 *  HELPERS
 * ==================================================================== */

/**
 * Optimization #10: Direct u256_64 to address without intermediate byte conversion
 * Skip the pubkey[33] byte array entirely.
 * 
 * Takes x-coordinate in u256_64 format + version byte, produces address directly.
 * Eliminates 32 shift/mask/store operations per call.
 */
__device__ __noinline__ bool pubkey_to_address_direct_u256_64(
    uint8_t version,
    const uint64_t px[4],
    char address[64]
) {
    // Fused SHA256 + RIPEMD160 + prefix check with early exit
    uint32_t h160_u32[5];
    if (!hash160_check_prefix_direct_u256_64(version, px, h160_u32)) return false;

    // Filter passed — convert h160 to bytes for checksum + Base58 (rare path)
    uint8_t hash160[20];
    #pragma unroll
    for (int i = 0; i < 5; i++) {
        hash160[i*4 + 0] = (uint8_t)(h160_u32[i] >> 24);
        hash160[i*4 + 1] = (uint8_t)(h160_u32[i] >> 16);
        hash160[i*4 + 2] = (uint8_t)(h160_u32[i] >> 8);
        hash160[i*4 + 3] = (uint8_t)h160_u32[i];
    }

    uint8_t payload[25];
    payload[0] = 0x00;
    memcpy(payload + 1, hash160, 20);

    uint8_t checksum_input[21];
    memcpy(checksum_input, payload, 21);
    uint8_t sha_out[32];
    sha256_21_opt(checksum_input, sha_out);
    sha256_32_opt(sha_out, sha_out);
    memcpy(payload + 21, sha_out, 4);

    base58_encode(payload, 25, address, 64);
    return true;
}

/* ── Address match helper — prefix or suffix depending on mode ── */
// mode is passed as kernel parameter to avoid __constant__ read issues
__device__ __forceinline__ bool match_target(
    const char *address, const char *target, int tlen, int mode)
{
    if (mode == 0) {
        // Prefix check: compare first tlen characters
        for (int k = 0; k < tlen; k++) {
            if (address[k] != target[k]) return false;
        }
        return true;
    } else {
        // Suffix check: compare last tlen characters
        int alen = 0;
        while (address[alen] && alen < 40) alen++;
        if (alen < tlen) return false;
        int offset = alen - tlen;
        for (int k = 0; k < tlen; k++) {
            if (address[offset + k] != target[k]) return false;
        }
        return true;
    }
}

/* ====================================================================
 *  CHECK 6 VARIATIONS — reusable device function
 *  Checks P, -P, β·P, -β·P, β²·P, -β²·P for address prefix match.
 *  Used by both the grouped kernel and the batched kernel.
 * ==================================================================== */

__device__ __forceinline__ void check_6_variations(
    const u256_64 px, const u256_64 py, const u256_64 iter_privkey,
    const char *prefix, int prefix_len, int search_mode, int *d_found)
{
    // Variation 0: (px, py) — direct P
    {
        uint8_t version = (py[0] & 1) ? 0x03 : 0x02;
        char address[64];
        if (pubkey_to_address_direct_u256_64(version, px, address)) {
            bool match = match_target(address, prefix, prefix_len, search_mode);
            if (match) {
                int idx = atomicAdd(&g_result_count, 1);
                if (idx < MAX_RESULTS) {
                    for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                    for (int k = 0; k < 4; k++) {
                        g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                        g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                        g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                        g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                    }
                    uint8_t pubkey[33]; pubkey[0] = version;
                    for (int j = 0; j < 4; j++) {
                        int idx_j = 3 - j;
                        pubkey[1+j*8+0]=(px[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(px[idx_j]>>48)&0xFF;
                        pubkey[1+j*8+2]=(px[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(px[idx_j]>>32)&0xFF;
                        pubkey[1+j*8+4]=(px[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(px[idx_j]>>16)&0xFF;
                        pubkey[1+j*8+6]=(px[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(px[idx_j])&0xFF;
                    }
                    for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                    g_results[idx].valid = 1;
                    g_results[idx].variation = 0;
                }
                atomicAdd(d_found, 1);
            }
        }
    }

#if USE_POINT_SYMMETRY
    // Variation 1: (px, -py) — symmetry
    {
        u256_64 py_neg;
        mod_sub_64(py_neg, P_64, py);
        uint8_t version = (py_neg[0] & 1) ? 0x03 : 0x02;
        char address[64];
        if (pubkey_to_address_direct_u256_64(version, px, address)) {
            bool match = match_target(address, prefix, prefix_len, search_mode);
            if (match) {
                int idx = atomicAdd(&g_result_count, 1);
                if (idx < MAX_RESULTS) {
                    for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                    for (int k = 0; k < 4; k++) {
                        g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                        g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                        g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                        g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                    }
                    uint8_t pubkey[33]; pubkey[0] = version;
                    for (int j = 0; j < 4; j++) {
                        int idx_j = 3 - j;
                        pubkey[1+j*8+0]=(px[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(px[idx_j]>>48)&0xFF;
                        pubkey[1+j*8+2]=(px[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(px[idx_j]>>32)&0xFF;
                        pubkey[1+j*8+4]=(px[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(px[idx_j]>>16)&0xFF;
                        pubkey[1+j*8+6]=(px[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(px[idx_j])&0xFF;
                    }
                    for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                    g_results[idx].valid = 1;
                    g_results[idx].variation = 1;
                }
                atomicAdd(d_found, 1);
            }
        }
    }
#endif

#if USE_GLV_ENDOMORPHISM
    // Variation 2: (β·px, py) — GLV
    {
        u256_64 endo_x;
        mod_mul_64(endo_x, px, BETA_64);

        {
            uint8_t version = (py[0] & 1) ? 0x03 : 0x02;
            char address[64];
            if (pubkey_to_address_direct_u256_64(version, endo_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = version;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 2;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }

        // Variation 3: (β·px, -py) — GLV neg
        {
            u256_64 py_neg;
            mod_sub_64(py_neg, P_64, py);
            uint8_t version = (py_neg[0] & 1) ? 0x03 : 0x02;
            char address[64];
            if (pubkey_to_address_direct_u256_64(version, endo_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = version;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 3;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
    }

    // Variation 4: (β²·px, py) — GLV2
    {
        u256_64 endo2_x;
        mod_mul_64(endo2_x, px, BETA2_64);

        {
            uint8_t version = (py[0] & 1) ? 0x03 : 0x02;
            char address[64];
            if (pubkey_to_address_direct_u256_64(version, endo2_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = version;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo2_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo2_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo2_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo2_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo2_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo2_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo2_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo2_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 4;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }

        // Variation 5: (β²·px, -py) — GLV2 neg
        {
            u256_64 py_neg;
            mod_sub_64(py_neg, P_64, py);
            uint8_t version = (py_neg[0] & 1) ? 0x03 : 0x02;
            char address[64];
            if (pubkey_to_address_direct_u256_64(version, endo2_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = version;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo2_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo2_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo2_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo2_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo2_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo2_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo2_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo2_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 5;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
    }
#endif  // USE_GLV_ENDOMORPHISM
}

/* ====================================================================
 *  CHECK 6 VARIATIONS — COMPRESSED (skip py computation)
 *  Hashes both 02+x and 03+x for each x-coordinate (px, β·px, β²·px).
 *  py is NOT computed — version byte determines variation tentatively.
 *  CPU-side correct_privkey_compressed() fixes any wrong parity.
 *  Saves 1 mod_mul + 2 mod_sub per EC point in the main loop.
 *  NO extra parameters → zero register pressure overhead.
 *
 *  Variation encoding: version 02 → even variation (0,2,4)
 *                      version 03 → odd  variation (1,3,5)
 *  CPU verifies parity and flips if needed.
 * ==================================================================== */

__device__ __forceinline__ void check_6_variations_compressed(
    const u256_64 px, const u256_64 iter_privkey,
    const char *prefix, int prefix_len, int search_mode, int *d_found)
{
    // Variation 0/1: (px, ?) — direct P / symmetry -P
    {
        // 02+px → tentative variation 0 (even y)
        char address[64];
        if (pubkey_to_address_direct_u256_64(0x02, px, address)) {
            bool match = match_target(address, prefix, prefix_len, search_mode);
            if (match) {
                int idx = atomicAdd(&g_result_count, 1);
                if (idx < MAX_RESULTS) {
                    for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                    for (int k = 0; k < 4; k++) {
                        g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                        g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                        g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                        g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                    }
                    uint8_t pubkey[33]; pubkey[0] = 0x02;
                    for (int j = 0; j < 4; j++) {
                        int idx_j = 3 - j;
                        pubkey[1+j*8+0]=(px[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(px[idx_j]>>48)&0xFF;
                        pubkey[1+j*8+2]=(px[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(px[idx_j]>>32)&0xFF;
                        pubkey[1+j*8+4]=(px[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(px[idx_j]>>16)&0xFF;
                        pubkey[1+j*8+6]=(px[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(px[idx_j])&0xFF;
                    }
                    for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                    g_results[idx].valid = 1;
                    g_results[idx].variation = 0;
                }
                atomicAdd(d_found, 1);
            }
        }
    }
    {
        // 03+px → tentative variation 1 (odd y)
        char address[64];
        if (pubkey_to_address_direct_u256_64(0x03, px, address)) {
            bool match = match_target(address, prefix, prefix_len, search_mode);
            if (match) {
                int idx = atomicAdd(&g_result_count, 1);
                if (idx < MAX_RESULTS) {
                    for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                    for (int k = 0; k < 4; k++) {
                        g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                        g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                        g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                        g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                    }
                    uint8_t pubkey[33]; pubkey[0] = 0x03;
                    for (int j = 0; j < 4; j++) {
                        int idx_j = 3 - j;
                        pubkey[1+j*8+0]=(px[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(px[idx_j]>>48)&0xFF;
                        pubkey[1+j*8+2]=(px[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(px[idx_j]>>32)&0xFF;
                        pubkey[1+j*8+4]=(px[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(px[idx_j]>>16)&0xFF;
                        pubkey[1+j*8+6]=(px[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(px[idx_j])&0xFF;
                    }
                    for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                    g_results[idx].valid = 1;
                    g_results[idx].variation = 1;
                }
                atomicAdd(d_found, 1);
            }
        }
    }

#if USE_GLV_ENDOMORPHISM
    // Variation 2/3: (β·px, ?) — GLV / GLV neg
    {
        u256_64 endo_x;
        mod_mul_64(endo_x, px, BETA_64);

        {
            char address[64];
            if (pubkey_to_address_direct_u256_64(0x02, endo_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = 0x02;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 2;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
        {
            char address[64];
            if (pubkey_to_address_direct_u256_64(0x03, endo_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = 0x03;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 3;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
    }

    // Variation 4/5: (β²·px, ?) — GLV2 / GLV2 neg
    {
        u256_64 endo2_x;
        mod_mul_64(endo2_x, px, BETA2_64);

        {
            char address[64];
            if (pubkey_to_address_direct_u256_64(0x02, endo2_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = 0x02;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo2_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo2_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo2_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo2_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo2_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo2_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo2_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo2_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 4;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
        {
            char address[64];
            if (pubkey_to_address_direct_u256_64(0x03, endo2_x, address)) {
                bool match = match_target(address, prefix, prefix_len, search_mode);
                if (match) {
                    int idx = atomicAdd(&g_result_count, 1);
                    if (idx < MAX_RESULTS) {
                        for (int k = 0; k < 35; k++) { g_results[idx].address[k] = address[k]; if (!address[k]) break; }
                        for (int k = 0; k < 4; k++) {
                            g_results[idx].privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  g_results[idx].privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
                            g_results[idx].privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; g_results[idx].privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
                            g_results[idx].privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; g_results[idx].privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
                            g_results[idx].privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; g_results[idx].privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
                        }
                        uint8_t pubkey[33]; pubkey[0] = 0x03;
                        for (int j = 0; j < 4; j++) {
                            int idx_j = 3 - j;
                            pubkey[1+j*8+0]=(endo2_x[idx_j]>>56)&0xFF; pubkey[1+j*8+1]=(endo2_x[idx_j]>>48)&0xFF;
                            pubkey[1+j*8+2]=(endo2_x[idx_j]>>40)&0xFF; pubkey[1+j*8+3]=(endo2_x[idx_j]>>32)&0xFF;
                            pubkey[1+j*8+4]=(endo2_x[idx_j]>>24)&0xFF; pubkey[1+j*8+5]=(endo2_x[idx_j]>>16)&0xFF;
                            pubkey[1+j*8+6]=(endo2_x[idx_j]>>8)&0xFF;  pubkey[1+j*8+7]=(endo2_x[idx_j])&0xFF;
                        }
                        for (int k = 0; k < 33; k++) g_results[idx].pubkey[k] = pubkey[k];
                        g_results[idx].valid = 1;
                        g_results[idx].variation = 5;
                    }
                    atomicAdd(d_found, 1);
                }
            }
        }
    }
#endif  // USE_GLV_ENDOMORPHISM
}

/* ====================================================================
 *  SYMMETRY KERNEL (VanitySearch-style ±i*G from shared inverse)
 *
 *  Each thread's start point is at the CENTER of its key group.
 *  For each i=1..HALF_GRP, both S+i*G and S-i*G share the same
 *  delta-x (Gx_table[i] - sx), so we get 2 points per inverse.
 *
 *  Keys per mod_inv:  GRP_SIZE (= 2 * HALF_GRP)
 *  Old batched kernel: BATCH_KEYS (128)
 *  Improvement:        2× keys per mod_inv → ~2× throughput boost
 * ==================================================================== */

#define HALF_GRP (GRP_SIZE / 2)

__global__ void vanity_search_symmetry_kernel(
    const char *prefix,
    int prefix_len,
    int search_mode,
    int *d_found,
    uint64_t base0, uint64_t base1, uint64_t base2, uint64_t base3,
    const uint64_t * __restrict__ d_sp_x,
    const uint64_t * __restrict__ d_sp_y
) {
    int gid = blockIdx.x * blockDim.x + threadIdx.x;

    // Load precomputed center point for this thread
    // center_point = (base + gid * GRP_SIZE + HALF_GRP) * G
    int sp_base = gid * 4;
    u256_64 sx, sy;
    sx[0] = d_sp_x[sp_base + 0]; sx[1] = d_sp_x[sp_base + 1];
    sx[2] = d_sp_x[sp_base + 2]; sx[3] = d_sp_x[sp_base + 3];
    sy[0] = d_sp_y[sp_base + 0]; sy[1] = d_sp_y[sp_base + 1];
    sy[2] = d_sp_y[sp_base + 2]; sy[3] = d_sp_y[sp_base + 3];

    // ── Forward pass: cumulative product of dx[i] = Gx_table[i] - sx ──
    // dx_arr ELIMINATED: recomputed in backward pass (saves 12 KB stack / thread)
    u256_64 products[HALF_GRP + 1];
    u256_64_set_one(products[0]);

    for (int i = 0; i < HALF_GRP; i++) {
        u256_64 gx_i, dx;
        gx_i[0] = Gx_table[i][0]; gx_i[1] = Gx_table[i][1];
        gx_i[2] = Gx_table[i][2]; gx_i[3] = Gx_table[i][3];
        mod_sub_64(dx, gx_i, sx);
        mod_mul_64(products[i + 1], products[i], dx);
    }

    // Skip if any dx is zero (center coincides with a table point)
    if (u256_64_is_zero(products[HALF_GRP])) return;

    u256_64 inv;
    mod_inv_fermat_64(inv, products[HALF_GRP]);

    // Center private key: base + gid * GRP_SIZE + HALF_GRP
    uint64_t ctr0, ctr1, ctr2, ctr3;
    {
        uint64_t offset = (uint64_t)gid * GRP_SIZE + HALF_GRP;
        ctr0 = base0 + offset;
        uint64_t c = (ctr0 < base0) ? 1ULL : 0ULL;
        ctr1 = base1 + c; c = (ctr1 < base1) ? 1ULL : 0ULL;
        ctr2 = base2 + c; c = (ctr2 < base2) ? 1ULL : 0ULL;
        ctr3 = base3 + c;
    }

    // Check center point directly (no field ops needed — already have sx, sy)
    {
        u256_64 center_pk;
        center_pk[0] = ctr0; center_pk[1] = ctr1;
        center_pk[2] = ctr2; center_pk[3] = ctr3;
        check_6_variations(sx, sy, center_pk, prefix, prefix_len, search_mode, d_found);
    }

    // ── Backward pass with symmetry: 2 points per inverse ──
    for (int i = HALF_GRP - 1; i >= 0; i--) {
        // Load table point once (used for dx recompute + both directions)
        u256_64 gx_i, gy_i;
        gx_i[0] = Gx_table[i][0]; gx_i[1] = Gx_table[i][1];
        gx_i[2] = Gx_table[i][2]; gx_i[3] = Gx_table[i][3];
        gy_i[0] = Gy_table[i][0]; gy_i[1] = Gy_table[i][1];
        gy_i[2] = Gy_table[i][2]; gy_i[3] = Gy_table[i][3];

        // Recompute dx (cheap mod_sub, avoids 12 KB dx_arr stack)
        u256_64 dx;
        mod_sub_64(dx, gx_i, sx);

        // Extract individual inverse from batch
        u256_64 dx_inv;
        mod_mul_64(dx_inv, inv, products[i]);
        mod_mul_64(inv, inv, dx);

        // ── POSITIVE direction: center + (i+1) ──
        // Point = center_point + (i+1)*G
        // Skip py computation — hash both parities, recover py lazily on match
        {
            u256_64 dy, s, s2, px;
            mod_sub_64(dy, gy_i, sy);           // dy = Gy[i] - sy
            mod_mul_64(s, dy, dx_inv);           // s = dy / dx
            mod_sqr_64(s2, s);
            mod_sub_64(px, s2, sx);
            mod_sub_64(px, px, gx_i);            // px = s² - sx - Gx[i]
            // py = s*(Gx[i]-px) - Gy[i]  ← SKIPPED (recovered lazily on match)

            u256_64 pk;
            uint64_t add_val = (uint64_t)(i + 1);
            pk[0] = ctr0 + add_val;
            uint64_t c = (pk[0] < ctr0) ? 1ULL : 0ULL;
            pk[1] = ctr1 + c; c = (pk[1] < ctr1) ? 1ULL : 0ULL;
            pk[2] = ctr2 + c; c = (pk[2] < ctr2) ? 1ULL : 0ULL;
            pk[3] = ctr3 + c;

            check_6_variations_compressed(px, pk, prefix, prefix_len, search_mode, d_found);
        }

        // ── NEGATIVE direction: center - (i+1) ──
        // Point = center_point - (i+1)*G = center_point + (-(i+1)*G)
        // -(i+1)*G has coords (Gx[i], P - Gy[i]) — same x, negated y
        // So dx is the SAME → reuse dx_inv!
        // Skip py computation — hash both parities directly
        {
            u256_64 neg_gy, dy, s, s2, px;
            mod_sub_64(neg_gy, P_64, gy_i);     // -Gy[i] = P - Gy[i]
            mod_sub_64(dy, neg_gy, sy);          // dy = -Gy[i] - sy
            mod_mul_64(s, dy, dx_inv);           // same dx_inv!
            mod_sqr_64(s2, s);
            mod_sub_64(px, s2, sx);
            mod_sub_64(px, px, gx_i);            // px = s² - sx - Gx[i]
            // py SKIPPED — both parities hashed in check function

            u256_64 pk;
            uint64_t sub_val = (uint64_t)(i + 1);
            pk[0] = ctr0 - sub_val;
            uint64_t borrow = (sub_val > ctr0) ? 1ULL : 0ULL;
            pk[1] = ctr1 - borrow; borrow = (pk[1] > ctr1) ? 1ULL : 0ULL;
            pk[2] = ctr2 - borrow; borrow = (pk[2] > ctr2) ? 1ULL : 0ULL;
            pk[3] = ctr3 - borrow;

            check_6_variations_compressed(px, pk, prefix, prefix_len, search_mode, d_found);
        }
    }
}

/* ====================================================================
 *  HOST MAIN
 * ==================================================================== */

/* ── Immediate save helper ────────────────────────────────────────────*/
// Saves results[from..to) to CSV and prints to console.
// Returns number of entries actually saved.
// range_lo / range_hi: uint64_t[4] LE limbs. Pass NULL to skip range filtering.
static int save_new_matches(FoundResult *buf, int from, int to,
                             const uint64_t *range_lo, const uint64_t *range_hi,
                             int *dropped_glv) {
    FILE *fp = fopen("brucity_addresses.csv", "a");
    if (!fp) {
        fp = fopen("brucity_addresses.csv", "w");
        if (fp) fprintf(fp, "address,privkey_hex,pubkey_hex,wif\n");
    }
    if (!fp) return 0;

    int n = 0;
    for (int i = from; i < to; i++) {
        if (!buf[i].valid) continue;

        // CPU-verified correction: try all 6 variations, find the one that matches
        uint8_t corr[32];
        {
            int found_var = -1;
            for (int var = 0; var < 6 && found_var < 0; var++) {
                uint8_t trial[32];
                correct_privkey(trial, buf[i].privkey, var);
                uint64_t ck[4] = {0};
                for (int limb = 0; limb < 4; limb++)
                    for (int b = 0; b < 8; b++)
                        ck[limb] |= ((uint64_t)trial[(3-limb)*8 + (7-b)]) << (b * 8);
                uint64_t vx[4], vy[4];
                cpu_ec_mul_G(vx, vy, ck);
                // Convert vx to big-endian bytes
                uint8_t vx_be[32];
                for (int limb = 0; limb < 4; limb++) {
                    int base = (3 - limb) * 8;
                    for (int b = 0; b < 8; b++)
                        vx_be[base + (7 - b)] = (uint8_t)((vx[limb] >> (b * 8)) & 0xFF);
                }
                // Match both x-coordinate AND version byte (y parity)
                uint8_t actual_ver = (vy[0] & 1) ? 0x03 : 0x02;
                if (memcmp(vx_be, buf[i].pubkey + 1, 32) == 0 &&
                    actual_ver == buf[i].pubkey[0]) {
                    memcpy(corr, trial, 32);
                    buf[i].variation = var;
                    found_var = var;
                }
            }
            if (found_var < 0) {
                if (dropped_glv) (*dropped_glv)++;
                continue;
            }
        }

        /* Range check: corr is big-endian bytes → convert to LE limbs */
        if (range_lo) {
            uint64_t key_limbs[4];
            for (int j = 0; j < 4; j++) {
                int base = 24 - j*8;
                key_limbs[j] = ((uint64_t)corr[base+7])      |
                               ((uint64_t)corr[base+6] <<  8) |
                               ((uint64_t)corr[base+5] << 16) |
                               ((uint64_t)corr[base+4] << 24) |
                               ((uint64_t)corr[base+3] << 32) |
                               ((uint64_t)corr[base+2] << 40) |
                               ((uint64_t)corr[base+1] << 48) |
                               ((uint64_t)corr[base+0] << 56);
            }
            if (!u256_cmp_gte(key_limbs, range_lo)) continue;           /* key < start → skip */
            if (range_hi && !u256_cmp_gte(range_hi, key_limbs)) continue; /* key > end   → skip */
        }

        char hex[65];
        for (int j = 0; j < 32; j++) sprintf(hex + j*2, "%02x", corr[j]);
        hex[64] = 0;

        char pubhex[67];
        for (int j = 0; j < 33; j++) sprintf(pubhex + j*2, "%02x", buf[i].pubkey[j]);
        pubhex[66] = 0;

        fprintf(fp, "%s,%s,%s,WIF_%s\n", buf[i].address, hex, pubhex, hex);
        printf("\n\n🎯 TROVATO! Indirizzo: %s\n   Privkey:  %s\n   Publickey: %s\n   Salvato: brucity_addresses.csv\n\n",
               buf[i].address, hex, pubhex);
        fflush(stdout);
        n++;
    }
    fclose(fp);
    return n;
}

/* ====================================================================
 *  MULTI-GPU SUPPORT — GPUContext + Keyspace Partitioning
 * ==================================================================== */

struct GPUContext {
    int gpu_id;
    char gpu_name[256];
    int num_sms;

    // Grid config (per-GPU, depends on SM count)
    int blocks;
    int threads_per_block;
    int total_groups;
    int keys_stride;

    // Keyspace partition
    uint64_t part_start[4];
    uint64_t part_end[4];
    uint64_t cur_key[4];

    // Stats (updated by worker, read by main for display)
    volatile uint64_t total_checked;
    volatile int total_found;
    volatile uint64_t batch;
    int dropped_glv;
    int total_csv_saved;

    // State
    volatile int running;  // 1 while worker is active, 0 when done

    // Shared config (set by main before thread spawn)
    char prefix[64];   // target string (prefix or suffix depending on search_mode)
    int prefix_len;    // length of target string
    int search_mode;   // 0 = prefix search, 1 = suffix search
    int use_random;
    bool has_range;
    uint64_t config_start_key[4];  // original from config (for range filter)
    uint64_t config_end_key[4];

    // H160 prefix bounds (same for all GPUs)
    uint64_t h160_low;
    uint64_t h160_high;

    // Random range config
    int random_has_range;
    uint64_t random_start[4];
    uint64_t random_end[4];
    uint64_t random_mask[4];

    // Shared precomputed data (read-only pointers, owned by main)
    uint64_t *h_gx_table;
    uint64_t *h_gy_table;
    uint64_t stride_gx[4];
    uint64_t stride_gy[4];

    // Checkpoint/resume
    bool resuming;
};

/* ── CPUContext placeholder (fleshed out in CPU hybrid section) ── */
struct CPUContext {
    int thread_id;
    uint64_t part_start[4];
    uint64_t part_end[4];
    uint64_t cur_key[4];
    volatile uint64_t total_checked;
    volatile int total_found;
    volatile uint64_t batch;
    int total_csv_saved;
    int dropped_glv;
    volatile int running;
    bool resuming;

    char prefix[64];
    int prefix_len;
    int search_mode;
    int use_random;
    bool has_range;
    uint64_t config_start_key[4];
    uint64_t config_end_key[4];

    uint64_t h160_low;
    uint64_t h160_high;

    uint64_t *h_gx_table;
    uint64_t *h_gy_table;
    uint64_t stride_gx[4];
    uint64_t stride_gy[4];
};

/* ── save_checkpoint (needs GPUContext + CPUContext) ── */
static void save_checkpoint(GPUContext *gpu_ctxs, int num_gpus,
                            CPUContext *cpu_ctxs, int num_cpu,
                            double elapsed) {
    FILE *f = fopen(CKPT_FILE ".tmp", "wb");
    if (!f) return;

    CheckpointHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = CKPT_MAGIC;
    hdr.version = CKPT_VERSION;
    hdr.num_gpus = (uint32_t)num_gpus;
    hdr.search_mode = (uint32_t)gpu_ctxs[0].search_mode;
    hdr.use_random = (uint32_t)gpu_ctxs[0].use_random;
    hdr.has_range = gpu_ctxs[0].has_range ? 1u : 0u;
    memcpy(hdr.start_key, gpu_ctxs[0].config_start_key, 32);
    memcpy(hdr.end_key,   gpu_ctxs[0].config_end_key, 32);
    hdr.prefix_len = (uint32_t)gpu_ctxs[0].prefix_len;
    memcpy(hdr.prefix, gpu_ctxs[0].prefix, 64);
    hdr.elapsed_secs = elapsed;
    hdr.num_cpu_threads = (uint32_t)num_cpu;
    fwrite(&hdr, sizeof(hdr), 1, f);

    for (int i = 0; i < num_gpus; i++) {
        CheckpointWorker cw;
        memcpy(cw.cur_key, (const void*)gpu_ctxs[i].cur_key, 32);
        cw.batch = gpu_ctxs[i].batch;
        cw.total_checked = gpu_ctxs[i].total_checked;
        cw.total_found = (uint32_t)gpu_ctxs[i].total_found;
        cw.total_csv_saved = (uint32_t)gpu_ctxs[i].total_csv_saved;
        memcpy(cw.part_start, gpu_ctxs[i].part_start, 32);
        memcpy(cw.part_end, gpu_ctxs[i].part_end, 32);
        fwrite(&cw, sizeof(cw), 1, f);
    }

    for (int i = 0; i < num_cpu; i++) {
        CheckpointWorker cw;
        memcpy(cw.cur_key, (const void*)cpu_ctxs[i].cur_key, 32);
        cw.batch = cpu_ctxs[i].batch;
        cw.total_checked = cpu_ctxs[i].total_checked;
        cw.total_found = (uint32_t)cpu_ctxs[i].total_found;
        cw.total_csv_saved = (uint32_t)cpu_ctxs[i].total_csv_saved;
        memcpy(cw.part_start, cpu_ctxs[i].part_start, 32);
        memcpy(cw.part_end, cpu_ctxs[i].part_end, 32);
        fwrite(&cw, sizeof(cw), 1, f);
    }

    fclose(f);
    rename(CKPT_FILE ".tmp", CKPT_FILE);
}

/* ── 256-bit unsigned arithmetic helpers for keyspace partitioning ─── */

// result = a - b  (assumes a >= b)
static void host_u256_sub(uint64_t *result, const uint64_t *a, const uint64_t *b) {
    uint64_t borrow = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t prev = a[i];
        uint64_t sub1 = prev - borrow;
        uint64_t b1 = (sub1 > prev) ? 1ULL : 0ULL;
        result[i] = sub1 - b[i];
        uint64_t b2 = (result[i] > sub1) ? 1ULL : 0ULL;
        borrow = b1 | b2;
    }
}

// result = a * m  (256-bit × 64-bit → 256-bit, truncated)
static void u256_mul_small(uint64_t *result, const uint64_t *a, uint64_t m) {
    unsigned __int128 carry = 0;
    for (int i = 0; i < 4; i++) {
        unsigned __int128 prod = (unsigned __int128)a[i] * m + carry;
        result[i] = (uint64_t)prod;
        carry = prod >> 64;
    }
}

// result = a / d  (256-bit ÷ 64-bit → 256-bit quotient)
static void u256_div_small(uint64_t *result, const uint64_t *a, uint64_t d) {
    unsigned __int128 rem = 0;
    for (int i = 3; i >= 0; i--) {
        unsigned __int128 cur = (rem << 64) | a[i];
        result[i] = (uint64_t)(cur / d);
        rem = cur % d;
    }
}

// result = a + b  (256-bit, no modular reduction)
static void host_u256_add(uint64_t *result, const uint64_t *a, const uint64_t *b) {
    unsigned __int128 carry = 0;
    for (int i = 0; i < 4; i++) {
        unsigned __int128 t = (unsigned __int128)a[i] + b[i] + carry;
        result[i] = (uint64_t)t;
        carry = t >> 64;
    }
}

// Partition keyspace [start, end] evenly among num_gpus GPUs.
// GPU gpu_index gets [part_start, part_end).
// Last GPU gets the remainder to ensure full coverage.
static void u256_partition(const uint64_t *start, const uint64_t *end,
                           int num_gpus, int gpu_index,
                           uint64_t *part_start, uint64_t *part_end) {
    uint64_t range[4];
    host_u256_sub(range, end, start);

    uint64_t chunk[4];
    u256_div_small(chunk, range, (uint64_t)num_gpus);

    uint64_t offset[4];
    u256_mul_small(offset, chunk, (uint64_t)gpu_index);

    // part_start = start + offset
    host_u256_add(part_start, start, offset);

    if (gpu_index == num_gpus - 1) {
        // Last GPU: go all the way to end
        memcpy(part_end, end, 32);
    } else {
        // part_end = part_start + chunk
        host_u256_add(part_end, part_start, chunk);
    }
}

/* ====================================================================
 *  GPU WORKER THREAD — one per GPU
 *
 *  Each thread calls cudaSetDevice() first, then allocates memory,
 *  uploads constant memory, and runs the main search loop independently.
 *  __constant__ and __device__ variables are per-device in CUDA runtime.
 * ==================================================================== */

static void *gpu_worker(void *arg) {
    GPUContext *ctx = (GPUContext *)arg;
    CUDA_CHECK(cudaSetDevice(ctx->gpu_id));

    // GPU tuning (per-device)
    CUDA_CHECK(cudaDeviceSetCacheConfig(cudaFuncCachePreferL1));
    CUDA_CHECK(cudaDeviceSetLimit(cudaLimitStackSize, 49152));

    // Query device properties + occupancy
    cudaDeviceProp gpuProp;
    CUDA_CHECK(cudaGetDeviceProperties(&gpuProp, ctx->gpu_id));
    strncpy(ctx->gpu_name, gpuProp.name, 255);
    ctx->gpu_name[255] = '\0';
    ctx->num_sms = gpuProp.multiProcessorCount;

    int maxBlocksPerSM = 0;
    {
        size_t dynamic_smem = 0;
        cudaOccupancyMaxActiveBlocksPerMultiprocessor(
            &maxBlocksPerSM, vanity_search_symmetry_kernel, BATCHED_THREADS_PER_BLOCK, dynamic_smem);
        if (maxBlocksPerSM < 1) maxBlocksPerSM = 2;
    }

    int numSMs = gpuProp.multiProcessorCount;
    int optimal_blocks = numSMs * maxBlocksPerSM * 8;
    if (optimal_blocks < 256) optimal_blocks = 256;
    if (numSMs > 0)
        optimal_blocks = ((optimal_blocks + numSMs - 1) / numSMs) * numSMs;

    ctx->blocks = optimal_blocks;
    ctx->threads_per_block = BATCHED_THREADS_PER_BLOCK;
    ctx->total_groups = ctx->blocks * ctx->threads_per_block;
    ctx->keys_stride = GRP_SIZE;

    printf("[GPU %d] %s (%d SMs, %d blocks/SM, grid: %d blocks x %d threads = %d groups)\n",
           ctx->gpu_id, ctx->gpu_name, numSMs, maxBlocksPerSM,
           ctx->blocks, ctx->threads_per_block, ctx->total_groups);
    fflush(stdout);

    // ── Upload constant memory (per-device: cudaMemcpyToSymbol targets current device) ──
    CUDA_CHECK(cudaMemcpyToSymbol(Gx_table, ctx->h_gx_table, HALF_GRP_TABLE * 4 * sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(Gy_table, ctx->h_gy_table, HALF_GRP_TABLE * 4 * sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(H160_PREFIX_LOW,  &ctx->h160_low,  sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(H160_PREFIX_HIGH, &ctx->h160_high, sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(SEARCH_MODE,      &ctx->search_mode, sizeof(int)));
    CUDA_CHECK(cudaMemcpyToSymbol(RANDOM_HAS_RANGE,  &ctx->random_has_range, sizeof(int)));
    CUDA_CHECK(cudaMemcpyToSymbol(RANDOM_START_KEY,   ctx->random_start,  4 * sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(RANDOM_END_KEY,     ctx->random_end,    4 * sizeof(uint64_t)));
    CUDA_CHECK(cudaMemcpyToSymbol(RANDOM_RANGE_MASK,  ctx->random_mask,   4 * sizeof(uint64_t)));

    // Compute G_advance for this GPU (depends on grid size which may vary per GPU)
    {
        uint64_t advance_scalar = (uint64_t)NUM_STREAMS * ctx->total_groups * ctx->keys_stride;
        uint64_t h_adv_x[4], h_adv_y[4];
        uint64_t adv_k[4] = {advance_scalar, 0, 0, 0};
        cpu_ec_mul_G(h_adv_x, h_adv_y, adv_k);
        CUDA_CHECK(cudaMemcpyToSymbol(G_ADVANCE_X_64, h_adv_x, sizeof(u256_64)));
        CUDA_CHECK(cudaMemcpyToSymbol(G_ADVANCE_Y_64, h_adv_y, sizeof(u256_64)));
    }

    // ── Allocate device memory ──
    char *d_prefix;
    int *d_results[NUM_STREAMS];
    int *h_results[NUM_STREAMS];
    uint64_t *d_sp_x[NUM_STREAMS], *d_sp_y[NUM_STREAMS];

    for (int i = 0; i < NUM_STREAMS; i++) {
        CUDA_CHECK(cudaMalloc(&d_sp_x[i], (size_t)ctx->total_groups * 4 * sizeof(uint64_t)));
        CUDA_CHECK(cudaMalloc(&d_sp_y[i], (size_t)ctx->total_groups * 4 * sizeof(uint64_t)));
    }

    CUDA_CHECK(cudaMalloc(&d_prefix, 64));
    CUDA_CHECK(cudaMemcpy(d_prefix, ctx->prefix, ctx->prefix_len + 1, cudaMemcpyHostToDevice));

    cudaStream_t streams[NUM_STREAMS];
    for (int i = 0; i < NUM_STREAMS; i++) {
        CUDA_CHECK(cudaStreamCreate(&streams[i]));
        CUDA_CHECK(cudaMalloc(&d_results[i], sizeof(int)));
        CUDA_CHECK(cudaMallocHost(&h_results[i], sizeof(int)));
        *h_results[i] = 0;
        CUDA_CHECK(cudaMemcpy(d_results[i], h_results[i], sizeof(int), cudaMemcpyHostToDevice));
    }

    // Init current key from partition start (skip if resuming — main already set cur_key)
    if (!ctx->resuming) {
        memcpy(ctx->cur_key, ctx->part_start, 32);
        if (ctx->use_random) {
            generate_random_base_key(ctx->cur_key, ctx->part_start, ctx->part_end, ctx->has_range);
        }
    }

    // Reset device result counter
    int zero = 0;
    CUDA_CHECK(cudaMemcpyToSymbol(g_result_count, &zero, sizeof(int)));

    FoundResult *h_match_buf = (FoundResult*)malloc(sizeof(FoundResult) * MAX_RESULTS);
    int device_saved = 0;

    bool stream_initialized[NUM_STREAMS];
    for (int i = 0; i < NUM_STREAMS; i++) stream_initialized[i] = false;

    if (!ctx->resuming) {
        ctx->batch = 0;
        ctx->total_checked = 0;
        ctx->total_found = 0;
        ctx->dropped_glv = 0;
        ctx->total_csv_saved = 0;
    }

    // ── Main search loop ──
    while (!g_stop) {
        int stream_idx = ctx->batch % NUM_STREAMS;

        CUDA_CHECK(cudaStreamSynchronize(streams[stream_idx]));

        // Count keys from completed batch (skip first NUM_STREAMS warm-up iterations)
        if (ctx->batch >= NUM_STREAMS) {
            uint64_t keys_this_batch = (uint64_t)ctx->total_groups * ctx->keys_stride;
#if USE_POINT_SYMMETRY
            keys_this_batch *= 2;
#endif
#if USE_GLV_ENDOMORPHISM
            keys_this_batch *= 3;
#endif
            ctx->total_checked += keys_this_batch;
        }

        CUDA_CHECK(cudaMemcpyAsync(h_results[stream_idx], d_results[stream_idx],
                                   sizeof(int), cudaMemcpyDeviceToHost, streams[stream_idx]));
        CUDA_CHECK(cudaStreamSynchronize(streams[stream_idx]));

        ctx->total_found += *h_results[stream_idx];

        // ── Immediate save: as soon as new matches appear ──
        if (ctx->total_found > device_saved) {
            int dev_count = 0;
            cudaMemcpyFromSymbol(&dev_count, g_result_count, sizeof(int));
            int to_copy = (dev_count > MAX_RESULTS) ? MAX_RESULTS : dev_count;
            if (to_copy > device_saved) {
                cudaMemcpyFromSymbol(
                    h_match_buf + device_saved, g_results,
                    sizeof(FoundResult) * (to_copy - device_saved),
                    (size_t)device_saved * sizeof(FoundResult),
                    cudaMemcpyDeviceToHost);

                pthread_mutex_lock(&csv_mutex);
                int saved = save_new_matches(h_match_buf, device_saved, to_copy,
                                 ctx->has_range ? ctx->config_start_key : NULL,
                                 ctx->has_range ? ctx->config_end_key   : NULL,
                                 &ctx->dropped_glv);
                pthread_mutex_unlock(&csv_mutex);

                ctx->total_csv_saved += saved;
                device_saved = to_copy;
            }
            if (dev_count >= (MAX_RESULTS * 3 / 4)) {
                cudaDeviceSynchronize();
                int z = 0;
                cudaMemcpyToSymbol(g_result_count, &z, sizeof(int));
                device_saved = 0;
            }
        }

        *h_results[stream_idx] = 0;
        CUDA_CHECK(cudaMemcpyAsync(d_results[stream_idx], h_results[stream_idx],
                                   sizeof(int), cudaMemcpyHostToDevice, streams[stream_idx]));

        // Random mode: re-randomize every RERANDOM_INTERVAL batches
        if (ctx->use_random && ctx->batch > 0 && (ctx->batch % RERANDOM_INTERVAL) == 0) {
            cudaDeviceSynchronize();
            generate_random_base_key(ctx->cur_key, ctx->part_start, ctx->part_end, ctx->has_range);
            for (int s = 0; s < NUM_STREAMS; s++) stream_initialized[s] = false;
        }

        // End of range check (incremental mode)
        if (!ctx->use_random && ctx->has_range && u256_cmp_gte(ctx->cur_key, ctx->part_end)) {
            break;
        }

        // ── Start point computation ──
        int sp_launch_blocks = (ctx->total_groups + 255) / 256;
        if (!stream_initialized[stream_idx]) {
            // CPU-computed center points (GPU ec_mul_G is unreliable)
            uint64_t adj_key[4];
            memcpy(adj_key, ctx->cur_key, 32);
            u256_add_u64_ip(adj_key, GRP_SIZE / 2);

            uint64_t first_x[4], first_y[4];
            cpu_ec_mul_G(first_x, first_y, adj_key);

            uint64_t *h_sp_x = (uint64_t*)malloc(ctx->total_groups * 4 * sizeof(uint64_t));
            uint64_t *h_sp_y = (uint64_t*)malloc(ctx->total_groups * 4 * sizeof(uint64_t));
            cpu_compute_center_points(h_sp_x, h_sp_y, first_x, first_y,
                                      ctx->stride_gx, ctx->stride_gy, ctx->total_groups);

            CUDA_CHECK(cudaMemcpyAsync(d_sp_x[stream_idx], h_sp_x,
                       ctx->total_groups * 4 * sizeof(uint64_t), cudaMemcpyHostToDevice, streams[stream_idx]));
            CUDA_CHECK(cudaMemcpyAsync(d_sp_y[stream_idx], h_sp_y,
                       ctx->total_groups * 4 * sizeof(uint64_t), cudaMemcpyHostToDevice, streams[stream_idx]));

            free(h_sp_x);
            free(h_sp_y);
            stream_initialized[stream_idx] = true;
        } else {
            // Incremental: GPU affine point addition (reliable, no ec_mul_G)
            advance_start_points_kernel<<<sp_launch_blocks, 256, 0, streams[stream_idx]>>>(
                d_sp_x[stream_idx], d_sp_y[stream_idx],
                ctx->total_groups);
        }

        vanity_search_symmetry_kernel<<<ctx->blocks, ctx->threads_per_block, 0, streams[stream_idx]>>>(
            d_prefix, ctx->prefix_len, ctx->search_mode, d_results[stream_idx],
            ctx->cur_key[0], ctx->cur_key[1], ctx->cur_key[2], ctx->cur_key[3],
            d_sp_x[stream_idx], d_sp_y[stream_idx]);

        // Advance cur_key
        uint64_t keys_per_batch = (uint64_t)ctx->total_groups * ctx->keys_stride;
        u256_add_u64_ip(ctx->cur_key, keys_per_batch);

        CUDA_CHECK(cudaMemcpyAsync(h_results[stream_idx], d_results[stream_idx],
                                   sizeof(int), cudaMemcpyDeviceToHost, streams[stream_idx]));

        ctx->batch++;
    }

    // ── Final flush: save remaining results ──
    cudaDeviceSynchronize();
    {
        int dev_count = 0;
        cudaMemcpyFromSymbol(&dev_count, g_result_count, sizeof(int));
        int to_copy = (dev_count > MAX_RESULTS) ? MAX_RESULTS : dev_count;
        if (to_copy > device_saved) {
            cudaMemcpyFromSymbol(
                h_match_buf + device_saved, g_results,
                sizeof(FoundResult) * (to_copy - device_saved),
                (size_t)device_saved * sizeof(FoundResult),
                cudaMemcpyDeviceToHost);
            pthread_mutex_lock(&csv_mutex);
            int saved = save_new_matches(h_match_buf, device_saved, to_copy,
                             ctx->has_range ? ctx->config_start_key : NULL,
                             ctx->has_range ? ctx->config_end_key   : NULL,
                             &ctx->dropped_glv);
            pthread_mutex_unlock(&csv_mutex);
            ctx->total_csv_saved += saved;
        }
    }

    // Cleanup
    free(h_match_buf);
    for (int i = 0; i < NUM_STREAMS; i++) {
        cudaFree(d_sp_x[i]);
        cudaFree(d_sp_y[i]);
        cudaStreamDestroy(streams[i]);
        cudaFree(d_results[i]);
        cudaFreeHost(h_results[i]);
    }
    cudaFree(d_prefix);

    ctx->running = 0;
    return NULL;
}

/* ====================================================================
 *  CPU HASH FUNCTIONS (host-side SHA256 + RIPEMD160 + Base58)
 * ==================================================================== */

static const uint32_t cpu_sha256_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

static inline uint32_t cpu_rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void cpu_sha256(const uint8_t *msg, size_t len, uint8_t out[32]) {
    uint32_t h0=0x6a09e667,h1=0xbb67ae85,h2=0x3c6ef372,h3=0xa54ff53a,
             h4=0x510e527f,h5=0x9b05688c,h6=0x1f83d9ab,h7=0x5be0cd19;

    // Pad: msg + 0x80 + zeros + 64-bit big-endian length
    size_t padded_len = ((len + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t*)calloc(padded_len, 1);
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    uint64_t bitlen = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) buf[padded_len - 1 - i] = (uint8_t)(bitlen >> (i * 8));

    for (size_t off = 0; off < padded_len; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)buf[off+i*4]<<24)|((uint32_t)buf[off+i*4+1]<<16)|
                   ((uint32_t)buf[off+i*4+2]<<8)|buf[off+i*4+3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = cpu_rotr32(w[i-15],7)^cpu_rotr32(w[i-15],18)^(w[i-15]>>3);
            uint32_t s1 = cpu_rotr32(w[i-2],17)^cpu_rotr32(w[i-2],19)^(w[i-2]>>10);
            w[i] = w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,hh=h7;
        for (int i = 0; i < 64; i++) {
            uint32_t S1=cpu_rotr32(e,6)^cpu_rotr32(e,11)^cpu_rotr32(e,25);
            uint32_t ch=(e&f)^(~e&g);
            uint32_t t1=hh+S1+ch+cpu_sha256_k[i]+w[i];
            uint32_t S0=cpu_rotr32(a,2)^cpu_rotr32(a,13)^cpu_rotr32(a,22);
            uint32_t maj=(a&b)^(a&c)^(b&c);
            uint32_t t2=S0+maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=hh;
    }
    free(buf);
    uint32_t hv[8] = {h0,h1,h2,h3,h4,h5,h6,h7};
    for (int i = 0; i < 8; i++) {
        out[i*4]=(uint8_t)(hv[i]>>24); out[i*4+1]=(uint8_t)(hv[i]>>16);
        out[i*4+2]=(uint8_t)(hv[i]>>8); out[i*4+3]=(uint8_t)hv[i];
    }
}

static void cpu_ripemd160(const uint8_t *msg, size_t len, uint8_t out[20]) {
    static const int rl[80] = {
        0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
        7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8,
        3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12,
        1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2,
        4,0,5,9,7,12,2,10,14,1,3,8,11,6,15,13};
    static const int sl[80] = {
        11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8,
        7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12,
        11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5,
        11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12,
        9,15,5,11,6,8,13,12,5,12,13,14,11,8,5,6};
    static const int rr[80] = {
        5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12,
        6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2,
        15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13,
        8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14,
        12,15,10,4,1,5,8,7,6,2,13,14,0,3,9,11};
    static const int sr[80] = {
        8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6,
        9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11,
        9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5,
        15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8,
        8,5,12,9,12,5,14,6,8,13,6,5,15,13,11,11};
    static const uint32_t kl[5] = {0x00000000,0x5A827999,0x6ED9EBA1,0x8F1BBCDC,0xA953FD4E};
    static const uint32_t kr[5] = {0x50A28BE6,0x5C4DD124,0x6D703EF3,0x7A6D76E9,0x00000000};

    #define ROTL32(x,n) (((x)<<(n))|((x)>>(32-(n))))

    size_t padded_len = ((len + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t*)calloc(padded_len, 1);
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    uint64_t bitlen = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) buf[padded_len - 8 + i] = (uint8_t)(bitlen >> (i * 8));

    uint32_t h0=0x67452301,h1=0xEFCDAB89,h2=0x98BADCFE,h3=0x10325476,h4=0xC3D2E1F0;

    for (size_t off = 0; off < padded_len; off += 64) {
        uint32_t x[16];
        for (int i = 0; i < 16; i++)
            x[i] = (uint32_t)buf[off+i*4]|((uint32_t)buf[off+i*4+1]<<8)|
                   ((uint32_t)buf[off+i*4+2]<<16)|((uint32_t)buf[off+i*4+3]<<24);

        uint32_t al=h0,bl=h1,cl=h2,dl=h3,el=h4;
        uint32_t ar=h0,br=h1,cr=h2,dr=h3,er=h4;

        for (int j = 0; j < 80; j++) {
            uint32_t fl, fr;
            int rnd = j / 16;
            // Left f-functions: f(b,c,d)
            switch(rnd) {
                case 0: fl=bl^cl^dl;           break;
                case 1: fl=(bl&cl)|(~bl&dl);   break;
                case 2: fl=(bl|~cl)^dl;        break;
                case 3: fl=(bl&dl)|(cl&~dl);   break;
                default:fl=bl^(cl|~dl);        break;
            }
            // Right f-functions: reversed order
            switch(rnd) {
                case 0: fr=br^(cr|~dr);        break;
                case 1: fr=(br&dr)|(cr&~dr);   break;
                case 2: fr=(br|~cr)^dr;        break;
                case 3: fr=(br&cr)|(~br&dr);   break;
                default:fr=br^cr^dr;           break;
            }

            uint32_t tl = ROTL32(al + fl + x[rl[j]] + kl[rnd], sl[j]) + el;
            al=el; el=dl; dl=ROTL32(cl,10); cl=bl; bl=tl;

            uint32_t tr2 = ROTL32(ar + fr + x[rr[j]] + kr[rnd], sr[j]) + er;
            ar=er; er=dr; dr=ROTL32(cr,10); cr=br; br=tr2;
        }
        uint32_t t = h1 + cl + dr;
        h1 = h2 + dl + er;
        h2 = h3 + el + ar;
        h3 = h4 + al + br;
        h4 = h0 + bl + cr;
        h0 = t;
    }
    free(buf);
    #undef ROTL32
    uint32_t hv[5] = {h0,h1,h2,h3,h4};
    for (int i = 0; i < 5; i++) {
        out[i*4]=(uint8_t)hv[i]; out[i*4+1]=(uint8_t)(hv[i]>>8);
        out[i*4+2]=(uint8_t)(hv[i]>>16); out[i*4+3]=(uint8_t)(hv[i]>>24);
    }
}

static const char *cpu_b58_alphabet = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

static void cpu_base58_encode(const uint8_t input[25], char output[35]) {
    // Count leading zeros
    int leading = 0;
    while (leading < 25 && input[leading] == 0) leading++;

    // Convert to base58 using repeated division
    uint8_t tmp[25];
    memcpy(tmp, input, 25);
    char rev[35];
    int idx = 0;

    int begin = leading;
    while (begin < 25) {
        int rem = 0;
        int new_begin = 25;
        for (int i = begin; i < 25; i++) {
            int cur = rem * 256 + tmp[i];
            tmp[i] = (uint8_t)(cur / 58);
            rem = cur % 58;
            if (tmp[i] != 0 && new_begin == 25) new_begin = i;
        }
        rev[idx++] = cpu_b58_alphabet[rem];
        begin = new_begin;
        if (new_begin == 25) break;
    }

    // Add leading '1's
    int pos = 0;
    for (int i = 0; i < leading; i++) output[pos++] = '1';
    for (int i = idx - 1; i >= 0; i--) output[pos++] = rev[i];
    output[pos] = '\0';
}

// CPU H160 prefix check: returns true if first 8 bytes of H160 are in [lo, hi]
static bool cpu_hash160_check_prefix(uint8_t version, const uint64_t px[4],
                                     uint64_t h160_lo, uint64_t h160_hi,
                                     uint8_t h160_out[20]) {
    // Build compressed pubkey bytes
    uint8_t pubkey[33];
    pubkey[0] = version;
    for (int limb = 0; limb < 4; limb++) {
        int base = (3 - limb) * 8;
        for (int b = 0; b < 8; b++)
            pubkey[1 + base + (7 - b)] = (uint8_t)((px[limb] >> (b * 8)) & 0xFF);
    }

    uint8_t sha_out[32];
    cpu_sha256(pubkey, 33, sha_out);
    cpu_ripemd160(sha_out, 32, h160_out);

    // Extract first 8 bytes as big-endian uint64
    uint64_t h160_prefix = 0;
    for (int i = 0; i < 8; i++)
        h160_prefix |= ((uint64_t)h160_out[i]) << (56 - i * 8);

    return (h160_prefix >= h160_lo && h160_prefix <= h160_hi);
}

// CPU address match helper (same logic as GPU match_target)
static bool cpu_match_target(const char *address, const char *target, int tlen, int mode) {
    if (mode == 0) {
        for (int k = 0; k < tlen; k++)
            if (address[k] != target[k]) return false;
        return true;
    } else {
        int alen = (int)strlen(address);
        if (alen < tlen) return false;
        return (memcmp(address + alen - tlen, target, tlen) == 0);
    }
}

// CPU check 6 variations (with full y computation, correct variation assignment)
static void cpu_check_6_variations(
    const uint64_t px[4], const uint64_t py[4], const uint64_t iter_privkey[4],
    const char *prefix, int prefix_len, int search_mode,
    uint64_t h160_lo, uint64_t h160_hi,
    const uint64_t *range_lo, const uint64_t *range_hi,
    int *found_count, int *csv_saved, int *dropped_glv)
{
    // Helper: build result and save if match
    struct CandidatePoint { const uint64_t *cx; const uint64_t *cy; uint8_t variation; };
    uint64_t endo_x[4], endo2_x[4], py_neg[4];
    cpu_mod_sub(py_neg, SECP256K1_P, py);

    // secp256k1 β = 0x7ae96a2b657c07106e64479eac3434e99cf0497512f58995c1396c28719501ee
    static const uint64_t SECP256K1_BETA[4] = {
        0xC1396C28719501EEULL, 0x9CF0497512F58995ULL,
        0x6E64479EAC3434E9ULL, 0x7AE96A2B657C0710ULL
    };
    // β² = β * β mod P
    static const uint64_t SECP256K1_BETA2[4] = {
        0x3EC693D68E6AFA40ULL, 0x630FB68AED0A766AULL,
        0x919BB86153CBCB16ULL, 0x851695D49A83F8EFULL
    };

    cpu_mod_mul(endo_x, px, SECP256K1_BETA);
    cpu_mod_mul(endo2_x, px, SECP256K1_BETA2);

    CandidatePoint candidates[6] = {
        {px,      py,      0},  // P
        {px,      py_neg,  1},  // -P
        {endo_x,  py,      2},  // β·P
        {endo_x,  py_neg,  3},  // -β·P
        {endo2_x, py,      4},  // β²·P
        {endo2_x, py_neg,  5},  // -β²·P
    };

    for (int v = 0; v < 6; v++) {
        uint8_t version = (candidates[v].cy[0] & 1) ? 0x03 : 0x02;
        uint8_t h160[20];
        if (!cpu_hash160_check_prefix(version, candidates[v].cx, h160_lo, h160_hi, h160)) continue;

        // Build full address from H160
        uint8_t payload[25];
        payload[0] = 0x00;
        memcpy(payload + 1, h160, 20);
        uint8_t sha_out[32], sha2[32];
        cpu_sha256(payload, 21, sha_out);
        cpu_sha256(sha_out, 32, sha2);
        memcpy(payload + 21, sha2, 4);
        char address[35];
        cpu_base58_encode(payload, address);

        if (!cpu_match_target(address, prefix, prefix_len, search_mode)) continue;

        // Match found! Build result and save via existing save_new_matches
        (*found_count)++;
        FoundResult res;
        memset(&res, 0, sizeof(res));
        res.valid = 1;
        res.variation = candidates[v].variation;
        strncpy(res.address, address, 34);
        res.address[34] = '\0';

        // Store privkey as LE bytes
        for (int k = 0; k < 4; k++) {
            res.privkey[k*8+0]=(iter_privkey[k]>>0)&0xFF;  res.privkey[k*8+1]=(iter_privkey[k]>>8)&0xFF;
            res.privkey[k*8+2]=(iter_privkey[k]>>16)&0xFF; res.privkey[k*8+3]=(iter_privkey[k]>>24)&0xFF;
            res.privkey[k*8+4]=(iter_privkey[k]>>32)&0xFF; res.privkey[k*8+5]=(iter_privkey[k]>>40)&0xFF;
            res.privkey[k*8+6]=(iter_privkey[k]>>48)&0xFF; res.privkey[k*8+7]=(iter_privkey[k]>>56)&0xFF;
        }
        res.pubkey[0] = version;
        for (int j = 0; j < 4; j++) {
            int idx_j = 3 - j;
            res.pubkey[1+j*8+0]=(candidates[v].cx[idx_j]>>56)&0xFF;
            res.pubkey[1+j*8+1]=(candidates[v].cx[idx_j]>>48)&0xFF;
            res.pubkey[1+j*8+2]=(candidates[v].cx[idx_j]>>40)&0xFF;
            res.pubkey[1+j*8+3]=(candidates[v].cx[idx_j]>>32)&0xFF;
            res.pubkey[1+j*8+4]=(candidates[v].cx[idx_j]>>24)&0xFF;
            res.pubkey[1+j*8+5]=(candidates[v].cx[idx_j]>>16)&0xFF;
            res.pubkey[1+j*8+6]=(candidates[v].cx[idx_j]>>8)&0xFF;
            res.pubkey[1+j*8+7]=(candidates[v].cx[idx_j])&0xFF;
        }

        pthread_mutex_lock(&csv_mutex);
        int saved = save_new_matches(&res, 0, 1, range_lo, range_hi, dropped_glv);
        pthread_mutex_unlock(&csv_mutex);
        *csv_saved += saved;
    }
}

/* ====================================================================
 *  CPU WORKER THREAD
 * ==================================================================== */

static void *cpu_worker(void *arg) {
    CPUContext *ctx = (CPUContext *)arg;

    if (!ctx->resuming) {
        memcpy(ctx->cur_key, ctx->part_start, 32);
        if (ctx->use_random) {
            generate_random_base_key(ctx->cur_key, ctx->part_start, ctx->part_end, ctx->has_range);
        }
        ctx->batch = 0;
        ctx->total_checked = 0;
        ctx->total_found = 0;
        ctx->dropped_glv = 0;
        ctx->total_csv_saved = 0;
    }

    const int cpu_grp_size = GRP_SIZE;
    const int cpu_half_grp = cpu_grp_size / 2;

    while (!g_stop) {
        // Compute center point: (cur_key + HALF_GRP) * G
        uint64_t center_key[4];
        memcpy(center_key, (const void*)ctx->cur_key, 32);
        u256_add_u64_ip(center_key, cpu_half_grp);
        uint64_t cx[4], cy[4];
        cpu_ec_mul_G(cx, cy, center_key);

        // Check center point (6 variations)
        cpu_check_6_variations(cx, cy, center_key,
            ctx->prefix, ctx->prefix_len, ctx->search_mode,
            ctx->h160_low, ctx->h160_high,
            ctx->has_range ? ctx->config_start_key : NULL,
            ctx->has_range ? ctx->config_end_key : NULL,
            (int*)&ctx->total_found, &ctx->total_csv_saved, &ctx->dropped_glv);

        // Check ±i*G offsets
        for (int i = 0; i < cpu_half_grp && !g_stop; i++) {
            // Positive: center + (i+1)*G
            uint64_t px[4], py[4];
            cpu_ec_add(px, py, cx, cy,
                       &ctx->h_gx_table[i*4], &ctx->h_gy_table[i*4]);

            uint64_t pk[4];
            memcpy(pk, center_key, 32);
            u256_add_u64_ip(pk, (uint64_t)(i + 1));

            cpu_check_6_variations(px, py, pk,
                ctx->prefix, ctx->prefix_len, ctx->search_mode,
                ctx->h160_low, ctx->h160_high,
                ctx->has_range ? ctx->config_start_key : NULL,
                ctx->has_range ? ctx->config_end_key : NULL,
                (int*)&ctx->total_found, &ctx->total_csv_saved, &ctx->dropped_glv);

            // Negative: center - (i+1)*G → same x, negated y
            uint64_t neg_gy[4];
            cpu_mod_sub(neg_gy, SECP256K1_P, &ctx->h_gy_table[i*4]);
            uint64_t nx[4], ny[4];
            cpu_ec_add(nx, ny, cx, cy,
                       &ctx->h_gx_table[i*4], neg_gy);

            uint64_t nk[4];
            memcpy(nk, center_key, 32);
            // nk = center_key - (i+1)
            uint64_t sub_val = (uint64_t)(i + 1);
            uint64_t borrow = 0;
            nk[0] = center_key[0] - sub_val;
            borrow = (sub_val > center_key[0]) ? 1ULL : 0ULL;
            nk[1] = center_key[1] - borrow; borrow = (nk[1] > center_key[1]) ? 1ULL : 0ULL;
            nk[2] = center_key[2] - borrow; borrow = (nk[2] > center_key[2]) ? 1ULL : 0ULL;
            nk[3] = center_key[3] - borrow;

            cpu_check_6_variations(nx, ny, nk,
                ctx->prefix, ctx->prefix_len, ctx->search_mode,
                ctx->h160_low, ctx->h160_high,
                ctx->has_range ? ctx->config_start_key : NULL,
                ctx->has_range ? ctx->config_end_key : NULL,
                (int*)&ctx->total_found, &ctx->total_csv_saved, &ctx->dropped_glv);
        }

        // Count keys checked
        uint64_t keys_this_batch = (uint64_t)cpu_grp_size * 6;  // 6 variations each
        ctx->total_checked += keys_this_batch;
        ctx->batch++;

        // Advance cur_key
        u256_add_u64_ip((uint64_t*)ctx->cur_key, cpu_grp_size);

        // End of range check
        if (!ctx->use_random && ctx->has_range &&
            u256_cmp_gte((uint64_t*)ctx->cur_key, ctx->part_end)) {
            break;
        }

        // Re-randomize periodically
        if (ctx->use_random && ctx->batch > 0 && (ctx->batch % RERANDOM_INTERVAL) == 0) {
            generate_random_base_key((uint64_t*)ctx->cur_key, ctx->part_start, ctx->part_end, ctx->has_range);
        }
    }

    ctx->running = 0;
    return NULL;
}

/* ====================================================================
 *  MAIN — Multi-GPU orchestrator
 * ==================================================================== */

int main(int argc, char **argv) {
    draw_banner();

    const char *config_file = (argc >= 2) ? argv[1] : "config.txt";

    signal(SIGINT, sigint_handler);
    signal(SIGTERM, sigint_handler);

    // ── Parse config file ──
    FILE *cfg = fopen(config_file, "r");
    if (!cfg) {
        fprintf(stderr, "Error: Cannot open config file '%s'\n", argv[1]);
        return 1;
    }

    char line[256];
    char prefix[64] = "";
    char suffix[64] = "";
    int use_random = 0;
    char start_key_str[65] = "";
    char end_key_str[65] = "";

    int cpu_threads_cfg = 0;
    while (fgets(line, sizeof(line), cfg)) {
        if (strncmp(line, "ADDRESSES=", 10) == 0) sscanf(line + 10, "%63s", prefix);
        if (strncmp(line, "SUFFIX=", 7) == 0) sscanf(line + 7, "%63s", suffix);
        if (strncmp(line, "RANDOM=", 7) == 0) sscanf(line + 7, "%d", &use_random);
        if (strncmp(line, "START_KEY=", 10) == 0) sscanf(line + 10, "%64s", start_key_str);
        if (strncmp(line, "END_KEY=", 8) == 0) sscanf(line + 8, "%64s", end_key_str);
        if (strncmp(line, "CPU_THREADS=", 12) == 0) sscanf(line + 12, "%d", &cpu_threads_cfg);
    }
    fclose(cfg);

    uint64_t start_key[4] = {1, 0, 0, 0};
    uint64_t end_key[4]   = {0, 0, 0, 0};
    if (strlen(start_key_str) > 0) {
        parse_hex256(start_key, start_key_str);
        if (key256_is_zero(start_key)) start_key[0] = 1;
    }
    if (strlen(end_key_str) > 0) parse_hex256(end_key, end_key_str);

    // ── Determine search mode from config ──
    bool prefix_active = (strlen(prefix) > 0 && strcmp(prefix, "auto") != 0);
    bool suffix_active = (strlen(suffix) > 0 && strcmp(suffix, "auto") != 0);

    if (prefix_active && suffix_active) {
        fprintf(stderr, "Error: ADDRESSES= and SUFFIX= cannot both be set (use 'auto' for one)\n");
        return 1;
    }
    if (!prefix_active && !suffix_active) {
        fprintf(stderr, "Error: Set ADDRESSES=<prefix> with SUFFIX=auto, OR ADDRESSES=auto with SUFFIX=<suffix>\n");
        return 1;
    }

    int search_mode = suffix_active ? 1 : 0;          // 0=prefix, 1=suffix
    const char *target_str = suffix_active ? suffix : prefix;
    int prefix_len = (int)strlen(target_str);          // target string length

    bool has_range = !key256_is_zero(end_key);

    // ── Detect GPUs ──
    int num_gpus = 0;
    CUDA_CHECK(cudaGetDeviceCount(&num_gpus));
    if (num_gpus <= 0) {
        fprintf(stderr, "Error: No CUDA GPUs found\n");
        return 1;
    }
    if (num_gpus > MAX_GPUS) num_gpus = MAX_GPUS;

    printf("Found %d GPU(s):\n", num_gpus);
    for (int i = 0; i < num_gpus; i++) {
        cudaDeviceProp prop;
        CUDA_CHECK(cudaGetDeviceProperties(&prop, i));
        printf("  [GPU %d] %s (%d SMs)\n",
               i, prop.name, prop.multiProcessorCount);
    }
    printf("\n");

    // ── Precompute tables (shared across all GPUs, done once on CPU) ──
    uint64_t *h_gx_table = (uint64_t*)malloc(HALF_GRP_TABLE * 4 * sizeof(uint64_t));
    uint64_t *h_gy_table = (uint64_t*)malloc(HALF_GRP_TABLE * 4 * sizeof(uint64_t));
    if (load_table_cache(h_gx_table, h_gy_table, HALF_GRP_TABLE)) {
        printf("Precomputed tables loaded from cache (%s, %d points, %d KB)\n\n",
               TABLE_CACHE_FILE, HALF_GRP_TABLE, (HALF_GRP_TABLE * 64) / 1024);
    } else {
        printf("Computing precomputed tables (i*G for i=1..%d)...\n", HALF_GRP_TABLE);
        for (int i = 0; i < HALF_GRP_TABLE; i++) {
            uint64_t ck[4] = {(uint64_t)(i + 1), 0, 0, 0};
            cpu_ec_mul_G(&h_gx_table[i * 4], &h_gy_table[i * 4], ck);
        }
        save_table_cache(h_gx_table, h_gy_table, HALF_GRP_TABLE);
        printf("Precomputed tables ready — saved to %s (%d points, %d KB)\n\n",
               TABLE_CACHE_FILE, HALF_GRP_TABLE, (HALF_GRP_TABLE * 64) / 1024);
    }

    // Precompute stride_G = GRP_SIZE * G (same for all GPUs, GRP_SIZE is constant)
    uint64_t stride_gx[4], stride_gy[4];
    {
        uint64_t sk[4] = {(uint64_t)GRP_SIZE, 0, 0, 0};
        cpu_ec_mul_G(stride_gx, stride_gy, sk);
    }

    // ── Compute Hash160 prefix filter ──
    uint64_t h160_low = 0, h160_high = 0;
    if (search_mode == 0) {
        // PREFIX mode: compute tight H160 range for fast GPU pre-filter
        const char *b58_alphabet = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

        char addr_min[35], addr_max[35];
        memset(addr_min, '1', 34); addr_min[34] = 0;
        memset(addr_max, 'z', 34); addr_max[34] = 0;
        memcpy(addr_min, target_str, prefix_len);
        memcpy(addr_max, target_str, prefix_len);

        auto b58_decode = [&](const char *str, uint8_t *out) {
            memset(out, 0, 25);
            for (int i = 0; str[i]; i++) {
                const char *p = strchr(b58_alphabet, str[i]);
                if (!p) continue;
                unsigned carry = (unsigned)(p - b58_alphabet);
                for (int j = 24; j >= 0; j--) {
                    carry += 58u * (unsigned)out[j];
                    out[j] = carry & 0xFF;
                    carry >>= 8;
                }
            }
        };

        uint8_t payload_min[25], payload_max[25];
        b58_decode(addr_min, payload_min);
        b58_decode(addr_max, payload_max);

        for (int i = 0; i < 8; i++) {
            h160_low  |= ((uint64_t)payload_min[1 + i]) << (56 - i * 8);
            h160_high |= ((uint64_t)payload_max[1 + i]) << (56 - i * 8);
        }

        printf("Hash160 prefix filter: [%016lx, %016lx] (8-byte filter)\n",
               h160_low, h160_high);
        printf("Filter selectivity: ~%.6f%% of keys pass\n\n",
               100.0 * ((double)(h160_high - h160_low + 1) / 1.8446744e19));
    } else {
        // SUFFIX mode: H160 filter cannot target a suffix — bypass it (pass all)
        h160_low  = 0ULL;
        h160_high = ~0ULL;
        printf("Hash160 filter: BYPASSED (suffix mode — all keys proceed to Base58)\n");
        printf("Note: suffix search is ~58x slower per character than prefix search\n\n");
    }

    // ── Compute random range config ──
    int random_has_range = 0;
    uint64_t random_start[4] = {0,0,0,0};
    uint64_t random_end[4]   = {0,0,0,0};
    uint64_t random_mask[4]  = {~0ULL, ~0ULL, ~0ULL, ~0ULL};
    if (has_range) {
        random_has_range = 1;
        memcpy(random_start, start_key, 32);
        memcpy(random_end, end_key, 32);
        uint64_t range[4];
        uint64_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            range[i] = random_end[i] - random_start[i] - borrow;
            borrow = (random_end[i] < random_start[i] + borrow) ? 1ULL : 0ULL;
        }
        int top_limb = 3;
        while (top_limb > 0 && range[top_limb] == 0) top_limb--;
        int top_bit = 63;
        while (top_bit > 0 && !((range[top_limb] >> top_bit) & 1)) top_bit--;
        for (int i = 0; i < 4; i++) {
            if (i < top_limb)      random_mask[i] = ~0ULL;
            else if (i == top_limb) random_mask[i] = (top_bit == 63) ? ~0ULL
                                                                      : ((1ULL << (top_bit + 1)) - 1);
            else                   random_mask[i] = 0;
        }
    }

    // ── Create results directory ──
    mkdir("results", 0755);
    FILE *fp_hdr = fopen("brucity_addresses.csv", "r");
    if (!fp_hdr) {
        fp_hdr = fopen("brucity_addresses.csv", "w");
        if (fp_hdr) { fprintf(fp_hdr, "address,privkey_hex,pubkey_hex,wif\n"); fclose(fp_hdr); }
    } else { fclose(fp_hdr); }

    // ── Setup GPU contexts ──
    GPUContext contexts[MAX_GPUS];
    memset(contexts, 0, sizeof(contexts));

    for (int i = 0; i < num_gpus; i++) {
        contexts[i].gpu_id = i;
        contexts[i].running = 1;

        snprintf(contexts[i].prefix, sizeof(contexts[i].prefix), "%s", target_str);
        contexts[i].prefix_len = prefix_len;
        contexts[i].search_mode = search_mode;
        contexts[i].use_random = use_random;
        contexts[i].has_range = has_range;
        memcpy(contexts[i].config_start_key, start_key, 32);
        memcpy(contexts[i].config_end_key, end_key, 32);

        contexts[i].h160_low = h160_low;
        contexts[i].h160_high = h160_high;

        contexts[i].random_has_range = random_has_range;
        memcpy(contexts[i].random_start, random_start, 32);
        memcpy(contexts[i].random_end, random_end, 32);
        memcpy(contexts[i].random_mask, random_mask, 32);

        contexts[i].h_gx_table = h_gx_table;
        contexts[i].h_gy_table = h_gy_table;
        memcpy(contexts[i].stride_gx, stride_gx, 32);
        memcpy(contexts[i].stride_gy, stride_gy, 32);

        // Partition keyspace among GPUs
        if (has_range) {
            u256_partition(start_key, end_key, num_gpus, i,
                          contexts[i].part_start, contexts[i].part_end);
            // Random mode: each GPU re-randomizes within its partition
        } else {
            // No end key
            if (num_gpus == 1 || use_random) {
                // Single GPU or random mode: use full [start, max)
                memcpy(contexts[i].part_start, start_key, 32);
                // secp256k1 group order n - 1
                uint64_t max_key[4] = {0xBFD25E8CD0364140ULL, 0xBAAEDCE6AF48A03BULL,
                                       0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL};
                memcpy(contexts[i].part_end, max_key, 32);
                contexts[i].has_range = true;
            } else {
                // Multiple GPUs, incremental, no end key: partition [start, n-1]
                uint64_t max_key[4] = {0xBFD25E8CD0364140ULL, 0xBAAEDCE6AF48A03BULL,
                                       0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL};
                u256_partition(start_key, max_key, num_gpus, i,
                              contexts[i].part_start, contexts[i].part_end);
                contexts[i].has_range = true;
            }
        }
    }

    // ── Try to load checkpoint ──
    int num_cpu_threads = cpu_threads_cfg;
    double resumed_elapsed = 0.0;
    bool checkpoint_loaded = false;
    {
        CheckpointHeader ckpt_hdr;
        CheckpointWorker ckpt_workers[MAX_GPUS + 64];  // GPU + CPU workers
        if (load_checkpoint(&ckpt_hdr, ckpt_workers, MAX_GPUS + 64)) {
            // Validate: config must match
            bool config_match = ((int)ckpt_hdr.num_gpus == num_gpus) &&
                                ((int)ckpt_hdr.search_mode == search_mode) &&
                                ((int)ckpt_hdr.use_random == use_random) &&
                                ((int)ckpt_hdr.prefix_len == prefix_len) &&
                                (memcmp(ckpt_hdr.prefix, target_str, prefix_len) == 0);
            if (config_match) {
                for (int i = 0; i < num_gpus; i++) {
                    memcpy(contexts[i].cur_key,    ckpt_workers[i].cur_key, 32);
                    contexts[i].batch          = ckpt_workers[i].batch;
                    contexts[i].total_checked  = ckpt_workers[i].total_checked;
                    contexts[i].total_found    = (int)ckpt_workers[i].total_found;
                    contexts[i].total_csv_saved = (int)ckpt_workers[i].total_csv_saved;
                    memcpy(contexts[i].part_start, ckpt_workers[i].part_start, 32);
                    memcpy(contexts[i].part_end,   ckpt_workers[i].part_end, 32);
                    contexts[i].resuming = true;
                }
                resumed_elapsed = ckpt_hdr.elapsed_secs;
                checkpoint_loaded = true;

                char ck_str[65];
                format_hex256(ck_str, contexts[0].cur_key);
                printf("RESUMING from checkpoint (%s)\n", CKPT_FILE);
                printf("  Previous elapsed: %.0fs, GPU0 cur_key: 0x%s\n",
                       resumed_elapsed, ck_str);
                uint64_t agg_ck = 0;
                for (int i = 0; i < num_gpus; i++) agg_ck += contexts[i].total_checked;
                printf("  Total checked so far: %lu\n\n", agg_ck);
            } else {
                printf("Checkpoint found but config mismatch — starting fresh\n\n");
            }
        }
    }

    // ── Print configuration ──
    printf("=========================================================\n");
    if (use_random) {
        printf("  BRUCITY v4.5 — %d GPU%s — RANDOM + INCREMENTAL\n",
               num_gpus, num_gpus > 1 ? "s" : "");
    } else {
        printf("  BRUCITY v4.5 — %d GPU%s — INCREMENTAL\n",
               num_gpus, num_gpus > 1 ? "s" : "");
    }
    printf("=========================================================\n");
    printf("Search:  %s '%s'\n", search_mode == 0 ? "PREFIX" : "SUFFIX", target_str);
    printf("Mode:    %s\n", use_random ? "Random start + incremental" : "Incremental (sequential)");
    if (has_range) {
        char sk_str[65], ek_str[65];
        format_hex256(sk_str, start_key);
        format_hex256(ek_str, end_key);
        printf("Range:   0x%s -> 0x%s\n", sk_str, ek_str);
    }
    printf("Kernel:  SYMMETRY (%d keys/thread, +/-i*G shared inverse)\n", GRP_SIZE);
    printf("Streams: %d per GPU\n", NUM_STREAMS);
    if (num_cpu_threads > 0)
        printf("CPU:     %d thread%s\n", num_cpu_threads, num_cpu_threads > 1 ? "s" : "");
    if (num_gpus > 1 || num_cpu_threads > 0) {
        printf("Keyspace partitions:\n");
        for (int i = 0; i < num_gpus; i++) {
            char ps[65], pe[65];
            format_hex256(ps, contexts[i].part_start);
            format_hex256(pe, contexts[i].part_end);
            printf("  [GPU %d] 0x%s -> 0x%s\n", i, ps, pe);
        }
    }
    printf("=========================================================\n\n");

    // ── Setup CPU contexts (if CPU_THREADS > 0) ──
    CPUContext *cpu_contexts = NULL;
    pthread_t *cpu_threads_arr = NULL;
    if (num_cpu_threads > 0) {
        cpu_contexts = (CPUContext*)calloc(num_cpu_threads, sizeof(CPUContext));
        cpu_threads_arr = (pthread_t*)malloc(num_cpu_threads * sizeof(pthread_t));

        // CPU gets much smaller keyspace share than GPU
        // Weighted partitioning: GPU weight=1000, CPU weight=1
        // But the GPU contexts already got their partitions. For CPU, carve out from
        // the last GPU's partition (simple approach) or use separate random coverage.
        // Simple: give CPU threads their own partition from the same overall range.
        // If random mode, all workers sample from the same range — no partition conflict.
        // If incremental, we need weighted partitions.

        for (int i = 0; i < num_cpu_threads; i++) {
            cpu_contexts[i].thread_id = i;
            cpu_contexts[i].running = 1;
            cpu_contexts[i].resuming = false;
            snprintf(cpu_contexts[i].prefix, sizeof(cpu_contexts[i].prefix), "%s", target_str);
            cpu_contexts[i].prefix_len = prefix_len;
            cpu_contexts[i].search_mode = search_mode;
            cpu_contexts[i].use_random = use_random;
            cpu_contexts[i].has_range = has_range;
            memcpy(cpu_contexts[i].config_start_key, start_key, 32);
            memcpy(cpu_contexts[i].config_end_key, end_key, 32);
            cpu_contexts[i].h160_low = h160_low;
            cpu_contexts[i].h160_high = h160_high;
            cpu_contexts[i].h_gx_table = h_gx_table;
            cpu_contexts[i].h_gy_table = h_gy_table;
            memcpy(cpu_contexts[i].stride_gx, stride_gx, 32);
            memcpy(cpu_contexts[i].stride_gy, stride_gy, 32);

            // Partition: CPU threads get separate partitions
            // In random mode, each CPU thread samples from the full range
            if (has_range) {
                // Use a separate partition for each CPU thread
                // CPU partitions start after the last GPU partition
                // For simplicity with random mode, just use the same range
                memcpy(cpu_contexts[i].part_start, start_key, 32);
                uint64_t max_key[4] = {0xBFD25E8CD0364140ULL, 0xBAAEDCE6AF48A03BULL,
                                       0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL};
                memcpy(cpu_contexts[i].part_end, has_range ? end_key : max_key, 32);
            } else {
                memcpy(cpu_contexts[i].part_start, start_key, 32);
                uint64_t max_key[4] = {0xBFD25E8CD0364140ULL, 0xBAAEDCE6AF48A03BULL,
                                       0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL};
                memcpy(cpu_contexts[i].part_end, max_key, 32);
                cpu_contexts[i].has_range = true;
            }
        }

        // If we have a checkpoint with CPU workers, restore them
        if (checkpoint_loaded) {
            CheckpointHeader ckpt_hdr;
            CheckpointWorker ckpt_workers[MAX_GPUS + 64];
            if (load_checkpoint(&ckpt_hdr, ckpt_workers, MAX_GPUS + 64)) {
                int ckpt_cpu = (int)ckpt_hdr.num_cpu_threads;
                int restore_cpu = (ckpt_cpu < num_cpu_threads) ? ckpt_cpu : num_cpu_threads;
                for (int i = 0; i < restore_cpu; i++) {
                    int wi = (int)ckpt_hdr.num_gpus + i;
                    memcpy(cpu_contexts[i].cur_key, ckpt_workers[wi].cur_key, 32);
                    cpu_contexts[i].batch = ckpt_workers[wi].batch;
                    cpu_contexts[i].total_checked = ckpt_workers[wi].total_checked;
                    cpu_contexts[i].total_found = (int)ckpt_workers[wi].total_found;
                    cpu_contexts[i].total_csv_saved = (int)ckpt_workers[wi].total_csv_saved;
                    cpu_contexts[i].resuming = true;
                }
            }
        }

        printf("Launching %d CPU worker thread%s...\n", num_cpu_threads,
               num_cpu_threads > 1 ? "s" : "");
    }

    // ── Spawn worker threads ──
    pthread_t threads[MAX_GPUS];
    for (int i = 0; i < num_gpus; i++) {
        pthread_create(&threads[i], NULL, gpu_worker, &contexts[i]);
    }
    for (int i = 0; i < num_cpu_threads; i++) {
        pthread_create(&cpu_threads_arr[i], NULL, cpu_worker, &cpu_contexts[i]);
    }

    // ── Progress display loop (main thread) ──
    struct timespec start_time, now;
    clock_gettime(CLOCK_MONOTONIC, &start_time);
    const char *spinner = "|/-\\";
    int spinner_idx = 0;
    double last_ckpt_time = 0.0;

    while (1) {
        usleep(1000000);  // 1 second

        // Check if all workers done
        int all_done = 1;
        for (int i = 0; i < num_gpus; i++) {
            if (contexts[i].running) { all_done = 0; break; }
        }
        if (all_done && cpu_contexts) {
            for (int i = 0; i < num_cpu_threads; i++) {
                if (cpu_contexts[i].running) { all_done = 0; break; }
            }
        }
        if (all_done) break;
        if (g_stop) break;

        // Aggregate stats across all GPUs (+ CPU if any)
        uint64_t agg_checked = 0;
        int agg_found = 0;
        for (int i = 0; i < num_gpus; i++) {
            agg_checked += contexts[i].total_checked;
            agg_found += contexts[i].total_found;
        }
        for (int i = 0; i < num_cpu_threads; i++) {
            if (cpu_contexts) {
                agg_checked += cpu_contexts[i].total_checked;
                agg_found += cpu_contexts[i].total_found;
            }
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (now.tv_sec - start_time.tv_sec) +
                         (now.tv_nsec - start_time.tv_nsec) / 1e9;
        double total_elapsed = elapsed + resumed_elapsed;
        double speed = (total_elapsed > 0) ? ((double)agg_checked / total_elapsed / 1e6) : 0.0;

        int hours = (int)(total_elapsed / 3600);
        int minutes = (int)((total_elapsed - hours * 3600) / 60);
        int seconds = (int)(total_elapsed - hours * 3600 - minutes * 60);

        int total_workers = num_gpus + num_cpu_threads;
        printf("\r  %c %d worker%s | Time: %02d:%02d:%02d | Checked: %lu | Speed: %.2f MKeys/s | Found: %d     ",
               spinner[spinner_idx++ % 4], total_workers, total_workers > 1 ? "s" : "",
               hours, minutes, seconds, agg_checked, speed, agg_found);
        fflush(stdout);

        // Periodic checkpoint save
        if (elapsed - last_ckpt_time >= CKPT_INTERVAL_SEC) {
            save_checkpoint(contexts, num_gpus, cpu_contexts, num_cpu_threads, total_elapsed);
            last_ckpt_time = elapsed;
        }
    }

    // Signal stop to workers still running (e.g. if we broke out due to g_stop)
    g_stop = 1;

    // Final checkpoint save
    {
        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (now.tv_sec - start_time.tv_sec) +
                         (now.tv_nsec - start_time.tv_nsec) / 1e9;
        save_checkpoint(contexts, num_gpus, cpu_contexts, num_cpu_threads,
                        elapsed + resumed_elapsed);
        printf("\nCheckpoint saved to %s\n", CKPT_FILE);
    }

    // Wait for all workers to finish
    for (int i = 0; i < num_gpus; i++) {
        pthread_join(threads[i], NULL);
    }
    for (int i = 0; i < num_cpu_threads; i++) {
        pthread_join(cpu_threads_arr[i], NULL);
    }

    // ── Final stats ──
    uint64_t total_checked = 0;
    int total_found = 0;
    int total_csv_saved = 0;
    int total_dropped = 0;
    for (int i = 0; i < num_gpus; i++) {
        total_checked += contexts[i].total_checked;
        total_found += contexts[i].total_found;
        total_csv_saved += contexts[i].total_csv_saved;
        total_dropped += contexts[i].dropped_glv;
    }
    for (int i = 0; i < num_cpu_threads; i++) {
        if (cpu_contexts) {
            total_checked += cpu_contexts[i].total_checked;
            total_found += cpu_contexts[i].total_found;
            total_csv_saved += cpu_contexts[i].total_csv_saved;
            total_dropped += cpu_contexts[i].dropped_glv;
        }
    }

    struct timespec end_time;
    clock_gettime(CLOCK_MONOTONIC, &end_time);
    double elapsed = (end_time.tv_sec - start_time.tv_sec) +
                     (end_time.tv_nsec - start_time.tv_nsec) / 1e9;
    double total_elapsed_final = elapsed + resumed_elapsed;
    double speed = (total_elapsed_final > 0) ? ((double)total_checked / total_elapsed_final / 1e6) : 0.0;

    // Per-GPU breakdown
    printf("\n\n");
    for (int i = 0; i < num_gpus; i++) {
        double gpu_speed = (total_elapsed_final > 0)
            ? ((double)contexts[i].total_checked / total_elapsed_final / 1e6) : 0.0;
        printf("[GPU %d] %s: %.2f MKeys/s, %lu checked, %d found\n",
               i, contexts[i].gpu_name, gpu_speed,
               (unsigned long)contexts[i].total_checked,
               (int)contexts[i].total_found);
    }
    for (int i = 0; i < num_cpu_threads; i++) {
        if (cpu_contexts) {
            double cpu_speed = (total_elapsed_final > 0)
                ? ((double)cpu_contexts[i].total_checked / total_elapsed_final / 1e6) : 0.0;
            printf("[CPU %d]: %.4f MKeys/s, %lu checked, %d found\n",
                   i, cpu_speed,
                   (unsigned long)cpu_contexts[i].total_checked,
                   (int)cpu_contexts[i].total_found);
        }
    }

    fprintf(stderr, "\n[FINAL] %.2f MKeys/sec | Checked: %lu | Found: %d | Dropped: %d | Time: %.1fs\n",
            speed, total_checked, total_found, total_dropped, total_elapsed_final);

    if (total_csv_saved > 0)
        printf("\nTotal: %d addresses saved in brucity_addresses.csv\n", total_csv_saved);
    else
        printf("\nNo matches found.\n");

    // If all workers finished (range exhausted), delete checkpoint
    {
        bool all_stopped_cleanly = true;
        for (int i = 0; i < num_gpus; i++) {
            if (contexts[i].running) { all_stopped_cleanly = false; break; }
        }
        for (int i = 0; i < num_cpu_threads && all_stopped_cleanly; i++) {
            if (cpu_contexts && cpu_contexts[i].running) { all_stopped_cleanly = false; break; }
        }
        if (all_stopped_cleanly && has_range) {
            delete_checkpoint();
            printf("Range exhausted — checkpoint removed.\n");
        }
    }

    free(h_gx_table);
    free(h_gy_table);
    if (cpu_contexts) free(cpu_contexts);

    return 0;
}
