#pragma once
#include <cstdint>
#include <string>
#include <functional>
#include <vector>

struct BrainwalletResult {
    std::string phrase;
    std::string privkey_hex;
    std::string privkey_wif;
    std::string pubkey_compressed;    // 66 hex chars (33 bytes)
    std::string pubkey_uncompressed;  // 130 hex chars (65 bytes)
    std::string addr_compressed;      // P2PKH 1... from compressed pubkey
    std::string addr_uncompressed;    // P2PKH 1... from uncompressed pubkey
};

// Check a single passphrase against a target Bitcoin address.
// privkey = SHA256(phrase); derives both compressed and uncompressed addresses.
// Returns result with privkey_hex non-empty if either address matches.
// Returns empty result (privkey_hex.empty()) on mismatch or error.
BrainwalletResult brainwallet_check_phrase(const std::string& target_address,
                                            const std::string& phrase);

// Scan a wordlist file line-by-line against target_address.
// progress_cb(line_number, phrase) is called before each attempt.
// Returns on first match with non-empty privkey_hex; returns empty result on failure.
BrainwalletResult brainwallet_check_file(
    const std::string& target_address,
    const std::string& wordlist_path,
    std::function<void(size_t, const std::string&)> progress_cb = nullptr);

// Verify if a raw privkey_hex (64 hex chars = 32 bytes) corresponds to target_address.
// Performs secp256k1 scalar multiplication to derive the public key and address.
// Returns result with non-empty privkey_hex on match; empty result on mismatch/error.
BrainwalletResult brainwallet_from_privkey_hex(const std::string& target_address,
                                                const std::string& privkey_hex);

// Compute SHA-256 of data (32 bytes output). Utility exposed for double-hash checks.
void brainwallet_sha256(const uint8_t* data, size_t len, uint8_t out[32]);

// Compute RIPEMD-160 of data (20 bytes output).
void brainwallet_ripemd160(const uint8_t* data, size_t len, uint8_t out[20]);

// Compute HASH160 = RIPEMD160(SHA256(data)) (20 bytes output).
void brainwallet_hash160(const uint8_t* data, size_t len, uint8_t out[20]);

// Compute HMAC-SHA512 (64 bytes output). Used by BIP32 key derivation.
void brainwallet_hmac_sha512(const uint8_t* key, size_t key_len,
                              const uint8_t* data, size_t data_len,
                              uint8_t out[64]);

// BIP32 parent private key recovery.
// parent_privkey = child_privkey - IL  mod N
// where IL = HMAC-SHA512(chain_code, parent_pubkey_33 || child_index_BE32)[0:32].
// parent_xpub: base58check encoded extended public key (78-byte payload).
// child_privkey_hex: 64-char hex of the known child private key (non-hardened).
// Returns match against target_address; empty result on failure.
BrainwalletResult brainwallet_bip32_parent_leak(
    const std::string& target_address,
    const std::string& parent_xpub,
    const std::string& child_privkey_hex,
    uint32_t child_index);

// K-sequential nonce brute force: incremental k*G (Jacobian coords) for k = 1..max_k.
// For each k: checks if x(k*G) == r, recovers d = (s*k - z)*r^{-1} mod n,
// verifies d derives to target_address. Returns first match found.
BrainwalletResult brainwallet_k_sequential(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_k = (1u << 20));

// GPU-accelerated version (CUDA). Launches max_k threads in parallel on the GPU.
// Functionally identical to brainwallet_k_sequential but ~1000x faster on RTX 3080.
BrainwalletResult cuda_k_sequential(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_k = (1u << 20));

// GPU batch privkey check: compute d*G on GPU for each candidate and verify address.
// Much faster than serial CPU scalar_mult for K_PLUS_D, K_EQUALS_D, K_MUL_D.
// Returns first match found, empty result on no match.
BrainwalletResult cuda_batch_check_candidates(
    const std::string& target_address,
    const std::vector<std::string>& d_hex_candidates);

