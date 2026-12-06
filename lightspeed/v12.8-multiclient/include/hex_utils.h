#ifndef HEX_UTILS_H
#define HEX_UTILS_H
#include <string>
#include <vector>
#include <cstdint>
#include "unified_types.h"

std::vector<unsigned char> hex_to_bytes(const std::string& hex);
uint256_t hex_to_uint256(const std::string& hex);
std::string uint256_to_hex_string(const uint256_t& value);
void uint256_to_bytes(const uint256_t& value, unsigned char* bytes);
uint256_t bytes_to_uint256(const unsigned char* bytes);

#endif
