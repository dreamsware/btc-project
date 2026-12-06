#ifndef CPU_API_H
#define CPU_API_H

#include <string>
#include <vector>
#include "unified_types.h"
#include "secp256k1.h"

// ===============================
// Main API functions
// ===============================
void api_initialize_math_engine();
void api_shutdown_math_engine();

bool api_run_validations(const Config& config);

// Jump table (HOST → GPU)
void api_build_jump_table(Point_Device_Affine* h_jump_table_gpu,
                          uint256_t* h_jump_distances,
                          const uint256_t& total_range_width,
                          int jump_table_size = 64);

// Wild start point (Q)
void api_get_wild_start_point(const std::string& pubkey_hex,
                              Point_Device_Jacobian* out);

// Symmetry method: compute Q' = Q - mid_key*G and -Q' for range halving
void api_compute_symmetry_points(const std::string& pubkey_hex,
                                  const uint256_t& mid_key,
                                  Point_Device_Jacobian* Q_prime,
                                  Point_Device_Jacobian* neg_Q_prime);

// Verify solution
bool api_verify_solution(const uint256_t& solution,
                         const Config& config);

// Save solution
void api_save_solution(const std::string& pubkey_hex,
                       const uint256_t& private_key);

// Verify jump table
bool api_verify_jump_table(const Point_Device_Jacobian* jump_table,
                           const uint256_t* jump_distances);

// ===============================
// NEW: Compute total kangaroos
// ===============================
void api_compute_total_kangaroos(Config& config);

// ===============================
// Build tame seeds on CPU
// ===============================
void api_build_tame_seeds(Point_Device_Jacobian* seeds,
                          uint256_t* distances,
                          int n_tame_seeds,
                          const uint256_t& d0,
                          const uint256_t& stride);

// ===============================
// Helper
// ===============================
bool cpu_uint256_equals(const uint256_t& a, const uint256_t& b);

#endif // CPU_API_H

