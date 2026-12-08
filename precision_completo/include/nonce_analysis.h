#pragma once
#include <string>
#include <vector>
#include <functional>

// Tipo di anomalia rilevata
// NONCE_REUSE : stessa (pubkey, r) in due TX diverse → k riusato → privkey recuperabile
// WEAK_R      : valore r con N bit iniziali a zero → nonce k statisticamente debole
// LOW_S       : valore s con N bit iniziali a zero → anomalia statistica sulla firma
enum class AnomalyType { NONCE_REUSE, WEAK_R, LOW_S, RANGE_NONCE };

struct NonceAnomaly {
    AnomalyType type;

    std::string address;   // indirizzo Bitcoin
    std::string pubkey;    // chiave pubblica (hex)

    // Prima occorrenza (sempre presente)
    std::string txid1;
    int         input1;
    std::string r;
    std::string s1;

    // Seconda occorrenza (solo NONCE_REUSE)
    std::string txid2;
    int         input2;
    std::string s2;

    std::string note;      // es. "leading_zero_bits=40", "k<2^216"
};

// Analizza tutti i file CSV in rs3b_dir (output di G)
// progress_cb viene chiamata con il nome file corrente
std::vector<NonceAnomaly> analyze_nonces(
    const std::string& rs3b_dir,
    std::function<void(const std::string&)> progress_cb = nullptr);

// Scrive un file <address>.csv per ogni indirizzo che ha anomalie in out_dir.
// Colonne: TYPE,PUBKEY,TXID1,INPUT1,R,S1,TXID2,INPUT2,S2,NOTE
// Restituisce il numero di file creati.
int write_nonce_per_address(const std::string& out_dir,
                             const std::vector<NonceAnomaly>& anomalies);

// Soglie: leading zero bits in r/s per essere segnalato
static constexpr int WEAK_R_THRESHOLD_BITS = 16;  // r < 2^240
static constexpr int LOW_S_THRESHOLD_BITS  = 16;  // s < 2^240
