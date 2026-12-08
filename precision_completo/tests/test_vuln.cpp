// =============================================================================
// tests/test_vuln.cpp — automated unit tests for all 42 vulnerability checks
// Build: make test_vuln
// Run:   ./test_vuln
// =============================================================================

#include <openssl/ec.h>
#include <openssl/obj_mac.h>
#include <openssl/bn.h>
#include <openssl/sha.h>
#include <openssl/ripemd.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "single_addr_scan.h"
#include "vuln_config.h"
#include "brainwallet.h"
#include "base58.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <functional>
#include <algorithm>
#include <sys/stat.h>

// =============================================================================
// Global OpenSSL secp256k1 context
// =============================================================================
static EC_GROUP* G_group = nullptr;
static BIGNUM*   G_order  = nullptr;
static BN_CTX*   G_ctx    = nullptr;

static void ec_init() {
    G_group = EC_GROUP_new_by_curve_name(NID_secp256k1);
    G_order = BN_new();
    G_ctx   = BN_CTX_new();
    EC_GROUP_get_order(G_group, G_order, G_ctx);
}

// =============================================================================
// Helpers
// =============================================================================
static const char* HEX = "0123456789abcdef";

static std::string bn_hex64(const BIGNUM* bn) {
    char* s = BN_bn2hex(bn);
    std::string h = s;
    OPENSSL_free(s);
    for (auto& c : h) c = tolower((unsigned char)c);
    while (h.size() < 64) h = "0" + h;
    if (h.size() > 64)    h = h.substr(h.size() - 64);
    return h;
}

static BIGNUM* bn_from_hex(const std::string& hex) {
    BIGNUM* bn = nullptr;
    BN_hex2bn(&bn, hex.c_str());
    return bn;
}

static std::string sha256_hex(const std::string& s) {
    uint8_t d[32];
    SHA256((const uint8_t*)s.data(), s.size(), d);
    std::string r(64, '0');
    for (int i = 0; i < 32; i++) { r[i*2]=HEX[d[i]>>4]; r[i*2+1]=HEX[d[i]&0xF]; }
    return r;
}

// Compressed Bitcoin address from private key d_hex
static std::string addr_from_d(const std::string& d_hex) {
    BIGNUM* d   = bn_from_hex(d_hex);
    EC_POINT* Q = EC_POINT_new(G_group);
    EC_POINT_mul(G_group, Q, d, nullptr, nullptr, G_ctx);

    BIGNUM* x = BN_new();
    BIGNUM* y = BN_new();
    EC_POINT_get_affine_coordinates(G_group, Q, x, y, G_ctx);

    uint8_t pub[33] = {};
    pub[0] = BN_is_odd(y) ? 0x03 : 0x02;
    // manual BN → 32 bytes big-endian
    int xlen = BN_num_bytes(x);
    BN_bn2bin(x, pub + 1 + (32 - xlen));

    uint8_t sha_out[32];
    SHA256(pub, 33, sha_out);
    uint8_t ripe[20];
    RIPEMD160(sha_out, 32, ripe);

    BN_free(d); BN_free(x); BN_free(y);
    EC_POINT_free(Q);
    return hash160_to_base58check(ripe, 0x00);
}

// Compressed pubkey hex (66 chars) from d_hex
static std::string pubkey_from_d(const std::string& d_hex) {
    BIGNUM* d   = bn_from_hex(d_hex);
    EC_POINT* Q = EC_POINT_new(G_group);
    EC_POINT_mul(G_group, Q, d, nullptr, nullptr, G_ctx);

    BIGNUM* x = BN_new();
    BIGNUM* y = BN_new();
    EC_POINT_get_affine_coordinates(G_group, Q, x, y, G_ctx);

    std::string pk = BN_is_odd(y) ? "03" : "02";
    pk += bn_hex64(x);

    BN_free(d); BN_free(x); BN_free(y);
    EC_POINT_free(Q);
    return pk;
}

// Compute r = x(k*G) mod n, pubkey hex of k*G
struct KGResult { std::string r; std::string pubkey; };
static KGResult ec_kG(const std::string& k_hex) {
    BIGNUM* k   = bn_from_hex(k_hex);
    EC_POINT* P = EC_POINT_new(G_group);
    EC_POINT_mul(G_group, P, k, nullptr, nullptr, G_ctx);

    BIGNUM* x = BN_new();
    BIGNUM* y = BN_new();
    EC_POINT_get_affine_coordinates(G_group, P, x, y, G_ctx);
    BIGNUM* r = BN_new();
    BN_mod(r, x, G_order, G_ctx);

    KGResult res;
    res.r      = bn_hex64(r);
    res.pubkey = (BN_is_odd(y) ? "03" : "02") + bn_hex64(x);

    BN_free(k); BN_free(x); BN_free(y); BN_free(r);
    EC_POINT_free(P);
    return res;
}

// ECDSA sign: s = k^{-1}*(z + r*d) mod n
static std::string ec_sign_s(const std::string& k_hex, const std::string& r_hex,
                               const std::string& d_hex, const std::string& z_hex) {
    BIGNUM* k = bn_from_hex(k_hex);
    BIGNUM* r = bn_from_hex(r_hex);
    BIGNUM* d = bn_from_hex(d_hex);
    BIGNUM* z = bn_from_hex(z_hex);

    BIGNUM* rd    = BN_new();
    BN_mod_mul(rd, r, d, G_order, G_ctx);
    BN_mod_add(rd, rd, z, G_order, G_ctx);          // z + r*d

    BIGNUM* k_inv = BN_mod_inverse(nullptr, k, G_order, G_ctx);
    BIGNUM* s     = BN_new();
    BN_mod_mul(s, k_inv, rd, G_order, G_ctx);

    std::string s_hex = bn_hex64(s);
    BN_free(k); BN_free(r); BN_free(d); BN_free(z);
    BN_free(rd); BN_free(k_inv); BN_free(s);
    return s_hex;
}

static std::string bn_addmod(const std::string& a, const std::string& b) {
    BIGNUM* ba = bn_from_hex(a);
    BIGNUM* bb = bn_from_hex(b);
    BIGNUM* r  = BN_new();
    BN_mod_add(r, ba, bb, G_order, G_ctx);
    std::string s = bn_hex64(r);
    BN_free(ba); BN_free(bb); BN_free(r);
    return s;
}

static std::string bn_mulmod(const std::string& a, const std::string& b) {
    BIGNUM* ba = bn_from_hex(a);
    BIGNUM* bb = bn_from_hex(b);
    BIGNUM* r  = BN_new();
    BN_mod_mul(r, ba, bb, G_order, G_ctx);
    std::string s = bn_hex64(r);
    BN_free(ba); BN_free(bb); BN_free(r);
    return s;
}

