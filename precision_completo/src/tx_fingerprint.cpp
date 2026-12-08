#include "tx_fingerprint.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <sstream>
#include <fstream>
#include <algorithm>
#include <sys/stat.h>
#include <dirent.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/obj_mac.h>
#include <openssl/sha.h>

// ============================================================================
// Internal utilities
// ============================================================================

static int fp_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

// Count leading zero bits in a hex string (assumed 64 hex chars = 32 bytes)
static int leading_zero_bits(const std::string& hex) {
    int bits = 0;
    for (char c : hex) {
        int nibble = fp_hex_nibble(c);
        if (nibble == 0) {
            bits += 4;
            continue;
        }
        if (nibble < 2)  { bits += 3; break; }
        if (nibble < 4)  { bits += 2; break; }
        if (nibble < 8)  { bits += 1; break; }
        break;
    }
    return bits;
}

// secp256k1 n/2 (lowercase hex, 64 chars) — s > N_HALF → low_s violation
static const std::string SECP256K1_N_HALF =
    "7fffffffffffffffffffffffffffffff5d576e7357a4501ddfe92f46681b20a0";

// Compare two 64-char lowercase hex strings: -1 / 0 / +1
static int hex_cmp(const std::string& a, const std::string& b) {
    std::string la = a, lb = b;
    std::transform(la.begin(), la.end(), la.begin(), ::tolower);
    std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
    if (la < lb) return -1;
    if (la > lb) return  1;
    return 0;
}

// ISO timestamp
static std::string iso_now() {
    time_t t = time(nullptr);
    struct tm* tm_info = localtime(&t);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", tm_info);
    return std::string(buf);
}

// Ensure directory exists
static void ensure_dir(const char* path) {
    mkdir(path, 0777);
}

// ============================================================================
// compute_fingerprint
// ============================================================================

AddressFingerprint compute_fingerprint(
    const std::string& address,
    const std::vector<SigRow>& sigs,
    const std::vector<TxMetadata>& metas)
{
    AddressFingerprint fp;
    fp.address     = address;
    fp.analyzed_at = iso_now();

    // ---- TX-level analysis ----
    std::set<std::string> seen_txids;
    for (const auto& sig : sigs) {
        if (!sig.txid.empty()) seen_txids.insert(sig.txid);
    }
    fp.tx_count  = (int)seen_txids.size();
    fp.sig_count = (int)sigs.size();

    for (const auto& meta : metas) {
        fp.version1_count         += (meta.version == 1) ? 1 : 0;
        fp.version2_count         += (meta.version == 2) ? 1 : 0;
        fp.locktime_zero_count    += (meta.locktime == 0) ? 1 : 0;
        fp.locktime_nonzero_count += (meta.locktime != 0) ? 1 : 0;
        fp.segwit_count           += meta.segwit ? 1 : 0;

        // RBF: any input with nSequence == 0xFFFFFFFD signals RBF
        bool has_rbf = false;
        for (uint32_t seq : meta.sequences) {
            if (seq == 0xFFFFFFFD || seq == 0xFFFFFFFE) { has_rbf = true; break; }
        }
        fp.rbf_count += has_rbf ? 1 : 0;
    }

    // If we have sigs but no metas (e.g. metadata fetch failed), estimate tx_count from sigs
    if (fp.tx_count == 0 && fp.sig_count > 0) {
        fp.tx_count = fp.sig_count;  // conservative fallback
    }

    // ---- Sig-level analysis ----
    double r_zero_bits_total = 0.0;
    std::map<std::string, int> r_map;  // r_hex → count

    for (const auto& sig : sigs) {
        // Skip entries without a proper DER sig (r+s both empty)
        if (sig.r.empty() || sig.s.empty()) continue;

        // Weak R (>= 8 leading zero bits)
        if (!sig.r.empty()) {
            int lzb = leading_zero_bits(sig.r);
            r_zero_bits_total += lzb;
            if (lzb >= 8) fp.weak_r_count++;
            r_map[sig.r]++;
        }

        // Low S violation
        if (!sig.s.empty() && sig.s.size() == 64) {
            if (hex_cmp(sig.s, SECP256K1_N_HALF) > 0) {
                fp.low_s_violations++;
            }
        }

        // SIGHASH type
        switch (sig.sighash_type & 0x1F) {  // mask out ANYONECANPAY bit
            case 0x01: fp.sighash_all++;    break;
            case 0x02: fp.sighash_none++;   break;
            case 0x03: fp.sighash_single++; break;
            default:   fp.sighash_all++;    break;  // treat unknown as ALL
        }
    }

    // Nonce reuse: pairs with same R
    for (const auto& kv : r_map) {
        if (kv.second >= 2) {
            fp.nonce_reuse_pairs += (kv.second * (kv.second - 1)) / 2;
        }
    }

    // Average R leading zero bits
    int effective_sigs = 0;
    for (const auto& sig : sigs) { if (!sig.r.empty() && !sig.s.empty()) effective_sigs++; }
    if (effective_sigs > 0)
        fp.avg_r_leading_zero_bits = r_zero_bits_total / effective_sigs;

    // ---- Infer labels ----
    infer_wallet_label(fp);

    return fp;
}

// ============================================================================
// infer_wallet_label
// ============================================================================

void infer_wallet_label(AddressFingerprint& fp) {
    int tx = (fp.tx_count > 0) ? fp.tx_count : 1;

    // Determine dominant version
    bool v2_dominant = (fp.version2_count * 2 > tx);  // > 50%
    bool v1_dominant = (fp.version1_count * 2 > tx);

    // Wallet label (checked in priority order)
    if (fp.weak_r_count > 0 && fp.nonce_reuse_pairs > 0) {
        fp.wallet_label = "ANDROID_SECURERANDOM_BUG";
    } else if (fp.low_s_violations > fp.sig_count / 2 && fp.sig_count > 2) {
        fp.wallet_label = "PRE_BIP66_WALLET";
    } else if (fp.weak_r_count > 0 && fp.nonce_reuse_pairs == 0) {
        fp.wallet_label = "WEAK_NONCE_GENERATOR";
    } else if (fp.nonce_reuse_pairs > 0 && fp.weak_r_count == 0) {
        fp.wallet_label = "CUSTOM_BUGGY_WALLET";
    } else if (fp.weak_r_count == 0 && fp.nonce_reuse_pairs == 0
               && fp.low_s_violations == 0 && v2_dominant) {
        fp.wallet_label = "BITCOIN_CORE_MODERN";
    } else if (fp.weak_r_count == 0 && fp.nonce_reuse_pairs == 0
               && fp.low_s_violations == 0 && v1_dominant) {
        fp.wallet_label = "BITCOIN_CORE_LEGACY";
    } else {
        fp.wallet_label = "UNKNOWN";
    }

    // Nonce method
    if (fp.nonce_reuse_pairs > 0 && fp.weak_r_count > 0) {
        fp.nonce_method = "ANDROID_SECURERANDOM";
    } else if (fp.nonce_reuse_pairs > 0) {
        fp.nonce_method = "REUSED";
    } else if (fp.weak_r_count > 0) {
        fp.nonce_method = "WEAK_NONCE";
    } else if (fp.sig_count >= 3 && fp.weak_r_count == 0 && fp.nonce_reuse_pairs == 0) {
        fp.nonce_method = "RFC6979";
    } else {
        fp.nonce_method = "UNKNOWN";
    }

    // Confidence (0-100)
    int conf = 30;
    if (fp.sig_count  >= 5)  conf += 15;
    if (fp.sig_count  >= 20) conf += 10;
    if (fp.tx_count   >= 5)  conf +=  8;
    if (fp.wallet_label != "UNKNOWN") conf += 18;
    if (fp.nonce_method != "UNKNOWN") conf += 12;
    // Consistency bonuses
    if (fp.version1_count == fp.tx_count || fp.version2_count == fp.tx_count) conf += 5;
    if (fp.locktime_zero_count == fp.tx_count || fp.locktime_nonzero_count == fp.tx_count) conf += 2;
    if (fp.sig_count > 0 && (fp.low_s_violations == 0 || fp.low_s_violations == fp.sig_count)) conf += 2;

    fp.confidence = std::min(conf, 95);
}

// ============================================================================
// compare_fingerprints
// ============================================================================

