#include "cpu_api.h"
#include "hex_utils.h"
#include "cpu_uint256_math.h"
#include "kangaroo_constants.h"

#include <iostream>
#include <stdexcept>
#include <random>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <cstring>

// Global secp256k1 context
static secp256k1_context* ctx = nullptr;

// ============================================================================
// API: compute total kangaroos (tame + wild)
// ============================================================================
void api_compute_total_kangaroos(Config& config)
{
    config.kangaroos = config.num_tame + config.num_wild;
}

// ============================================================================
// Helper: convert scalar → Jacobian point using libsecp256k1
// ============================================================================

static void create_point_from_scalar(Point_Device_Jacobian& point,
                                     const uint256_t& scalar)
{
    // Convert little-endian limbs → big-endian 32-byte secret key
    unsigned char seckey[32];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 8; j++) {
            seckey[31 - (i * 8 + j)] = (scalar.limbs[i] >> (j * 8)) & 0xFF;
        }
    }

    // Create pubkey
    secp256k1_pubkey pubkey;
    memset(&pubkey, 0, sizeof(pubkey));

    if (!secp256k1_ec_pubkey_create(ctx, &pubkey, seckey)) {
        throw std::runtime_error("secp256k1_ec_pubkey_create failed");
    }

    // Serialize uncompressed
    unsigned char output[65];
    size_t out_len = 65;
    memset(output, 0, sizeof(output));

    secp256k1_ec_pubkey_serialize(
        ctx, output, &out_len, &pubkey, SECP256K1_EC_UNCOMPRESSED);

    // Extract X,Y (big-endian → little-endian)
    unsigned char* x_bytes = output + 1;
    unsigned char* y_bytes = output + 33;

    std::reverse(x_bytes, x_bytes + 32);
    std::reverse(y_bytes, y_bytes + 32);

    memcpy(&point.x, x_bytes, 32);
    memcpy(&point.y, y_bytes, 32);

    point.z = {{1,0,0,0}};
    point.is_infinity = 0;
}

// ============================================================================
// API: initialize / shutdown
// ============================================================================

void api_initialize_math_engine() {
    ctx = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
}

void api_shutdown_math_engine() {
    if (ctx) {
        secp256k1_context_destroy(ctx);
        ctx = nullptr;
    }
}

// ============================================================================
// API: build jump table
// ============================================================================

void api_build_jump_table(Point_Device_Affine* table,
                          uint256_t* distances,
                          const uint256_t&,
                          int jump_table_size)
{
    int base_exp  = 20;
    int num_sizes = 16;

    for (int i = 0; i < jump_table_size; i++) {
        uint64_t d = 1ULL << (base_exp + (i % num_sizes));
        distances[i] = {{d,0,0,0}};
        Point_Device_Jacobian jac;
        create_point_from_scalar(jac, distances[i]);
        table[i].x = jac.x;
        table[i].y = jac.y;
    }

    std::cout << "Built power-of-two jump table\n";
}

bool api_verify_jump_table(const Point_Device_Jacobian* table,
                           const uint256_t* distances)
{
    Point_Device_Jacobian expected;
    create_point_from_scalar(expected, distances[0]);

    if (!cpu_uint256_equals(table[0].x, expected.x) ||
        !cpu_uint256_equals(table[0].y, expected.y))
    {
        std::cout << "Jump table mismatch at entry 0\n";
        return false;
    }
    return true;
}

// ============================================================================
// API: build tame seeds (d0 + k*stride)*G, k = 0..n_tame_seeds-1
// ============================================================================

