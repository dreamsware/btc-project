#pragma once
#include "types.h"
#include <string>
#include <vector>

enum InputFormat {
    FORMAT_UNKNOWN = 0,
    FORMAT_HEX     = 1,  // Raw hex private key (with or without 0x prefix)
    FORMAT_WIF     = 2,  // Wallet Import Format
    FORMAT_MNEMONIC = 3, // BIP39 mnemonic phrase
    FORMAT_PUBKEY_COMPRESSED   = 10, // 66 hex chars, starts with 02/03
    FORMAT_PUBKEY_UNCOMPRESSED = 11, // 130 hex chars, starts with 04
    FORMAT_ADDRESS_P2PKH       = 20, // starts with 1, valid Base58Check
    FORMAT_ADDRESS_P2SH        = 21, // starts with 3, valid Base58Check
    FORMAT_ADDRESS_BECH32      = 22  // starts with bc1
};

// Returns true if the format represents a private key (can derive pubkey + addresses)
inline bool is_private_key_format(InputFormat fmt) {
    return fmt == FORMAT_HEX || fmt == FORMAT_WIF || fmt == FORMAT_MNEMONIC;
}

struct ParsedKey {
    uint256_t    privkey;
    InputFormat  format;
    bool         compressed;  // Relevant for WIF: whether key indicates compressed pubkey
    std::string  original;    // Original input string
};

// Parsed input: can be a private key OR a non-private-key (pubkey, address)
struct ParsedInput {
    InputFormat  format;
    std::string  original;    // Original input string
    // If private key format, privkey is populated
    uint256_t    privkey;
    bool         compressed;
};

// Auto-detect format and parse a single input string (any type)
InputFormat detect_input_format(const std::string& input);

// Auto-detect format and parse a single private key string
bool parse_private_key(const std::string& input, ParsedKey& out);

// Parse any input: detect type and fill ParsedInput
bool parse_input(const std::string& input, ParsedInput& out);

// Read lines from a CSV file (one per line, first field)
std::vector<std::string> read_keys_from_file(const std::string& path);

// Parse hex string to uint256_t
bool parse_hex_to_uint256(const std::string& hex_str, uint256_t& out);

// Convert uint256_t to hex string (zero-padded 64 chars)
std::string uint256_to_hex_padded(const uint256_t& v);

// Convert uint256_t to hex string (no leading zeros)
std::string uint256_to_hex(const uint256_t& v);

// Convert uint256_t to 32-byte big-endian array
void uint256_to_bytes_be(const uint256_t& v, uint8_t out[32]);
