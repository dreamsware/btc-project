#include "address_gen.h"
#include "base58.h"
#include "bech32.h"
#include "wif.h"
#include <cstring>
#include <cstdio>

// =============================================================================
// Host-side crypto helpers
// =============================================================================

namespace {

static std::string bytes_to_hex(const uint8_t* data, size_t len) {
    std::string result;
    result.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        char buf[3];
        sprintf(buf, "%02x", data[i]);
        result += buf;
    }
    return result;
}

static bool hex_to_bytes(const std::string& hex, uint8_t* out, size_t expected_len) {
    if (hex.size() != expected_len * 2) return false;
    for (size_t i = 0; i < expected_len; i++) {
        unsigned int byte;
        if (sscanf(hex.c_str() + i * 2, "%02x", &byte) != 1) return false;
        out[i] = (uint8_t)byte;
    }
    return true;
}

// Host-side SHA-256
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void host_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint32_t h0=0x6a09e667,h1=0xbb67ae85,h2=0x3c6ef372,h3=0xa54ff53a;
    uint32_t h4=0x510e527f,h5=0x9b05688c,h6=0x1f83d9ab,h7=0x5be0cd19;

    size_t padded_len = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded_len];
    std::memcpy(msg, data, len);
    std::memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;
    uint64_t bit_len = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) msg[padded_len - 1 - i] = (uint8_t)(bit_len >> (i * 8));

    for (size_t off = 0; off < padded_len; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)msg[off+i*4]<<24)|((uint32_t)msg[off+i*4+1]<<16)|
                   ((uint32_t)msg[off+i*4+2]<<8)|((uint32_t)msg[off+i*4+3]);
        for (int i = 16; i < 64; i++)
            w[i] = (rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10)) + w[i-7] +
                   (rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3)) + w[i-16];
        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h + (rotr32(e,6)^rotr32(e,11)^rotr32(e,25)) + ((e&f)^(~e&g)) + K256[i] + w[i];
            uint32_t t2 = (rotr32(a,2)^rotr32(a,13)^rotr32(a,22)) + ((a&b)^(a&c)^(b&c));
            h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h0+=a;h1+=b;h2+=c;h3+=d;h4+=e;h5+=f;h6+=g;h7+=h;
    }
    delete[] msg;
    uint32_t hh[8]={h0,h1,h2,h3,h4,h5,h6,h7};
    for (int i=0;i<8;i++){out[i*4]=(uint8_t)(hh[i]>>24);out[i*4+1]=(uint8_t)(hh[i]>>16);out[i*4+2]=(uint8_t)(hh[i]>>8);out[i*4+3]=(uint8_t)(hh[i]);}
}

// Host-side RIPEMD-160
static void host_ripemd160(const uint8_t* data, size_t len, uint8_t out[20]) {
    size_t padded_len = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded_len];
    std::memcpy(msg, data, len);
    std::memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;
    uint64_t bit_len = (uint64_t)len * 8;
    msg[padded_len-8]=(uint8_t)(bit_len); msg[padded_len-7]=(uint8_t)(bit_len>>8);
    msg[padded_len-6]=(uint8_t)(bit_len>>16); msg[padded_len-5]=(uint8_t)(bit_len>>24);
    msg[padded_len-4]=msg[padded_len-3]=msg[padded_len-2]=msg[padded_len-1]=0;

    uint32_t h0=0x67452301,h1=0xEFCDAB89,h2=0x98BADCFE,h3=0x10325476,h4=0xC3D2E1F0;

    static const int RL[80]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8,3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12,1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2,4,0,5,9,7,12,2,10,14,1,3,8,11,6,15,13};
    static const int SL[80]={11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8,7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12,11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5,11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12,9,15,5,11,6,8,13,12,5,12,13,14,11,8,5,6};
    static const int RR[80]={5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12,6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2,15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13,8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14,12,15,10,4,1,5,8,7,6,2,13,14,0,3,9,11};
    static const int SR[80]={8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6,9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11,9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5,15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8,8,5,12,9,12,5,14,6,8,13,6,5,15,13,11,11};
    static const uint32_t KL[5]={0x00000000,0x5A827999,0x6ED9EBA1,0x8F1BBCDC,0xA953FD4E};
    static const uint32_t KR[5]={0x50A28BE6,0x5C4DD124,0x6D703EF3,0x7A6D76E9,0x00000000};

    auto rol=[](uint32_t v,int n)->uint32_t{return(v<<n)|(v>>(32-n));};
    auto f1=[](uint32_t x,uint32_t y,uint32_t z){return x^y^z;};
    auto f2=[](uint32_t x,uint32_t y,uint32_t z){return(x&y)|(~x&z);};
    auto f3=[](uint32_t x,uint32_t y,uint32_t z){return(x|~y)^z;};
    auto f4=[](uint32_t x,uint32_t y,uint32_t z){return(x&z)|(y&~z);};
    auto f5=[](uint32_t x,uint32_t y,uint32_t z){return x^(y|~z);};

    using FnType=uint32_t(*)(uint32_t,uint32_t,uint32_t);
    FnType fl[5]={f1,f2,f3,f4,f5};
    FnType fr[5]={f5,f4,f3,f2,f1};

    for(size_t off=0;off<padded_len;off+=64){
        uint32_t W[16];
        for(int i=0;i<16;i++)
            W[i]=((uint32_t)msg[off+i*4])|((uint32_t)msg[off+i*4+1]<<8)|((uint32_t)msg[off+i*4+2]<<16)|((uint32_t)msg[off+i*4+3]<<24);
        uint32_t al=h0,bl=h1,cl=h2,dl=h3,el=h4;
        uint32_t ar=h0,br=h1,cr=h2,dr=h3,er=h4;
        for(int j=0;j<80;j++){
            int grp=j/16;
            uint32_t T;
            T=rol(al+fl[grp](bl,cl,dl)+W[RL[j]]+KL[grp],SL[j])+el;
            al=el;el=dl;dl=rol(cl,10);cl=bl;bl=T;
            T=rol(ar+fr[grp](br,cr,dr)+W[RR[j]]+KR[grp],SR[j])+er;
            ar=er;er=dr;dr=rol(cr,10);cr=br;br=T;
        }
        uint32_t T=h1+cl+dr; h1=h2+dl+er; h2=h3+el+ar;
        h3=h4+al+br; h4=h0+bl+cr; h0=T;
    }
    delete[] msg;
    auto store_le32=[](uint8_t*p,uint32_t v){p[0]=(uint8_t)(v);p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);};
    store_le32(out+0,h0);store_le32(out+4,h1);store_le32(out+8,h2);store_le32(out+12,h3);store_le32(out+16,h4);
}