void api_build_tame_seeds(Point_Device_Jacobian* seeds,
                          uint256_t* distances,
                          int n_tame_seeds,
                          const uint256_t& d0,
                          const uint256_t& stride)
{
    if (n_tame_seeds <= 0) {
        std::cout << "api_build_tame_seeds: n_tame_seeds <= 0, nothing to do\n";
        return;
    }

    uint256_t current = d0;

    auto add_256_inplace = [](uint256_t& a, const uint256_t& b) {
        uint64_t carry = 0;
        for (int i = 3; i >= 0; --i) {  // dal limb basso (3) a quello alto (0)
            uint64_t av = (uint64_t)a.limbs[i];
            uint64_t bv = (uint64_t)b.limbs[i];
            uint64_t sum = av + bv + carry;
            carry = (sum < av || (carry && sum == av));
            a.limbs[i] = (uint64_t)sum;
        }
    };

    for (int k = 0; k < n_tame_seeds; ++k) {
        distances[k] = current;
        create_point_from_scalar(seeds[k], current);

        // incrementa current per il prossimo seed (salta l’ultimo)
        if (k + 1 < n_tame_seeds) {
            add_256_inplace(current, stride);
        }
    }

    std::cout << "Built " << n_tame_seeds << " tame seeds on CPU\n";
}

// ============================================================================
// API: get wild start point
// ============================================================================

void api_get_wild_start_point(const std::string& pubkey_hex,
                              Point_Device_Jacobian* out)
{
    std::vector<unsigned char> bytes = hex_to_bytes(pubkey_hex);

    secp256k1_pubkey pubkey;
    if (!secp256k1_ec_pubkey_parse(ctx, &pubkey, bytes.data(), bytes.size())) {
        throw std::runtime_error("Invalid public key");
    }

    unsigned char output[65];
    size_t out_len = 65;

    secp256k1_ec_pubkey_serialize(
        ctx, output, &out_len, &pubkey, SECP256K1_EC_UNCOMPRESSED);

    unsigned char* x_bytes = output + 1;
    unsigned char* y_bytes = output + 33;

    std::reverse(x_bytes, x_bytes + 32);
    std::reverse(y_bytes, y_bytes + 32);

    memcpy(&out->x, x_bytes, 32);
    memcpy(&out->y, y_bytes, 32);

    out->z = {{1,0,0,0}};
    out->is_infinity = 0;
}

