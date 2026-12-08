#pragma once
#include <string>

// Risultato del recupero della chiave privata da NONCE_REUSE
struct RecoveredKey {
    std::string address;      // indirizzo Bitcoin (dal nome file)
    std::string privkey_hex;  // chiave privata, 64 hex chars (32 byte)
    std::string privkey_wif;  // chiave privata in formato WIF
    std::string pubkey;       // chiave pubblica compressa

    // Dati usati per il recupero
    std::string txid1;
    int         input1;
    std::string txid2;
    int         input2;
    std::string r;            // valore r condiviso (nonce riusato)
    std::string note;         // es. "NONCE_REUSE: k=(z1-z2)/(s1-s2) mod n"
};

// Recupera la chiave privata da due firme ECDSA con stesso nonce (k riusato).
// Tutti i valori r, s1, z1, s2, z2 sono stringhe hex 64-char (256-bit big-endian).
// Restituisce RecoveredKey con privkey_hex vuoto in caso di errore.
RecoveredKey recover_from_nonce_reuse(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& txid2, int input2,
    const std::string& r,
    const std::string& s1, const std::string& z1,
    const std::string& s2, const std::string& z2);

// Recupera la chiave privata da una firma con k = z (Range Nonce vulnerability).
// Formula: privkey = z * (s - 1) * r^(-1) mod n
// Verifica: se più firme dello stesso indirizzo concordano sul candidato → confermato.
// Restituisce RecoveredKey con privkey_hex vuoto in caso di errore.
RecoveredKey recover_from_range_nonce(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid, int input,
    const std::string& r,
    const std::string& s,
    const std::string& z);

// Recupera la chiave privata col pattern k = Z_upper_128 || d_upper_128.
// Richiede DUE firme distinte dello stesso indirizzo per risolvere il sistema lineare 2×2:
//   k_i = (Z_i >> 128) * 2^128 + (d >> 128)
//   => (s_i - R_i * 2^128) * X - R_i * L = Z_i - s_i * (Z_i >> 128) * 2^128  mod n
//   dove X = d >> 128, L = d & mask128, d = X * 2^128 + L
// Restituisce RecoveredKey con privkey_hex vuoto se il pattern non è applicabile.
RecoveredKey recover_from_range_nonce_kzp(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& r1, const std::string& s1, const std::string& z1,
    const std::string& txid2, int input2,
    const std::string& r2, const std::string& s2, const std::string& z2);

// Costruisce un RecoveredKey (con WIF) partendo direttamente da privkey_hex.
// Utile quando il privkey è già noto.
RecoveredKey recover_from_privkey_hex(
    const std::string& address,
    const std::string& pubkey,
    const std::string& txid1, int input1,
    const std::string& txid2, int input2,
    const std::string& r,
    const std::string& privkey_hex,
    const std::string& note);