static void host_hash160(const uint8_t* data, size_t len, uint8_t out[20]) {
    uint8_t sha[32];
    host_sha256(data, len, sha);
    host_ripemd160(sha, 32, out);
}

// Initialize an empty AddressSet
static AddressSet empty_address_set() {
    AddressSet addr;
    addr.total_fund    = "0";
    addr.total_send    = "0";
    addr.total_receive = "0";
    return addr;
}

} // anonymous namespace

// =============================================================================
// Full derivation from GPU result
// =============================================================================

AddressSet generate_addresses(const KeyDerivationResult& kdr, const uint256_t& privkey) {
    AddressSet addr = empty_address_set();

    addr.privkey_hex = uint256_to_hex_padded(privkey);
    addr.pub_compressed = bytes_to_hex(kdr.pubkey_compressed, 33);
    addr.pub_uncompressed = bytes_to_hex(kdr.pubkey_uncompressed, 65);

    uint8_t privkey_bytes[32];
    uint256_to_bytes_be(privkey, privkey_bytes);
    addr.wif = privkey_to_wif(privkey_bytes, true, true);

    addr.addr_compressed = hash160_to_base58check(kdr.hash160, 0x00);
    addr.addr_uncompressed = hash160_to_base58check(kdr.hash160_uncompressed, 0x00);
    addr.ripemd160_hex = bytes_to_hex(kdr.hash160, 20);
    addr.sha256_hex = bytes_to_hex(kdr.sha256_compressed, 32);

    return addr;
}

// =============================================================================
// Partial derivation from pubkey or address (no private key)
// =============================================================================

AddressSet generate_partial_addresses(const ParsedInput& input) {
    AddressSet addr = empty_address_set();

    switch (input.format) {

    case FORMAT_PUBKEY_COMPRESSED: {
        // 66 hex chars → 33 bytes compressed pubkey
        uint8_t pubkey[33];
        if (!hex_to_bytes(input.original, pubkey, 33)) break;

        addr.pub_compressed = input.original;

        // hash160 + sha256 from compressed pubkey
        uint8_t sha[32], h160[20];
        host_sha256(pubkey, 33, sha);
        host_ripemd160(sha, 32, h160);
        addr.sha256_hex = bytes_to_hex(sha, 32);
        addr.ripemd160_hex = bytes_to_hex(h160, 20);

        // P2PKH address from compressed pubkey
        addr.addr_compressed = hash160_to_base58check(h160, 0x00);
        break;
    }

    case FORMAT_PUBKEY_UNCOMPRESSED: {
        // 130 hex chars → 65 bytes uncompressed pubkey
        uint8_t pubkey[65];
        if (!hex_to_bytes(input.original, pubkey, 65)) break;

        addr.pub_uncompressed = input.original;

        // hash160 from uncompressed pubkey → address
        uint8_t h160[20];
        host_hash160(pubkey, 65, h160);
        addr.addr_uncompressed = hash160_to_base58check(h160, 0x00);
        break;
    }

    case FORMAT_ADDRESS_P2PKH: {
        // Indirizzo P2PKH: potrebbe essere compressed o uncompressed
        // Non sappiamo quale, lo mettiamo in addr_compressed per convenzione
        addr.addr_compressed = input.original;

        // Estraiamo il hash160 dall'indirizzo
        uint8_t h160[20];
        uint8_t version;
        if (base58check_to_hash160(input.original, h160, &version)) {
            addr.ripemd160_hex = bytes_to_hex(h160, 20);
        }
        break;
    }

    case FORMAT_ADDRESS_P2SH: {
        addr.addr_compressed = input.original;
        uint8_t h160[20];
        uint8_t version;
        if (base58check_to_hash160(input.original, h160, &version)) {
            addr.ripemd160_hex = bytes_to_hex(h160, 20);
        }
        break;
    }

    case FORMAT_ADDRESS_BECH32: {
        addr.addr_compressed = input.original;
        break;
    }

    default:
        break;
    }

    return addr;
}

// =============================================================================
// Get best address for blockchain query
// =============================================================================

std::string get_queryable_address(const AddressSet& addr, const ParsedInput& input) {
    // Priorità: addr_compressed > addr_uncompressed > original input
    if (!addr.addr_compressed.empty()) return addr.addr_compressed;
    if (!addr.addr_uncompressed.empty()) return addr.addr_uncompressed;
    // Se l'input è un indirizzo, usalo direttamente
    if (input.format == FORMAT_ADDRESS_P2PKH ||
        input.format == FORMAT_ADDRESS_P2SH ||
        input.format == FORMAT_ADDRESS_BECH32)
        return input.original;
    return "";
}
