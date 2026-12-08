#include "privkey_recovery.h"
#include "wif.h"
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>

// ============================================================================
// Aritmetica modulare a 256 bit
// Rappresentazione: uint32_t[8] big-endian (d[0] = word più significativa)
// Modulo: n = ordine del gruppo secp256k1
// ============================================================================

static const uint32_t N[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD0364141
};

// n - 2  (per Fermat: a^(-1) = a^(n-2) mod n, con n primo)
static const uint32_t N_MINUS_2[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD036413F
};

typedef uint32_t u256[8];

// ---------------------------------------------------------------------------
// Primitivi
// ---------------------------------------------------------------------------

static int cmp256(const u256 a, const u256 b) {
    for (int i = 0; i < 8; i++) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return  1;
    }
    return 0;
}

// out = a + b, ritorna carry (0 o 1)
static uint32_t add256(const u256 a, const u256 b, u256 out) {
    uint64_t carry = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        out[i] = (uint32_t)s;
        carry  = s >> 32;
    }
    return (uint32_t)carry;
}

// out = a - b  (richiede a >= b)
static void sub256(const u256 a, const u256 b, u256 out) {
    uint32_t borrow = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t av = a[i];
        uint64_t bv = (uint64_t)b[i] + borrow;
        if (av >= bv) {
            out[i] = (uint32_t)(av - bv);
            borrow = 0;
        } else {
            out[i] = (uint32_t)(av + 0x100000000ULL - bv);
            borrow = 1;
        }
    }
}

// out = (a + b) mod n
static void addmod(const u256 a, const u256 b, u256 out) {
    uint32_t carry = add256(a, b, out);
    if (carry || cmp256(out, N) >= 0)
        sub256(out, N, out);
}

// out = (a - b) mod n
static void submod(const u256 a, const u256 b, u256 out) {
    if (cmp256(a, b) >= 0) {
        sub256(a, b, out);
    } else {
        u256 tmp;
        sub256(b, a, tmp);
        sub256(N, tmp, out);
    }
}

// out = (2 * a) mod n
static void dblmod(const u256 a, u256 out) {
    uint64_t carry = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t v = (uint64_t)a[i] * 2 + carry;
        out[i] = (uint32_t)v;
        carry  = v >> 32;
    }
    if (carry || cmp256(out, N) >= 0)
        sub256(out, N, out);
}

// out = (a * b) mod n  — metodo binario right-to-left (LSB first)
static void mulmod(const u256 a, const u256 b, u256 out) {
    u256 result = {0};
    u256 base;
    memcpy(base, a, 32);

    for (int i = 7; i >= 0; i--) {
        for (int bit = 0; bit < 32; bit++) {
            if (b[i] & (1U << bit))
                addmod(result, base, result);
            dblmod(base, base);
        }
    }
    memcpy(out, result, 32);
}

// out = base^exp mod n  — square-and-multiply
static void modpow(const u256 base_in, const u256 exp, u256 out) {
    u256 result = {0}; result[7] = 1;  // result = 1
    u256 b;
    memcpy(b, base_in, 32);

    for (int i = 7; i >= 0; i--) {
        for (int bit = 0; bit < 32; bit++) {
            if (exp[i] & (1U << bit))
                mulmod(result, b, result);
            mulmod(b, b, b);  // square
        }
    }
    memcpy(out, result, 32);
}

// out = a^(-1) mod n  — Fermat: a^(n-2) mod n  (n primo)
static void modinv(const u256 a, u256 out) {
    modpow(a, N_MINUS_2, out);
}

// ---------------------------------------------------------------------------
// Conversione hex <-> uint256
// ---------------------------------------------------------------------------

static uint8_t hx(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0;
}

// Converte stringa hex 64-char in u256 big-endian
static bool hex_to_u256(const std::string& hex, u256 out) {
    if (hex.size() != 64) return false;
    for (int i = 0; i < 8; i++) {
        uint32_t w = 0;
        for (int j = 0; j < 8; j++)
            w = (w << 4) | hx(hex[i * 8 + j]);
        out[i] = w;
    }
    return true;
}

// Converte u256 big-endian in stringa hex 64-char
static std::string u256_to_hex(const u256 v) {
    static const char* H = "0123456789abcdef";
    std::string r;
    r.reserve(64);
    for (int i = 0; i < 8; i++) {
        for (int shift = 28; shift >= 0; shift -= 4)
            r += H[(v[i] >> shift) & 0xF];
    }
    return r;
}

