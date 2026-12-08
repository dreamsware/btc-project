#pragma once
#include <cstdint>
#include <string>

// Decode a Bitcoin Base58Check address to its 20-byte hash160.
// Returns true on success, false if address is invalid.
// Only supports version byte 0x00 (mainnet P2PKH addresses starting with '1').
bool base58check_to_hash160(const std::string& address, uint8_t hash160[20]);