FingerprintDiff compare_fingerprints(const AddressFingerprint& a,
                                     const AddressFingerprint& b)
{
    FingerprintDiff diff;
    int score = 0;
    int checks = 0;

    auto check = [&](const std::string& label, bool match) {
        checks++;
        if (match) {
            score++;
            diff.matches.push_back(label);
        } else {
            diff.diffs.push_back(label);
        }
    };

    // Wallet label
    check("WALLET TYPE", a.wallet_label == b.wallet_label);

    // Nonce method
    check("NONCE METHOD", a.nonce_method == b.nonce_method);

    // Version dominance
    {
        int at = (a.tx_count > 0) ? a.tx_count : 1;
        int bt = (b.tx_count > 0) ? b.tx_count : 1;
        bool av2 = (a.version2_count * 2 > at);
        bool bv2 = (b.version2_count * 2 > bt);
        check("TX VERSION", av2 == bv2);
    }

    // Locktime zero dominance
    {
        int at = (a.tx_count > 0) ? a.tx_count : 1;
        int bt = (b.tx_count > 0) ? b.tx_count : 1;
        bool alt0 = (a.locktime_zero_count * 2 > at);
        bool blt0 = (b.locktime_zero_count * 2 > bt);
        check("LOCKTIME ZERO", alt0 == blt0);
    }

    // RBF usage
    {
        int at = (a.tx_count > 0) ? a.tx_count : 1;
        int bt = (b.tx_count > 0) ? b.tx_count : 1;
        bool arbf = (a.rbf_count * 2 > at);
        bool brbf = (b.rbf_count * 2 > bt);
        check("RBF SIGNAL", arbf == brbf);
    }

    // Segwit usage
    {
        int at = (a.tx_count > 0) ? a.tx_count : 1;
        int bt = (b.tx_count > 0) ? b.tx_count : 1;
        bool asw = (a.segwit_count * 2 > at);
        bool bsw = (b.segwit_count * 2 > bt);
        check("SEGWIT", asw == bsw);
    }

    // Low-S rate similarity (within 10%)
    {
        int as = (a.sig_count > 0) ? a.sig_count : 1;
        int bs = (b.sig_count > 0) ? b.sig_count : 1;
        int a_lsr = (a.sig_count - a.low_s_violations) * 100 / as;
        int b_lsr = (b.sig_count - b.low_s_violations) * 100 / bs;
        check("LOW-S RATE", std::abs(a_lsr - b_lsr) <= 10);
    }

    // Weak R
    check("WEAK-R PRESENCE", (a.weak_r_count > 0) == (b.weak_r_count > 0));

    // Nonce reuse
    check("NONCE REUSE", (a.nonce_reuse_pairs > 0) == (b.nonce_reuse_pairs > 0));

    diff.similarity = (checks > 0) ? (score * 100 / checks) : 0;
    return diff;
}

// ============================================================================
// DB helpers
// ============================================================================

static const char* DB_DIR  = "RS4_FINGERPRINT";
static const char* DB_PATH = "RS4_FINGERPRINT/fingerprint_db.csv";
static const char* DB_HDR  =
    "ADDRESS,ANALYZED_AT,TX_COUNT,SIG_COUNT,V1_PCT,V2_PCT,LT_ZERO_PCT,RBF_PCT,"
    "SEGWIT_PCT,WEAK_R,LOW_S_VIOL,NONCE_REUSE,AVG_R_ZERO_BITS,SIGHASH_ALL_PCT,"
    "WALLET_LABEL,NONCE_METHOD,CONFIDENCE\n";

// Split CSV line by comma (simple, no quoting)
static std::vector<std::string> csv_split(const std::string& line) {
    std::vector<std::string> fields;
    std::string cur;
    for (char c : line) {
        if (c == ',') { fields.push_back(cur); cur.clear(); }
        else           cur += c;
    }
    fields.push_back(cur);
    return fields;
}

// Serialize fingerprint to CSV row (no newline)
static std::string fp_to_csv_row(const AddressFingerprint& fp) {
    int tx  = (fp.tx_count  > 0) ? fp.tx_count  : 1;
    int sig = (fp.sig_count > 0) ? fp.sig_count : 1;

    int v1p   = fp.version1_count        * 100 / tx;
    int v2p   = fp.version2_count        * 100 / tx;
    int lt0p  = fp.locktime_zero_count   * 100 / tx;
    int rbfp  = fp.rbf_count             * 100 / tx;
    int segp  = fp.segwit_count          * 100 / tx;
    int sha_p = fp.sighash_all           * 100 / sig;

    char buf[512];
    snprintf(buf, sizeof(buf),
        "%s,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.1f,%d,%s,%s,%d",
        fp.address.c_str(),
        fp.analyzed_at.c_str(),
        fp.tx_count, fp.sig_count,
        v1p, v2p, lt0p, rbfp, segp,
        fp.weak_r_count, fp.low_s_violations, fp.nonce_reuse_pairs,
        fp.avg_r_leading_zero_bits,
        sha_p,
        fp.wallet_label.c_str(),
        fp.nonce_method.c_str(),
        fp.confidence);
    return std::string(buf);
}

// Parse a CSV row back to AddressFingerprint (best-effort)
static bool csv_row_to_fp(const std::string& line, AddressFingerprint& fp) {
    auto f = csv_split(line);
    if (f.size() < 17) return false;
    fp.address               = f[0];
    fp.analyzed_at           = f[1];
    fp.tx_count              = std::stoi(f[2]);
    fp.sig_count             = std::stoi(f[3]);
    // f[4]=V1_PCT ... stored as percentages — we store counts directly above,
    // so reconstruct from percentages as best effort
    int v1p   = std::stoi(f[4]);
    int v2p   = std::stoi(f[5]);
    int lt0p  = std::stoi(f[6]);
    int rbfp  = std::stoi(f[7]);
    int segp  = std::stoi(f[8]);
    fp.version1_count        = fp.tx_count * v1p  / 100;
    fp.version2_count        = fp.tx_count * v2p  / 100;
    fp.locktime_zero_count   = fp.tx_count * lt0p / 100;
    fp.locktime_nonzero_count= fp.tx_count - fp.locktime_zero_count;
    fp.rbf_count             = fp.tx_count * rbfp / 100;
    fp.segwit_count          = fp.tx_count * segp / 100;
    fp.weak_r_count          = std::stoi(f[9]);
    fp.low_s_violations      = std::stoi(f[10]);
    fp.nonce_reuse_pairs     = std::stoi(f[11]);
    fp.avg_r_leading_zero_bits = std::stod(f[12]);
    // f[13] = sighash_all_pct
    fp.sighash_all           = fp.sig_count * std::stoi(f[13]) / 100;
    fp.wallet_label          = f[14];
    fp.nonce_method          = f[15];
    fp.confidence            = std::stoi(f[16]);
    return true;
}

// ============================================================================
// save_fingerprint_db — upsert
// ============================================================================

bool save_fingerprint_db(const AddressFingerprint& fp) {
    ensure_dir(DB_DIR);

    // Read existing rows
    std::vector<std::string> rows;
    {
        std::ifstream in(DB_PATH);
        if (in.is_open()) {
            std::string line;
            while (std::getline(in, line)) {
                if (line.empty()) continue;
                rows.push_back(line);
            }
        }
    }

    std::string new_row = fp_to_csv_row(fp);

    // Remove existing header if present
    if (!rows.empty() && rows[0].substr(0, 7) == "ADDRESS") {
        rows.erase(rows.begin());
    }

    // Remove existing entry for this address (upsert)
    rows.erase(
        std::remove_if(rows.begin(), rows.end(), [&](const std::string& l) {
            auto f = csv_split(l);
            return !f.empty() && f[0] == fp.address;
        }),
        rows.end());

    // Append new row
    rows.push_back(new_row);

    // Write back
    FILE* f = fopen(DB_PATH, "w");
    if (!f) return false;
    fputs(DB_HDR, f);
    for (const auto& r : rows) {
        fputs(r.c_str(), f);
        fputc('\n', f);
    }
    fclose(f);
    return true;
}

// ============================================================================
// load_fingerprint_db
// ============================================================================

bool load_fingerprint_db(const std::string& address, AddressFingerprint& out) {
    std::ifstream in(DB_PATH);
    if (!in.is_open()) return false;

    std::string line;
    std::getline(in, line);  // skip header

    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto f = csv_split(line);
        if (!f.empty() && f[0] == address) {
            return csv_row_to_fp(line, out);
        }
    }
    return false;
}

// ============================================================================
// list_fingerprint_db
// ============================================================================

std::vector<AddressFingerprint> list_fingerprint_db() {
    std::vector<AddressFingerprint> result;
    std::ifstream in(DB_PATH);
    if (!in.is_open()) return result;

    std::string line;
    std::getline(in, line);  // skip header

    while (std::getline(in, line)) {
        if (line.empty()) continue;
        AddressFingerprint fp;
        if (csv_row_to_fp(line, fp)) {
            result.push_back(std::move(fp));
        }
    }
    return result;
}

// ============================================================================
// save_fingerprint_individual
// ============================================================================

