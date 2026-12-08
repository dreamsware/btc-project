#include "tx_parser.h"
#include <cstring>
#include <sstream>
#include <iomanip>

// =============================================================================
// Hex utilities
// =============================================================================

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static std::vector<uint8_t> hex_to_bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    if (hex.size() % 2 != 0) return out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = hex_nibble(hex[i]);
        int lo = hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back((uint8_t)((hi << 4) | lo));
    }
    return out;
}

// Converte bytes in hex, zero-padded a target_bytes (es. 32 per 256-bit).
// Se len > target_bytes tronca i byte di testa (leading zeros DER).
static std::string bytes_to_hex_padded(const uint8_t* data, size_t len,
                                        size_t target_bytes) {
    // Rimuovi zero byte di testa in eccesso rispetto a target_bytes
    while (len > target_bytes && data[0] == 0x00) { data++; len--; }

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');

    // Pad a sinistra se necessario
    for (size_t i = len; i < target_bytes; i++) oss << "00";
    for (size_t i = 0; i < len; i++) oss << std::setw(2) << (int)data[i];
    return oss.str();
}

static std::string bytes_to_hex(const uint8_t* data, size_t len) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (size_t i = 0; i < len; i++) oss << std::setw(2) << (int)data[i];
    return oss.str();
}

// =============================================================================
// Varint reader (Bitcoin compact integer)
// =============================================================================

static uint64_t read_varint(const uint8_t* data, size_t total, size_t& pos) {
    if (pos >= total) return 0;
    uint8_t first = data[pos++];
    if (first < 0xfd) return first;
    if (first == 0xfd) {
        if (pos + 2 > total) return 0;
        uint64_t v = (uint64_t)data[pos] | ((uint64_t)data[pos + 1] << 8);
        pos += 2;
        return v;
    }
    if (first == 0xfe) {
        if (pos + 4 > total) return 0;
        uint64_t v = (uint64_t)data[pos]
                   | ((uint64_t)data[pos + 1] << 8)
                   | ((uint64_t)data[pos + 2] << 16)
                   | ((uint64_t)data[pos + 3] << 24);
        pos += 4;
        return v;
    }
    // 0xff
    if (pos + 8 > total) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= ((uint64_t)data[pos + i] << (i * 8));
    pos += 8;
    return v;
}

// =============================================================================
// DER signature parser
// Formato: 0x30 [seq_len] 0x02 [r_len] [r...] 0x02 [s_len] [s...] [sighash]
// =============================================================================

static bool parse_der_sig(const uint8_t* sig, size_t sig_len,
                           std::string& r_hex, std::string& s_hex,
                           uint8_t& sighash_type) {
    if (sig_len < 9) return false;
    if (sig[0] != 0x30) return false;

    size_t pos = 1;
    // sequence length
    if (pos >= sig_len) return false;
    /* uint8_t seq_len = */ sig[pos++]; // consumed but not used further

    // r
    if (pos >= sig_len || sig[pos++] != 0x02) return false;
    if (pos >= sig_len) return false;
    uint8_t r_len = sig[pos++];
    if (r_len == 0 || pos + r_len > sig_len) return false;

    // In DER, r può avere un leading 0x00 se il bit più alto è 1 (segno).
    // Lo strip avviene in bytes_to_hex_padded.
    const uint8_t* r_data = &sig[pos];
    pos += r_len;

    // s
    if (pos >= sig_len || sig[pos++] != 0x02) return false;
    if (pos >= sig_len) return false;
    uint8_t s_len = sig[pos++];
    if (s_len == 0 || pos + s_len > sig_len) return false;

    const uint8_t* s_data = &sig[pos];
    pos += s_len;

    // sighash type: byte finale
    if (pos >= sig_len) return false;
    sighash_type = sig[pos];

    // Serializza r e s come 32 byte zero-padded (secp256k1 = 256-bit)
    r_hex = bytes_to_hex_padded(r_data, r_len, 32);
    s_hex = bytes_to_hex_padded(s_data, s_len, 32);

    return (!r_hex.empty() && !s_hex.empty());
}

// =============================================================================
// parse_tx_signatures — entry point pubblico
// =============================================================================

