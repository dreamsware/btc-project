#pragma once
// Host-only helpers for the server build (main_helpers.cpp pulls in CUDA).
#include "hex_utils.h"
#include <string>
static inline std::string uint256_to_hex(const uint256_t& v) { return uint256_to_hex_string(v); }