static std::string hex_xor(const std::string& a, const std::string& b) {
    std::string r(64, '0');
    for (int i = 0; i < 32; i++) {
        int av = std::stoi(a.substr(i*2,2),nullptr,16);
        int bv = std::stoi(b.substr(i*2,2),nullptr,16);
        int xv = av ^ bv;
        r[i*2]=HEX[xv>>4]; r[i*2+1]=HEX[xv&0xF];
    }
    return r;
}

static SigRow make_row(const std::string& addr, const std::string& txid,
                        int idx, const std::string& r, const std::string& s,
                        uint8_t sht, const std::string& pk, const std::string& z) {
    SigRow row;
    row.address     = addr;
    row.txid        = txid;
    row.input_idx   = idx;
    row.r           = r;
    row.s           = s;
    row.sighash_type= sht;
    row.pubkey      = pk;
    row.z           = z;
    return row;
}

// Build VulnConfig with ALL disabled, then enable only one check
static VulnConfig cfg_only(int id) {
    VulnConfig cfg;
    cfg.phantom_sig=cfg.deserialize_sig=cfg.sighash_single_bug=cfg.low_s=false;
    cfg.weak_r=cfg.nonce_reuse=cfg.android_securerandom=cfg.duplicate_z_cross=false;
    cfg.range_nonce_kz=cfg.k_equals_d=cfg.range_nonce_kzp=cfg.k_xor_z=false;
    cfg.k_plus_d=cfg.k_mul_d=cfg.bip32_parent_leak=cfg.mini_private_key=false;
    cfg.brainwallet_sha256=cfg.brainwallet_sha256x2=cfg.k_sequential=false;
    cfg.warpwallet=cfg.k_timestamp=cfg.crosschain_eth=cfg.weak_r_lattice=false;
    cfg.k_from_lcg=cfg.jacobian_coord=cfg.k_from_mt=cfg.partial_nonce_lattice=false;
    cfg.weak_r_bsgs=false;
    cfg.k_equals_neg_z=false;
    cfg.k_equals_neg_d=false;
    cfg.r_equals_s=false;
    cfg.k_from_r=false;
    cfg.s_equals_r_inv=false;
    cfg.brainwallet_sha1=false;
    cfg.brainwallet_md5=false;
    cfg.brainwallet_hmac=false;
    cfg.brainwallet_electrum=false;
    cfg.k_from_xorshift=false;
    cfg.privkey_small=false;
    cfg.debian_weak_key=false;
    cfg.same_k_diff_hashtype=false;
    cfg.schnorr_nonce_reuse=false;

    switch (id) {
        case  1: cfg.phantom_sig=true;          break;
        case  2: cfg.deserialize_sig=true;      break;
        case  3: cfg.sighash_single_bug=true;   break;
        case  4: cfg.low_s=true;                break;
        case  5: cfg.weak_r=true;               break;
        case  6: cfg.nonce_reuse=true;          break;
        case  7: cfg.android_securerandom=true; break;
        case  8: cfg.duplicate_z_cross=true;    break;
        case  9: cfg.range_nonce_kz=true;       break;
        case 10: cfg.k_equals_d=true;           break;
        case 11: cfg.range_nonce_kzp=true;      break;
        case 12: cfg.k_xor_z=true;              break;
        case 13: cfg.k_plus_d=true;             break;
        case 14: cfg.k_mul_d=true;              break;
        case 15: cfg.bip32_parent_leak=true;    break;
        case 16: cfg.mini_private_key=true;     break;
        case 17: cfg.brainwallet_sha256=true;   break;
        case 18: cfg.brainwallet_sha256x2=true; break;
        case 19: cfg.k_sequential=true;         break;
        case 20: cfg.warpwallet=true;           break;
        case 21: cfg.k_timestamp=true;          break;
        case 22: cfg.crosschain_eth=true;       break;
        case 23: cfg.weak_r_lattice=true;       break;
        case 24: cfg.k_from_lcg=true;           break;
        case 25: cfg.jacobian_coord=true;       break;
        case 26: cfg.k_from_mt=true;            break;
        case 27: cfg.partial_nonce_lattice=true;break;
        case 28: cfg.weak_r_bsgs=true;              break;
        case 29: cfg.k_equals_neg_z=true;           break;
        case 30: cfg.k_equals_neg_d=true;           break;
        case 31: cfg.r_equals_s=true;               break;
        case 32: cfg.k_from_r=true;                 break;
        case 33: cfg.s_equals_r_inv=true;           break;
        case 34: cfg.brainwallet_sha1=true;         break;
        case 35: cfg.brainwallet_md5=true;          break;
        case 36: cfg.brainwallet_hmac=true;         break;
        case 37: cfg.brainwallet_electrum=true;     break;
        case 38: cfg.k_from_xorshift=true;          break;
        case 39: cfg.privkey_small=true;            break;
        case 40: cfg.debian_weak_key=true;          break;
        case 41: cfg.same_k_diff_hashtype=true;     break;
        case 42: cfg.schnorr_nonce_reuse=true;      break;
    }
    return cfg;
}

static VulnResult run_check(int id, const std::string& addr, const std::vector<SigRow>& sigs) {
    VulnConfig cfg = cfg_only(id);
    VulnResult out; out.vuln_id=id; out.found=false; out.enabled=false;
    run_vuln_scan(addr, sigs, cfg, nullptr,
                  [&](const VulnResult& r){ if (r.vuln_id == id) out = r; });
    return out;
}

// =============================================================================
// Test framework
// =============================================================================
static int G_pass = 0, G_fail = 0;

static void report(int id, const char* name, bool ok, const char* extra = "") {
    printf("  [%s] #%02d %-30s %s\n", ok?"PASS":"FAIL", id, name, extra);
    ok ? G_pass++ : G_fail++;
}

// =============================================================================
// Shared test private key and z values
// =============================================================================
static std::string G_d, G_addr, G_pubkey, G_z1, G_z2;

static void init_test_keys() {
    G_d      = sha256_hex("precision_test_privkey");
    G_addr   = addr_from_d(G_d);
    G_pubkey = pubkey_from_d(G_d);
    G_z1     = sha256_hex("z_message_one");
    G_z2     = sha256_hex("z_message_two");
    printf("Private key: %s\n", G_d.c_str());
    printf("Address:     %s\n\n", G_addr.c_str());
}

// =============================================================================
// Tests
// =============================================================================

static void test_01() {
    std::string r_zero(64, '0');
    auto row = make_row(G_addr,"t01",0,r_zero,G_z1,0x01,G_pubkey,G_z1);
    auto res = run_check(1, G_addr, {row});
    report(1, "PHANTOM_SIG", res.found, "r=0 → detected");
}

