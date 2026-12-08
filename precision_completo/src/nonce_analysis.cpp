#include "nonce_analysis.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <map>
#include <vector>
#include <string>
#include <dirent.h>

// =============================================================================
// Helpers
// =============================================================================

// Conta i bit iniziali a zero in una stringa hex big-endian (es. "00ff..." → 8 bit)
static int leading_zero_bits(const std::string& hex) {
    int bits = 0;
    for (char c : hex) {
        int nibble;
        if      (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
        else break;

        if      (nibble == 0)               { bits += 4; }
        else if (nibble < 2)                { bits += 3; break; }
        else if (nibble < 4)                { bits += 2; break; }
        else if (nibble < 8)                { bits += 1; break; }
        else                                {            break; }
    }
    return bits;
}

static std::string anomaly_type_str(AnomalyType t) {
    switch (t) {
        case AnomalyType::NONCE_REUSE:  return "NONCE_REUSE";
        case AnomalyType::WEAK_R:       return "WEAK_R";
        case AnomalyType::LOW_S:        return "LOW_S";
        case AnomalyType::RANGE_NONCE:  return "RANGE_NONCE";
    }
    return "UNKNOWN";
}

// Escapa un campo CSV (aggiunge virgolette se contiene virgole)
static std::string csv_field(const std::string& s) {
    if (s.find(',') != std::string::npos)
        return '"' + s + '"';
    return s;
}

// =============================================================================
// Struttura interna per una singola firma letta dal CSV
// =============================================================================

struct SigRecord {
    std::string address;
    std::string txid;
    int         input_idx;
    std::string r;
    std::string s;
    uint8_t     sighash_type;
    std::string pubkey;
};

// Parsing di un file RS3B CSV
static std::vector<SigRecord> load_rs3b_csv(const std::string& path) {
    std::vector<SigRecord> recs;
    std::ifstream ifs(path);
    if (!ifs.is_open()) return recs;

    std::string line;
    bool first = true;
    while (std::getline(ifs, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (first) { first = false; continue; } // skip header

        // CSV: ADDRESS,TXID,INPUT_IDX,R,S,SIGHASH_TYPE,PUBKEY
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string tok;
        while (std::getline(ss, tok, ',')) cols.push_back(tok);

        if (cols.size() < 7) continue;

        SigRecord rec;
        rec.address     = cols[0];
        rec.txid        = cols[1];
        try { rec.input_idx = std::stoi(cols[2]); } catch (...) { rec.input_idx = 0; }
        rec.r           = cols[3];
        rec.s           = cols[4];
        try { rec.sighash_type = (uint8_t)std::stoul(cols[5], nullptr, 16); }
        catch (...) { rec.sighash_type = 0x01; }
        rec.pubkey      = cols[6];

        // Scarta record con r o s vuoti o troppo corti
        if (rec.r.size() < 2 || rec.s.size() < 2) continue;

        recs.push_back(std::move(rec));
    }
    return recs;
}

// =============================================================================
// analyze_nonces
// =============================================================================

std::vector<NonceAnomaly> analyze_nonces(
    const std::string& rs3b_dir,
    std::function<void(const std::string&)> progress_cb)
{
    std::vector<NonceAnomaly> anomalies;

    // --- Carica tutti i record da tutti i file CSV in rs3b_dir ---
    std::vector<SigRecord> all_recs;

    DIR* dir = opendir(rs3b_dir.c_str());
    if (!dir) return anomalies;

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        std::string fname = entry->d_name;
        if (fname.size() < 5) continue;
        if (fname.substr(fname.size() - 4) != ".csv") continue;

        std::string path = rs3b_dir + "/" + fname;
        if (progress_cb) progress_cb(fname);

        auto recs = load_rs3b_csv(path);
        for (auto& r : recs)
            all_recs.push_back(std::move(r));
    }
    closedir(dir);

    if (all_recs.empty()) return anomalies;

    // ==========================================================================
    // CHECK 1: NONCE_REUSE — stessa (pubkey, r) in TX diverse
    // Mappa: pubkey → map di r → lista di record
    // ==========================================================================
    {
        std::map<std::string,                          // pubkey
                 std::map<std::string,                 // r
                          std::vector<size_t>>>        // indici in all_recs
            pubkey_r_map;

        for (size_t i = 0; i < all_recs.size(); i++) {
            const auto& rec = all_recs[i];
            if (rec.pubkey.empty() || rec.r.empty()) continue;
            pubkey_r_map[rec.pubkey][rec.r].push_back(i);
        }

        for (const auto& [pubkey, r_map] : pubkey_r_map) {
            for (const auto& [r_val, idxs] : r_map) {
                if (idxs.size() < 2) continue;

                // Segnala ogni coppia (i, j) come NONCE_REUSE
                for (size_t a = 0; a < idxs.size(); a++) {
                    for (size_t b = a + 1; b < idxs.size(); b++) {
                        const SigRecord& ra = all_recs[idxs[a]];
                        const SigRecord& rb = all_recs[idxs[b]];

                        // Deve essere TX diversa (stesso txid + input non conta)
                        if (ra.txid == rb.txid && ra.input_idx == rb.input_idx)
                            continue;

                        NonceAnomaly an;
                        an.type    = AnomalyType::NONCE_REUSE;
                        an.address = ra.address;
                        an.pubkey  = pubkey;
                        an.txid1   = ra.txid;
                        an.input1  = ra.input_idx;
                        an.r       = r_val;
                        an.s1      = ra.s;
                        an.txid2   = rb.txid;
                        an.input2  = rb.input_idx;
                        an.s2      = rb.s;
                        an.note    = "k_reused: privkey_recoverable_with_z_values";
                        anomalies.push_back(std::move(an));
                    }
                }
            }
        }
    }

    // ==========================================================================
    // CHECK 2: WEAK_R — r ha N bit iniziali a zero (nonce k statisticamente debole)
    // ==========================================================================
    {
        for (const auto& rec : all_recs) {
            int zbits = leading_zero_bits(rec.r);
            if (zbits < WEAK_R_THRESHOLD_BITS) continue;

            NonceAnomaly an;
            an.type    = AnomalyType::WEAK_R;
            an.address = rec.address;
            an.pubkey  = rec.pubkey;
            an.txid1   = rec.txid;
            an.input1  = rec.input_idx;
            an.r       = rec.r;
            an.s1      = rec.s;
            an.input2  = -1;

            char note_buf[128];
            snprintf(note_buf, sizeof(note_buf),
                     "leading_zero_bits=%d  r<2^%d",
                     zbits, 256 - zbits);
            an.note = note_buf;

            anomalies.push_back(std::move(an));
        }
    }

    // ==========================================================================
    // CHECK 3: LOW_S — s ha N bit iniziali a zero (anomalia statistica)
    // ==========================================================================
    {
        for (const auto& rec : all_recs) {
            int zbits = leading_zero_bits(rec.s);
            if (zbits < LOW_S_THRESHOLD_BITS) continue;

            NonceAnomaly an;
            an.type    = AnomalyType::LOW_S;
            an.address = rec.address;
            an.pubkey  = rec.pubkey;
            an.txid1   = rec.txid;
            an.input1  = rec.input_idx;
            an.r       = rec.r;
            an.s1      = rec.s;
            an.input2  = -1;

            char note_buf[128];
            snprintf(note_buf, sizeof(note_buf),
                     "leading_zero_bits=%d  s<2^%d",
                     zbits, 256 - zbits);
            an.note = note_buf;

            anomalies.push_back(std::move(an));
        }
    }

    return anomalies;
}

// =============================================================================
// write_nonce_per_address
// Scrive un file <address>.csv per ogni indirizzo che ha anomalie in out_dir.
// =============================================================================

int write_nonce_per_address(const std::string& out_dir,
                             const std::vector<NonceAnomaly>& anomalies)
{
    if (anomalies.empty()) return 0;

    // Raggruppa anomalie per indirizzo
    std::map<std::string, std::vector<const NonceAnomaly*>> by_address;
    for (const auto& an : anomalies)
        by_address[an.address].push_back(&an);

    int files_created = 0;

    for (const auto& [address, anoms] : by_address) {
        std::string path = out_dir + "/" + address + ".csv";
        FILE* fp = fopen(path.c_str(), "w");
        if (!fp) continue;

        // Header: l'ADDRESS è nel nome file, non serve ripeterlo in ogni riga
        fprintf(fp, "TYPE,PUBKEY,TXID1,INPUT1,R,S1,TXID2,INPUT2,S2,NOTE\n");

        for (const auto* an : anoms) {
            fprintf(fp, "%s,%s,%s,%d,%s,%s,%s,%s,%s,%s\n",
                    anomaly_type_str(an->type).c_str(),
                    csv_field(an->pubkey).c_str(),
                    csv_field(an->txid1).c_str(),
                    an->input1,
                    csv_field(an->r).c_str(),
                    csv_field(an->s1).c_str(),
                    csv_field(an->txid2).c_str(),
                    an->input2 >= 0 ? std::to_string(an->input2).c_str() : "",
                    csv_field(an->s2).c_str(),
                    csv_field(an->note).c_str());
        }

        fclose(fp);
        files_created++;
    }

    return files_created;
}
