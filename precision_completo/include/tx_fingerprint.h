#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include "tx_parser.h"
#include "single_addr_scan.h"

// ============================================================================
// AddressFingerprint — transaction/signature pattern analysis for a Bitcoin address
// ============================================================================

struct AddressFingerprint {
    std::string address;
    std::string analyzed_at;     // timestamp ISO

    // Conteggi base
    int tx_count  = 0;
    int sig_count = 0;

    // TX-level (aggregati su tutti i tx)
    int  version1_count         = 0;
    int  version2_count         = 0;
    int  locktime_zero_count    = 0;
    int  locktime_nonzero_count = 0;
    int  rbf_count              = 0;   // tx con almeno un seq==0xFFFFFFFD
    int  segwit_count           = 0;

    // Sig-level (aggregati su tutte le firme)
    int    weak_r_count             = 0;   // R con >= 8 leading zero bits
    int    low_s_violations         = 0;   // s > n/2
    int    nonce_reuse_pairs        = 0;   // coppie R duplicate
    int    sighash_all              = 0;
    int    sighash_single           = 0;
    int    sighash_none             = 0;
    double avg_r_leading_zero_bits  = 0.0;

    // Etichette derivate
    std::string nonce_method;    // RFC6979/WEAK_NONCE/REUSED/ANDROID_SECURERANDOM/UNKNOWN
    std::string wallet_label;    // BITCOIN_CORE_MODERN/BITCOIN_CORE_LEGACY/ANDROID_SECURERANDOM_BUG/etc
    int         confidence = 0;  // 0-100
};

// ============================================================================
// FingerprintDiff — result of comparing two fingerprints
// ============================================================================

struct FingerprintDiff {
    int   similarity;                    // 0-100
    std::vector<std::string> matches;    // features that match
    std::vector<std::string> diffs;      // features that differ
};

// ============================================================================
// API
// ============================================================================

// Calcola fingerprint da sigs + metadati tx
AddressFingerprint compute_fingerprint(
    const std::string& address,
    const std::vector<SigRow>& sigs,
    const std::vector<TxMetadata>& metas);

// Inferisce wallet_label e nonce_method (chiamata da compute_fingerprint)
void infer_wallet_label(AddressFingerprint& fp);

// Confronto due fingerprint → similarity 0-100 + lista match/diff
FingerprintDiff compare_fingerprints(const AddressFingerprint& a,
                                     const AddressFingerprint& b);

// DB: RS4_FINGERPRINT/fingerprint_db.csv (upsert per address)
bool save_fingerprint_db(const AddressFingerprint& fp);
bool load_fingerprint_db(const std::string& address, AddressFingerprint& out);
std::vector<AddressFingerprint> list_fingerprint_db();

// Individual result: RS4_FINGERPRINT/RSB4_FINGERPRINT_AUTHOR/<addr>.csv
bool save_fingerprint_individual(const AddressFingerprint& fp);

// Group analysis: salva AUTHOR<N>.csv per ogni cluster con >=2 membri
// in RS4_FINGERPRINT/RS4B_FINGERPRINT_GROUPAUTHOR/
// N è incrementale globale (scansiona file esistenti per trovare il prossimo numero).
// Restituisce i path dei file creati (uno per cluster).
std::vector<std::string> save_author_files(
    const std::vector<AddressFingerprint>& fps,
    const std::vector<std::vector<int>>& clusters);

// ============================================================================
// SigConstraint — ECDSA range-narrowing constraint per singola firma
// ============================================================================

struct SigConstraint {
    std::string txid;
    int         input_idx    = 0;
    int         r_zero_bits  = 0;      // leading zero bit in r
    std::string d_cand1;               // d per k=r  (64 hex chars)
    std::string d_cand2;               // d per k=-r (64 hex chars)
    bool        cand1_ok = false;      // verificato vs pubkey
    bool        cand2_ok = false;
    // "WEAK_R_HIGH" (>=32 bit zero), "WEAK_R_MED" (>=16), "WEAK_R_LOW" (>=8), "NONE"
    std::string type;
};

// Risultato aggregato dell'analisi di constraint su tutte le firme di un indirizzo
struct RangeConstraintResult {
    std::vector<SigConstraint> constraints;
    int    total_sigs    = 0;
    int    weak_r_count  = 0;      // firme con r anomalo
    int    max_zero_bits = 0;      // massimo zero bit trovato
    std::vector<std::string> verified_candidates;  // d hex verificati vs pubkey
    std::string recommended;       // metodo consigliato di ricerca
};

// ============================================================================
// PuzzlePattern — analisi PRNG su chiavi puzzle Bitcoin note (Strada A)
// ============================================================================

