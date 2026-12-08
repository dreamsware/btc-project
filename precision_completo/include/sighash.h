#pragma once
#include <string>
#include <cstdint>
#include <map>

// Forward declaration per evitare #include <curl/curl.h> nell'header
typedef void CURL;

// Calcola lo sighash z (messaggio firmato) per un specifico input di una TX.
// - rawtx_hex   : raw transaction hex
// - input_idx   : indice dell'input da firmare
// - sighash_type: tipicamente 0x01 (SIGHASH_ALL)
// - curl        : handle CURL riusabile (nullptr = crea/distruggi internamente)
//
// Supporta:
//   SegWit P2WPKH (BIP143) — richiede query blockchain per il valore dell'input
//   Legacy  P2PKH (legacy sighash) — richiede query per lo scriptPubKey precedente
//
// Restituisce stringa hex 64 char (32 byte, big-endian), oppure "" in caso di errore.
std::string compute_z_for_input(const std::string& rawtx_hex,
                                 int               input_idx,
                                 uint8_t           sighash_type,
                                 CURL*             curl = nullptr);

// Calcola Z per TUTTI gli input di una transazione con un'unica sessione di fetch,
// deduplicando le query per prev_txid uguali.
// Restituisce: map input_idx → z_hex (solo per input calcolati con successo).
std::map<int,std::string> compute_z_all_inputs(
    const std::string& rawtx_hex,
    uint8_t            sighash_type = 0x01,
    CURL*              curl         = nullptr);
