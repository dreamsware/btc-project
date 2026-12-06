#include "server_resolver.h"
#include "cpu_uint256_math.h"
#include "hex_utils.h"
#include "uint256_utils.h"
#include "server_util.h"
#include "net_types.h"

#include <secp256k1.h>
#include <cstdio>
#include <cstring>
#include <vector>

// ============================================================================
// Module state
// ============================================================================
static uint256_t s_mid_key;
static uint256_t s_range_start;
static uint256_t s_range_end;
static std::string s_public_key_hex;
static secp256k1_context* s_ctx = nullptr;
static secp256k1_pubkey s_target_pubkey;

void resolver_init(const uint256_t& mid_key,
                   const std::string& public_key_hex,
                   const uint256_t& range_start,
                   const uint256_t& range_end) {
    s_mid_key = mid_key;
    s_range_start = range_start;
    s_range_end = range_end;
    s_public_key_hex = public_key_hex;

    if (s_ctx) secp256k1_context_destroy(s_ctx);
    s_ctx = secp256k1_context_create(SECP256K1_CONTEXT_SIGN | SECP256K1_CONTEXT_VERIFY);

    // Parse target public key
    std::vector<uint8_t> pk_bytes = hex_to_bytes(public_key_hex);
    if (!secp256k1_ec_pubkey_parse(s_ctx, &s_target_pubkey, pk_bytes.data(), pk_bytes.size())) {
        fprintf(stderr, "[RESOLVER] ERROR: Cannot parse target public key!\n");
    }
}

// ============================================================================
// Helper: convert uint256_t to big-endian 32-byte scalar
// ============================================================================
static void uint256_to_seckey(const uint256_t& val, unsigned char out[32]) {
    memset(out, 0, 32);
    for (int li = 0; li < 4; li++)
        for (int bi = 0; bi < 8; bi++)
            out[31 - (li * 8 + bi)] = (val.limbs[li] >> (bi * 8)) & 0xFF;
}

// ============================================================================
// Helper: verify candidate private key against target public key
// ============================================================================
static bool verify_candidate(const uint256_t& candidate) {
    unsigned char seckey[32];
    uint256_to_seckey(candidate, seckey);

    // Check for zero or out-of-range key
    bool all_zero = true;
    for (int i = 0; i < 32; i++) if (seckey[i]) { all_zero = false; break; }
    if (all_zero) return false;

    secp256k1_pubkey pk;
    if (!secp256k1_ec_pubkey_create(s_ctx, &pk, seckey)) return false;

    // Compare serialized public keys
    unsigned char out1[65], out2[65];
    size_t len1 = 65, len2 = 65;
    secp256k1_ec_pubkey_serialize(s_ctx, out1, &len1, &pk, SECP256K1_EC_UNCOMPRESSED);
    secp256k1_ec_pubkey_serialize(s_ctx, out2, &len2, &s_target_pubkey, SECP256K1_EC_UNCOMPRESSED);

    return (len1 == len2 && memcmp(out1, out2, len1) == 0);
}