bool save_fingerprint_individual(const AddressFingerprint& fp) {
    ensure_dir(DB_DIR);
    ensure_dir("RS4_FINGERPRINT/RSB4_FINGERPRINT_AUTHOR");

    std::string path = "RS4_FINGERPRINT/RSB4_FINGERPRINT_AUTHOR/" + fp.address + ".csv";
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return false;

    int tx  = (fp.tx_count  > 0) ? fp.tx_count  : 1;
    int sig = (fp.sig_count > 0) ? fp.sig_count : 1;
    int v1p  = fp.version1_count       * 100 / tx;
    int v2p  = fp.version2_count       * 100 / tx;
    int lt0p = fp.locktime_zero_count  * 100 / tx;
    int ltnz = fp.locktime_nonzero_count * 100 / tx;
    int rbfp = fp.rbf_count            * 100 / tx;
    int segp = fp.segwit_count         * 100 / tx;
    int lowsp= (fp.sig_count - fp.low_s_violations) * 100 / sig;
    int weakp= fp.weak_r_count         * 100 / sig;
    int sha_p= fp.sighash_all          * 100 / sig;
    int shn_p= fp.sighash_none         * 100 / sig;
    int shs_p= fp.sighash_single       * 100 / sig;
    int acp_p= 100 - sha_p - shn_p - shs_p;
    if (acp_p < 0) acp_p = 0;

    fprintf(f, "FIELD,VALUE\n");
    fprintf(f, "ADDRESS,%s\n",       fp.address.c_str());
    fprintf(f, "ANALYZED_AT,%s\n",   fp.analyzed_at.c_str());
    fprintf(f, "TX_COUNT,%d\n",      fp.tx_count);
    fprintf(f, "SIG_COUNT,%d\n",     fp.sig_count);
    fprintf(f, "WALLET_LABEL,%s\n",  fp.wallet_label.c_str());
    fprintf(f, "NONCE_METHOD,%s\n",  fp.nonce_method.c_str());
    fprintf(f, "CONFIDENCE,%d%%\n",  fp.confidence);
    fprintf(f, "V1_PCT,%d%%\n",      v1p);
    fprintf(f, "V2_PCT,%d%%\n",      v2p);
    fprintf(f, "LT_ZERO_PCT,%d%%\n", lt0p);
    fprintf(f, "LT_NONZERO_PCT,%d%%\n", ltnz);
    fprintf(f, "RBF_PCT,%d%%\n",     rbfp);
    fprintf(f, "SEGWIT_PCT,%d%%\n",  segp);
    fprintf(f, "LOW_S_OK_PCT,%d%%\n",lowsp);
    fprintf(f, "LOW_S_VIOLATIONS,%d\n", fp.low_s_violations);
    fprintf(f, "WEAK_R_COUNT,%d\n",  fp.weak_r_count);
    fprintf(f, "WEAK_R_PCT,%d%%\n",  weakp);
    fprintf(f, "NONCE_REUSE_PAIRS,%d\n", fp.nonce_reuse_pairs);
    fprintf(f, "AVG_R_ZERO_BITS,%.2f\n", fp.avg_r_leading_zero_bits);
    fprintf(f, "SIGHASH_ALL_PCT,%d%%\n",    sha_p);
    fprintf(f, "SIGHASH_NONE_PCT,%d%%\n",   shn_p);
    fprintf(f, "SIGHASH_SINGLE_PCT,%d%%\n", shs_p);
    fprintf(f, "SIGHASH_ACP_PCT,%d%%\n",    acp_p);
    fclose(f);
    return true;
}

// ============================================================================
// save_author_files — group analysis output
// RS4_FINGERPRINT/RS4B_FINGERPRINT_GROUPAUTHOR/AUTHOR<N>.csv
// N è incrementale globale: si scansiona la cartella per trovare il massimo
// esistente, poi si assegnano N+1, N+2, ... ai nuovi cluster.
// Un cluster viene salvato solo se ha >= 2 membri.
// ============================================================================

std::vector<std::string> save_author_files(
    const std::vector<AddressFingerprint>& fps,
    const std::vector<std::vector<int>>& clusters)
{
    static const char* GROUP_DIR = "RS4_FINGERPRINT/RS4B_FINGERPRINT_GROUPAUTHOR";
    ensure_dir("RS4_FINGERPRINT");
    ensure_dir(GROUP_DIR);

    // Trova il prossimo numero incrementale scannerizzando AUTHOR*.csv esistenti
    int next_num = 1;
    {
        DIR* d = opendir(GROUP_DIR);
        if (d) {
            struct dirent* ent;
            while ((ent = readdir(d)) != nullptr) {
                std::string name(ent->d_name);
                if (name.rfind("AUTHOR", 0) != 0) continue;
                std::string numpart = name.substr(6);
                size_t dot = numpart.find('.');
                if (dot != std::string::npos) numpart = numpart.substr(0, dot);
                if (numpart.empty()) continue;
                try {
                    int n = std::stoi(numpart);
                    if (n >= next_num) next_num = n + 1;
                } catch (...) {}
            }
            closedir(d);
        }
    }

    std::vector<std::string> created;
    std::string ts = iso_now();

    for (const auto& members : clusters) {
        if ((int)members.size() < 2) continue;  // singletons: nessun file

        int author_num = next_num++;
        char path[256];
        snprintf(path, sizeof(path), "%s/AUTHOR%d.csv", GROUP_DIR, author_num);

        FILE* f = fopen(path, "w");
        if (!f) continue;

        // Wallet label e nonce method dominanti (più frequenti nel cluster)
        std::map<std::string, int> wl_cnt, nm_cnt;
        for (int idx : members) {
            wl_cnt[fps[idx].wallet_label]++;
            nm_cnt[fps[idx].nonce_method]++;
        }
        std::string dom_wl = wl_cnt.begin()->first;
        for (auto& kv : wl_cnt) if (kv.second > wl_cnt[dom_wl]) dom_wl = kv.first;
        std::string dom_nm = nm_cnt.begin()->first;
        for (auto& kv : nm_cnt) if (kv.second > nm_cnt[dom_nm]) dom_nm = kv.first;

        // ── Intestazione ──────────────────────────────────────────────────
        fprintf(f, "AUTHOR_ID,%d\n",        author_num);
        fprintf(f, "ANALYZED_AT,%s\n",      ts.c_str());
        fprintf(f, "MEMBER_COUNT,%d\n",     (int)members.size());
        fprintf(f, "DOMINANT_WALLET,%s\n",  dom_wl.c_str());
        fprintf(f, "DOMINANT_NONCE,%s\n",   dom_nm.c_str());
        fprintf(f, "\n");

        // ── Sezione MEMBERS ───────────────────────────────────────────────
        fprintf(f, "SECTION,MEMBERS\n");
        fprintf(f, "ADDRESS,TX,SIG,WEAK_R,LOW_S_VIOL,NONCE_REUSE,AVG_R_ZERO_BITS,WALLET_LABEL,NONCE_METHOD,CONFIDENCE\n");
        for (int idx : members) {
            const auto& fp = fps[idx];
            fprintf(f, "%s,%d,%d,%d,%d,%d,%.2f,%s,%s,%d\n",
                    fp.address.c_str(),
                    fp.tx_count, fp.sig_count,
                    fp.weak_r_count, fp.low_s_violations,
                    fp.nonce_reuse_pairs,
                    fp.avg_r_leading_zero_bits,
                    fp.wallet_label.c_str(),
                    fp.nonce_method.c_str(),
                    fp.confidence);
        }
        fprintf(f, "\n");

        // ── Sezione PAIRS (cross-correlazione intra-cluster) ──────────────
        fprintf(f, "SECTION,PAIRS\n");
        fprintf(f, "ADDR1,ADDR2,SIMILARITY,"
                   "WALLET_TYPE,NONCE_METHOD,TX_VERSION,LOCKTIME,RBF,SEGWIT,"
                   "LOW_S_RATE,WEAK_R,NONCE_REUSE\n");

        // Helper: 1 se label è nella lista match, 0 altrimenti
        auto has_match = [](const FingerprintDiff& d, const char* label) -> int {
            for (const auto& m : d.matches)
                if (m == label) return 1;
            return 0;
        };

        for (int mi = 0; mi < (int)members.size(); mi++) {
            for (int mj = mi + 1; mj < (int)members.size(); mj++) {
                int i = members[mi], j = members[mj];
                FingerprintDiff d = compare_fingerprints(fps[i], fps[j]);
                fprintf(f, "%s,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
                        fps[i].address.c_str(),
                        fps[j].address.c_str(),
                        d.similarity,
                        has_match(d, "WALLET TYPE"),
                        has_match(d, "NONCE METHOD"),
                        has_match(d, "TX VERSION"),
                        has_match(d, "LOCKTIME ZERO"),
                        has_match(d, "RBF SIGNAL"),
                        has_match(d, "SEGWIT"),
                        has_match(d, "LOW-S RATE"),
                        has_match(d, "WEAK-R PRESENCE"),
                        has_match(d, "NONCE REUSE"));
            }
        }

        fclose(f);
        created.push_back(std::string(path));
    }

    return created;
}

