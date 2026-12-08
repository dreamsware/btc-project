#pragma once
#include <cstdint>
#include <string>

// Encode a 20-byte hash160 to a Bitcoin Base58Check address.
// version: 0x00 for P2PKH (1...), 0x05 for P2SH (3...)
std::string hash160_to_base58check(const uint8_t hash160[20], uint8_t version = 0x00);

// Decode a Bitcoin Base58Check address to its 20-byte hash160.
bool base58check_to_hash160(const std::string& address, uint8_t hash160[20], uint8_t* version = nullptr);

// Encode arbitrary bytes with Base58Check (used for WIF)
std::string base58check_encode(const uint8_t* data, size_t len);

// Decode Base58Check to raw bytes. Returns decoded length (excluding checksum), 0 on failure.
size_t base58check_decode(const std::string& encoded, uint8_t* output, size_t max_len);