// ============================================================================
// resolve_collision — try 12 GLV candidates
// Port of main.cu:1927-2043 to pure CPU
// ============================================================================
ResolverResult resolve_collision(const CollisionInfo& info) {
    ResolverResult result = {false, {}, 0, ""};

    const uint256_t& h_n = glv::SECP256K1_N;
    const uint256_t& lambda_val = glv::GLV_LAMBDA;
    const uint256_t& lambda2_val = glv::GLV_LAMBDA2;

    int type_a = info.ex_is_wild & 0x03;
    int type_b = info.in_is_wild & 0x03;
    uint256_t dist_a = {{info.ex_dist[0], info.ex_dist[1], info.ex_dist[2], info.ex_dist[3]}};
    uint256_t dist_b = {{info.in_dist[0], info.in_dist[1], info.in_dist[2], info.in_dist[3]}};

    // Normalize: type_a <= type_b
    if (type_a > type_b) {
        int tmp_t = type_a; type_a = type_b; type_b = tmp_t;
        uint256_t tmp_d = dist_a; dist_a = dist_b; dist_b = tmp_d;
    }

    const char* type_names[] = {"TAME", "WILD+", "WILD-"};
    fprintf(stderr, "[RESOLVER] Collision: %s (dist=0x%s) vs %s (dist=0x%s)\n",
            type_names[type_a], uint256_to_hex(dist_a).c_str(),
            type_names[type_b], uint256_to_hex(dist_b).c_str());

    // WILD+/WILD- mirror merge (d_wp + d_wm == 0 mod n): negation-map artifact,
    // carries no information. Same test as the solver's [USELESS] branch.
    if (type_a == 1 && type_b == 2) {
        uint256_t s = cpu_mod_add(dist_a, dist_b, h_n);
        if (s.limbs[0] == 0 && s.limbs[1] == 0 && s.limbs[2] == 0 && s.limbs[3] == 0) {
            result.formula_name = "useless-mirror";
            return result;
        }
    }

    // Compute two diff formulas (same-point and conjugate)
    uint256_t diffs[2];
    const char* diff_labels[2] = {"same-point", "conjugate"};

    // Formula 0: same-point diff
    if (type_a == 0 && (type_b == 1 || type_b == 2)) {
        if (type_b == 1) {
            diffs[0] = cpu_mod_sub(dist_a, dist_b, h_n);  // T-W+: d_T - d_W
        } else {
            diffs[0] = cpu_mod_sub(dist_b, dist_a, h_n);  // T-W-: d_W - d_T
        }
    } else {
        // W+-W-
        uint256_t d_wp = (type_a == 1) ? dist_a : dist_b;
        uint256_t d_wm = (type_a == 1) ? dist_b : dist_a;
        uint256_t wdiff = cpu_mod_sub(d_wm, d_wp, h_n);
        diffs[0] = cpu_mod_mul(wdiff, glv::INV2_MOD_N, h_n);
    }

    // Formula 1: conjugate diff
    if (type_a == 0 && type_b == 1) {
        uint256_t sum = cpu_mod_add(dist_a, dist_b, h_n);
        diffs[1] = cpu_mod_sub(h_n, sum, h_n);
        if (diffs[1] == h_n) diffs[1] = {0, 0, 0, 0};
    } else if (type_a == 0 && type_b == 2) {
        diffs[1] = cpu_mod_add(dist_a, dist_b, h_n);
    } else {
        diffs[1] = {0, 0, 0, 0};  // W+-W- conjugate is degenerate
    }

    // Try all 12 candidates (6 per formula)
    const char* labels[] = {
        "sym+ (mid + diff)", "sym- (mid - diff)",
        "sym+phi (mid + lambda*diff)", "sym-phi (mid - lambda*diff)",
        "sym+phi2 (mid + lambda^2*diff)", "sym-phi2 (mid - lambda^2*diff)"
    };

    for (int df = 0; df < 2 && !result.found; df++) {
        uint256_t diff = diffs[df];
        bool diff_is_zero = (diff.limbs[0] == 0 && diff.limbs[1] == 0 &&
                             diff.limbs[2] == 0 && diff.limbs[3] == 0);
        if (diff_is_zero && df > 0) continue;

        uint256_t neg_diff = cpu_mod_sub(h_n, diff, h_n);
        if (neg_diff == h_n) neg_diff = {0, 0, 0, 0};
        uint256_t lambda_diff = cpu_mod_mul(lambda_val, diff, h_n);
        uint256_t lambda2_diff = cpu_mod_mul(lambda2_val, diff, h_n);

        uint256_t candidates[6];
        candidates[0] = cpu_mod_add(s_mid_key, diff, h_n);
        candidates[1] = cpu_mod_add(s_mid_key, neg_diff, h_n);
        candidates[2] = cpu_mod_add(s_mid_key, lambda_diff, h_n);
        candidates[3] = cpu_mod_sub(s_mid_key, lambda_diff, h_n);
        candidates[4] = cpu_mod_add(s_mid_key, lambda2_diff, h_n);
        candidates[5] = cpu_mod_sub(s_mid_key, lambda2_diff, h_n);

        for (int c = 0; c < 6; c++) {
            if (verify_candidate(candidates[c])) {
                result.found = true;
                result.private_key = candidates[c];
                result.formula_idx = df * 6 + c;
                result.formula_name = std::string(diff_labels[df]) + " " + labels[c];

                fprintf(stderr, "[RESOLVER] VERIFIED via %s formula #%d: %s\n",
                        diff_labels[df], c, labels[c]);
                fprintf(stderr, "[RESOLVER] Private Key: 0x%s\n",
                        uint256_to_hex(result.private_key).c_str());
                return result;
            }
        }
    }

    fprintf(stderr, "[RESOLVER] FALSE POSITIVE: none of 12 candidates verified\n");
    return result;
}

bool resolver_verify_key(const uint256_t& candidate) { return verify_candidate(candidate); }