// Converte u256 big-endian in array uint8_t[32] (per WIF)
static void u256_to_bytes(const u256 v, uint8_t out[32]) {
    for (int i = 0; i < 8; i++) {
        out[i*4+0] = (v[i] >> 24) & 0xFF;
        out[i*4+1] = (v[i] >> 16) & 0xFF;
        out[i*4+2] = (v[i] >>  8) & 0xFF;
        out[i*4+3] = (v[i]      ) & 0xFF;
    }
}

// Controlla se u256 è zero
static bool is_zero(const u256 v) {
    for (int i = 0; i < 8; i++) if (v[i]) return false;
    return true;
}

// ============================================================================
// recover_from_nonce_reuse — API pubblica
//
// Matematica ECDSA nonce reuse (stessa k in due firme):
//   s1 = k^-1 * (z1 + r * priv) mod n
//   s2 = k^-1 * (z2 + r * priv) mod n
//
// Sottraendo: s1 - s2 = k^-1 * (z1 - z2) mod n
//   =>  k = (z1 - z2) * (s1 - s2)^-1 mod n
//
// Poi:  priv = (s1 * k - z1) * r^-1 mod n
// ============================================================================

RecoveredKey recover_from_nonce_reuse(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& txid2, int input2,
    const std::string& r_hex,
    const std::string& s1_hex, const std::string& z1_hex,
    const std::string& s2_hex, const std::string& z2_hex)
{
    RecoveredKey result;
    result.address = address;
    result.pubkey  = pubkey;
    result.txid1   = txid1;
    result.input1  = input1;
    result.txid2   = txid2;
    result.input2  = input2;
    result.r       = r_hex;

    // Parse tutti i valori
    u256 r, s1, z1, s2, z2;
    if (!hex_to_u256(r_hex,  r)  || !hex_to_u256(s1_hex, s1) ||
        !hex_to_u256(z1_hex, z1) || !hex_to_u256(s2_hex, s2) ||
        !hex_to_u256(z2_hex, z2)) {
        result.note = "ERR: parse hex fallito";
        return result;
    }

    // ds = s1 - s2 mod n
    u256 ds;
    submod(s1, s2, ds);
    if (is_zero(ds)) {
        result.note = "ERR: s1 == s2 mod n, impossibile recuperare k";
        return result;
    }

    // dz = z1 - z2 mod n
    u256 dz;
    submod(z1, z2, dz);
    if (is_zero(dz)) {
        result.note = "ERR: z1 == z2 mod n (messaggi identici)";
        return result;
    }

    // k = dz * ds^-1 mod n
    u256 ds_inv, k;
    modinv(ds, ds_inv);
    mulmod(dz, ds_inv, k);

    if (is_zero(k) || cmp256(k, N) >= 0) {
        result.note = "ERR: k fuori range";
        return result;
    }

    // privkey = (s1 * k - z1) * r^-1 mod n
    u256 sk, sk_z, r_inv, privkey;
    mulmod(s1, k, sk);
    submod(sk, z1, sk_z);
    modinv(r, r_inv);
    mulmod(sk_z, r_inv, privkey);

    if (is_zero(privkey) || cmp256(privkey, N) >= 0) {
        result.note = "ERR: privkey fuori range";
        return result;
    }

    // Verifica indipendente con s2: s2*k - z2 deve dare r * privkey mod n
    {
        u256 sk2, sk2_z, rp, check;
        mulmod(s2, k, sk2);
        submod(sk2, z2, sk2_z);
        mulmod(r, privkey, rp);
        if (cmp256(sk2_z, rp) != 0) {
            result.note = "WARN: verifica s2 fallita — dati incoerenti";
            // Continuiamo comunque, potrebbe essere un problema nei dati Z
        } else {
            result.note = "OK: verificato con s2";
        }
    }

    // Converti privkey in hex e WIF
    result.privkey_hex = u256_to_hex(privkey);

    uint8_t privkey_bytes[32];
    u256_to_bytes(privkey, privkey_bytes);

    // Determina se pubkey è compressa (33 byte = 66 hex) o non compressa (65 byte = 130 hex)
    bool compressed = (pubkey.size() == 66);
    result.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);

    return result;
}

// ============================================================================
// recover_from_range_nonce — API pubblica
//
// Matematica ECDSA Range Nonce (k = z, cioè il nonce usato è uguale al sighash):
//   s = k^-1 * (z + r * priv) mod n
//   con k = z:
//   s * z = z + r * priv  mod n
//   r * priv = z * (s - 1)  mod n
//   priv = z * (s - 1) * r^-1  mod n
// ============================================================================

