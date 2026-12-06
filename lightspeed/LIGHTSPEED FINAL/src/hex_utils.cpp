#include "hex_utils.h"
#include <sstream>
#include <iomanip>
#include <stdexcept>
#include <algorithm>
#include <cstring>

// REPLACE your existing function with this correct version
std::string uint256_to_hex_string(const uint256_t& val) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    
    // Print limbs in big-endian order (most significant first)
    // The limbs themselves are little-endian, so this prints correctly.
    for (int i = 3; i >= 0; i--) {
        ss << std::setw(16) << val.limbs[i];
    }
    
    return ss.str();
}
// --- General Hex/Byte Conversions ---
std::vector<unsigned char> hex_to_bytes(const std::string& hex) {
    std::vector<unsigned char> bytes;
    for (unsigned int i = 0; i < hex.length(); i += 2) {
        std::string byteString = hex.substr(i, 2);
        if (byteString.length() < 2) byteString += "0"; // Pad if odd length
        bytes.push_back((unsigned char)std::stoul(byteString, nullptr, 16));
    }
    return bytes;
}

uint256_t hex_to_uint256(const std::string& hex) {
    uint256_t res = {{0, 0, 0, 0}};
    std::string temp = hex;
    if (temp.rfind("0x", 0) == 0) {
        temp = temp.substr(2);
    }
    
    // Ensure the string is 64 characters long by padding with leading zeros
    if (temp.length() < 64) {
        temp = std::string(64 - temp.length(), '0') + temp;
    }
    
    // Convert 16-char chunks to 64-bit limbs
    for (int i = 0; i < 4; ++i) {
        std::string limb_str = temp.substr(i * 16, 16);
        res.limbs[3 - i] = std::stoull(limb_str, nullptr, 16);
    }
    return res;
}

// Helper for byte swapping (for endian correctness)
static uint64_t bswap64(uint64_t val) {
    val = ((val << 8) & 0xFF00FF00FF00FF00ULL) | ((val >> 8) & 0x00FF00FF00FF00FFULL);
    val = ((val << 16) & 0xFFFF0000FFFF0000ULL) | ((val >> 16) & 0x0000FFFF0000FFFFULL);
    return (val << 32) | (val >> 32);
}

void uint256_to_bytes(const uint256_t& val, unsigned char* out) {
    // Convert from little-endian limbs to big-endian byte array
    for (int i = 0; i < 4; ++i) {
        uint64_t limb = bswap64(val.limbs[i]);
        memcpy(out + (3 - i) * 8, &limb, 8);
    }
}

uint256_t bytes_to_uint256(const unsigned char* in) {
    uint256_t res;
    // Convert from big-endian byte array to little-endian limbs
    for (int i = 0; i < 4; ++i) {
        uint64_t limb;
        memcpy(&limb, in + (3 - i) * 8, 8);
        res.limbs[i] = bswap64(limb);
    }
    return res;
}
