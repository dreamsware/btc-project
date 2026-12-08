#pragma once
#include <cstdint>
#include <string>

// Encode a 32-byte private key to WIF format
// compressed: if true, indicates this key should generate compressed pubkeys (adds 0x01 suffix)
// mainnet: if true, uses version byte 0x80; if false, uses 0xEF (testnet)
std::string privkey_to_wif(const uint8_t privkey[32], bool compressed = true, bool mainnet = true);

// Decode a WIF-encoded private key back to 32 bytes
// Returns true on success. Sets compressed and mainnet flags.
bool wif_to_privkey(const std::string& wif, uint8_t privkey[32],
                    bool* compressed = nullptr, bool* mainnet = nullptr);