struct PuzzlePattern {
    bool        found     = false;
    std::string type;              // "ARITHMETIC" / "LCG" / "SHA256_CHAIN" / "RATIO" / "BIP32_SEQ" / "MT19937" / "NONE" / "NO_FILE" / "FEW_KEYS"
    int         num_known = 0;     // chiavi caricate da CSV
    std::string step_hex;          // passo aritmetico (se ARITHMETIC)
    std::string lcg_a_hex;         // moltiplicatore LCG (se LCG)
    std::string lcg_b_hex;         // addendo LCG (se LCG)
    std::string ratio_hex;         // rapporto costante mod n (se RATIO)
    std::string sha_variant;       // variante SHA256 trovata (se SHA256_CHAIN)
    std::string bip32_path_prefix; // path prefix BIP32 (se BIP32_SEQ)
    std::string predicted_d_hex;   // d predetto per il prossimo puzzle (se pattern trovato)
    std::string note;
};

// Analisi ECDSA: per ogni firma WEAK_R calcola d_cand1/d_cand2 e (se pubkey disponibile) verifica
RangeConstraintResult compute_range_constraints(const std::vector<SigRow>& sigs);

// Carica RS4_FINGERPRINT/puzzle_solutions.csv e testa pattern PRNG sulle chiavi note
// CSV format: puzzle_num,address,privkey_hex  (una per riga, # = commento)
PuzzlePattern analyze_puzzle_prng(const std::string& csv_path);

// ============================================================================
// KSeqEntry / NonceSeqResult — analisi sequenza nonce dalla batch tx
// (cross-check tra puzzle risolti e target nella stessa transazione)
// ============================================================================

// Un entry nella sequenza nonce: firma di un puzzle address nella batch tx
struct KSeqEntry {
    std::string address;
    int         input_idx  = 0;   // posizione nell'input della batch tx
    std::string r_hex;            // 64 char hex
    std::string s_hex;
    std::string z_hex;            // sighash (può essere vuoto)
    std::string d_hex;            // chiave privata nota (vuoto = ignoto = TARGET)
    std::string k_hex;            // nonce calcolato (filled by analyze_nonce_sequence)
    std::string pubkey;           // compressed pubkey (per verifica target)
};

// Risultato analisi sequenza k
struct NonceSeqResult {
    bool        found             = false;
    std::string pattern;          // "SEQUENTIAL" / "LCG" / "NONE" / "NO_DATA"
    std::string batch_txid;       // batch tx rilevata
    int         k_count           = 0;   // nonce k effettivamente calcolati
    int         nonce_reuse_count = 0;   // k duplicati nella sequenza
    std::string k_pred_hex;       // k predetto per il target
    std::string d_pred_hex;       // d predetto per il target
    bool        d_verified        = false;
    std::string step_hex;         // passo aritmetico (SEQUENTIAL)
    std::string lcg_a_hex;        // moltiplicatore LCG
    std::string lcg_b_hex;        // addendo LCG
    std::vector<std::string> k_sample; // prime k della sequenza (per display)
    std::string note;

    // ── Bit-pattern analysis (k values) ──
    bool        k_common_prefix   = false;  // k AND mask = stesso prefisso per tutti
    std::string k_prefix_hex;               // prefisso comune (hex)
    int         k_prefix_bits     = 0;      // quanti bit in comune
    bool        k_xor_constant    = false;  // k[i] XOR k[i+1] = costante
    std::string k_xor_hex;                  // valore XOR costante
    bool        k_low32_biased    = false;  // distribuzione low 32 bit non uniforme
    double      k_low32_entropy   = 0.0;    // entropia bit bassi (0-32, atteso ~32)
    int         k_effective_bits  = 0;      // bit effettivi PRNG (256=uniforme, 32=troncato)

    // ── R-value group pattern analysis ──
    bool        r_high32_fixed    = false;  // r>>224 = stesso valore per tutti
    std::string r_high32_hex;               // valore fisso alto (se trovato)
    bool        r_low_byte_seq    = false;  // byte basso sequenziale
    int         r_dup_count       = 0;      // R duplicati esatti nel batch
};

// Analisi sequenza nonce: calcola k per ogni entry con d noto, cerca pattern,
// predice k/d per il target (d vuoto).
// entries: puzzle risolti, ordinati per input_idx, d_hex non vuoto
// target : puzzle target, d_hex vuoto, r/s/z/pubkey noti
NonceSeqResult analyze_nonce_sequence(
    std::vector<KSeqEntry>& entries,
    const KSeqEntry& target);
