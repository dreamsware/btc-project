#pragma once
#include <string>

struct VulnConfig {
    // 27 flags in order (fastest -> slowest)
    bool phantom_sig           = true;
    bool deserialize_sig       = true;
    bool sighash_single_bug    = true;
    bool low_s                 = true;
    bool weak_r                = true;
    bool nonce_reuse           = true;
    bool android_securerandom  = true;
    bool duplicate_z_cross     = false;
    bool range_nonce_kz        = true;
    bool k_equals_d            = true;
    bool range_nonce_kzp       = true;
    bool k_xor_z               = false;
    bool k_plus_d              = false;
    bool k_mul_d               = false;
    bool bip32_parent_leak     = false;
    bool mini_private_key      = true;
    bool brainwallet_sha256    = true;
    bool brainwallet_sha256x2  = true;
    bool k_sequential          = true;
    bool warpwallet            = false;
    bool k_timestamp           = false;
    bool crosschain_eth        = false;
    bool weak_r_lattice        = false;
    bool k_from_lcg            = false;
    bool jacobian_coord        = false;
    bool k_from_mt             = false;
    bool partial_nonce_lattice = false;
    // #28 — added beyond original 27
    bool weak_r_bsgs           = true;
    // #29-#42 — new checks
    bool k_equals_neg_z        = true;
    bool k_equals_neg_d        = true;
    bool r_equals_s            = true;
    bool k_from_r              = true;
    bool s_equals_r_inv        = true;
    bool brainwallet_sha1      = true;
    bool brainwallet_md5       = true;
    bool brainwallet_hmac      = true;
    bool brainwallet_electrum  = true;
    bool k_from_xorshift       = false;
    bool privkey_small         = true;
    bool debian_weak_key       = false;
    bool same_k_diff_hashtype  = true;
    bool schnorr_nonce_reuse   = false;
    // #43-#52 — new checks (CryptoDeepTools parity)
    bool padding_oracle        = true;
    bool gauss_jacobi          = true;
    bool btc_recover           = true;
    bool pohlig_hellman        = true;
    bool whitebox              = true;
    bool fault_injection       = true;
    bool scalar_timing         = true;
    bool quantum_estimate      = true;
    bool vector76              = true;
    bool dust_tracking         = true;
};

VulnConfig load_vuln_config(const std::string& path);
void       write_default_vuln_config(const std::string& path);