// ============================================================================
// BN helpers (file-local)
// ============================================================================

static BIGNUM*  g_fp_N   = nullptr;
static BN_CTX*  g_fp_ctx = nullptr;

static void fp_bn_init() {
    if (g_fp_N) return;
    g_fp_ctx = BN_CTX_new();
    g_fp_N   = BN_new();
    BN_hex2bn(&g_fp_N,
        "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141");
}

// Pad hex string to 64 lowercase chars
static std::string fp_pad64(const std::string& h) {
    std::string s = h;
    for (char& c : s) c = (char)tolower((unsigned char)c);
    while (s.size() < 64) s = "0" + s;
    return s;
}

// Verify that privkey d_hex * G == compressed pubkey_hex
// Returns false if pubkey empty or EC op fails
static bool fp_verify_privkey(const std::string& d_hex,
                               const std::string& pubkey_hex) {
    if (pubkey_hex.size() < 66) return false;   // compressed = 33 bytes = 66 hex
    EC_GROUP* grp = EC_GROUP_new_by_curve_name(NID_secp256k1);
    if (!grp) return false;
    BIGNUM* d   = BN_new();
    BN_hex2bn(&d, d_hex.c_str());
    EC_POINT* pt = EC_POINT_new(grp);
    EC_POINT_mul(grp, pt, d, nullptr, nullptr, g_fp_ctx);
    unsigned char buf[65];
    size_t len = EC_POINT_point2oct(grp, pt,
                     POINT_CONVERSION_COMPRESSED, buf, 65, g_fp_ctx);
    std::string computed;
    for (size_t i = 0; i < len; i++) {
        char tmp[3]; snprintf(tmp, sizeof(tmp), "%02x", buf[i]);
        computed += tmp;
    }
    BN_free(d); EC_POINT_free(pt); EC_GROUP_free(grp);
    // Case-insensitive compare
    std::string pk = pubkey_hex;
    for (char& c : pk) c = (char)tolower((unsigned char)c);
    return (computed == pk);
}

// ============================================================================
// compute_range_constraints
// Per ogni firma WEAK_R del target: calcola i 2 candidati d (k≈r, k≈-r)
// e, se pubkey disponibile, li verifica via EC point multiplication.
// ============================================================================

RangeConstraintResult compute_range_constraints(const std::vector<SigRow>& sigs) {
    fp_bn_init();
    RangeConstraintResult res;
    res.total_sigs = (int)sigs.size();

    for (const auto& sig : sigs) {
        if (sig.r.size() != 64 || sig.s.size() != 64) continue;
        if (sig.z.empty()) continue;

        SigConstraint sc;
        sc.txid      = sig.txid;
        sc.input_idx = sig.input_idx;
        sc.r_zero_bits = leading_zero_bits(sig.r);

        // Classify by zero-bit threshold
        if      (sc.r_zero_bits >= 32) sc.type = "WEAK_R_HIGH";
        else if (sc.r_zero_bits >= 16) sc.type = "WEAK_R_MED";
        else if (sc.r_zero_bits >=  8) sc.type = "WEAK_R_LOW";
        else { sc.type = "NONE"; res.constraints.push_back(sc); continue; }

        res.weak_r_count++;
        if (sc.r_zero_bits > res.max_zero_bits) res.max_zero_bits = sc.r_zero_bits;

        // Build BIGNUMs
        BIGNUM* r = BN_new(); BIGNUM* s = BN_new(); BIGNUM* z = BN_new();
        BN_hex2bn(&r, sig.r.c_str());
        BN_hex2bn(&s, sig.s.c_str());
        std::string z_pad = fp_pad64(sig.z);
        BN_hex2bn(&z, z_pad.c_str());

        // r_inv = modinv(r, N)
        BIGNUM* r_inv = BN_mod_inverse(nullptr, r, g_fp_N, g_fp_ctx);

        // rinvz = r_inv * z mod N
        BIGNUM* rinvz = BN_new();
        BN_mod_mul(rinvz, r_inv, z, g_fp_N, g_fp_ctx);

        BIGNUM* d1 = BN_new(); BIGNUM* d2 = BN_new();

        // d_cand1 = s - rinvz mod N   (for k = r)
        BN_mod_sub(d1, s, rinvz, g_fp_N, g_fp_ctx);

        // d_cand2 = -s - rinvz mod N  (for k = n-r = -r)
        BIGNUM* neg_s = BN_new();
        BN_zero(neg_s);
        BN_mod_sub(neg_s, neg_s, s, g_fp_N, g_fp_ctx);  // neg_s = -s mod N
        BN_mod_sub(d2, neg_s, rinvz, g_fp_N, g_fp_ctx);

        char* h1 = BN_bn2hex(d1); sc.d_cand1 = fp_pad64(h1); OPENSSL_free(h1);
        char* h2 = BN_bn2hex(d2); sc.d_cand2 = fp_pad64(h2); OPENSSL_free(h2);

        // Verify vs pubkey if available
        if (!sig.pubkey.empty()) {
            sc.cand1_ok = fp_verify_privkey(sc.d_cand1, sig.pubkey);
            sc.cand2_ok = fp_verify_privkey(sc.d_cand2, sig.pubkey);
            if (sc.cand1_ok) res.verified_candidates.push_back(sc.d_cand1);
            if (sc.cand2_ok) res.verified_candidates.push_back(sc.d_cand2);
        }

        BN_free(r); BN_free(s); BN_free(z);
        BN_free(r_inv); BN_free(rinvz); BN_free(d1); BN_free(d2); BN_free(neg_s);

        res.constraints.push_back(sc);
    }

    // Build recommendation
    if (!res.verified_candidates.empty()) {
        char buf[80];
        snprintf(buf, sizeof(buf), "CHIAVE TROVATA — %d candidati verificati vs pubkey",
                 (int)res.verified_candidates.size());
        res.recommended = buf;
    } else if (res.weak_r_count > 0 && res.max_zero_bits >= 32) {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "Verifica diretta %d cand. (k=r / k=-r) — oppure BSGS su k<%d bit",
                 res.weak_r_count * 2, 256 - res.max_zero_bits);
        res.recommended = buf;
    } else if (res.weak_r_count > 0) {
        char buf[80];
        snprintf(buf, sizeof(buf),
                 "BSGS nonce k<%d bit — costo O(2^%d) — poi d=r^-1*(k*s-z)",
                 256 - res.max_zero_bits, (256 - res.max_zero_bits) / 2);
        res.recommended = buf;
    } else {
        res.recommended = "Nessun bias WEAK_R — Kangaroo nel range specificato";
    }

    return res;
}

// ============================================================================
// analyze_puzzle_prng  (Strada A)
// Carica puzzle_solutions.csv, testa pattern ARITHMETIC e LCG sulle d note
// ============================================================================