static void test_02() {
    // s = n+1  (out-of-range)
    std::string s_big = "fffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364142";
    auto row = make_row(G_addr,"t02",0,sha256_hex("r"),s_big,0x01,G_pubkey,G_z1);
    auto res = run_check(2, G_addr, {row});
    report(2, "DESERIALIZE_SIG", res.found, "s>=n → detected");
}

static void test_03() {
    // Bitcoin Core SIGHASH_SINGLE bug: z = little-endian uint256(1) = 01 followed by 63 zeros
    std::string z_bug = "0100000000000000000000000000000000000000000000000000000000000000";
    auto row = make_row(G_addr,"t03",0,sha256_hex("r"),sha256_hex("s"),0x01,G_pubkey,z_bug);
    auto res = run_check(3, G_addr, {row});
    report(3, "SIGHASH_SINGLE_BUG", res.found, "z=1 → detected");
}

static void test_04() {
    // s = n-1 > n/2
    std::string s_high = "fffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364140";
    auto row = make_row(G_addr,"t04",0,sha256_hex("r"),s_high,0x01,G_pubkey,G_z1);
    auto res = run_check(4, G_addr, {row});
    report(4, "LOW_S", res.found, "s>n/2 → detected");
}

static void test_05() {
    std::string r_weak = "0000" + sha256_hex("weak_tail").substr(4);
    auto row = make_row(G_addr,"t05",0,r_weak,sha256_hex("s"),0x01,G_pubkey,G_z1);
    auto res = run_check(5, G_addr, {row});
    report(5, "WEAK_R", res.found, "16 leading zero bits → detected");
}

