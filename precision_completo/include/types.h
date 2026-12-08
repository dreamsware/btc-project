#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// 256-bit unsigned integer (little-endian limbs: limbs[0] = LSB)
struct uint256_t {
    uint64_t limbs[4];
};

// Affine point on secp256k1
struct Point_Affine {
    uint256_t x;
    uint256_t y;
};

// Jacobian point on secp256k1 (X, Y, Z where x=X/Z^2, y=Y/Z^3)
struct Point_Jacobian {
    uint256_t X;
    uint256_t Y;
    uint256_t Z;
};

// Result of key derivation for a single private key
struct KeyDerivationResult {
    uint256_t     privkey;
    Point_Affine  pubkey;
    uint8_t       hash160[20];              // RIPEMD160(SHA256(compressed_pubkey))
    uint8_t       hash160_uncompressed[20]; // RIPEMD160(SHA256(uncompressed_pubkey))
    uint8_t       sha256_compressed[32];    // SHA256(compressed_pubkey) - intermediate
    uint8_t       pubkey_compressed[33];
    uint8_t       pubkey_uncompressed[65];
};
