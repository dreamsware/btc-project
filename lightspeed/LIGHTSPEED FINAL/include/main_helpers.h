#pragma once
#include <string>
#include "unified_types.h"

// Converte uint256_t in stringa esadecimale
std::string uint256_to_hex(const uint256_t& val);

// Converte stringa hex in uint256_t
uint256_t hex_to_uint256(const std::string& hex);

// Versione alternativa usata in cpu_api.cpp
std::string uint256_to_hex_string(const uint256_t& val);

