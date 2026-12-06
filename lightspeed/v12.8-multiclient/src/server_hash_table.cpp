#include "server_hash_table.h"
#include <cstring>
#include <cstdio>
#include <fstream>

// ============================================================================
// Constructor
// ============================================================================
ServerHashTable::ServerHashTable(size_t capacity)
    : capacity_(capacity), count_(0)
{
    entries_.resize(capacity_);
    clear();
}

void ServerHashTable::clear() {
    count_.store(0);
    total_inserts.store(0);
    total_collisions.store(0);
    total_glv_hits.store(0);
    for (size_t i = 0; i < capacity_; i++) {
        entries_[i].occupied = false;
    }
}

// ============================================================================
// 256-bit × 256-bit modular multiplication (schoolbook, mod secp256k1 P)
// This is CPU-only, used for GLV beta multiplication on server
// ============================================================================

// Helper: 512-bit intermediate
struct uint512_t {
    uint64_t limbs[8];
};

static uint512_t mul_256x256(const uint256_t& a, const uint256_t& b) {
    uint512_t result = {};
    for (int i = 0; i < 4; i++) {
        __uint128_t carry = 0;
        for (int j = 0; j < 4; j++) {
            __uint128_t prod = (__uint128_t)a.limbs[i] * b.limbs[j]
                             + result.limbs[i + j] + carry;
            result.limbs[i + j] = (uint64_t)prod;
            carry = prod >> 64;
        }
        result.limbs[i + 4] = (uint64_t)carry;
    }
    return result;
}

// Reduce 512-bit value mod secp256k1 P using the special form P = 2^256 - 2^32 - 977
// P = FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F
static uint256_t reduce_mod_p(const uint512_t& z) {
    // secp256k1 fast reduction:
    // z = z_hi * 2^256 + z_lo
    // z mod P = z_lo + z_hi * (2^32 + 977) mod P
    // Since 2^256 = 2^32 + 977 mod P

    // c = 0x1000003D1 = 2^32 + 977
    static constexpr uint64_t c = 0x1000003D1ULL;

    // result = z[0..3] + z[4..7] * c
    __uint128_t carry = 0;
    uint256_t result;

    for (int i = 0; i < 4; i++) {
        __uint128_t val = (__uint128_t)z.limbs[i] + (__uint128_t)z.limbs[i + 4] * c + carry;
        result.limbs[i] = (uint64_t)val;
        carry = val >> 64;
    }

    // Handle remaining carry: multiply carry by c again
    while (carry > 0) {
        __uint128_t val = (__uint128_t)result.limbs[0] + (__uint128_t)((uint64_t)carry) * c;
        result.limbs[0] = (uint64_t)val;
        carry = val >> 64;
        for (int i = 1; i < 4 && carry > 0; i++) {
            val = (__uint128_t)result.limbs[i] + carry;
            result.limbs[i] = (uint64_t)val;
            carry = val >> 64;
        }
    }

    // Final reduction: if result >= P, subtract P
    static constexpr uint256_t P = {{
        0xFFFFFFFEFFFFFC2FULL, 0xFFFFFFFFFFFFFFFFULL,
        0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL
    }};

    // Compare result >= P
    bool ge = false;
    if (result.limbs[3] > P.limbs[3]) ge = true;
    else if (result.limbs[3] == P.limbs[3]) {
        if (result.limbs[2] > P.limbs[2]) ge = true;
        else if (result.limbs[2] == P.limbs[2]) {
            if (result.limbs[1] > P.limbs[1]) ge = true;
            else if (result.limbs[1] == P.limbs[1]) {
                if (result.limbs[0] >= P.limbs[0]) ge = true;
            }
        }
    }

    if (ge) {
        // result -= P
        __uint128_t borrow = 0;
        for (int i = 0; i < 4; i++) {
            __uint128_t diff = (__uint128_t)result.limbs[i] - P.limbs[i] - borrow;
            result.limbs[i] = (uint64_t)diff;
            borrow = (diff >> 127) & 1;  // borrow if underflow
        }
    }

    return result;
}

uint256_t ServerHashTable::cpu_field_mul(const uint256_t& a, const uint256_t& b) {
    uint512_t product = mul_256x256(a, b);
    return reduce_mod_p(product);
}