std::vector<TxSignature> parse_tx_signatures(const std::string& txid,
                                              const std::string& rawtx_hex) {
    std::vector<TxSignature> results;

    auto raw = hex_to_bytes(rawtx_hex);
    if (raw.size() < 10) return results;

    const uint8_t* data = raw.data();
    size_t total = raw.size();
    size_t pos = 0;

    // --- Version (4 bytes LE) ---
    if (pos + 4 > total) return results;
    pos += 4;

    // --- SegWit marker/flag ---
    bool segwit = false;
    if (pos + 2 <= total && data[pos] == 0x00 && data[pos + 1] == 0x01) {
        segwit = true;
        pos += 2;
    }

    // --- Input count ---
    uint64_t input_count = read_varint(data, total, pos);
    if (input_count == 0 || input_count > 100000) return results;

    // Struttura per tenere posizione scriptSig dei singoli input (legacy)
    struct InputRecord {
        size_t script_pos;
        size_t script_len;
    };
    std::vector<InputRecord> inputs(input_count);

    for (uint64_t i = 0; i < input_count; i++) {
        // prev txid (32) + prev vout (4)
        if (pos + 36 > total) return results;
        pos += 36;

        // scriptSig
        uint64_t slen = read_varint(data, total, pos);
        inputs[i].script_pos = pos;
        inputs[i].script_len = (size_t)slen;
        if (pos + slen > total) return results;
        pos += slen;

        // sequence (4)
        if (pos + 4 > total) return results;
        pos += 4;
    }

    // --- Output count + outputs (skippiamo, non ci servono i valori) ---
    uint64_t output_count = read_varint(data, total, pos);
    if (output_count > 1000000) return results;

    for (uint64_t i = 0; i < output_count; i++) {
        if (pos + 8 > total) return results;
        pos += 8; // value

        uint64_t slen = read_varint(data, total, pos);
        if (pos + slen > total) return results;
        pos += slen; // scriptPubKey
    }

    // ==========================================================================
    // Estrazione firme
    // ==========================================================================

    if (segwit) {
        // --- SegWit: witness data, una stack per ogni input ---
        for (uint64_t i = 0; i < input_count; i++) {
            uint64_t item_count = read_varint(data, total, pos);

            // Leggi tutti gli item della stack
            std::vector<std::pair<size_t, size_t>> items; // (pos, len)
            for (uint64_t j = 0; j < item_count; j++) {
                uint64_t ilen = read_varint(data, total, pos);
                if (pos + ilen > total) return results;
                items.push_back({pos, (size_t)ilen});
                pos += ilen;
            }

            // P2WPKH: 2 item = [sig, pubkey]
            if (items.size() == 2) {
                size_t sig_pos = items[0].first;
                size_t sig_len = items[0].second;
                size_t pk_pos  = items[1].first;
                size_t pk_len  = items[1].second;

                if (sig_len >= 9 && (pk_len == 33 || pk_len == 65)) {
                    std::string r_hex, s_hex;
                    uint8_t sht;
                    if (parse_der_sig(&data[sig_pos], sig_len,
                                      r_hex, s_hex, sht)) {
                        TxSignature ts;
                        ts.txid        = txid;
                        ts.input_idx   = (int)i;
                        ts.r_hex       = r_hex;
                        ts.s_hex       = s_hex;
                        ts.sighash_type = sht;
                        ts.pubkey_hex  = bytes_to_hex(&data[pk_pos], pk_len);
                        results.push_back(std::move(ts));
                    }
                }
            }
            // P2WSH o altri tipi witness: non gestiti in questa versione
        }
    } else {
        // --- Legacy: scriptSig per ogni input ---
        for (uint64_t i = 0; i < input_count; i++) {
            const uint8_t* script = &data[inputs[i].script_pos];
            size_t slen = inputs[i].script_len;
            if (slen < 4) continue;

            size_t sp = 0;

            // P2PKH scriptSig: OP_PUSHDATA <sig> OP_PUSHDATA <pubkey>
            // Il primo byte è la lunghezza del push della firma
            uint8_t sig_push = script[sp++];
            if (sig_push < 0x01 || sig_push > 0x4b) continue;
            if (sp + sig_push > slen) continue;

            std::string r_hex, s_hex;
            uint8_t sht;
            if (!parse_der_sig(&script[sp], sig_push, r_hex, s_hex, sht)) {
                continue;
            }
            sp += sig_push;

            // Byte lunghezza pubkey
            if (sp >= slen) continue;
            uint8_t pk_push = script[sp++];
            if (pk_push < 0x21 || pk_push > 0x41) continue; // 33 o 65 bytes
            if (sp + pk_push > slen) continue;

            TxSignature ts;
            ts.txid        = txid;
            ts.input_idx   = (int)i;
            ts.r_hex       = r_hex;
            ts.s_hex       = s_hex;
            ts.sighash_type = sht;
            ts.pubkey_hex  = bytes_to_hex(&script[sp], pk_push);
            results.push_back(std::move(ts));
        }
    }

    return results;
}