PuzzlePattern analyze_puzzle_prng(const std::string& csv_path) {
    fp_bn_init();
    PuzzlePattern pat;

    FILE* f = fopen(csv_path.c_str(), "r");
    if (!f) { pat.type = "NO_FILE"; return pat; }

    struct PK { int num; std::string hex; };
    std::vector<PK> keys;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        // Split by comma: num , address , privkey_hex
        std::vector<std::string> parts;
        std::string cur;
        for (char* p = line; *p && *p != '\n' && *p != '\r'; p++) {
            if (*p == ',') { parts.push_back(cur); cur.clear(); }
            else            cur += *p;
        }
        parts.push_back(cur);
        if (parts.size() < 3) continue;
        try {
            int num = std::stoi(parts[0]);
            std::string hex = parts[2];
            // Strip spaces/quotes
            while (!hex.empty() && (hex.front() == ' ' || hex.front() == '"'))
                hex = hex.substr(1);
            while (!hex.empty() && (hex.back()  == ' ' || hex.back()  == '"'))
                hex.pop_back();
            if (hex.size() > 64) continue;
            hex = fp_pad64(hex);
            if (hex.size() == 64) keys.push_back({num, hex});
        } catch (...) {}
    }
    fclose(f);

    std::sort(keys.begin(), keys.end(),
              [](const PK& a, const PK& b){ return a.num < b.num; });

    pat.num_known = (int)keys.size();
    pat.type = "NONE";

    if (keys.size() < 3) {
        pat.note = "Servono almeno 3 chiavi per analisi PRNG";
        pat.type = "FEW_KEYS";
        return pat;
    }

    // ── Test ARITHMETIC: d[i+1] - d[i] = costante ────────────────────────
    {
        BIGNUM* d0   = BN_new(); BN_hex2bn(&d0, keys[0].hex.c_str());
        BIGNUM* d1   = BN_new(); BN_hex2bn(&d1, keys[1].hex.c_str());
        BIGNUM* step = BN_new();
        BN_mod_sub(step, d1, d0, g_fp_N, g_fp_ctx);  // step = d1 - d0 mod N

        bool arithmetic = true;
        for (size_t i = 2; i < keys.size(); i++) {
            BIGNUM* di   = BN_new(); BN_hex2bn(&di,   keys[i  ].hex.c_str());
            BIGNUM* di_1 = BN_new(); BN_hex2bn(&di_1, keys[i-1].hex.c_str());
            BIGNUM* diff = BN_new();
            BN_mod_sub(diff, di, di_1, g_fp_N, g_fp_ctx);
            if (BN_cmp(diff, step) != 0) arithmetic = false;
            BN_free(di); BN_free(di_1); BN_free(diff);
            if (!arithmetic) break;
        }

        if (arithmetic) {
            pat.found = true; pat.type = "ARITHMETIC";
            char* sh = BN_bn2hex(step);
            pat.step_hex = fp_pad64(sh); OPENSSL_free(sh);
            pat.note = "Progressione aritmetica confermata — generatore lineare rilevato";
            BN_free(d0); BN_free(d1); BN_free(step);
            return pat;
        }
        BN_free(d0); BN_free(d1); BN_free(step);
    }

    // ── Test LCG: d[i] = a*d[i-1] + b mod N ─────────────────────────────
    // Stima a e b dalle prime 3 chiavi, verifica sul resto
    {
        BIGNUM* d0    = BN_new(); BN_hex2bn(&d0, keys[0].hex.c_str());
        BIGNUM* d1    = BN_new(); BN_hex2bn(&d1, keys[1].hex.c_str());
        BIGNUM* d2    = BN_new(); BN_hex2bn(&d2, keys[2].hex.c_str());
        BIGNUM* diff01= BN_new();
        BIGNUM* diff12= BN_new();
        BIGNUM* lcg_a = BN_new();
        BIGNUM* lcg_b = BN_new();
        bool lcg = false;

        BN_mod_sub(diff01, d1, d0, g_fp_N, g_fp_ctx);  // d1 - d0
        BN_mod_sub(diff12, d2, d1, g_fp_N, g_fp_ctx);  // d2 - d1

        if (!BN_is_zero(diff01)) {
            BIGNUM* inv01 = BN_mod_inverse(nullptr, diff01, g_fp_N, g_fp_ctx);
            BN_mod_mul(lcg_a, diff12, inv01, g_fp_N, g_fp_ctx);
            // b = d1 - a*d0 mod N
            BIGNUM* tmp = BN_new();
            BN_mod_mul(tmp, lcg_a, d0, g_fp_N, g_fp_ctx);
            BN_mod_sub(lcg_b, d1, tmp, g_fp_N, g_fp_ctx);
            BN_free(tmp); BN_free(inv01);

            // Verify with remaining keys (prev = d2, start from i=3)
            lcg = true;
            BIGNUM* prev = BN_new(); BN_copy(prev, d2);
            for (size_t i = 3; i < keys.size(); i++) {
                BIGNUM* pred   = BN_new();
                BIGNUM* actual = BN_new(); BN_hex2bn(&actual, keys[i].hex.c_str());
                BN_mod_mul(pred, lcg_a, prev, g_fp_N, g_fp_ctx);
                BN_mod_add(pred, pred, lcg_b, g_fp_N, g_fp_ctx);
                if (BN_cmp(pred, actual) != 0) lcg = false;
                BN_copy(prev, actual);
                BN_free(pred); BN_free(actual);
                if (!lcg) break;
            }
            BN_free(prev);
        }

        if (lcg) {
            pat.found = true; pat.type = "LCG";
            char* ah = BN_bn2hex(lcg_a); pat.lcg_a_hex = fp_pad64(ah); OPENSSL_free(ah);
            char* bh = BN_bn2hex(lcg_b); pat.lcg_b_hex = fp_pad64(bh); OPENSSL_free(bh);
            pat.note = "LCG confermato su tutte le chiavi note — predizione possibile";
            BN_free(d0); BN_free(d1); BN_free(d2);
            BN_free(diff01); BN_free(diff12); BN_free(lcg_a); BN_free(lcg_b);
            return pat;
        }

        BN_free(d0); BN_free(d1); BN_free(d2);
        BN_free(diff01); BN_free(diff12); BN_free(lcg_a); BN_free(lcg_b);
    }

    // ── Test RATIO: d[i+1] / d[i] mod N = costante ──────────────────────
    {
        BIGNUM* d0 = BN_new(); BN_hex2bn(&d0, keys[0].hex.c_str());
        BIGNUM* d1 = BN_new(); BN_hex2bn(&d1, keys[1].hex.c_str());
        BIGNUM* ratio = BN_new();

        if (!BN_is_zero(d0)) {
            BIGNUM* d0_inv = BN_mod_inverse(nullptr, d0, g_fp_N, g_fp_ctx);
            if (d0_inv) {
                BN_mod_mul(ratio, d1, d0_inv, g_fp_N, g_fp_ctx);
                BN_free(d0_inv);

                bool ratio_ok = true;
                for (size_t i = 2; i < keys.size(); i++) {
                    BIGNUM* di   = BN_new(); BN_hex2bn(&di,   keys[i  ].hex.c_str());
                    BIGNUM* di_1 = BN_new(); BN_hex2bn(&di_1, keys[i-1].hex.c_str());
                    BIGNUM* ri   = BN_new();
                    BIGNUM* di_1_inv = BN_mod_inverse(nullptr, di_1, g_fp_N, g_fp_ctx);
                    if (!di_1_inv) { ratio_ok = false; BN_free(di); BN_free(di_1); BN_free(ri); break; }
                    BN_mod_mul(ri, di, di_1_inv, g_fp_N, g_fp_ctx);
                    if (BN_cmp(ri, ratio) != 0) ratio_ok = false;
                    BN_free(di); BN_free(di_1); BN_free(ri); BN_free(di_1_inv);
                    if (!ratio_ok) break;
                }
                if (ratio_ok) {
                    pat.found = true; pat.type = "RATIO";
                    char* rh = BN_bn2hex(ratio);
                    pat.ratio_hex = fp_pad64(rh); OPENSSL_free(rh);
                    pat.note = "Rapporto moltiplicativo costante d[i+1]/d[i] mod n — generatore geometrico";
                    BN_free(d0); BN_free(d1); BN_free(ratio);
                    return pat;
                }
            }
        }
        BN_free(d0); BN_free(d1); BN_free(ratio);
    }

    // ── Test SHA256 chain: d[i+1] = SHA256(d[i]) ────────────────────────
    {
        bool sha_direct = true;   // d[i+1] = SHA256(d[i])
        bool sha_num    = true;   // d[i]   = SHA256("puzzle" + num_i)
        bool sha_seed   = true;   // d[i]   = SHA256(d[0] + num_i)  (seed + index)

        unsigned char hash[32];
        // Test 1: SHA256 chain d[i+1] = SHA256(d[i])
        for (size_t i = 0; i + 1 < keys.size(); i++) {
            // Convert hex to bytes
            unsigned char di_bytes[32];
            for (int b = 0; b < 32; b++) {
                di_bytes[b] = (unsigned char)(
                    (fp_hex_nibble(keys[i].hex[b*2]) << 4) |
                     fp_hex_nibble(keys[i].hex[b*2+1]));
            }
            SHA256(di_bytes, 32, hash);
            // Compare with d[i+1]
            char computed[65];
            for (int b = 0; b < 32; b++)
                snprintf(computed + b*2, 3, "%02x", hash[b]);
            computed[64] = 0;
            std::string comp_str(computed);
            std::string next_lower = keys[i+1].hex;
            std::transform(next_lower.begin(), next_lower.end(), next_lower.begin(), ::tolower);
            std::transform(comp_str.begin(), comp_str.end(), comp_str.begin(), ::tolower);
            if (comp_str != next_lower) { sha_direct = false; break; }
        }
        if (sha_direct) {
            pat.found = true; pat.type = "SHA256_CHAIN";
            pat.sha_variant = "SHA256(d[i])";
            pat.note = "Catena SHA256 diretta confermata: d[i+1] = SHA256(d[i])";
            return pat;
        }

        // Test 2: d[i] = SHA256("puzzle" + num)
        for (size_t i = 0; i < keys.size(); i++) {
            std::string input = "puzzle" + std::to_string(keys[i].num);
            SHA256((unsigned char*)input.c_str(), input.size(), hash);
            char computed[65];
            for (int b = 0; b < 32; b++)
                snprintf(computed + b*2, 3, "%02x", hash[b]);
            computed[64] = 0;
            std::string comp_str(computed);
            std::string d_lower = keys[i].hex;
            std::transform(d_lower.begin(), d_lower.end(), d_lower.begin(), ::tolower);
            std::transform(comp_str.begin(), comp_str.end(), comp_str.begin(), ::tolower);
            if (comp_str != d_lower) { sha_num = false; break; }
        }
        if (sha_num) {
            pat.found = true; pat.type = "SHA256_CHAIN";
            pat.sha_variant = "SHA256(\"puzzle\"+num)";
            pat.note = "Pattern SHA256 con indice: d[i] = SHA256(\"puzzle\" + puzzle_num)";
            return pat;
        }

        // Test 3: d[i] = SHA256(seed_hex || num) where seed = d[0]
        for (size_t i = 1; i < keys.size(); i++) {
            std::string input = keys[0].hex + std::to_string(keys[i].num);
            SHA256((unsigned char*)input.c_str(), input.size(), hash);
            char computed[65];
            for (int b = 0; b < 32; b++)
                snprintf(computed + b*2, 3, "%02x", hash[b]);
            computed[64] = 0;
            std::string comp_str(computed);
            std::string d_lower = keys[i].hex;
            std::transform(d_lower.begin(), d_lower.end(), d_lower.begin(), ::tolower);
            std::transform(comp_str.begin(), comp_str.end(), comp_str.begin(), ::tolower);
            if (comp_str != d_lower) { sha_seed = false; break; }
        }
        if (sha_seed) {
            pat.found = true; pat.type = "SHA256_CHAIN";
            pat.sha_variant = "SHA256(seed+num)";
            pat.note = "Pattern SHA256 con seed: d[i] = SHA256(d[0] || puzzle_num)";
            return pat;
        }
    }

    // ── Test BIP32 sequential derivation: CKD(parent, i) ────────────────
    // If keys are at sequential BIP32 paths m/0/65, m/0/70 etc:
    // child_i = parse256(IL) + parent_key mod n   where IL = HMAC-SHA512(chain, pubkey||ser32(i))
    // With 2 consecutive children and known indices, test: d[j] - d[i] = f(j) - f(i) (index-dependent)
    // Simpler: test if d[i+1] - d[i] varies proportionally with index gap
    {
        // For BIP32 non-hardened: d_child(i) = IL(i) + d_parent mod n
        // So d_child(j) - d_child(i) = IL(j) - IL(i) mod n
        // We can't recover parent without chain_code, but we can test consistency:
        // If (d[2]-d[1])/(idx[2]-idx[1]) == (d[1]-d[0])/(idx[1]-idx[0])  → linear in index (unlikely for BIP32)
        // Real test: check if differences scale with HMAC variation
        // Since without chain_code we can't compute IL, we check linear-in-index as proxy
        bool bip32_linear = true;
        if (keys.size() >= 3) {
            BIGNUM* d0 = BN_new(); BN_hex2bn(&d0, keys[0].hex.c_str());
            BIGNUM* d1 = BN_new(); BN_hex2bn(&d1, keys[1].hex.c_str());
            BIGNUM* d2 = BN_new(); BN_hex2bn(&d2, keys[2].hex.c_str());
            BIGNUM* diff01 = BN_new(); BN_mod_sub(diff01, d1, d0, g_fp_N, g_fp_ctx);
            BIGNUM* diff12 = BN_new(); BN_mod_sub(diff12, d2, d1, g_fp_N, g_fp_ctx);

            int gap01 = keys[1].num - keys[0].num;
            int gap12 = keys[2].num - keys[1].num;
            if (gap01 > 0 && gap12 > 0) {
                // Normalize: diff_per_index = diff / gap
                BIGNUM* gap01_bn = BN_new(); BN_set_word(gap01_bn, gap01);
                BIGNUM* gap12_bn = BN_new(); BN_set_word(gap12_bn, gap12);
                // rate01 = diff01 * inv(gap01) mod n
                BIGNUM* inv_g01 = BN_mod_inverse(nullptr, gap01_bn, g_fp_N, g_fp_ctx);
                BIGNUM* inv_g12 = BN_mod_inverse(nullptr, gap12_bn, g_fp_N, g_fp_ctx);
                BIGNUM* rate01 = BN_new(); BN_mod_mul(rate01, diff01, inv_g01, g_fp_N, g_fp_ctx);
                BIGNUM* rate12 = BN_new(); BN_mod_mul(rate12, diff12, inv_g12, g_fp_N, g_fp_ctx);

                if (BN_cmp(rate01, rate12) == 0) {
                    // Verify on remaining keys
                    for (size_t i = 3; i < keys.size() && bip32_linear; i++) {
                        BIGNUM* di   = BN_new(); BN_hex2bn(&di,   keys[i  ].hex.c_str());
                        BIGNUM* di_1 = BN_new(); BN_hex2bn(&di_1, keys[i-1].hex.c_str());
                        BIGNUM* diff_i = BN_new(); BN_mod_sub(diff_i, di, di_1, g_fp_N, g_fp_ctx);
                        int gap_i = keys[i].num - keys[i-1].num;
                        BIGNUM* gap_i_bn = BN_new(); BN_set_word(gap_i_bn, gap_i);
                        BIGNUM* inv_gi = BN_mod_inverse(nullptr, gap_i_bn, g_fp_N, g_fp_ctx);
                        BIGNUM* rate_i = BN_new();
                        if (inv_gi) {
                            BN_mod_mul(rate_i, diff_i, inv_gi, g_fp_N, g_fp_ctx);
                            if (BN_cmp(rate_i, rate01) != 0) bip32_linear = false;
                            BN_free(inv_gi);
                        } else { bip32_linear = false; }
                        BN_free(di); BN_free(di_1); BN_free(diff_i);
                        BN_free(gap_i_bn); BN_free(rate_i);
                    }
                } else {
                    bip32_linear = false;
                }
                BN_free(gap01_bn); BN_free(gap12_bn);
                BN_free(inv_g01); BN_free(inv_g12);
                BN_free(rate01); BN_free(rate12);
            } else {
                bip32_linear = false;
            }
            BN_free(d0); BN_free(d1); BN_free(d2);
            BN_free(diff01); BN_free(diff12);

            if (bip32_linear) {
                pat.found = true; pat.type = "BIP32_SEQ";
                pat.bip32_path_prefix = "m/0/";
                pat.note = "Derivazione lineare in indice confermata — compatibile con BIP32 path sequenziale";
                return pat;
            }
        }
    }

    // ── Test MT19937: untemper d values → attempt state recovery ─────────
    // Each 256-bit d gives 8 x 32-bit MT outputs.
    // With >=3 keys (24 outputs) try partial state reconstruction.
    {
        std::vector<uint32_t> mt_outputs;
        for (const auto& k : keys) {
            // Split 64 hex = 8 × 8 hex = 8 × 32-bit words (big-endian)
            for (int w = 0; w < 8; w++) {
                std::string word_hex = k.hex.substr(w * 8, 8);
                uint32_t val = (uint32_t)strtoul(word_hex.c_str(), nullptr, 16);
                mt_outputs.push_back(val);
            }
        }

        // MT19937 untemper: reverse the tempering transform
        auto untemper = [](uint32_t y) -> uint32_t {
            // Reverse y ^= y >> 18
            y ^= y >> 18;
            // Reverse y ^= (y << 15) & 0xEFC60000
            y ^= (y << 15) & 0xEFC60000u;
            // Reverse y ^= (y << 7) & 0x9D2C5680
            {
                uint32_t t = y;
                t = y ^ ((t << 7) & 0x9D2C5680u);
                t = y ^ ((t << 7) & 0x9D2C5680u);
                t = y ^ ((t << 7) & 0x9D2C5680u);
                t = y ^ ((t << 7) & 0x9D2C5680u);
                y = t;
            }
            // Reverse y ^= y >> 11
            y ^= y >> 11;
            y ^= y >> 22;
            return y;
        };

        // Try: if outputs are consecutive MT state entries, predict next
        // Build untempered state
        if (mt_outputs.size() >= 24) {
            std::vector<uint32_t> state;
            for (auto v : mt_outputs) state.push_back(untemper(v));

            // Verify: temper state[i] should reproduce mt_outputs[i]
            auto temper = [](uint32_t y) -> uint32_t {
                y ^= y >> 11;
                y ^= (y << 7) & 0x9D2C5680u;
                y ^= (y << 15) & 0xEFC60000u;
                y ^= y >> 18;
                return y;
            };

            bool consistent = true;
            for (size_t i = 0; i < mt_outputs.size(); i++) {
                if (temper(state[i]) != mt_outputs[i]) { consistent = false; break; }
            }

            if (consistent && state.size() >= 16) {
                // Try MT twist: predict state[624..] from state[0..623]
                // With partial state: verify twist relation between windows
                // MT twist: state[i] = state[i+397] ^ (mix >> 1) ^ (mag[mix&1])
                // where mix = (state[i]&0x80000000) | (state[i+1]&0x7FFFFFFF)
                // We can't verify full twist without 624 entries, but test periodicity
                bool mt_periodic = false;
                if (state.size() >= 16) {
                    // Check if state repeats with any period in [1..state.size()/2]
                    for (int period = 1; period <= (int)state.size() / 2; period++) {
                        bool ok = true;
                        for (int j = period; j < (int)state.size(); j++) {
                            if (state[j] != state[j - period]) { ok = false; break; }
                        }
                        if (ok) { mt_periodic = true; break; }
                    }
                }

                if (mt_periodic) {
                    pat.found = true; pat.type = "MT19937";
                    pat.note = "Periodicita MT19937 rilevata — stato PRNG parzialmente ricostruibile";
                    return pat;
                }
            }
        }
    }

    pat.note = "Nessun pattern PRNG nelle chiavi note (LCG/ARITH/SHA256/RATIO/BIP32/MT negativi)";
    return pat;
}

