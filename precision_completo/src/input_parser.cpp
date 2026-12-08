#include "input_parser.h"
#include "wif.h"
#include "bip39.h"
#include "base58.h"
#include <fstream>
#include <cstring>
#include <cstdio>
#include <algorithm>

bool parse_hex_to_uint256(const std::string& hex_str, uint256_t& out) {
    std::string val = hex_str;
    if (val.size() >= 2 && (val.substr(0, 2) == "0x" || val.substr(0, 2) == "0X"))
        val = val.substr(2);

    std::memset(&out, 0, sizeof(uint256_t));
    size_t len = val.size();
    if (len == 0 || len > 64) return false;

    for (size_t i = 0; i < len; i++) {
        char c = val[len - 1 - i];
        int nibble = 0;
        if (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = 10 + c - 'a';
        else if (c >= 'A' && c <= 'F') nibble = 10 + c - 'A';
        else return false;
        int limb_idx = (int)(i / 16);
        int shift = (int)((i % 16) * 4);
        out.limbs[limb_idx] |= ((uint64_t)nibble << shift);
    }
    return true;
}

std::string uint256_to_hex_padded(const uint256_t& v) {
    char buf[65];
    int pos = 0;
    for (int i = 3; i >= 0; i--)
        pos += sprintf(buf + pos, "%016lx", (unsigned long)v.limbs[i]);
    buf[64] = '\0';
    return std::string(buf);
}

std::string uint256_to_hex(const uint256_t& v) {
    char buf[65];
    bool leading = true;
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        if (leading && v.limbs[i] == 0 && i > 0) continue;
        if (leading) {
            pos += sprintf(buf + pos, "%lx", (unsigned long)v.limbs[i]);
            leading = false;
        } else {
            pos += sprintf(buf + pos, "%016lx", (unsigned long)v.limbs[i]);
        }
    }
    if (leading) { buf[0] = '0'; buf[1] = '\0'; }
    else buf[pos] = '\0';
    return std::string(buf);
}

void uint256_to_bytes_be(const uint256_t& v, uint8_t out[32]) {
    for (int i = 0; i < 4; i++) {
        uint64_t limb = v.limbs[3 - i];
        out[i*8+0] = (uint8_t)(limb >> 56);
        out[i*8+1] = (uint8_t)(limb >> 48);
        out[i*8+2] = (uint8_t)(limb >> 40);
        out[i*8+3] = (uint8_t)(limb >> 32);
        out[i*8+4] = (uint8_t)(limb >> 24);
        out[i*8+5] = (uint8_t)(limb >> 16);
        out[i*8+6] = (uint8_t)(limb >> 8);
        out[i*8+7] = (uint8_t)(limb);
    }
}

static bool is_hex_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool is_all_hex(const std::string& s) {
    for (char c : s)
        if (!is_hex_char(c)) return false;
    return !s.empty();
}

static bool is_hex_string(const std::string& s) {
    std::string check = s;
    if (check.size() >= 2 && (check.substr(0, 2) == "0x" || check.substr(0, 2) == "0X"))
        check = check.substr(2);
    if (check.empty() || check.size() > 64) return false;
    return is_all_hex(check);
}

static bool is_wif_string(const std::string& s) {
    if (s.empty()) return false;
    char first = s[0];
    if (first == '5' || first == 'K' || first == 'L' ||
        first == '9' || first == 'c') {
        if (s.size() >= 51 && s.size() <= 52)
            return true;
    }
    return false;
}

// Base58 alphabet check
static bool is_base58_char(char c) {
    static const char* b58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    for (const char* p = b58; *p; p++)
        if (*p == c) return true;
    return false;
}

static bool is_base58_string(const std::string& s) {
    for (char c : s)
        if (!is_base58_char(c)) return false;
    return !s.empty();
}

// Bech32 charset check (lowercase)
static bool is_bech32_char(char c) {
    static const char* charset = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    for (const char* p = charset; *p; p++)
        if (*p == c) return true;
    return false;
}

