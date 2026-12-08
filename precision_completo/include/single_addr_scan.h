#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include "vuln_config.h"

struct SigRow {
    std::string address;
    std::string txid;
    int         input_idx;
    std::string r, s;
    uint8_t     sighash_type;
    std::string pubkey;
    std::string z;       // empty if compute failed
};

struct VulnResult {
    int         vuln_id;       // 1-27
    std::string vuln_key;      // config key
    std::string vuln_name;     // short label
    bool        enabled;
    bool        implemented;
    bool        found;
    std::string privkey_hex, privkey_wif, pubkey_out, note;
};

// Fetch rawtx + extract sigs + compute z  ->  writes RS3B_SINGLE_ADDRESSES/<addr>.csv
// progress_cb(message, step, total)
bool collect_single_address_data(
    const std::string& address,
    std::vector<SigRow>& out_sigs,
    std::function<void(const std::string&, int, int)> progress_cb = nullptr);

// Load sigs from already-existing CSV
bool load_single_address_csv(const std::string& path, std::vector<SigRow>& out_sigs);

// Run 27 vulnerability checks in order (fastest -> slowest)
// check_cb(vuln_id, key, name)  ->  called before each check
// result_cb(VulnResult)         ->  called after each check
void run_vuln_scan(
    const std::string& address,
    const std::vector<SigRow>& sigs,
    const VulnConfig& cfg,
    std::function<void(int, const std::string&, const std::string&)> check_cb = nullptr,
    std::function<void(const VulnResult&)> result_cb = nullptr);