// GPU brainwallet: compute SHA256(phrase) or SHA256(SHA256(phrase)) for each
// phrase in the wordlist, derive Bitcoin address on GPU, compare against target.
// double_hash=0: single SHA256; double_hash=1: double SHA256 (SHA256x2 check).
BrainwalletResult cuda_brainwallet_sha256(
    const std::string& target_address,
    const std::string& wordlist_path,
    int double_hash = 0);

// Baby-Step Giant-Step ECDLP: find nonce k ∈ [1, m²] where m = 2^baby_bits.
// Requires a WEAK_R signature (R has >= baby_bits leading zero bits in k).
// GPU computes m baby steps j*G; CPU does m giant steps with batch inversion.
// baby_bits capped at 18 → k range [1, 2^36].
BrainwalletResult cuda_bsgs_weak_r(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    int baby_bits = 18);

// K_XOR_Z: algebraic check for nonce pattern k = d XOR z.
// Tests d ∈ [1, max_d] (default 2^20) without any EC multiplication.
// Returns match if s*(d XOR z) ≡ z + r*d (mod N) and d*G matches target address.
BrainwalletResult cuda_k_xor_z(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_d = (1u << 20));

// K_TIMESTAMP: brute-force Unix timestamp nonce k ∈ [1, 2^32-1].
// Scans full 32-bit range in batches of 2^24 on GPU.
BrainwalletResult cuda_k_timestamp(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex);

// K_XORSHIFT: brute-force XorShift32 nonce seed ∈ [1, 2^32-1].
// For each seed: k = xorshift32(seed), checks x(k·G)==r, recovers d.
BrainwalletResult cuda_k_xorshift(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex);

// WarpWallet: privkey = scrypt(pass+\x01, salt+\x01) XOR PBKDF2-SHA256(pass+\x02, salt+\x02).
// passphrase: the candidate passphrase.  salt: typically email (may be empty).
// scrypt_n/scrypt_r/scrypt_p: scrypt parameters (default: N=262144, r=8, p=1).
// maxmem is computed automatically as 2*N*r*128 + 1MB to accommodate the scrypt memory.
BrainwalletResult brainwallet_warpwallet(
    const std::string& target_address,
    const std::string& passphrase,
    const std::string& salt,
    uint64_t scrypt_n = 262144,
    uint32_t scrypt_r = 8,
    uint32_t scrypt_p = 1);

// K_FROM_LCG: algebraic detection of LCG-generated nonces.
// Tries 6 common LCG parameter sets across consecutive signature pairs.
// No GPU required — pure host-side modular arithmetic.
BrainwalletResult cuda_k_from_lcg(
    const std::string& target_address,
    const std::vector<std::string>& r_hexes,
    const std::vector<std::string>& s_hexes,
    const std::vector<std::string>& z_hexes);

// Brainwallet SHA1: privkey = SHA1(passphrase) left-padded to 32 bytes (try both variants).
BrainwalletResult brainwallet_sha1(
    const std::string& target_address,
    const std::string& passphrase);

// Brainwallet MD5: privkey = MD5(passphrase) left-padded to 32 bytes (try both variants).
BrainwalletResult brainwallet_md5(
    const std::string& target_address,
    const std::string& passphrase);

// Brainwallet HMAC: privkey = HMAC-SHA256(passphrase, "Bitcoin seed").
BrainwalletResult brainwallet_hmac(
    const std::string& target_address,
    const std::string& passphrase);

// Brainwallet Electrum v1: privkey = SHA256(passphrase + passphrase) [concatenation].
BrainwalletResult brainwallet_electrum_v1(
    const std::string& target_address,
    const std::string& passphrase);

// Privkey small brute force: search d in [1, max_d] such that d*G.x == pubkey_x.
// pubkey_hex: 66-char compressed public key (02/03 prefix + 32-byte x).
BrainwalletResult brainwallet_privkey_small(
    const std::string& target_address,
    const std::string& pubkey_hex,
    uint32_t max_d = (1u << 20));