InputFormat detect_input_format(const std::string& input) {
    std::string trimmed = input;
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t' || trimmed.back() == '\r' || trimmed.back() == '\n'))
        trimmed.pop_back();
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t'))
        trimmed = trimmed.substr(1);

    if (trimmed.empty()) return FORMAT_UNKNOWN;

    // 1. Bech32 address (bc1...)
    if (trimmed.size() >= 4) {
        std::string prefix = trimmed.substr(0, 3);
        // Case insensitive bc1
        if ((prefix == "bc1" || prefix == "BC1") && trimmed.size() >= 14) {
            // Basic bech32 validation: rest should be bech32 charset (lowercase or uppercase, not mixed)
            std::string rest = trimmed.substr(3);
            bool all_lower = true, all_upper = true;
            for (char c : rest) {
                if (c >= 'A' && c <= 'Z') all_lower = false;
                else if (c >= 'a' && c <= 'z') all_upper = false;
            }
            if (all_lower || all_upper) {
                // Convert to lowercase for charset check
                std::string lower_rest = rest;
                for (char& c : lower_rest)
                    if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
                bool valid = true;
                for (char c : lower_rest)
                    if (!is_bech32_char(c) && c != '1') { valid = false; break; }
                if (valid)
                    return FORMAT_ADDRESS_BECH32;
            }
        }
    }

    // 2. Compressed pubkey: 02/03 + 64 hex = 66 chars
    if (trimmed.size() == 66 && (trimmed[0] == '0' && (trimmed[1] == '2' || trimmed[1] == '3'))) {
        if (is_all_hex(trimmed))
            return FORMAT_PUBKEY_COMPRESSED;
    }

    // 3. Uncompressed pubkey: 04 + 128 hex = 130 chars
    if (trimmed.size() == 130 && trimmed[0] == '0' && trimmed[1] == '4') {
        if (is_all_hex(trimmed))
            return FORMAT_PUBKEY_UNCOMPRESSED;
    }

    // 4. WIF: 5/K/L (51-52 chars, valid Base58Check)
    if (is_wif_string(trimmed)) {
        // Validate it actually decodes as WIF
        uint8_t dummy[32];
        bool comp, mainnet;
        if (wif_to_privkey(trimmed, dummy, &comp, &mainnet))
            return FORMAT_WIF;
    }

    // 5. P2PKH address: starts with 1, 25-34 chars, valid Base58Check
    if (trimmed[0] == '1' && trimmed.size() >= 25 && trimmed.size() <= 34) {
        if (is_base58_string(trimmed)) {
            uint8_t hash[20];
            uint8_t version;
            if (base58check_to_hash160(trimmed, hash, &version) && version == 0x00)
                return FORMAT_ADDRESS_P2PKH;
        }
    }

    // 6. P2SH address: starts with 3, valid Base58Check
    if (trimmed[0] == '3' && trimmed.size() >= 25 && trimmed.size() <= 34) {
        if (is_base58_string(trimmed)) {
            uint8_t hash[20];
            uint8_t version;
            if (base58check_to_hash160(trimmed, hash, &version) && version == 0x05)
                return FORMAT_ADDRESS_P2SH;
        }
    }

    // 7. Mnemonic: contains spaces, >= 12 words
    if (is_likely_mnemonic(trimmed)) {
        return FORMAT_MNEMONIC;
    }

    // 8. Hex private key: 1-64 hex chars (fallback)
    if (is_hex_string(trimmed)) {
        return FORMAT_HEX;
    }

    return FORMAT_UNKNOWN;
}

bool parse_private_key(const std::string& input, ParsedKey& out) {
    std::string trimmed = input;
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t' || trimmed.back() == '\r' || trimmed.back() == '\n'))
        trimmed.pop_back();
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t'))
        trimmed = trimmed.substr(1);

    if (trimmed.empty()) return false;

    out.original = trimmed;
    out.compressed = true;

    // Try mnemonic first (contains spaces)
    if (is_likely_mnemonic(trimmed)) {
        uint8_t seed[64];
        if (!bip39_mnemonic_to_seed(trimmed, "", seed)) return false;

        uint8_t privkey_bytes[32];
        if (!bip39_seed_to_master_key(seed, privkey_bytes)) return false;

        std::memset(&out.privkey, 0, sizeof(uint256_t));
        for (int i = 0; i < 4; i++) {
            uint64_t limb = 0;
            for (int j = 0; j < 8; j++) {
                limb = (limb << 8) | privkey_bytes[(3-i)*8 + j];
            }
            out.privkey.limbs[i] = limb;
        }
        out.format = FORMAT_MNEMONIC;
        return true;
    }

    // Try WIF
    if (is_wif_string(trimmed)) {
        uint8_t privkey_bytes[32];
        bool compressed, mainnet;
        if (wif_to_privkey(trimmed, privkey_bytes, &compressed, &mainnet)) {
            std::memset(&out.privkey, 0, sizeof(uint256_t));
            for (int i = 0; i < 4; i++) {
                uint64_t limb = 0;
                for (int j = 0; j < 8; j++) {
                    limb = (limb << 8) | privkey_bytes[(3-i)*8 + j];
                }
                out.privkey.limbs[i] = limb;
            }
            out.format = FORMAT_WIF;
            out.compressed = compressed;
            return true;
        }
    }

    // Try hex
    if (is_hex_string(trimmed)) {
        if (parse_hex_to_uint256(trimmed, out.privkey)) {
            out.format = FORMAT_HEX;
            return true;
        }
    }

    return false;
}

bool parse_input(const std::string& input, ParsedInput& out) {
    std::string trimmed = input;
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t' || trimmed.back() == '\r' || trimmed.back() == '\n'))
        trimmed.pop_back();
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t'))
        trimmed = trimmed.substr(1);

    if (trimmed.empty()) return false;

    out.original = trimmed;
    out.compressed = true;
    std::memset(&out.privkey, 0, sizeof(uint256_t));

    out.format = detect_input_format(trimmed);
    if (out.format == FORMAT_UNKNOWN) return false;

    // If it's a private key format, parse the key
    if (is_private_key_format(out.format)) {
        ParsedKey pk;
        if (!parse_private_key(trimmed, pk)) return false;
        out.privkey = pk.privkey;
        out.compressed = pk.compressed;
    }

    return true;
}

std::vector<std::string> read_keys_from_file(const std::string& path) {
    std::vector<std::string> keys;
    std::ifstream f(path);
    if (!f.is_open()) return keys;

    std::string line;
    while (std::getline(f, line)) {
        // Trim
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line = line.substr(1);
        if (line.empty()) continue;

        // Extract first field (before comma) — but for mnemonics allow commas? No, mnemonics use spaces.
        size_t comma = line.find(',');
        std::string key = (comma != std::string::npos) ? line.substr(0, comma) : line;

        // Trim key
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();

        if (!key.empty()) keys.push_back(key);
    }
    return keys;
}