// ============================================================================
// Core insert: insert under a specific fingerprint
// ============================================================================
bool ServerHashTable::insert_entry(uint64_t fingerprint, const DPExportNetEntry& dp,
                                    CollisionInfo& info) {
    uint64_t h = fingerprint * 0x9E3779B97F4A7C15ULL;
    size_t idx = (size_t)(h % capacity_);

    size_t lock_idx = idx / (capacity_ / NUM_LOCKS + 1);
    std::lock_guard<std::mutex> guard(locks_[lock_idx % NUM_LOCKS]);

    for (size_t probe = 0; probe < 8192; probe++) {
        ServerDPEntry& slot = entries_[idx];

        if (!slot.occupied) {
            // Insert
            slot.fingerprint = fingerprint;
            slot.dist_lo     = dp.dist_lo;
            slot.dist_hi     = dp.dist_hi;
            slot.is_wild     = dp.is_wild;
            slot.gpu_id      = dp.gpu_id;
            slot.occupied     = true;
            count_.fetch_add(1, std::memory_order_relaxed);
            total_inserts.fetch_add(1, std::memory_order_relaxed);
            return false;  // no collision
        }

        if (slot.fingerprint == fingerprint) {
            int type_existing = slot.is_wild & 0x03;
            int type_new      = dp.is_wild & 0x03;
            if (type_existing == type_new)
                return false;  // same type, ignore

            // Cross-type collision found!
            info.ex_dist_lo  = slot.dist_lo;
            info.ex_dist_hi  = slot.dist_hi;
            info.ex_is_wild  = slot.is_wild;
            info.ex_gpu_id   = slot.gpu_id;
            info.in_dist_lo  = dp.dist_lo;
            info.in_dist_hi  = dp.dist_hi;
            info.in_is_wild  = dp.is_wild;
            info.in_gpu_id   = dp.gpu_id;
            info.in_affine_x = dp.affine_x;
            total_collisions.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        idx = (idx + 1) % capacity_;
    }

    return false;  // probe exhausted
}

// ============================================================================
// Core lookup: check if fingerprint exists as cross-type
// ============================================================================
bool ServerHashTable::lookup_entry(uint64_t fingerprint, int is_wild_type,
                                    ServerDPEntry& out) const {
    uint64_t h = fingerprint * 0x9E3779B97F4A7C15ULL;
    size_t idx = (size_t)(h % capacity_);

    for (size_t probe = 0; probe < 8192; probe++) {
        const ServerDPEntry& slot = entries_[idx];

        if (!slot.occupied) return false;

        if (slot.fingerprint == fingerprint) {
            int type_existing = slot.is_wild & 0x03;
            if (type_existing != is_wild_type) {
                out = slot;
                return true;
            }
            return false;  // same type
        }

        idx = (idx + 1) % capacity_;
    }
    return false;
}

// ============================================================================
// insert_with_glv — main entry point
// For each incoming DP:
//   1. Compute fp_original = affine_x.limbs[0]
//   2. Compute beta_x = affine_x * BETA mod P, fp_beta = beta_x.limbs[0]
//   3. Compute beta2_x = affine_x * BETA2 mod P, fp_beta2 = beta2_x.limbs[0]
//   4. Lookup all 3 for cross-type collision
//   5. Insert under fp_original
// ============================================================================
bool ServerHashTable::insert_with_glv(const DPExportNetEntry& dp, CollisionInfo& info) {
    int dp_type = dp.is_wild & 0x03;

    // 1. Original fingerprint
    uint64_t fp_orig = dp.affine_x.limbs[0];

    // 2. GLV beta rotation
    uint256_t beta_x = cpu_field_mul(dp.affine_x, glv::GLV_BETA);
    uint64_t fp_beta = beta_x.limbs[0];

    // 3. GLV beta^2 rotation
    uint256_t beta2_x = cpu_field_mul(dp.affine_x, glv::GLV_BETA2);
    uint64_t fp_beta2 = beta2_x.limbs[0];

    // 4. Lookup all three fingerprints for existing cross-type entries
    ServerDPEntry existing;

    // Check beta rotation
    if (lookup_entry(fp_beta, dp_type, existing)) {
        info.ex_dist_lo  = existing.dist_lo;
        info.ex_dist_hi  = existing.dist_hi;
        info.ex_is_wild  = existing.is_wild;
        info.ex_gpu_id   = existing.gpu_id;
        info.in_dist_lo  = dp.dist_lo;
        info.in_dist_hi  = dp.dist_hi;
        info.in_is_wild  = dp.is_wild;
        info.in_gpu_id   = dp.gpu_id;
        info.in_affine_x = dp.affine_x;
        total_glv_hits.fetch_add(1, std::memory_order_relaxed);
        total_collisions.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // Check beta^2 rotation
    if (lookup_entry(fp_beta2, dp_type, existing)) {
        info.ex_dist_lo  = existing.dist_lo;
        info.ex_dist_hi  = existing.dist_hi;
        info.ex_is_wild  = existing.is_wild;
        info.ex_gpu_id   = existing.gpu_id;
        info.in_dist_lo  = dp.dist_lo;
        info.in_dist_hi  = dp.dist_hi;
        info.in_is_wild  = dp.is_wild;
        info.in_gpu_id   = dp.gpu_id;
        info.in_affine_x = dp.affine_x;
        total_glv_hits.fetch_add(1, std::memory_order_relaxed);
        total_collisions.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // 5. Insert under original fingerprint (may also find collision)
    return insert_entry(fp_orig, dp, info);
}

// ============================================================================
// Lookup only (no insert)
// ============================================================================
bool ServerHashTable::lookup_only(uint64_t fingerprint, int is_wild_type,
                                   ServerDPEntry& out) const {
    return lookup_entry(fingerprint, is_wild_type, out);
}

// ============================================================================
// Checkpoint save — binary dump of all occupied entries
// ============================================================================
bool ServerHashTable::save_checkpoint(const std::string& filepath) const {
    std::string tmp_path = filepath + ".tmp";
    std::ofstream out(tmp_path, std::ios::binary);
    if (!out) {
        fprintf(stderr, "[SERVER_HT] Cannot open %s for writing\n", tmp_path.c_str());
        return false;
    }

    // Header: magic + capacity + count
    char magic[4] = {'S', 'H', 'T', '1'};
    out.write(magic, 4);
    uint64_t cap = capacity_;
    uint64_t cnt = count_.load();
    out.write((const char*)&cap, sizeof(cap));
    out.write((const char*)&cnt, sizeof(cnt));

    // Write all occupied entries
    uint64_t written = 0;
    for (size_t i = 0; i < capacity_; i++) {
        if (entries_[i].occupied) {
            out.write((const char*)&entries_[i], sizeof(ServerDPEntry));
            written++;
        }
    }

    out.close();

    // Atomic rename
    if (rename(tmp_path.c_str(), filepath.c_str()) != 0) {
        perror("[SERVER_HT] rename");
        return false;
    }

    fprintf(stderr, "[SERVER_HT] Checkpoint saved: %lu entries to %s\n",
            (unsigned long)written, filepath.c_str());
    return true;
}

// ============================================================================
// Checkpoint load
// ============================================================================
bool ServerHashTable::load_checkpoint(const std::string& filepath) {
    std::ifstream in(filepath, std::ios::binary);
    if (!in) return false;

    char magic[4];
    in.read(magic, 4);
    if (memcmp(magic, "SHT1", 4) != 0) {
        fprintf(stderr, "[SERVER_HT] Invalid checkpoint magic\n");
        return false;
    }

    uint64_t cap, cnt;
    in.read((char*)&cap, sizeof(cap));
    in.read((char*)&cnt, sizeof(cnt));

    if (cap != capacity_) {
        fprintf(stderr, "[SERVER_HT] Checkpoint capacity mismatch: file=%lu current=%lu\n",
                (unsigned long)cap, (unsigned long)capacity_);
        return false;
    }

    clear();

    // Read entries and re-insert
    for (uint64_t i = 0; i < cnt; i++) {
        ServerDPEntry entry;
        in.read((char*)&entry, sizeof(entry));
        if (!in) break;

        // Direct insert without GLV (already resolved)
        uint64_t h = entry.fingerprint * 0x9E3779B97F4A7C15ULL;
        size_t idx = (size_t)(h % capacity_);
        for (size_t probe = 0; probe < 8192; probe++) {
            if (!entries_[idx].occupied) {
                entries_[idx] = entry;
                entries_[idx].occupied = true;
                count_.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            idx = (idx + 1) % capacity_;
        }
    }

    fprintf(stderr, "[SERVER_HT] Checkpoint loaded: %zu entries from %s\n",
            count_.load(), filepath.c_str());
    return true;
}