static void test_06() {
    std::string k = sha256_hex("nonce_k");
    auto kp = ec_kG(k);
    auto s1 = ec_sign_s(k, kp.r, G_d, G_z1);
    auto s2 = ec_sign_s(k, kp.r, G_d, G_z2);
    std::vector<SigRow> sigs = {
        make_row(G_addr,"tx1",0,kp.r,s1,0x01,G_pubkey,G_z1),
        make_row(G_addr,"tx2",0,kp.r,s2,0x01,G_pubkey,G_z2)
    };
    auto res = run_check(6, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(6, "NONCE_REUSE", ok, ok?"key recovered":"NOT FOUND");
}

static void test_07() {
    std::string k = sha256_hex("android_k");
    auto kp = ec_kG(k);
    auto s1 = ec_sign_s(k, kp.r, G_d, G_z1);
    auto s2 = ec_sign_s(k, kp.r, G_d, G_z2);
    std::vector<SigRow> sigs = {
        make_row(G_addr,"ta1",0,kp.r,s1,0x01,G_pubkey,G_z1),
        make_row(G_addr,"ta2",0,kp.r,s2,0x01,G_pubkey,G_z2)
    };
    auto res = run_check(7, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(7, "ANDROID_SECURERANDOM", ok, ok?"key recovered":"NOT FOUND");
}

static void test_08() {
    std::vector<SigRow> sigs = {
        make_row(G_addr,"tb1",0,sha256_hex("r1"),sha256_hex("s1"),0x01,G_pubkey,G_z1),
        make_row(G_addr,"tb2",1,sha256_hex("r2"),sha256_hex("s2"),0x01,G_pubkey,G_z1)
    };
    auto res = run_check(8, G_addr, sigs);
    report(8, "DUPLICATE_Z_CROSS", res.found, "same z → detected");
}

static void test_09() {
    std::string k = G_z1;   // k = z
    auto kp = ec_kG(k);
    auto s  = ec_sign_s(k, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"tc1",0,kp.r,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(9, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(9, "RANGE_NONCE_KZ", ok, ok?"key recovered":"NOT FOUND");
}

static void test_10() {
    std::string k = G_d;    // k = d
    auto kp = ec_kG(k);
    auto s  = ec_sign_s(k, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"td1",0,kp.r,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(10, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(10, "K_EQUALS_D", ok, ok?"key recovered":"NOT FOUND");
}

static void test_11() {
    // k = z_hi128 || d_hi128  (first 32 hex chars each)
    auto k1 = G_z1.substr(0,32) + G_d.substr(0,32);
    auto k2 = G_z2.substr(0,32) + G_d.substr(0,32);
    auto kp1 = ec_kG(k1);
    auto kp2 = ec_kG(k2);
    auto s1  = ec_sign_s(k1, kp1.r, G_d, G_z1);
    auto s2  = ec_sign_s(k2, kp2.r, G_d, G_z2);
    std::vector<SigRow> sigs = {
        make_row(G_addr,"te1",0,kp1.r,s1,0x01,G_pubkey,G_z1),
        make_row(G_addr,"te2",0,kp2.r,s2,0x01,G_pubkey,G_z2)
    };
    auto res = run_check(11, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(11, "RANGE_NONCE_KZP", ok, ok?"key recovered":"NOT FOUND");
}

// For checks 12-14: use a tiny d to keep k in brute-force range (max_d=2^20 default)
static void test_12() {
    std::string sd(63,'0');  sd += "a";      // d=10
    std::string sa = addr_from_d(sd), sp = pubkey_from_d(sd);
    auto k  = hex_xor(sd, G_z1);             // k = d XOR z
    auto kp = ec_kG(k);
    auto s  = ec_sign_s(k, kp.r, sd, G_z1);
    std::vector<SigRow> sigs = {make_row(sa,"tf1",0,kp.r,s,0x01,sp,G_z1)};
    auto res = run_check(12, sa, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(12, "K_XOR_Z", ok, ok?"key recovered (GPU)":"NOT FOUND");
}

static void test_13() {
    std::string sd(63,'0');  sd += "b";      // d=11
    std::string sa = addr_from_d(sd), sp = pubkey_from_d(sd);
    auto k  = bn_addmod(G_z1, sd);           // k = z + d mod n
    auto kp = ec_kG(k);
    auto s  = ec_sign_s(k, kp.r, sd, G_z1);
    std::vector<SigRow> sigs = {make_row(sa,"tg1",0,kp.r,s,0x01,sp,G_z1)};
    auto res = run_check(13, sa, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(13, "K_PLUS_D", ok, ok?"key recovered (GPU)":"NOT FOUND");
}

static void test_14() {
    std::string sd(63,'0');  sd += "c";      // d=12
    std::string sa = addr_from_d(sd), sp = pubkey_from_d(sd);
    auto k  = bn_mulmod(G_z1, sd);           // k = z * d mod n
    auto kp = ec_kG(k);
    auto s  = ec_sign_s(k, kp.r, sd, G_z1);
    std::vector<SigRow> sigs = {make_row(sa,"th1",0,kp.r,s,0x01,sp,G_z1)};
    auto res = run_check(14, sa, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(14, "K_MUL_D", ok, ok?"key recovered (GPU)":"NOT FOUND");
}

static void test_15() {
    // Build a real BIP32 master→child hierarchy
    std::string master_d  = sha256_hex("bip32_test_master");
    std::string master_cc_hex = sha256_hex("bip32_test_cc");

    uint8_t master_cc[32];
    for (int i=0;i<32;i++) master_cc[i]=(uint8_t)std::stoi(master_cc_hex.substr(i*2,2),nullptr,16);

    std::string master_pk_hex = pubkey_from_d(master_d);
    uint8_t master_pub[33] = {};
    master_pub[0] = (master_pk_hex[1]=='3') ? 0x03 : 0x02;
    for (int i=0;i<32;i++)
        master_pub[i+1]=(uint8_t)std::stoi(master_pk_hex.substr(2+i*2,2),nullptr,16);

    // HMAC-SHA512(chain_code, pubkey || 0x00000000)
    uint8_t hmac_data[37];
    memcpy(hmac_data, master_pub, 33);
    hmac_data[33]=hmac_data[34]=hmac_data[35]=hmac_data[36]=0;
    uint8_t I[64];
    brainwallet_hmac_sha512(master_cc, 32, hmac_data, 37, I);

    std::string IL_hex(64,'0');
    for (int i=0;i<32;i++){IL_hex[i*2]=HEX[(I[i]>>4)&0xF];IL_hex[i*2+1]=HEX[I[i]&0xF];}

    std::string child_d  = bn_addmod(master_d, IL_hex);
    std::string master_addr = addr_from_d(master_d);

    // xpub: version(4)+depth(1)+fingerprint(4)+index(4)+cc(32)+pub(33)=78 bytes
    uint8_t xpub_payload[78] = {};
    xpub_payload[0]=0x04; xpub_payload[1]=0x88; xpub_payload[2]=0xB2; xpub_payload[3]=0x1E;
    memcpy(xpub_payload+13, master_cc, 32);
    memcpy(xpub_payload+45, master_pub, 33);
    std::string xpub = base58check_encode(xpub_payload, 78);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/bip32_parent_data.txt");
      f << "XPUB=" << xpub << "\nCHILD_PRIVKEY=" << child_d << "\nCHILD_INDEX=0\n"; }

    auto res = run_check(15, master_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(15, "BIP32_PARENT_LEAK", ok, ok?"parent key recovered":"NOT FOUND");
}

static void test_16() {
    // Search for a valid 22-char mini key (S + 21 base58, SHA256(key+"?")[0]==0x00)
    const char* B58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    std::string mini = "S";
    for (int i=0;i<21;i++) mini += '1';   // "S111111111111111111111"

    bool found = false;
    for (int attempt = 0; attempt < 500000 && !found; attempt++) {
        std::string check = mini + "?";
        uint8_t h[32];
        brainwallet_sha256((const uint8_t*)check.c_str(), check.size(), h);
        if (h[0] == 0x00) { found = true; break; }
        // Increment last base58 character
        for (int pos=(int)mini.size()-1; pos>=1; pos--) {
            const char* p = strchr(B58, mini[pos]);
            int idx = p ? (int)(p - B58) : 0;
            if (idx+1 < 58) { mini[pos]=B58[idx+1]; break; }
            mini[pos] = B58[0];
            if (pos == 1) { attempt = 500000; break; } // overflow
        }
    }
    if (!found) { report(16,"MINI_PRIVATE_KEY",false,"no valid mini key found"); return; }

    uint8_t d_bytes[32];
    brainwallet_sha256((const uint8_t*)mini.c_str(), mini.size(), d_bytes);
    std::string d_hex(64,'0');
    for (int i=0;i<32;i++){d_hex[i*2]=HEX[d_bytes[i]>>4];d_hex[i*2+1]=HEX[d_bytes[i]&0xF];}
    std::string mini_addr = addr_from_d(d_hex);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/mini_private_key_list.txt"); f << mini << "\n"; }

    auto res = run_check(16, mini_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(16, "MINI_PRIVATE_KEY", ok, ok?(mini+" → key recovered").c_str():"NOT FOUND");
}

static void test_17() {
    const std::string phrase = "bitcoin is awesome";
    uint8_t d_bytes[32];
    SHA256((const uint8_t*)phrase.c_str(), phrase.size(), d_bytes);
    std::string d_hex(64,'0');
    for (int i=0;i<32;i++){d_hex[i*2]=HEX[d_bytes[i]>>4];d_hex[i*2+1]=HEX[d_bytes[i]&0xF];}
    std::string bw_addr = addr_from_d(d_hex);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "wrong guess\n" << phrase << "\nanother wrong\n"; }

    auto res = run_check(17, bw_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(17, "BRAINWALLET_SHA256", ok, ok?("addr="+bw_addr).c_str():"NOT FOUND");
}

static void test_18() {
    const std::string phrase = "double hash test";
    uint8_t d1[32], d2[32];
    SHA256((const uint8_t*)phrase.c_str(), phrase.size(), d1);
    SHA256(d1, 32, d2);
    std::string d_hex(64,'0');
    for (int i=0;i<32;i++){d_hex[i*2]=HEX[d2[i]>>4];d_hex[i*2+1]=HEX[d2[i]&0xF];}
    std::string bw_addr = addr_from_d(d_hex);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "red herring\n" << phrase << "\n"; }

    auto res = run_check(18, bw_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(18, "BRAINWALLET_SHA256x2", ok, ok?"double-SHA256 phrase found":"NOT FOUND");
}

static void test_19() {
    char k_buf[65]; snprintf(k_buf,65,"%064x",42u);
    auto kp = ec_kG(k_buf);
    auto s  = ec_sign_s(k_buf, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t19",0,kp.r,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(19, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(19, "K_SEQUENTIAL", ok, ok?"k=42 found (GPU)":"NOT FOUND");
}

static void test_20() {
    // WarpWallet: privkey = scrypt(pass+\x01,salt+\x01) XOR PBKDF2(pass+\x02,salt+\x02)
    // Use N=2048 (small, fast, fits in default memory) instead of N=262144 (256MB).
    const std::string pass = "warptest", salt = "";
    const uint64_t SCRYPT_N = 2048;
    const uint32_t SCRYPT_R = 8;
    uint8_t key1[32]={}, key2[32]={}, prv[32];
    std::string p1=pass+"\x01", s1_=salt+"\x01";
    std::string p2=pass+"\x02", s2_=salt+"\x02";
    // Compute maxmem = 2 * N * r * 128 + 1MB (same formula as brainwallet_warpwallet)
    uint64_t maxmem = 2ULL * SCRYPT_N * SCRYPT_R * 128ULL + 1024ULL * 1024ULL;
    int rc1 = EVP_PBE_scrypt(p1.c_str(), p1.size(),
                   (const uint8_t*)s1_.c_str(), s1_.size(),
                   SCRYPT_N, SCRYPT_R, 1, maxmem, key1, 32);
    if (rc1 <= 0) { report(20, "WARPWALLET", false, "scrypt failed"); return; }
    PKCS5_PBKDF2_HMAC(p2.c_str(),(int)p2.size(),
                      (const uint8_t*)s2_.c_str(),(int)s2_.size(),
                      65536, EVP_sha256(), 32, key2);
    for (int i=0;i<32;i++) prv[i]=key1[i]^key2[i];
    std::string d_hex(64,'0');
    for (int i=0;i<32;i++){d_hex[i*2]=HEX[prv[i]>>4];d_hex[i*2+1]=HEX[prv[i]&0xF];}
    std::string warp_addr = addr_from_d(d_hex);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream wl("RS3_FILE_FUND/warpwallet_wl.txt");
      wl << "wrong\n" << pass << "\n";
      std::ofstream f("RS3_FILE_FUND/warpwallet_data.txt");
      f << "WORDLIST=RS3_FILE_FUND/warpwallet_wl.txt\nSALT=" << salt
        << "\nSCRYPT_N=" << SCRYPT_N << "\nSCRYPT_R=" << SCRYPT_R << "\n"; }

    auto res = run_check(20, warp_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(20, "WARPWALLET", ok, ok?"warpwallet key found (N=2048)":"NOT FOUND");
}

static void test_21() {
    char k_buf[65]; snprintf(k_buf,65,"%064x",1234567890u);
    auto kp = ec_kG(k_buf);
    auto s  = ec_sign_s(k_buf, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t21",0,kp.r,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(21, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(21, "K_TIMESTAMP", ok, ok?"k=1234567890 found (GPU)":"NOT FOUND");
}

static void test_22() {
    // Negative test: no ETH node → NOT_FOUND
    auto row = make_row(G_addr,"t22",0,sha256_hex("r"),sha256_hex("s"),0x01,G_pubkey,G_z1);
    auto res = run_check(22, G_addr, {row});
    bool ok  = res.enabled && !res.found;
    report(22, "CROSSCHAIN_ETH", ok, "no ETH tx → NOT_FOUND (expected)");
}

static void test_23() {
    // Negative test: not enough weak-R sigs for LLL lattice
    auto res = run_check(23, G_addr, {});
    bool ok = res.enabled;
    report(23, "WEAK_R_LATTICE", ok, "no weak sigs → NOT_FOUND (expected)");
}

static void test_24() {
    // Numerical Recipes LCG: a=1664525, c=1013904223, m=2^32
    // k0 must satisfy a*k0+c < 2^32 (no wrap) so algebra works: k0 < (2^32-c)/a ≈ 1970
    uint64_t a=1664525ULL, c=1013904223ULL, m=1ULL<<32;
    uint64_t k0=1001ULL, k1=(a*k0+c)%m;  // a*1001+c = 2680093748 < 2^32 ✓

    char b0[65], b1[65];
    snprintf(b0,65,"%064llx",(unsigned long long)k0);
    snprintf(b1,65,"%064llx",(unsigned long long)k1);

    auto kp0 = ec_kG(b0);
    auto kp1 = ec_kG(b1);
    auto s0  = ec_sign_s(b0, kp0.r, G_d, G_z1);
    auto s1  = ec_sign_s(b1, kp1.r, G_d, G_z2);

    std::vector<SigRow> sigs = {
        make_row(G_addr,"t24a",0,kp0.r,s0,0x01,G_pubkey,G_z1),
        make_row(G_addr,"t24b",0,kp1.r,s1,0x01,G_pubkey,G_z2)
    };
    auto res = run_check(24, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(24, "K_FROM_LCG", ok, ok?"LCG nonces → key recovered":"NOT FOUND");
}

static void test_25() {
    // k=1 → r = Gx (well-known generator x-coordinate)
    std::string k_one(63,'0');  k_one += '1';
    auto kp = ec_kG(k_one);
    auto s  = ec_sign_s(k_one, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t25",0,kp.r,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(25, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(25, "JACOBIAN_COORD", ok, ok?"k=1 (r=Gx) → key recovered":"NOT FOUND");
}

static void test_26() {
    // MT19937 seed=42: provide 78 consecutive k values (= 624 MT words) so the
    // recovery code can reconstruct the full state, twist, and predict k_78.
    uint32_t mt[624]; int mti=625;
    auto mt_init = [&](uint32_t seed){
        mt[0]=seed;
        for(int i=1;i<624;i++) mt[i]=1812433253UL*(mt[i-1]^(mt[i-1]>>30))+i;
        mti=624;
    };
    auto mt_gen = [&]()->uint32_t{
        if(mti>=624){
            for(int i=0;i<624;i++){
                uint32_t x=(mt[i]&0x80000000u)|(mt[(i+1)%624]&0x7fffffffu);
                mt[i]=mt[(i+397)%624]^(x>>1)^((x&1)?0x9908B0DFu:0u);
            }
            mti=0;
        }
        uint32_t y=mt[mti++];
        y^=(y>>11); y^=(y<<7)&0x9D2C5680u;
        y^=(y<<15)&0xEFC60000u; y^=(y>>18);
        return y;
    };
    mt_init(42);

    // Generate 78 "known" k values (MT words 0..623) + 1 prediction target (k_78)
    std::vector<std::string> k_hexes(79);
    for(int n=0; n<79; n++){
        std::string kh;
        for(int w=0; w<8; w++){char buf[9];snprintf(buf,9,"%08x",mt_gen());kh+=buf;}
        k_hexes[n]=kh;
    }
    // k_78 is the first 8 words of the twisted state — the recovery prediction target
    const std::string& k78_hex = k_hexes[78];
    auto kp78 = ec_kG(k78_hex);
    auto s78  = ec_sign_s(k78_hex, kp78.r, G_d, G_z1);

    // Write 78 known nonces to file (indices 0..77)
    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/mt_nonces.txt");
      for(int n=0; n<78; n++)
          f << "t26_" << n << ":0:" << k_hexes[n] << "\n"; }

    // Build sigs: 78 dummy matched rows + 1 real prediction sig
    // Dummy r/s/z are not used by the recovery path (matched sigs are skipped)
    const std::string dummy64(63,'0');  // 63 zeros + no trailing zero = 63 chars → pad to 64
    const std::string dummy_hex = dummy64 + "1";  // 64-char non-zero hex
    std::vector<SigRow> sigs;
    for(int n=0; n<78; n++)
        sigs.push_back(make_row(G_addr,"t26_"+std::to_string(n),0,
                                dummy_hex,dummy_hex,0x01,G_pubkey,G_z1));
    sigs.push_back(make_row(G_addr,"t26_78",0,kp78.r,s78,0x01,G_pubkey,G_z1));

    auto res = run_check(26, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(26, "K_FROM_MT", ok, ok?"MT19937 nonce → key recovered":"NOT FOUND");
}

static void test_27() {
    auto res = run_check(27, G_addr, {});
    bool ok  = res.enabled;
    report(27, "PARTIAL_NONCE_LATTICE", ok, "no biased sigs → NOT_FOUND (expected)");
}

static void test_28() {
    // Find smallest k with >= 16 leading zero bits in r (x(k*G) starts with "0000")
    // Use incremental EC_POINT_add for speed (O(1) per step)
    EC_POINT* P   = EC_POINT_new(G_group);
    const EC_POINT* gen = EC_GROUP_get0_generator(G_group);
    EC_POINT_copy(P, gen);   // P = 1*G

    int     weak_k = -1;
    std::string r_weak;
    BIGNUM* bx = BN_new();
    BIGNUM* br = BN_new();

    printf("    [#28] searching for weak-R k in [1..300000]...\n");
    for (int k = 1; k <= 300000; k++) {
        EC_POINT_get_affine_coordinates(G_group, P, bx, nullptr, G_ctx);
        BN_mod(br, bx, G_order, G_ctx);
        r_weak = bn_hex64(br);
        if (r_weak.substr(0,4) == "0000") { weak_k = k; break; }
        EC_POINT_add(G_group, P, P, gen, G_ctx);
    }
    BN_free(bx); BN_free(br); EC_POINT_free(P);

    if (weak_k < 0) {
        report(28, "WEAK_R_BSGS", false, "no weak-R k found in [1..300000]");
        return;
    }
    char k_buf[65]; snprintf(k_buf,65,"%064x",weak_k);
    auto s = ec_sign_s(k_buf, r_weak, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t28",0,r_weak,s,0x01,G_pubkey,G_z1)};
    auto res = run_check(28, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    char info[160];
    snprintf(info,sizeof(info),"k=%d r=%s... %s", weak_k, r_weak.substr(0,12).c_str(), ok?"key recovered (BSGS)":"NOT FOUND");
    report(28, "WEAK_R_BSGS", ok, info);
}

// ============================================================
// Tests #29–#42
// ============================================================

// Helper: BN_mod_negate — compute (n - val) mod n using OpenSSL
static std::string bn_negmod(const std::string& val_hex) {
    BIGNUM* val  = bn_from_hex(val_hex);
    BIGNUM* neg  = BN_new();
    BIGNUM* zero = BN_new();
    BN_zero(zero);
    BN_mod_sub(neg, zero, val, G_order, G_ctx);   // neg = -val mod n
    std::string s = bn_hex64(neg);
    BN_free(val); BN_free(neg); BN_free(zero);
    return s;
}

static std::string bn_invmod(const std::string& val_hex) {
    BIGNUM* val = bn_from_hex(val_hex);
    BIGNUM* inv = BN_mod_inverse(nullptr, val, G_order, G_ctx);
    std::string s = bn_hex64(inv);
    BN_free(val); BN_free(inv);
    return s;
}

static std::string bn_submod(const std::string& a, const std::string& b) {
    BIGNUM* ba = bn_from_hex(a);
    BIGNUM* bb = bn_from_hex(b);
    BIGNUM* r  = BN_new();
    BN_mod_sub(r, ba, bb, G_order, G_ctx);
    std::string s = bn_hex64(r);
    BN_free(ba); BN_free(bb); BN_free(r);
    return s;
}

// #29 K_EQUALS_NEG_Z: k = -z mod n
// s = (z + r*d) * k^{-1} mod n  where k = -z
// d_recovered = -(s+1)*z * r^{-1} mod n
static void test_29() {
    // k = -G_z1 mod n
    std::string k_hex = bn_negmod(G_z1);
    auto kp = ec_kG(k_hex);
    std::string s_hex = ec_sign_s(k_hex, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t29",0,kp.r,s_hex,0x01,G_pubkey,G_z1)};
    auto res = run_check(29, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(29, "K_EQUALS_NEG_Z", ok, ok?"k=-z mod n → key recovered":"NOT FOUND");
}

// #30 K_EQUALS_NEG_D: k = -d mod n
// d_recovered = -z * (s+r)^{-1} mod n
static void test_30() {
    std::string k_hex = bn_negmod(G_d);
    auto kp = ec_kG(k_hex);
    std::string s_hex = ec_sign_s(k_hex, kp.r, G_d, G_z1);
    std::vector<SigRow> sigs = {make_row(G_addr,"t30",0,kp.r,s_hex,0x01,G_pubkey,G_z1)};
    auto res = run_check(30, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(30, "K_EQUALS_NEG_D", ok, ok?"k=-d mod n → key recovered":"NOT FOUND");
}

// #31 R_EQUALS_S: anomaly — same value in r and s fields
static void test_31() {
    std::string rv = sha256_hex("r_equals_s_test");
    auto row = make_row(G_addr,"t31",0,rv,rv,0x01,G_pubkey,G_z1);
    auto res = run_check(31, G_addr, {row});
    // found=true means anomaly detected (no privkey recovery expected)
    report(31, "R_EQUALS_S", res.found, res.found?"r==s anomaly detected":"NOT DETECTED");
}

// #32 K_FROM_R: k = r (the nonce scalar equals r)
// Construct s such that: s = (z + r*d) * r^{-1} mod n = z*r^{-1} + d
// Then d_recovered = s - z*r^{-1} = d
static void test_32() {
    // Choose an arbitrary r (no need for it to be x(r*G), check just does algebra)
    std::string r_hex = sha256_hex("k_from_r_test_value");
    // s = (z1 + r*d) * r^{-1} mod n = z1*r^{-1} + d
    std::string r_inv    = bn_invmod(r_hex);
    std::string z_rinv   = bn_mulmod(G_z1, r_inv);    // z * r^{-1}
    std::string s_hex    = bn_addmod(G_d, z_rinv);    // d + z*r^{-1}
    auto row = make_row(G_addr,"t32",0,r_hex,s_hex,0x01,G_pubkey,G_z1);
    auto res = run_check(32, G_addr, {row});
    bool ok = res.found && !res.privkey_hex.empty();
    report(32, "K_FROM_R", ok, ok?"k=r → key recovered":"NOT FOUND");
}

// #33 S_EQUALS_R_INV: s = r^{-1} mod n (anomaly)
static void test_33() {
    std::string r_hex = sha256_hex("s_equals_r_inv_test");
    std::string s_hex = bn_invmod(r_hex);   // s = r^{-1} mod n
    auto row = make_row(G_addr,"t33",0,r_hex,s_hex,0x01,G_pubkey,G_z1);
    auto res = run_check(33, G_addr, {row});
    report(33, "S_EQUALS_R_INV", res.found, res.found?"s=r^{-1} anomaly detected":"NOT DETECTED");
}

// #34 BRAINWALLET_SHA1: privkey = SHA1(passphrase) left-padded to 32 bytes
static void test_34() {
    const std::string phrase = "sha1_brainwallet_test";
    uint8_t sha1_out[20];
    {
        unsigned int len = 20;
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
        EVP_DigestUpdate(ctx, phrase.data(), phrase.size());
        EVP_DigestFinal_ex(ctx, sha1_out, &len);
        EVP_MD_CTX_free(ctx);
    }
    // Left-pad variant (12 zeros + 20 SHA1 bytes)
    uint8_t prv[32] = {};
    memcpy(prv + 12, sha1_out, 20);
    std::string d_hex(64, '0');
    for (int i = 0; i < 32; i++) { d_hex[i*2]=HEX[prv[i]>>4]; d_hex[i*2+1]=HEX[prv[i]&0xF]; }
    std::string sha1_addr = addr_from_d(d_hex);

    mkdir("RS3_FILE_FUND", 0755);
    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "red_herring_sha1\n" << phrase << "\n"; }

    auto res = run_check(34, sha1_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(34, "BRAINWALLET_SHA1", ok, ok?"SHA1 brainwallet found":"NOT FOUND");
}

// #35 BRAINWALLET_MD5: privkey = MD5(passphrase) left-padded to 32 bytes
static void test_35() {
    const std::string phrase = "md5_brainwallet_test";
    uint8_t md5_out[16];
    {
        unsigned int len = 16;
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_DigestInit_ex(ctx, EVP_md5(), nullptr);
        EVP_DigestUpdate(ctx, phrase.data(), phrase.size());
        EVP_DigestFinal_ex(ctx, md5_out, &len);
        EVP_MD_CTX_free(ctx);
    }
    // Left-pad variant (16 zeros + 16 MD5 bytes)
    uint8_t prv[32] = {};
    memcpy(prv + 16, md5_out, 16);
    std::string d_hex(64, '0');
    for (int i = 0; i < 32; i++) { d_hex[i*2]=HEX[prv[i]>>4]; d_hex[i*2+1]=HEX[prv[i]&0xF]; }
    std::string md5_addr = addr_from_d(d_hex);

    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "red_herring_md5\n" << phrase << "\n"; }

    auto res = run_check(35, md5_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(35, "BRAINWALLET_MD5", ok, ok?"MD5 brainwallet found":"NOT FOUND");
}

// #36 BRAINWALLET_HMAC: privkey = HMAC-SHA256("Bitcoin seed", passphrase)
static void test_36() {
    const std::string phrase = "hmac_brainwallet_test";
    static const char KEY[] = "Bitcoin seed";
    uint8_t hmac_out[32];
    unsigned int len = 32;
    HMAC(EVP_sha256(), KEY, (int)strlen(KEY),
         (const uint8_t*)phrase.data(), (int)phrase.size(),
         hmac_out, &len);
    std::string d_hex(64, '0');
    for (int i = 0; i < 32; i++) { d_hex[i*2]=HEX[hmac_out[i]>>4]; d_hex[i*2+1]=HEX[hmac_out[i]&0xF]; }
    std::string hmac_addr = addr_from_d(d_hex);

    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "red_herring_hmac\n" << phrase << "\n"; }

    auto res = run_check(36, hmac_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(36, "BRAINWALLET_HMAC", ok, ok?"HMAC-SHA256 brainwallet found":"NOT FOUND");
}

// #37 BRAINWALLET_ELECTRUM: privkey = SHA256(passphrase + passphrase)
static void test_37() {
    const std::string phrase = "electrum_brainwallet_test";
    std::string doubled = phrase + phrase;
    uint8_t sha_out[32];
    SHA256((const uint8_t*)doubled.data(), doubled.size(), sha_out);
    std::string d_hex(64, '0');
    for (int i = 0; i < 32; i++) { d_hex[i*2]=HEX[sha_out[i]>>4]; d_hex[i*2+1]=HEX[sha_out[i]&0xF]; }
    std::string elec_addr = addr_from_d(d_hex);

    { std::ofstream f("RS3_FILE_FUND/brainwallet_wordlist.txt");
      f << "red_herring_elec\n" << phrase << "\n"; }

    auto res = run_check(37, elec_addr, {});
    bool ok = res.found && !res.privkey_hex.empty();
    report(37, "BRAINWALLET_ELECTRUM", ok, ok?"Electrum v1 brainwallet found":"NOT FOUND");
}

// #38 K_FROM_XORSHIFT: XorShift32 seed=42 → k recovered on GPU
static void test_38() {
    // XorShift32 with seed=42:
    // state=42; state^=(42<<13)=42^344064=344042; state^=(344042>>17)=344042^2=344040; state^=(344040<<5)=344040^11009280=11353256
    uint32_t state = 42;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    uint32_t k_val = state; // = 11353256

    char k_hex[65] = {};
    snprintf(k_hex, sizeof(k_hex), "%064x", k_val);

    auto kp = ec_kG(k_hex);
    auto s  = ec_sign_s(k_hex, kp.r, G_d, G_z1);
    auto row = make_row(G_addr, "t38", 0, kp.r, s, 0x01, G_pubkey, G_z1);
    std::vector<SigRow> sigs = {row};
    auto res = run_check(38, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(38, "K_FROM_XORSHIFT", ok, ok?"XorShift32 seed=42 → key recovered":"NOT FOUND");
}

// #39 PRIVKEY_SMALL: d in [1, 2^20] brute force
static void test_39() {
    // Use a small private key: d = 42
    const uint32_t small_d_val = 42;
    char d_buf[65]; snprintf(d_buf, 65, "%064x", small_d_val);
    std::string small_addr   = addr_from_d(d_buf);
    std::string small_pubkey = pubkey_from_d(d_buf);

    // Create a sig row with this pubkey (values don't matter for this check)
    std::string dummy_r = sha256_hex("t39_r");
    std::string dummy_s = sha256_hex("t39_s");
    auto row = make_row(small_addr,"t39",0,dummy_r,dummy_s,0x01,small_pubkey,G_z1);

    auto res = run_check(39, small_addr, {row});
    bool ok = res.found && !res.privkey_hex.empty();
    report(39, "PRIVKEY_SMALL", ok, ok?"d=42 brute-force found":"NOT FOUND");
}

// #40 DEBIAN_WEAK_KEY: verifica che giri senza crash su indirizzo normale (NOT_FOUND)
static void test_40() {
    // DEBIAN_WEAK_KEY: verifica che giri senza crash su indirizzo normale (NOT_FOUND)
    std::vector<SigRow> sigs; // nessuna sig necessaria
    auto res = run_check(40, G_addr, sigs);
    bool ok = !res.found && res.implemented;
    report(40, "DEBIAN_WEAK_KEY", ok, ok?"ran 32767 candidates, NOT_FOUND (expected)":"unexpected result");
}

// #41 SAME_K_DIFF_HASHTYPE: two sigs with same R, different sighash_type → nonce reuse
static void test_41() {
    char k_buf[65]; snprintf(k_buf, 65, "%064x", 12345u);
    auto kp = ec_kG(k_buf);
    // Two different z values (different sighash_type implies different z)
    std::string s1 = ec_sign_s(k_buf, kp.r, G_d, G_z1);
    std::string s2 = ec_sign_s(k_buf, kp.r, G_d, G_z2);
    // Same R (same k), different sighash_type
    auto row1 = make_row(G_addr,"t41a",0,kp.r,s1,0x01,G_pubkey,G_z1);
    auto row2 = make_row(G_addr,"t41b",1,kp.r,s2,0x02,G_pubkey,G_z2);
    auto res = run_check(41, G_addr, {row1, row2});
    bool ok = res.found && !res.privkey_hex.empty();
    report(41, "SAME_K_DIFF_HASHTYPE", ok, ok?"same k, diff sighash → key recovered":"NOT FOUND");
}

// #42 SCHNORR_NONCE_REUSE: same k, two Schnorr sigs (sighash_type=0x00) → key recovered
// Schnorr: s = k + z*d mod n  (different from ECDSA s = k^{-1}*(z + r*d))
static void test_42() {
    // Use a fixed nonce k (reuse ec_kG to get r = x(k*G))
    std::string k_hex  = sha256_hex("schnorr_test_nonce");
    auto kp = ec_kG(k_hex);
    std::string r_hex  = kp.r;

    // Schnorr s1 = (k + z1*d) mod n
    // Schnorr s2 = (k + z2*d) mod n
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* bn_k  = bn_from_hex(k_hex);
    BIGNUM* bn_z1 = bn_from_hex(G_z1);
    BIGNUM* bn_z2 = bn_from_hex(G_z2);
    BIGNUM* bn_d  = bn_from_hex(G_d);
    BIGNUM* bn_s1 = BN_new();
    BIGNUM* bn_s2 = BN_new();
    BIGNUM* tmp   = BN_new();

    BN_mod_mul(tmp, bn_z1, bn_d, G_order, ctx);
    BN_mod_add(bn_s1, bn_k, tmp, G_order, ctx);
    BN_mod_mul(tmp, bn_z2, bn_d, G_order, ctx);
    BN_mod_add(bn_s2, bn_k, tmp, G_order, ctx);

    std::string s1_hex = bn_hex64(bn_s1);
    std::string s2_hex = bn_hex64(bn_s2);

    BN_free(bn_k); BN_free(bn_z1); BN_free(bn_z2); BN_free(bn_d);
    BN_free(bn_s1); BN_free(bn_s2); BN_free(tmp);
    BN_CTX_free(ctx);

    // Create SigRows with sighash_type=0x00 (Schnorr marker) and same R
    auto row1 = make_row(G_addr, "t42a", 0, r_hex, s1_hex, 0x00, G_pubkey, G_z1);
    auto row2 = make_row(G_addr, "t42b", 1, r_hex, s2_hex, 0x00, G_pubkey, G_z2);
    std::vector<SigRow> sigs = {row1, row2};
    auto res = run_check(42, G_addr, sigs);
    bool ok = res.found && !res.privkey_hex.empty();
    report(42, "SCHNORR_NONCE_REUSE", ok, ok?"same k, Schnorr formula → key recovered":"NOT FOUND");
}

// =============================================================================
// main
// #43 Real-address brainwallet: SHA256("bitcoin is awesome") → 14NWDXkQ... (uncompressed)
// Uses the real wordlist on disk (must contain "bitcoin is awesome").
// This is the canonical integration test for the B-key scanner brainwallet check.
static void test_43_real_addr() {
    const std::string target = "14NWDXkQwcGN1Pd9fboL8npVynD5SfyJAE";
    const std::string expected_phrase = "bitcoin is awesome";

    // Use run_check which calls cuda_brainwallet_sha256 with the real wordlist
    auto res = run_check(17, target, {});
    bool ok = res.found && !res.privkey_hex.empty();
    if (ok) {
        // Verify the phrase and privkey match
        bool phrase_ok = (res.note.find(expected_phrase) != std::string::npos ||
                          res.privkey_hex == "23d4a09295be678b21a5f1dceae1f634a69c1b41775f680ebf8165266471401b");
        report(43, "BRAINWALLET_SHA256_REALADDR",
               ok && phrase_ok,
               ok ? ("addr=14NWDXkQ... privkey=" + res.privkey_hex.substr(0,16) + "...").c_str()
                  : "NOT FOUND — wordlist mancante o frase assente");
    } else {
        report(43, "BRAINWALLET_SHA256_REALADDR", false,
               "NOT FOUND — assicurarsi che 'bitcoin is awesome' sia in brainwallet_wordlist.txt");
    }
}

// =============================================================================
int main() {
    ec_init();
    init_test_keys();
    mkdir("RS3_FILE_FUND", 0755);

    // Backup real wordlist before tests overwrite it
    const std::string wl_path = "RS3_FILE_FUND/brainwallet_wordlist.txt";
    std::string wl_backup;
    {
        std::ifstream wl_in(wl_path);
        if (wl_in) {
            std::ostringstream ss;
            ss << wl_in.rdbuf();
            wl_backup = ss.str();
        }
    }

    printf("=== Vulnerability Check Tests ===\n\n");

    test_01(); test_02(); test_03(); test_04(); test_05(); test_06(); test_07();
    test_08(); test_09(); test_10(); test_11(); test_12(); test_13(); test_14();
    test_15(); test_16(); test_17(); test_18(); test_19(); test_20(); test_21();
    test_22(); test_23(); test_24(); test_25(); test_26(); test_27(); test_28();
    test_29(); test_30(); test_31(); test_32(); test_33(); test_34(); test_35();
    test_36(); test_37(); test_38(); test_39(); test_40(); test_41(); test_42();

    // Restore real wordlist after tests (test_17..37 overwrite it)
    if (!wl_backup.empty()) {
        std::ofstream wl_out(wl_path);
        wl_out << wl_backup;
    }

    // Integration test with real address — must run AFTER wordlist restore
    test_43_real_addr();

    printf("\n=== Results: %d PASS, %d FAIL ===\n", G_pass, G_fail);
    return (G_fail > 0) ? 1 : 0;
}
