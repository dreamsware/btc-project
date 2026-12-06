#pragma once
#ifndef SERVER_RESOLVER_H
#define SERVER_RESOLVER_H

#include "unified_types.h"
#include "server_hash_table.h"
#include <string>

// ============================================================================
// Server-side GLV collision resolver
//
// When a cross-type collision is detected (tame vs wild), we need to compute
// the private key. Due to GLV endomorphism and negation map, there are up to
// 12 candidate private keys (6 per formula × 2 formulas).
//
// This is the CPU port of main.cu:1927-2043.
// Uses libsecp256k1 for final verification (scalar → pubkey → compare).
// ============================================================================

// Result of a collision resolution attempt
struct ResolverResult {
    bool     found;
    uint256_t private_key;
    int      formula_idx;       // which of the 12 candidates matched
    std::string formula_name;   // human-readable name
};

// Initialize the resolver with the search parameters.
// Must be called once before resolve_collision().
void resolver_init(const uint256_t& mid_key,
                   const std::string& public_key_hex,
                   const uint256_t& range_start,
                   const uint256_t& range_end);

// Attempt to resolve a collision. Returns true if a valid private key is found.
// Tries 12 GLV candidates (6 for same-point formula, 6 for conjugate formula).
ResolverResult resolve_collision(const CollisionInfo& info);

// Verify a private key claimed by a client (k*G == target public key).
bool resolver_verify_key(const uint256_t& candidate);

#endif // SERVER_RESOLVER_H