RecoveredKey recover_from_range_nonce(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid,  int input,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex)
{
    RecoveredKey result;
    result.address = address;
    result.pubkey  = pubkey;
    result.txid1   = txid;
    result.input1  = input;
    result.r       = r_hex;

    u256 r, s, z;
    if (!hex_to_u256(r_hex, r) || !hex_to_u256(s_hex, s) || !hex_to_u256(z_hex, z)) {
        result.note = "ERR: parse hex fallito";
        return result;
    }

    if (is_zero(z)) { result.note = "ERR: z = 0"; return result; }
    if (is_zero(r)) { result.note = "ERR: r = 0"; return result; }

    // s_minus_1 = (s - 1) mod n
    u256 one = {0}; one[7] = 1;
    u256 s_minus_1;
    submod(s, one, s_minus_1);

    if (is_zero(s_minus_1)) { result.note = "ERR: s = 1, privkey = 0"; return result; }

    // privkey = z * (s - 1) * r^(-1) mod n
    u256 zs1, r_inv, privkey;
    mulmod(z, s_minus_1, zs1);
    modinv(r, r_inv);
    mulmod(zs1, r_inv, privkey);

    if (is_zero(privkey) || cmp256(privkey, N) >= 0) {
        result.note = "ERR: privkey fuori range";
        return result;
    }

    result.privkey_hex = u256_to_hex(privkey);

    uint8_t privkey_bytes[32];
    u256_to_bytes(privkey, privkey_bytes);

    bool compressed = (pubkey.size() == 66);
    result.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);
    result.note = "RANGE_NONCE: k=z => privkey=z*(s-1)*r^-1 mod n";

    return result;
}

// ============================================================================
// recover_from_range_nonce_kzp — pattern k = Z_upper_128 || d_upper_128
//
// Hypothesis: for each signature, the nonce has the structure:
//   k_i = (Z_i >> 128) * 2^128  +  (d >> 128)
// where d is the private key.
//
// Substituting into s_i * k_i ≡ Z_i + R_i * d  (mod n):
//   s_i * ((Z_i >> 128) * 2^128 + X) ≡ Z_i + R_i * (X * 2^128 + L)  (mod n)
//   (s_i - R_i * 2^128) * X  -  R_i * L  ≡  Z_i - s_i*(Z_i>>128)*2^128  (mod n)
//
// Define:  A_i = (s_i - R_i * 2^128) mod n
//          C_i = (Z_i - s_i * (Z_i>>128) * 2^128) mod n
//
// Two-equation system:
//   A_1 * X - R_1 * L = C_1
//   A_2 * X - R_2 * L = C_2
//
// Cramer's rule (matrix [[A1,-R1],[A2,-R2]]):
//   det = R_1*A_2 - R_2*A_1  mod n
//   X   = (R_1*C_2 - R_2*C_1) * det^(-1)  mod n
//   L   = (A_1*X - C_1) * R_1^(-1)  mod n
//
// Valid only if X < 2^128 and L < 2^128.
// Private key: d = X * 2^128 + L
// ============================================================================

