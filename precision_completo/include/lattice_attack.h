#pragma once
#include <string>
#include <vector>
#include "single_addr_scan.h"

// Check #23 — WEAK_R + Lattice LLL
// Collects sigs where R has >= WEAK_R_THRESHOLD_BITS leading zero bits (k biased small).
// Builds HNP lattice, applies LLL in C++ (big-integer S512), verifies candidates on GPU.
// Requires >= 3 such signatures.
VulnResult check_weak_r_lattice(const std::string& address,
                                 const std::vector<SigRow>& sigs);

// Check #27 — Partial Nonce Exposure + Lattice BKZ
// Collects sigs with >= 8 leading zero bits in R (weaker bias, more sigs needed).
// Uses LLL then iterated BKZ with increasing block sizes.
// Requires >= 44 such signatures for 8-bit bias.
VulnResult check_partial_nonce_lattice(const std::string& address,
                                        const std::vector<SigRow>& sigs);