// =============================================================================
// parse_tx_metadata — estrae metadati strutturali (version, locktime, segwit, sequences)
// =============================================================================

TxMetadata parse_tx_metadata(const std::string& txid, const std::string& rawtx_hex) {
    TxMetadata meta;
    meta.txid     = txid;
    meta.version  = 0;
    meta.locktime = 0;
    meta.segwit   = false;

    auto raw = hex_to_bytes(rawtx_hex);
    if (raw.size() < 10) return meta;

    const uint8_t* data = raw.data();
    size_t total = raw.size();
    size_t pos   = 0;

    // --- Version (4 bytes LE) ---
    if (pos + 4 > total) return meta;
    meta.version = (int32_t)((uint32_t)data[pos]
                           | ((uint32_t)data[pos+1] << 8)
                           | ((uint32_t)data[pos+2] << 16)
                           | ((uint32_t)data[pos+3] << 24));
    pos += 4;

    // --- SegWit marker/flag ---
    uint64_t input_count_for_witness = 0;
    if (pos + 2 <= total && data[pos] == 0x00 && data[pos+1] == 0x01) {
        meta.segwit = true;
        pos += 2;
    }

    // --- Input count ---
    uint64_t input_count = read_varint(data, total, pos);
    if (input_count == 0 || input_count > 100000) return meta;
    input_count_for_witness = input_count;

    // --- Inputs: parse to extract nSequence ---
    for (uint64_t i = 0; i < input_count; i++) {
        if (pos + 36 > total) return meta;
        pos += 36;  // prev txid (32) + prev vout (4)

        uint64_t slen = read_varint(data, total, pos);
        if (pos + slen > total) return meta;
        pos += slen;  // scriptSig

        if (pos + 4 > total) return meta;
        uint32_t seq = (uint32_t)data[pos]
                     | ((uint32_t)data[pos+1] << 8)
                     | ((uint32_t)data[pos+2] << 16)
                     | ((uint32_t)data[pos+3] << 24);
        meta.sequences.push_back(seq);
        pos += 4;
    }

    // --- Outputs (skip) ---
    uint64_t output_count = read_varint(data, total, pos);
    if (output_count > 1000000) return meta;
    for (uint64_t i = 0; i < output_count; i++) {
        if (pos + 8 > total) return meta;
        pos += 8;  // value

        uint64_t slen = read_varint(data, total, pos);
        if (pos + slen > total) return meta;
        pos += slen;  // scriptPubKey
    }

    // --- Witness data (skip if segwit) ---
    if (meta.segwit) {
        for (uint64_t i = 0; i < input_count_for_witness; i++) {
            uint64_t item_count = read_varint(data, total, pos);
            for (uint64_t j = 0; j < item_count; j++) {
                uint64_t ilen = read_varint(data, total, pos);
                if (pos + ilen > total) return meta;
                pos += ilen;
            }
        }
    }

    // --- nLockTime (4 bytes LE) ---
    if (pos + 4 <= total) {
        meta.locktime = (uint32_t)data[pos]
                      | ((uint32_t)data[pos+1] << 8)
                      | ((uint32_t)data[pos+2] << 16)
                      | ((uint32_t)data[pos+3] << 24);
    }

    return meta;
}