RecoveredKey recover_from_range_nonce_kzp(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& r1_hex, const std::string& s1_hex, const std::string& z1_hex,
    const std::string& txid2, int input2,
    const std::string& r2_hex, const std::string& s2_hex, const std::string& z2_hex)
{
    RecoveredKey result;
    result.address = address;
    result.pubkey  = pubkey;
    result.txid1   = txid1;
    result.input1  = input1;
    result.txid2   = txid2;
    result.input2  = input2;
    result.r       = r1_hex;

    u256 r1, s1, z1, r2, s2, z2;
    if (!hex_to_u256(r1_hex, r1) || !hex_to_u256(s1_hex, s1) || !hex_to_u256(z1_hex, z1) ||
        !hex_to_u256(r2_hex, r2) || !hex_to_u256(s2_hex, s2) || !hex_to_u256(z2_hex, z2)) {
        result.note = "ERR: parse hex fallito";
        return result;
    }

    // TWO128 = 2^128 as u256 big-endian: {0,0,0,0,1,0,0,0}
    static const u256 TWO128 = {0, 0, 0, 0, 1, 0, 0, 0};

    // Zh128_i = (Z_i >> 128) * 2^128  =  upper 128 bits of Z_i in upper words
    // as u256: {z[0], z[1], z[2], z[3], 0, 0, 0, 0}
    u256 Zh128_1, Zh128_2;
    Zh128_1[0]=z1[0]; Zh128_1[1]=z1[1]; Zh128_1[2]=z1[2]; Zh128_1[3]=z1[3];
    Zh128_1[4]=0;     Zh128_1[5]=0;     Zh128_1[6]=0;     Zh128_1[7]=0;
    Zh128_2[0]=z2[0]; Zh128_2[1]=z2[1]; Zh128_2[2]=z2[2]; Zh128_2[3]=z2[3];
    Zh128_2[4]=0;     Zh128_2[5]=0;     Zh128_2[6]=0;     Zh128_2[7]=0;

    // A_i = (s_i - R_i * 2^128) mod n
    u256 R128_1, R128_2, A1, A2;
    mulmod(r1, TWO128, R128_1);
    mulmod(r2, TWO128, R128_2);
    submod(s1, R128_1, A1);
    submod(s2, R128_2, A2);

    // C_i = (Z_i - s_i * Zh128_i) mod n
    u256 sZh1, sZh2, C1, C2;
    mulmod(s1, Zh128_1, sZh1);
    mulmod(s2, Zh128_2, sZh2);
    submod(z1, sZh1, C1);
    submod(z2, sZh2, C2);

    // det = R1*A2 - R2*A1  mod n
    u256 R1A2, R2A1, det;
    mulmod(r1, A2, R1A2);
    mulmod(r2, A1, R2A1);
    submod(R1A2, R2A1, det);

    if (is_zero(det)) {
        result.note = "ERR: det=0 (equazioni dipendenti)";
        return result;
    }

    // X = (R1*C2 - R2*C1) * det^(-1)  mod n
    u256 R1C2, R2C1, num_X, det_inv, X;
    mulmod(r1, C2, R1C2);
    mulmod(r2, C1, R2C1);
    submod(R1C2, R2C1, num_X);
    modinv(det, det_inv);
    mulmod(num_X, det_inv, X);

    // X must fit in 128 bits: upper 4 words must be zero
    if (X[0] || X[1] || X[2] || X[3]) {
        result.note = "ERR: X>=2^128";
        return result;
    }

    // L = (A1*X - C1) * R1^(-1)  mod n
    u256 A1X, A1X_C1, R1_inv, L;
    mulmod(A1, X, A1X);
    submod(A1X, C1, A1X_C1);
    modinv(r1, R1_inv);
    mulmod(A1X_C1, R1_inv, L);

    // L must fit in 128 bits
    if (L[0] || L[1] || L[2] || L[3]) {
        result.note = "ERR: L>=2^128";
        return result;
    }

    // d = X * 2^128 + L  →  {X[4..7], L[4..7]}
    u256 privkey;
    privkey[0]=X[4]; privkey[1]=X[5]; privkey[2]=X[6]; privkey[3]=X[7];
    privkey[4]=L[4]; privkey[5]=L[5]; privkey[6]=L[6]; privkey[7]=L[7];

    if (is_zero(privkey) || cmp256(privkey, N) >= 0) {
        result.note = "ERR: privkey fuori range";
        return result;
    }

    result.privkey_hex = u256_to_hex(privkey);

    uint8_t privkey_bytes[32];
    u256_to_bytes(privkey, privkey_bytes);

    bool compressed = (pubkey.size() == 66);
    result.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);
    result.note = "RANGE_NONCE: k=Zh128||dh128 algebraic 2x2 solver";

    return result;
}

// ============================================================================
// recover_from_privkey_hex — costruisce RecoveredKey da privkey già noto
//
// Utile quando il privkey_hex è già noto (sia per k=z che per kzp).
// ============================================================================

RecoveredKey recover_from_privkey_hex(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& txid2, int input2,
    const std::string& r,
    const std::string& privkey_hex,
    const std::string& note)
{
    RecoveredKey result;
    result.address = address;
    result.pubkey  = pubkey;
    result.txid1   = txid1;
    result.input1  = input1;
    result.txid2   = txid2;
    result.input2  = input2;
    result.r       = r;
    result.note    = note;

    u256 privkey;
    if (!hex_to_u256(privkey_hex, privkey)) return result;  // privkey_hex stays empty
    if (is_zero(privkey) || cmp256(privkey, N) >= 0)        return result;

    result.privkey_hex = u256_to_hex(privkey);

    uint8_t privkey_bytes[32];
    u256_to_bytes(privkey, privkey_bytes);

    bool compressed = (pubkey.size() == 66);
    result.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);

    return result;
}