// ============================================================================
// API: compute symmetry points Q' = Q - mid_key*G and -Q'
// ============================================================================
void api_compute_symmetry_points(const std::string& pubkey_hex,
                                  const uint256_t& mid_key,
                                  Point_Device_Jacobian* Q_prime,
                                  Point_Device_Jacobian* neg_Q_prime)
{
    // 1. Compute mid_key * G
    unsigned char seckey[32];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 8; j++) {
            seckey[31 - (i * 8 + j)] = (mid_key.limbs[i] >> (j * 8)) & 0xFF;
        }
    }

    secp256k1_pubkey mid_G;
    if (!secp256k1_ec_pubkey_create(ctx, &mid_G, seckey)) {
        throw std::runtime_error("secp256k1_ec_pubkey_create failed for mid_key");
    }

    // 2. Negate mid_G: now mid_G = -(mid_key * G)
    if (!secp256k1_ec_pubkey_negate(ctx, &mid_G)) {
        throw std::runtime_error("secp256k1_ec_pubkey_negate failed");
    }

    // 3. Parse Q from public key hex
    std::vector<unsigned char> bytes = hex_to_bytes(pubkey_hex);
    secp256k1_pubkey Q;
    if (!secp256k1_ec_pubkey_parse(ctx, &Q, bytes.data(), bytes.size())) {
        throw std::runtime_error("Invalid public key in symmetry computation");
    }

    // 4. Combine Q + (-mid_G) = Q - mid*G = Q'
    const secp256k1_pubkey* pubkeys[2] = {&Q, &mid_G};
    secp256k1_pubkey Q_p;
    if (!secp256k1_ec_pubkey_combine(ctx, &Q_p, pubkeys, 2)) {
        throw std::runtime_error("secp256k1_ec_pubkey_combine failed");
    }

    // 5. Serialize Q' to get coordinates
    {
        unsigned char output[65];
        size_t out_len = 65;
        secp256k1_ec_pubkey_serialize(ctx, output, &out_len, &Q_p, SECP256K1_EC_UNCOMPRESSED);

        unsigned char* x_bytes = output + 1;
        unsigned char* y_bytes = output + 33;
        std::reverse(x_bytes, x_bytes + 32);
        std::reverse(y_bytes, y_bytes + 32);

        memcpy(&Q_prime->x, x_bytes, 32);
        memcpy(&Q_prime->y, y_bytes, 32);
        Q_prime->z = {{1,0,0,0}};
        Q_prime->is_infinity = 0;
    }

    // 6. Compute -Q' by negating Q'
    secp256k1_pubkey neg_Q_p = Q_p;
    if (!secp256k1_ec_pubkey_negate(ctx, &neg_Q_p)) {
        throw std::runtime_error("secp256k1_ec_pubkey_negate failed for Q'");
    }

    {
        unsigned char output[65];
        size_t out_len = 65;
        secp256k1_ec_pubkey_serialize(ctx, output, &out_len, &neg_Q_p, SECP256K1_EC_UNCOMPRESSED);

        unsigned char* x_bytes = output + 1;
        unsigned char* y_bytes = output + 33;
        std::reverse(x_bytes, x_bytes + 32);
        std::reverse(y_bytes, y_bytes + 32);

        memcpy(&neg_Q_prime->x, x_bytes, 32);
        memcpy(&neg_Q_prime->y, y_bytes, 32);
        neg_Q_prime->z = {{1,0,0,0}};
        neg_Q_prime->is_infinity = 0;
    }

    printf("[SYMMETRY] Q' = Q - mid*G computed (x.low=0x%016lx)\n",
           (unsigned long)Q_prime->x.limbs[0]);
    printf("[SYMMETRY] -Q' computed            (x.low=0x%016lx)\n",
           (unsigned long)neg_Q_prime->x.limbs[0]);
}

// ============================================================================
// API: validations
// ============================================================================

bool api_run_validations(const Config& config)
{
    
    std::vector<unsigned char> bytes = hex_to_bytes(config.public_key_hex);

    secp256k1_pubkey pubkey;
    if (!secp256k1_ec_pubkey_parse(ctx, &pubkey, bytes.data(), bytes.size())) {
        std::cerr << "[ERROR] Public key invalid — cannot parse\n";
        return false;
    }

    return true;
}

// ============================================================================
// API: verify solution
// ============================================================================

bool api_verify_solution(const uint256_t& priv_in_range,
                         const Config& config)
{
    uint256_t zero = {{0,0,0,0}};
    uint256_t n    = hex_to_uint256(SECP256K1_N_HEX);

    // k_real = (range_start + priv_in_range) mod n
    uint256_t k_real = cpu_mod_add(config.range_start, priv_in_range, n);

    Point_Device_Jacobian derived;
    create_point_from_scalar(derived, k_real);

    Point_Device_Jacobian target;
    api_get_wild_start_point(config.public_key_hex, &target);

    return cpu_uint256_equals(derived.x, target.x);
}



// ============================================================================
// API: save solution
// ============================================================================

void api_save_solution(const std::string& pubkey_hex,
                       const uint256_t& priv_in_range,
                       const Config& config)
{
    uint256_t zero = {{0,0,0,0}};
    uint256_t n    = hex_to_uint256(SECP256K1_N_HEX);

    // k_real = (range_start + priv_in_range) mod n
    uint256_t k_real = cpu_mod_add(config.range_start, priv_in_range, n);

    std::string filename = "found_" + pubkey_hex.substr(0,12) + ".txt";

    std::ofstream f(filename);
    if (!f.is_open()) return;

    f << "Public Key: "  << pubkey_hex << "\n";
    f << "Private Key: " << uint256_to_hex_string(k_real) << "\n";

    std::cout << "Saved to " << filename << "\n";
}



