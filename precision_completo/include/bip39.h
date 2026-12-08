#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Validate a BIP39 mnemonic phrase
bool bip39_validate(const std::string& mnemonic);

// Convert mnemonic to 64-byte seed using PBKDF2-HMAC-SHA512
// passphrase is optional (default "")
bool bip39_mnemonic_to_seed(const std::string& mnemonic, const std::string& passphrase,
                            uint8_t seed[64]);

// Derive master private key from BIP39 seed (BIP32 root key)
// Returns the 32-byte private key for m/44'/0'/0'/0/0 (first Bitcoin address)
// For simplicity, derives m (master key) directly
bool bip39_seed_to_master_key(const uint8_t seed[64], uint8_t privkey[32]);

// Check if a string looks like a mnemonic (contains spaces, words match wordlist)
bool is_likely_mnemonic(const std::string& input);
