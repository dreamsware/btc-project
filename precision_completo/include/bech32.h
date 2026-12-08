#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Bech32 encoding for SegWit addresses (BIP173)
// witness_version: 0 for P2WPKH/P2WSH, 1 for P2TR
// For version 0: uses Bech32 encoding  -> bc1q...
// For version 1: uses Bech32m encoding -> bc1p...
std::string segwit_encode(const std::string& hrp, int witness_version,
                          const uint8_t* witness_program, size_t prog_len);

// Bech32 decoding
bool segwit_decode(const std::string& addr, std::string& hrp_out,
                   int& witness_version, std::vector<uint8_t>& witness_program);
