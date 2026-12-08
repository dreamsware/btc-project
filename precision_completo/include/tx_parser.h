#pragma once
#include <string>
#include <vector>
#include <cstdint>

// Metadati strutturali estratti da una transazione Bitcoin
struct TxMetadata {
    std::string           txid;
    int32_t               version;       // nVersion (1 o 2)
    uint32_t              locktime;      // nLockTime
    bool                  segwit;        // marker 0x00 0x01 presente
    std::vector<uint32_t> sequences;     // nSequence per ogni input
};

TxMetadata parse_tx_metadata(const std::string& txid, const std::string& rawtx_hex);

// Dati estratti da una firma ECDSA all'interno di una transazione Bitcoin
struct TxSignature {
    std::string txid;
    int         input_idx;
    std::string r_hex;         // 64 hex chars (32 byte, big-endian, zero-padded)
    std::string s_hex;         // 64 hex chars (32 byte, big-endian, zero-padded)
    uint8_t     sighash_type;  // 0x01 = SIGHASH_ALL, ecc.
    std::string pubkey_hex;    // 66 hex chars (compressed) o 130 (uncompressed)
    bool        is_schnorr = false; // true if Taproot key-path spend (64/65 byte witness)
};

// Parsa un raw transaction hex ed estrae tutte le firme ECDSA presenti.
// Supporta transazioni legacy (P2PKH) e SegWit (P2WPKH).
// Restituisce un vettore di TxSignature, una entry per ogni input firmato.
std::vector<TxSignature> parse_tx_signatures(const std::string& txid,
                                              const std::string& rawtx_hex);
