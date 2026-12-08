#pragma once
#include "types.h"
#include "input_parser.h"
#include <string>

struct AddressSet {
    // Nuovo formato (ordine colonne):
    std::string addr_uncompressed;   // P2PKH da pubkey non compressa (1...)
    std::string addr_compressed;     // P2PKH da pubkey compressa (1...)
    std::string privkey_hex;         // 64 caratteri hex
    std::string pub_compressed;      // 33 bytes (66 hex chars)
    std::string pub_uncompressed;    // 65 bytes (130 hex chars)
    std::string wif;                 // WIF Base58
    std::string ripemd160_hex;       // RIPEMD160(SHA256(compressed_pubkey)) hex
    std::string sha256_hex;          // SHA256(compressed_pubkey) hex

    // Campi aggiuntivi (auto-compilati, default "0" / vuoto)
    std::string total_fund;          // TOTAL FUND
    std::string total_send;          // TOTAL SEND
    std::string total_receive;       // TOTAL RECEIVE
    std::string date_last_tx;        // DATE LAST TRANSACTION (HH-MM // GG-MM-AAAA)
    std::string date_first_tx;       // DATE FIRST TRANSACTION (HH-MM // GG-MM-AAAA)
};

// Generate all address data from GPU key derivation result (complete)
AddressSet generate_addresses(const KeyDerivationResult& kdr, const uint256_t& privkey);

// Generate partial address data from incomplete input (pubkey or address only)
// Fills everything derivable without private key
AddressSet generate_partial_addresses(const ParsedInput& input);

// Get the best address to query blockchain for a partial AddressSet
// Returns the first non-empty address (compressed > uncompressed > original)
std::string get_queryable_address(const AddressSet& addr, const ParsedInput& input);