// ============================================================================
// analyze_nonce_sequence
// Per i puzzle risolti (d noto): k_i = inv(s_i)*(z_i + r_i*d_i) mod n
// Cerca pattern SEQUENTIAL/LCG nella sequenza k.
// Se trovato: predice k_target → d_target = inv(r_t)*(s_t*k_pred - z_t) mod n
// Verifica d_target*G == pubkey_target.
// ============================================================================

NonceSeqResult analyze_nonce_sequence(
    std::vector<KSeqEntry>& entries,
    const KSeqEntry& target)
{
    fp_bn_init();
    NonceSeqResult res;

    // Sort by input_idx
    std::sort(entries.begin(), entries.end(),
              [](const KSeqEntry& a, const KSeqEntry& b){
                  return a.input_idx < b.input_idx;
              });

    // ── Step 1: compute k for each entry with known d and non-empty z ──────
    std::vector<std::pair<int,BIGNUM*>> k_vals; // (input_idx, k BN)

    for (auto& e : entries) {
        if (e.d_hex.empty() || e.r_hex.empty() ||
            e.s_hex.empty() || e.z_hex.empty()) continue;

        BIGNUM* r = BN_new(); BN_hex2bn(&r, fp_pad64(e.r_hex).c_str());
        BIGNUM* s = BN_new(); BN_hex2bn(&s, fp_pad64(e.s_hex).c_str());
        BIGNUM* z = BN_new(); BN_hex2bn(&z, fp_pad64(e.z_hex).c_str());
        BIGNUM* d = BN_new(); BN_hex2bn(&d, e.d_hex.c_str());

        // k = inv(s) * (z + r*d) mod n
        BIGNUM* s_inv = BN_mod_inverse(nullptr, s, g_fp_N, g_fp_ctx);
        BIGNUM* rd    = BN_new(); BN_mod_mul(rd, r, d, g_fp_N, g_fp_ctx);
        BIGNUM* zprd  = BN_new(); BN_mod_add(zprd, z, rd, g_fp_N, g_fp_ctx);
        BIGNUM* k     = BN_new(); BN_mod_mul(k, s_inv, zprd, g_fp_N, g_fp_ctx);

        char* kh = BN_bn2hex(k);
        e.k_hex = fp_pad64(kh); OPENSSL_free(kh);

        k_vals.push_back({e.input_idx, k});   // k ownership passed to vector

        BN_free(r); BN_free(s); BN_free(z); BN_free(d);
        BN_free(s_inv); BN_free(rd); BN_free(zprd);
    }

    res.k_count = (int)k_vals.size();

    // Build sample for display (first 5)
    for (int i = 0; i < (int)k_vals.size() && i < 5; i++)
        res.k_sample.push_back(entries[i].k_hex);

    // ── Step 2: nonce reuse check ─────────────────────────────────────────
    {
        std::map<std::string,int> seen;
        for (const auto& e : entries) if (!e.k_hex.empty()) seen[e.k_hex]++;
        for (const auto& kv : seen) if (kv.second > 1) res.nonce_reuse_count++;
    }

    if (k_vals.size() < 2) {
        res.pattern = "NO_DATA";
        res.note    = "Servono >=2 nonce k calcolati (puzzle risolti con z noto)";
        for (auto& kv : k_vals) BN_free(kv.second);
        return res;
    }

    // Extract ordered BIGNUM* array
    std::vector<BIGNUM*> ks;
    for (auto& kv : k_vals) ks.push_back(kv.second);

    // Gap between last known input and target
    int target_gap = (target.input_idx > k_vals.back().first)
                     ? (target.input_idx - k_vals.back().first) : 1;

    // Helper: compute d_target from k_pred
    auto compute_d_pred = [&](BIGNUM* k_pred) -> std::string {
        if (target.r_hex.empty() || target.s_hex.empty() ||
            target.z_hex.empty()) return "";
        BIGNUM* r = BN_new(); BN_hex2bn(&r, fp_pad64(target.r_hex).c_str());
        BIGNUM* s = BN_new(); BN_hex2bn(&s, fp_pad64(target.s_hex).c_str());
        BIGNUM* z = BN_new(); BN_hex2bn(&z, fp_pad64(target.z_hex).c_str());
        BIGNUM* r_inv = BN_mod_inverse(nullptr, r, g_fp_N, g_fp_ctx);
        BIGNUM* sk  = BN_new(); BN_mod_mul(sk,  s, k_pred, g_fp_N, g_fp_ctx);
        BIGNUM* skz = BN_new(); BN_mod_sub(skz, sk, z, g_fp_N, g_fp_ctx);
        BIGNUM* d   = BN_new(); BN_mod_mul(d, r_inv, skz, g_fp_N, g_fp_ctx);
        char* dh = BN_bn2hex(d); std::string ret = fp_pad64(dh); OPENSSL_free(dh);
        BN_free(r); BN_free(s); BN_free(z); BN_free(r_inv);
        BN_free(sk); BN_free(skz); BN_free(d);
        return ret;
    };

    // ── Step 3: test SEQUENTIAL ───────────────────────────────────────────
    {
        BIGNUM* step = BN_new();
        BN_mod_sub(step, ks[1], ks[0], g_fp_N, g_fp_ctx);
        bool ok = true;
        for (size_t i = 2; i < ks.size(); i++) {
            BIGNUM* diff = BN_new();
            BN_mod_sub(diff, ks[i], ks[i-1], g_fp_N, g_fp_ctx);
            if (BN_cmp(diff, step) != 0) ok = false;
            BN_free(diff);
            if (!ok) break;
        }
        if (ok) {
            res.found = true; res.pattern = "SEQUENTIAL";
            char* sh = BN_bn2hex(step); res.step_hex = fp_pad64(sh); OPENSSL_free(sh);

            // Predict k_target: k_last + step * target_gap
            BIGNUM* k_pred = BN_new(); BN_copy(k_pred, ks.back());
            for (int t = 0; t < target_gap; t++) {
                BIGNUM* tmp = BN_new();
                BN_mod_add(tmp, k_pred, step, g_fp_N, g_fp_ctx);
                BN_copy(k_pred, tmp); BN_free(tmp);
            }
            char* kph = BN_bn2hex(k_pred); res.k_pred_hex = fp_pad64(kph); OPENSSL_free(kph);
            res.d_pred_hex = compute_d_pred(k_pred);
            if (!res.d_pred_hex.empty() && !target.pubkey.empty())
                res.d_verified = fp_verify_privkey(res.d_pred_hex, target.pubkey);
            BN_free(k_pred);
            res.note = "Sequenza aritmetica confermata — nonce generato sequenzialmente";
        }
        BN_free(step);
    }

    // ── Step 4: test LCG (se non sequential) ─────────────────────────────
    if (!res.found && ks.size() >= 3) {
        BIGNUM* diff01 = BN_new(); BN_mod_sub(diff01, ks[1], ks[0], g_fp_N, g_fp_ctx);
        BIGNUM* diff12 = BN_new(); BN_mod_sub(diff12, ks[2], ks[1], g_fp_N, g_fp_ctx);
        BIGNUM* lcg_a  = BN_new();
        BIGNUM* lcg_b  = BN_new();
        bool lcg = false;

        if (!BN_is_zero(diff01)) {
            BIGNUM* inv01 = BN_mod_inverse(nullptr, diff01, g_fp_N, g_fp_ctx);
            BN_mod_mul(lcg_a, diff12, inv01, g_fp_N, g_fp_ctx);
            BIGNUM* tmp = BN_new();
            BN_mod_mul(tmp, lcg_a, ks[0], g_fp_N, g_fp_ctx);
            BN_mod_sub(lcg_b, ks[1], tmp, g_fp_N, g_fp_ctx);
            BN_free(tmp); BN_free(inv01);

            lcg = true;
            BIGNUM* prev = BN_new(); BN_copy(prev, ks[1]);
            for (size_t i = 2; i < ks.size(); i++) {
                BIGNUM* pred = BN_new();
                BN_mod_mul(pred, lcg_a, prev, g_fp_N, g_fp_ctx);
                BN_mod_add(pred, pred, lcg_b, g_fp_N, g_fp_ctx);
                if (BN_cmp(pred, ks[i]) != 0) lcg = false;
                BN_copy(prev, ks[i]);
                BN_free(pred);
                if (!lcg) break;
            }
            if (lcg) {
                // Predict k_target: apply LCG target_gap times from k_last
                BIGNUM* k_pred = BN_new(); BN_copy(k_pred, ks.back());
                for (int t = 0; t < target_gap; t++) {
                    BIGNUM* tmp2 = BN_new();
                    BN_mod_mul(tmp2, lcg_a, k_pred, g_fp_N, g_fp_ctx);
                    BN_mod_add(tmp2, tmp2, lcg_b, g_fp_N, g_fp_ctx);
                    BN_copy(k_pred, tmp2); BN_free(tmp2);
                }
                res.found = true; res.pattern = "LCG";
                char* ah = BN_bn2hex(lcg_a); res.lcg_a_hex = fp_pad64(ah); OPENSSL_free(ah);
                char* bh = BN_bn2hex(lcg_b); res.lcg_b_hex = fp_pad64(bh); OPENSSL_free(bh);
                char* kph = BN_bn2hex(k_pred); res.k_pred_hex = fp_pad64(kph); OPENSSL_free(kph);
                res.d_pred_hex = compute_d_pred(k_pred);
                if (!res.d_pred_hex.empty() && !target.pubkey.empty())
                    res.d_verified = fp_verify_privkey(res.d_pred_hex, target.pubkey);
                BN_free(k_pred);
                res.note = "Pattern LCG confermato — nonce da generatore lineare congruente";
            }
            BN_free(prev);
        }
        BN_free(diff01); BN_free(diff12); BN_free(lcg_a); BN_free(lcg_b);
    }

    if (!res.found) {
        res.pattern = "NONE";
        res.note = "Nessun pattern SEQUENTIAL/LCG — possibile RFC6979 (k indipendenti)";
    }

    // ── Step 5: Bit-pattern analysis on k values ─────────────────────────
    if (ks.size() >= 2) {
        // 5a: Common prefix — find longest common bit prefix among all k
        {
            // Convert each k to 64-char hex, find common prefix length
            std::vector<std::string> k_hexes;
            for (auto& e : entries) {
                if (!e.k_hex.empty()) k_hexes.push_back(e.k_hex);
            }
            if (k_hexes.size() >= 2) {
                int common_nibbles = 0;
                for (int n = 0; n < 64; n++) {
                    char first = tolower(k_hexes[0][n]);
                    bool all_same = true;
                    for (size_t j = 1; j < k_hexes.size(); j++) {
                        if (tolower(k_hexes[j][n]) != first) { all_same = false; break; }
                    }
                    if (!all_same) break;
                    common_nibbles++;
                }
                if (common_nibbles >= 8) {  // >= 32 bits in common
                    res.k_common_prefix = true;
                    res.k_prefix_hex = k_hexes[0].substr(0, common_nibbles);
                    res.k_prefix_bits = common_nibbles * 4;
                }
            }
        }

        // 5b: XOR constant — k[i] XOR k[i+1] = same value for all
        if (ks.size() >= 3) {
            BIGNUM* xor01 = BN_new();
            // BN doesn't have XOR, work with hex strings
            std::vector<std::string> k_hexes;
            for (auto& e : entries)
                if (!e.k_hex.empty()) k_hexes.push_back(e.k_hex);

            if (k_hexes.size() >= 3) {
                // Compute XOR as byte-by-byte
                auto hex_xor = [](const std::string& a, const std::string& b) -> std::string {
                    std::string result;
                    for (int i = 0; i < 64; i++) {
                        int na = (a[i] >= '0' && a[i] <= '9') ? a[i]-'0' :
                                 (a[i] >= 'a' && a[i] <= 'f') ? a[i]-'a'+10 : a[i]-'A'+10;
                        int nb = (b[i] >= '0' && b[i] <= '9') ? b[i]-'0' :
                                 (b[i] >= 'a' && b[i] <= 'f') ? b[i]-'a'+10 : b[i]-'A'+10;
                        char c = "0123456789abcdef"[na ^ nb];
                        result += c;
                    }
                    return result;
                };
                std::string xor_first = hex_xor(k_hexes[0], k_hexes[1]);
                bool all_same = true;
                for (size_t i = 1; i + 1 < k_hexes.size(); i++) {
                    std::string xor_i = hex_xor(k_hexes[i], k_hexes[i+1]);
                    if (xor_i != xor_first) { all_same = false; break; }
                }
                if (all_same && xor_first != std::string(64, '0')) {
                    res.k_xor_constant = true;
                    res.k_xor_hex = xor_first;
                }
            }
            BN_free(xor01);
        }

        // 5c: Low 32-bit entropy analysis
        {
            std::map<uint32_t, int> low32_counts;
            std::set<int> unique_bits;
            for (auto& e : entries) {
                if (e.k_hex.size() < 64) continue;
                // Last 8 hex chars = low 32 bits
                std::string low_hex = e.k_hex.substr(56, 8);
                uint32_t low32 = (uint32_t)strtoul(low_hex.c_str(), nullptr, 16);
                low32_counts[low32]++;
                // Count unique bits set across positions
                for (int b = 0; b < 32; b++)
                    if (low32 & (1u << b)) unique_bits.insert(b);
            }

            // Shannon entropy of low32 values
            double entropy = 0.0;
            int total = 0;
            for (auto& kv : low32_counts) total += kv.second;
            for (auto& kv : low32_counts) {
                double p = (double)kv.second / total;
                if (p > 0) entropy -= p * log2(p);
            }
            res.k_low32_entropy = entropy;

            // If entropy < log2(k_count) * 0.5, it's biased
            double expected = log2((double)std::max(1, res.k_count));
            if (entropy < expected * 0.5 && res.k_count >= 4) {
                res.k_low32_biased = true;
            }

            // Estimate effective PRNG bits: check how many unique high bits are non-zero
            // Count leading zero bits that are ALWAYS zero across all k values
            int always_zero_high = 256;
            for (auto& e : entries) {
                if (e.k_hex.empty()) continue;
                int lz = leading_zero_bits(e.k_hex);
                if (lz < always_zero_high) always_zero_high = lz;
            }
            res.k_effective_bits = 256 - always_zero_high;
        }
    }

    // ── Step 6: R-value group pattern analysis ───────────────────────────
    {
        std::vector<std::string> r_vals;
        for (auto& e : entries)
            if (!e.r_hex.empty()) r_vals.push_back(e.r_hex);
        // Include target R too
        if (!target.r_hex.empty()) r_vals.push_back(target.r_hex);

        if (r_vals.size() >= 2) {
            // 6a: R duplicates (instant nonce reuse detection)
            {
                std::map<std::string, int> r_map;
                for (auto& r : r_vals) {
                    std::string rl = r;
                    std::transform(rl.begin(), rl.end(), rl.begin(), ::tolower);
                    r_map[rl]++;
                }
                for (auto& kv : r_map)
                    if (kv.second > 1) res.r_dup_count += kv.second - 1;
            }

            // 6b: High 32 bits (r >> 224) — same for all?
            {
                std::string first_high = r_vals[0].substr(0, 8);
                std::transform(first_high.begin(), first_high.end(), first_high.begin(), ::tolower);
                bool all_same = true;
                for (size_t i = 1; i < r_vals.size(); i++) {
                    std::string hi = r_vals[i].substr(0, 8);
                    std::transform(hi.begin(), hi.end(), hi.begin(), ::tolower);
                    if (hi != first_high) { all_same = false; break; }
                }
                if (all_same) {
                    res.r_high32_fixed = true;
                    res.r_high32_hex = first_high;
                }
            }

            // 6c: Low byte sequential? r[i] & 0xFF increments by 1
            if (r_vals.size() >= 3) {
                bool sequential_low = true;
                std::vector<uint8_t> low_bytes;
                for (auto& r : r_vals) {
                    std::string lb = r.substr(62, 2);
                    low_bytes.push_back((uint8_t)strtoul(lb.c_str(), nullptr, 16));
                }
                for (size_t i = 1; i < low_bytes.size(); i++) {
                    uint8_t expected = (uint8_t)(low_bytes[i-1] + 1);
                    if (low_bytes[i] != expected) { sequential_low = false; break; }
                }
                if (sequential_low) res.r_low_byte_seq = true;
            }
        }
    }

    for (auto& kv : k_vals) BN_free(kv.second);
    return res;
}
