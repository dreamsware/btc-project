#include "brainwallet.h"
#include "base58.h"
#include "wif.h"
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <openssl/evp.h>
#include <openssl/hmac.h>

// ============================================================================
// secp256k1 field arithmetic — all mod P (field prime, NOT group order n)
//
// Representation: uint32_t[8] big-endian (words[0] = most significant)
//
// Field prime: P = 2^256 - 2^32 - 977
//   = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F
// ============================================================================

static const uint32_t P[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFC2F
};

// P - 2  (for Fermat inverse: a^(P-2) mod P)
static const uint32_t P_MINUS_2[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFC2D
};

// secp256k1 generator point G
static const uint32_t GX[8] = {
    0x79BE667E, 0xF9DCBBAC, 0x55A06295, 0xCE870B07,
    0x029BFCDB, 0x2DCE28D9, 0x59F2815B, 0x16F81798
};
static const uint32_t GY[8] = {
    0x483ADA77, 0x26A3C465, 0x5DA4FBFC, 0x0E1108A8,
    0xFD17B448, 0xA6855419, 0x9C47D08F, 0xFB10D4B8
};

// secp256k1 group order n (for clamping the private key)
static const uint32_t N[8] = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD0364141
};

typedef uint32_t fe[8];  // field element (big-endian 256-bit)

struct Point { fe x, y; bool infinity; };

// ---------------------------------------------------------------------------
// 256-bit helpers
// ---------------------------------------------------------------------------

static int cmp_fe(const fe a, const fe b) {
    for (int i = 0; i < 8; i++) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return  1;
    }
    return 0;
}

static uint32_t add_fe_raw(const fe a, const fe b, fe out) {
    uint64_t carry = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        out[i] = (uint32_t)s;
        carry  = s >> 32;
    }
    return (uint32_t)carry;
}

static void sub_fe_raw(const fe a, const fe b, fe out) {
    uint32_t borrow = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t av = a[i];
        uint64_t bv = (uint64_t)b[i] + borrow;
        if (av >= bv) { out[i] = (uint32_t)(av - bv); borrow = 0; }
        else           { out[i] = (uint32_t)(av + 0x100000000ULL - bv); borrow = 1; }
    }
}

// (a + b) mod P
static void fe_add(const fe a, const fe b, fe out) {
    uint32_t carry = add_fe_raw(a, b, out);
    if (carry || cmp_fe(out, P) >= 0)
        sub_fe_raw(out, P, out);
}

// (a - b) mod P
static void fe_sub(const fe a, const fe b, fe out) {
    if (cmp_fe(a, b) >= 0) {
        sub_fe_raw(a, b, out);
    } else {
        fe tmp;
        sub_fe_raw(b, a, tmp);
        sub_fe_raw(P, tmp, out);
    }
}

// (2 * a) mod P
static void fe_dbl(const fe a, fe out) {
    uint64_t carry = 0;
    for (int i = 7; i >= 0; i--) {
        uint64_t v = (uint64_t)a[i] * 2 + carry;
        out[i] = (uint32_t)v;
        carry  = v >> 32;
    }
    if (carry || cmp_fe(out, P) >= 0)
        sub_fe_raw(out, P, out);
}

// (a * b) mod P — double-and-add, MSB first on b
static void fe_mul(const fe a, const fe b, fe out) {
    fe result = {0};
    fe base; memcpy(base, a, 32);

    // Iterate bits of b from LSB (word 7, bit 0) to MSB
    for (int i = 7; i >= 0; i--) {
        for (int bit = 0; bit < 32; bit++) {
            if (b[i] & (1U << bit))
                fe_add(result, base, result);
            fe_dbl(base, base);
        }
    }
    memcpy(out, result, 32);
}

// a^exp mod P — square-and-multiply
static void fe_pow(const fe base_in, const fe exp, fe out) {
    fe result = {0}; result[7] = 1;
    fe b; memcpy(b, base_in, 32);
    for (int i = 7; i >= 0; i--) {
        for (int bit = 0; bit < 32; bit++) {
            if (exp[i] & (1U << bit))
                fe_mul(result, b, result);
            fe_mul(b, b, b);
        }
    }
    memcpy(out, result, 32);
}

// a^(-1) mod P = a^(P-2) mod P
static void fe_inv(const fe a, fe out) { fe_pow(a, P_MINUS_2, out); }

static bool fe_is_zero(const fe v) {
    for (int i = 0; i < 8; i++) if (v[i]) return false;
    return true;
}

static bool fe_is_odd(const fe v) { return (v[7] & 1) != 0; }

// ---------------------------------------------------------------------------
// secp256k1 point operations (affine)
// ---------------------------------------------------------------------------

static void point_double(const Point& P_in, Point& R) {
    if (P_in.infinity) { R.infinity = true; return; }

    // λ = 3x² / 2y
    fe x2, t3x2, t2y, lam, lam2, x3, y3;
    fe_mul(P_in.x, P_in.x, x2);            // x²
    fe tmp3 = {0}; tmp3[7] = 3;
    fe_mul(x2, tmp3, t3x2);                 // 3x²  (use fe_add triple)
    // Better: 3x² = 2x² + x²
    fe t2;
    fe_dbl(x2, t2); fe_add(t2, x2, t3x2);  // t3x2 = 3x²

    fe_dbl(P_in.y, t2y);                    // 2y
    fe t2y_inv;
    fe_inv(t2y, t2y_inv);                   // (2y)^-1
    fe_mul(t3x2, t2y_inv, lam);             // λ = 3x²/(2y)

    fe_mul(lam, lam, lam2);                 // λ²
    fe t2x;
    fe_dbl(P_in.x, t2x);                    // 2x
    fe_sub(lam2, t2x, x3);                  // x3 = λ² - 2x

    fe xm;
    fe_sub(P_in.x, x3, xm);                // x - x3
    fe_mul(lam, xm, y3);                    // λ*(x - x3)
    fe_sub(y3, P_in.y, y3);                // y3 = λ*(x-x3) - y

    memcpy(R.x, x3, 32); memcpy(R.y, y3, 32); R.infinity = false;
}

static void point_add(const Point& A, const Point& B, Point& R) {
    if (A.infinity) { R = B; return; }
    if (B.infinity) { R = A; return; }

    // Check if A == B
    if (cmp_fe(A.x, B.x) == 0) {
        if (cmp_fe(A.y, B.y) == 0) { point_double(A, R); return; }
        // A == -B: result is point at infinity
        R.infinity = true; return;
    }

    // λ = (y2 - y1) / (x2 - x1)
    fe dy, dx, dx_inv, lam, lam2, x3, y3;
    fe_sub(B.y, A.y, dy);
    fe_sub(B.x, A.x, dx);
    fe_inv(dx, dx_inv);
    fe_mul(dy, dx_inv, lam);

    fe_mul(lam, lam, lam2);
    fe t; memcpy(t, A.x, 32);
    fe_sub(lam2, t, x3);
    fe_sub(x3, B.x, x3);

    fe_sub(A.x, x3, t);
    fe_mul(lam, t, y3);
    fe_sub(y3, A.y, y3);

    memcpy(R.x, x3, 32); memcpy(R.y, y3, 32); R.infinity = false;
}

// Scalar multiplication: k * G  (k is big-endian 32-byte array)
static Point scalar_mult_G(const uint8_t k[32]) {
    // Load k as fe (big-endian)
    fe k_fe = {0};
    for (int i = 0; i < 8; i++)
        k_fe[i] = ((uint32_t)k[i*4] << 24) | ((uint32_t)k[i*4+1] << 16) |
                  ((uint32_t)k[i*4+2] << 8) | (uint32_t)k[i*4+3];

    Point G;
    memcpy(G.x, GX, 32); memcpy(G.y, GY, 32); G.infinity = false;

    Point R; R.infinity = true;  // R = identity

    // Double-and-add from MSB (word 0, bit 31) to LSB (word 7, bit 0)
    for (int i = 0; i < 8; i++) {
        for (int bit = 31; bit >= 0; bit--) {
            // Double
            if (!R.infinity) {
                Point D;
                point_double(R, D);
                R = D;
            }
            // Add G if bit is set
            if (k_fe[i] & (1U << bit)) {
                Point A;
                point_add(R, G, A);
                R = A;
            }
        }
    }
    return R;
}

// ---------------------------------------------------------------------------
// SHA-256 (self-contained — same as in sighash.cpp/address_gen.cpp)
// ---------------------------------------------------------------------------

static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

static inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void bw_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint32_t h0=0x6a09e667,h1=0xbb67ae85,h2=0x3c6ef372,h3=0xa54ff53a;
    uint32_t h4=0x510e527f,h5=0x9b05688c,h6=0x1f83d9ab,h7=0x5be0cd19;

    size_t padded = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded]();
    memcpy(msg, data, len);
    msg[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) msg[padded - 1 - i] = (uint8_t)(bits >> (i * 8));

    for (size_t off = 0; off < padded; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)msg[off+i*4]<<24)|((uint32_t)msg[off+i*4+1]<<16)|
                   ((uint32_t)msg[off+i*4+2]<<8)|(uint32_t)msg[off+i*4+3];
        for (int i = 16; i < 64; i++)
            w[i] = (rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10)) + w[i-7] +
                   (rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3)) + w[i-16];
        uint32_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h+(rotr32(e,6)^rotr32(e,11)^rotr32(e,25))+((e&f)^(~e&g))+K256[i]+w[i];
            uint32_t t2 = (rotr32(a,2)^rotr32(a,13)^rotr32(a,22))+((a&b)^(a&c)^(b&c));
            h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h0+=a;h1+=b;h2+=c;h3+=d;h4+=e;h5+=f;h6+=g;h7+=h;
    }
    delete[] msg;
    uint32_t hh[8]={h0,h1,h2,h3,h4,h5,h6,h7};
    for (int i=0;i<8;i++){out[i*4]=(uint8_t)(hh[i]>>24);out[i*4+1]=(uint8_t)(hh[i]>>16);
                           out[i*4+2]=(uint8_t)(hh[i]>>8);out[i*4+3]=(uint8_t)(hh[i]);}
}

// ---------------------------------------------------------------------------
// RIPEMD-160
// ---------------------------------------------------------------------------

static void bw_ripemd160(const uint8_t* data, size_t len, uint8_t out[20]) {
    size_t padded = ((len + 8) / 64 + 1) * 64;
    uint8_t* msg = new uint8_t[padded]();
    memcpy(msg, data, len);
    msg[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    msg[padded-8]=(uint8_t)(bits);     msg[padded-7]=(uint8_t)(bits>>8);
    msg[padded-6]=(uint8_t)(bits>>16); msg[padded-5]=(uint8_t)(bits>>24);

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
    for (size_t off = 0; off < padded; off += 64) {
        uint32_t W[16];
        for (int i=0;i<16;i++) W[i]=((uint32_t)msg[off+i*4])|((uint32_t)msg[off+i*4+1]<<8)|((uint32_t)msg[off+i*4+2]<<16)|((uint32_t)msg[off+i*4+3]<<24);
        uint32_t al=h0,bl=h1,cl=h2,dl=h3,el=h4;
        uint32_t ar=h0,br=h1,cr=h2,dr=h3,er=h4;
        for (int j=0;j<80;j++) {
            int grp=j/16;
            uint32_t T=rol(al+fl[grp](bl,cl,dl)+W[RL[j]]+KL[grp],SL[j])+el;
            al=el;el=dl;dl=rol(cl,10);cl=bl;bl=T;
            T=rol(ar+fr[grp](br,cr,dr)+W[RR[j]]+KR[grp],SR[j])+er;
            ar=er;er=dr;dr=rol(cr,10);cr=br;br=T;
        }
        uint32_t T=h1+cl+dr; h1=h2+dl+er; h2=h3+el+ar;
        h3=h4+al+br; h4=h0+bl+cr; h0=T;
    }
    delete[] msg;
    auto st=[](uint8_t*p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);};
    st(out+0,h0);st(out+4,h1);st(out+8,h2);st(out+12,h3);st(out+16,h4);
}

static void bw_hash160(const uint8_t* data, size_t len, uint8_t out[20]) {
    uint8_t sha[32];
    bw_sha256(data, len, sha);
    bw_ripemd160(sha, 32, out);
}

// ---------------------------------------------------------------------------
// Helper: bytes → hex string
// ---------------------------------------------------------------------------

static std::string to_hex(const uint8_t* b, size_t n) {
    static const char* H = "0123456789abcdef";
    std::string s; s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { s += H[b[i] >> 4]; s += H[b[i] & 0xF]; }
    return s;
}

static void fe_to_bytes(const fe v, uint8_t out[32]) {
    for (int i = 0; i < 8; i++) {
        out[i*4+0] = (v[i] >> 24) & 0xFF;
        out[i*4+1] = (v[i] >> 16) & 0xFF;
        out[i*4+2] = (v[i] >>  8) & 0xFF;
        out[i*4+3] = (v[i]      ) & 0xFF;
    }
}

// ============================================================================
// Jacobian coordinates for efficient incremental k*G computation
// (X:Y:Z) represents affine point (X/Z^2, Y/Z^3)
// ============================================================================

struct JacPoint { fe X, Y, Z; bool infinity; };

// Jacobian point doubling (a=0 for secp256k1)
static void jac_double(const JacPoint& A, JacPoint& R) {
    if (A.infinity || fe_is_zero(A.Y)) { R.infinity = true; return; }
    // W = 3*X^2
    fe X2, W;
    fe_mul(A.X, A.X, X2);            // X^2
    fe_dbl(X2, W); fe_add(W, X2, W); // W = 3*X^2
    // S = 4*X*Y^2
    fe Y2, XY2, S;
    fe_mul(A.Y, A.Y, Y2);            // Y^2
    fe_mul(A.X, Y2, XY2);            // X*Y^2
    fe_dbl(XY2, XY2); fe_dbl(XY2, S); // S = 4*X*Y^2
    // B = 8*Y^4
    fe Y4, B;
    fe_mul(Y2, Y2, Y4);              // Y^4
    fe_dbl(Y4, B); fe_dbl(B, B); fe_dbl(B, B); // B = 8*Y^4
    // X3 = W^2 - 2*S
    fe W2, twoS;
    fe_mul(W, W, W2);
    fe_dbl(S, twoS);
    fe_sub(W2, twoS, R.X);
    // Y3 = W*(S - X3) - B
    fe tmp;
    fe_sub(S, R.X, tmp);
    fe_mul(W, tmp, tmp);
    fe_sub(tmp, B, R.Y);
    // Z3 = 2*Y*Z
    fe_mul(A.Y, A.Z, tmp);
    fe_dbl(tmp, R.Z);
    R.infinity = false;
}

// Mixed Jacobian+affine addition: R = P (Jacobian) + Q (affine)
static void jac_add_affine(const JacPoint& P, const fe qx, const fe qy, JacPoint& R) {
    if (P.infinity) {
        memcpy(R.X, qx, sizeof(fe)); memcpy(R.Y, qy, sizeof(fe));
        memset(R.Z, 0, sizeof(fe)); R.Z[7] = 1;
        R.infinity = false; return;
    }
    // U2 = qx * Z1^2
    fe Z2, U2;
    fe_mul(P.Z, P.Z, Z2);
    fe_mul(qx,  Z2,  U2);
    // S2 = qy * Z1^3
    fe Z3, S2;
    fe_mul(Z2, P.Z, Z3);
    fe_mul(qy,  Z3,  S2);
    // H = U2 - X1,  Rv = S2 - Y1
    fe H, Rv;
    fe_sub(U2, P.X, H);
    fe_sub(S2, P.Y, Rv);
    if (fe_is_zero(H)) {
        if (fe_is_zero(Rv)) { jac_double(P, R); return; }
        R.infinity = true; return;
    }
    // H2 = H^2, H3 = H^3, U1H2 = X1*H^2
    fe H2, H3, U1H2;
    fe_mul(H, H, H2);
    fe_mul(H2, H, H3);
    fe_mul(P.X, H2, U1H2);
    // X3 = Rv^2 - H3 - 2*U1H2
    fe Rv2, twoU1H2;
    fe_mul(Rv, Rv, Rv2);
    fe_dbl(U1H2, twoU1H2);
    fe_sub(Rv2, H3, R.X);
    fe_sub(R.X, twoU1H2, R.X);
    // Y3 = Rv*(U1H2 - X3) - Y1*H3
    fe tmp, S1H3;
    fe_sub(U1H2, R.X, tmp);
    fe_mul(Rv, tmp, tmp);
    fe_mul(P.Y, H3, S1H3);
    fe_sub(tmp, S1H3, R.Y);
    // Z3 = H * Z1
    fe_mul(H, P.Z, R.Z);
    R.infinity = false;
}

// Check if affine x(P) == r_fe:  P.X == r_fe * P.Z^2  (mod Fp)
static bool jac_x_eq(const JacPoint& P, const fe r_fe) {
    if (P.infinity) return false;
    fe Z2, rZ2;
    fe_mul(P.Z, P.Z, Z2);
    fe_mul(r_fe, Z2, rZ2);
    return cmp_fe(P.X, rZ2) == 0;
}

// ============================================================================
// mod-n (group order) arithmetic for ECDSA private key recovery
// Reuses add_fe_raw / sub_fe_raw (same representation) but reduces mod N
// ============================================================================

static const uint32_t N_M2[8] = {  // N - 2  (for Fermat inverse)
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE,
    0xBAAEDCE6, 0xAF48A03B, 0xBFD25E8C, 0xD036413F
};

static void n_add(const fe a, const fe b, fe out) {
    uint32_t carry = add_fe_raw(a, b, out);
    if (carry || cmp_fe(out, N) >= 0) sub_fe_raw(out, N, out);
}

static void n_sub(const fe a, const fe b, fe out) {
    if (cmp_fe(a, b) >= 0) { sub_fe_raw(a, b, out); }
    else { fe tmp; sub_fe_raw(b, a, tmp); sub_fe_raw(N, tmp, out); }
}

static void n_mul(const fe a, const fe b, fe out) {
    fe result = {};
    fe base; memcpy(base, a, sizeof(fe));
    for (int i = 7; i >= 0; i--) {
        for (int bit = 0; bit < 32; bit++) {
            if (b[i] & (1U << bit)) n_add(result, base, result);
            n_add(base, base, base);
        }
    }
    memcpy(out, result, sizeof(fe));
}

static void n_inv(const fe a, fe out) {
    fe base; memcpy(base, a, sizeof(fe));
    fe result = {}; result[7] = 1;
    for (int i = 0; i < 8; i++) {
        for (int bit = 31; bit >= 0; bit--) {
            if (N_M2[i] & (1u << bit)) n_mul(result, base, result);
            n_mul(base, base, base);
        }
    }
    memcpy(out, result, sizeof(fe));
}

// ============================================================================
// Public API
// ============================================================================

void brainwallet_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    bw_sha256(data, len, out);
}

void brainwallet_ripemd160(const uint8_t* data, size_t len, uint8_t out[20]) {
    bw_ripemd160(data, len, out);
}

void brainwallet_hash160(const uint8_t* data, size_t len, uint8_t out[20]) {
    bw_hash160(data, len, out);
}

BrainwalletResult brainwallet_k_sequential(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_k)
{
    BrainwalletResult empty;
    if (r_hex.size() != 64 || s_hex.size() != 64 || z_hex.size() != 64) return empty;

    // Parse r, s, z into fe (big-endian uint32[8])
    auto parse_fe = [](const std::string& h, fe out) -> bool {
        if (h.size() != 64) return false;
        for (int i = 0; i < 8; i++) {
            uint32_t v = 0;
            for (int j = 0; j < 8; j++) {
                char c = h[i*8+j];
                int n;
                if (c >= '0' && c <= '9') n = c - '0';
                else if (c >= 'a' && c <= 'f') n = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') n = c - 'A' + 10;
                else return false;
                v = (v << 4) | (uint32_t)n;
            }
            out[i] = v;
        }
        return true;
    };

    fe r_fe, s_fe, z_fe;
    if (!parse_fe(r_hex, r_fe)) return empty;
    if (!parse_fe(s_hex, s_fe)) return empty;
    if (!parse_fe(z_hex, z_fe)) return empty;

    // Validate r, s in (0, N)
    fe zero_fe = {};
    if (cmp_fe(r_fe, zero_fe) == 0 || cmp_fe(r_fe, N) >= 0) return empty;
    if (cmp_fe(s_fe, zero_fe) == 0 || cmp_fe(s_fe, N) >= 0) return empty;

    // Precompute r_inv = r^{-1} mod n
    fe r_inv;
    n_inv(r_fe, r_inv);

    // G (generator point, affine)
    const fe& Gx = *reinterpret_cast<const fe*>(GX);
    const fe& Gy = *reinterpret_cast<const fe*>(GY);

    // Start with P = G (k=1)
    JacPoint P;
    memcpy(P.X, GX, sizeof(fe));
    memcpy(P.Y, GY, sizeof(fe));
    memset(P.Z, 0, sizeof(fe)); P.Z[7] = 1;
    P.infinity = false;

    static const char* HEX = "0123456789abcdef";

    for (uint32_t k = 1; k <= max_k; k++) {
        // Check if affine x(P) == r
        if (jac_x_eq(P, r_fe)) {
            // Candidate found: recover d = (s*k - z) * r_inv mod n
            // Represent k as fe (k is uint32_t so fits in low word)
            fe k_fe = {};
            k_fe[7] = k;

            fe sk, sk_minus_z, d_fe;
            n_mul(s_fe, k_fe, sk);
            n_sub(sk, z_fe, sk_minus_z);
            n_mul(sk_minus_z, r_inv, d_fe);

            // Convert d_fe to hex
            std::string d_hex;
            d_hex.reserve(64);
            for (int i = 0; i < 8; i++)
                for (int j = 7; j >= 0; j--)
                    d_hex += HEX[(d_fe[i] >> (j*4)) & 0xF];

            BrainwalletResult bwr = brainwallet_from_privkey_hex(target_address, d_hex);
            if (!bwr.privkey_hex.empty())
                return bwr;
        }

        // P = P + G  (increment k)
        JacPoint next;
        jac_add_affine(P, Gx, Gy, next);
        P = next;
    }
    return empty;
}

BrainwalletResult brainwallet_check_phrase(const std::string& target_address,
                                            const std::string& phrase)
{
    BrainwalletResult res;
    res.phrase = phrase;

    // privkey = SHA256(phrase_as_UTF8_bytes)
    const uint8_t* ph = reinterpret_cast<const uint8_t*>(phrase.data());
    uint8_t privkey_bytes[32];
    bw_sha256(ph, phrase.size(), privkey_bytes);

    // Validate privkey ∈ (0, n)
    fe priv_fe;
    for (int i = 0; i < 8; i++)
        priv_fe[i] = ((uint32_t)privkey_bytes[i*4]   << 24) |
                     ((uint32_t)privkey_bytes[i*4+1] << 16) |
                     ((uint32_t)privkey_bytes[i*4+2] <<  8) |
                      (uint32_t)privkey_bytes[i*4+3];

    if (fe_is_zero(priv_fe) || cmp_fe(priv_fe, N) >= 0)
        return res;  // invalid privkey

    // Compute public key = privkey * G
    Point pub = scalar_mult_G(privkey_bytes);
    if (pub.infinity) return res;

    uint8_t x_bytes[32], y_bytes[32];
    fe_to_bytes(pub.x, x_bytes);
    fe_to_bytes(pub.y, y_bytes);

    // Compressed pubkey: 0x02 (y even) or 0x03 (y odd) + x
    uint8_t pubkey_c[33];
    pubkey_c[0] = fe_is_odd(pub.y) ? 0x03 : 0x02;
    memcpy(pubkey_c + 1, x_bytes, 32);

    // Uncompressed pubkey: 0x04 + x + y
    uint8_t pubkey_u[65];
    pubkey_u[0] = 0x04;
    memcpy(pubkey_u + 1,  x_bytes, 32);
    memcpy(pubkey_u + 33, y_bytes, 32);

    // Derive addresses
    uint8_t h160c[20], h160u[20];
    bw_hash160(pubkey_c, 33, h160c);
    bw_hash160(pubkey_u, 65, h160u);

    std::string addr_c = hash160_to_base58check(h160c, 0x00);
    std::string addr_u = hash160_to_base58check(h160u, 0x00);

    // Check match
    if (addr_c != target_address && addr_u != target_address)
        return res;  // no match

    // Match found — fill result
    res.privkey_hex       = to_hex(privkey_bytes, 32);
    res.pubkey_compressed = to_hex(pubkey_c, 33);
    res.pubkey_uncompressed = to_hex(pubkey_u, 65);
    res.addr_compressed   = addr_c;
    res.addr_uncompressed = addr_u;

    bool compressed = (addr_c == target_address);
    res.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);

    return res;
}

BrainwalletResult brainwallet_check_file(
    const std::string& target_address,
    const std::string& wordlist_path,
    std::function<void(size_t, const std::string&)> progress_cb)
{
    BrainwalletResult empty;
    std::ifstream ifs(wordlist_path);
    if (!ifs.is_open()) return empty;

    std::string phrase;
    size_t line_num = 0;
    while (std::getline(ifs, phrase)) {
        // Strip CR/LF
        while (!phrase.empty() && (phrase.back() == '\r' || phrase.back() == '\n'))
            phrase.pop_back();
        if (phrase.empty()) continue;

        line_num++;
        if (progress_cb) progress_cb(line_num, phrase);

        BrainwalletResult r = brainwallet_check_phrase(target_address, phrase);
        if (!r.privkey_hex.empty())
            return r;
    }
    return empty;
}

BrainwalletResult brainwallet_from_privkey_hex(const std::string& target_address,
                                                const std::string& privkey_hex)
{
    BrainwalletResult res;

    // Decode hex string to 32 bytes
    if (privkey_hex.size() != 64) return res;
    uint8_t privkey_bytes[32];
    for (int i = 0; i < 32; i++) {
        auto hexnib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = hexnib(privkey_hex[i*2]);
        int lo = hexnib(privkey_hex[i*2+1]);
        if (hi < 0 || lo < 0) return res;
        privkey_bytes[i] = (uint8_t)((hi << 4) | lo);
    }

    // Validate privkey in (0, n)
    fe priv_fe;
    for (int i = 0; i < 8; i++)
        priv_fe[i] = ((uint32_t)privkey_bytes[i*4]   << 24) |
                     ((uint32_t)privkey_bytes[i*4+1] << 16) |
                     ((uint32_t)privkey_bytes[i*4+2] <<  8) |
                      (uint32_t)privkey_bytes[i*4+3];

    if (fe_is_zero(priv_fe) || cmp_fe(priv_fe, N) >= 0)
        return res;

    // Compute public key = privkey * G
    Point pub = scalar_mult_G(privkey_bytes);
    if (pub.infinity) return res;

    uint8_t x_bytes[32], y_bytes[32];
    fe_to_bytes(pub.x, x_bytes);
    fe_to_bytes(pub.y, y_bytes);

    uint8_t pubkey_c[33];
    pubkey_c[0] = fe_is_odd(pub.y) ? 0x03 : 0x02;
    memcpy(pubkey_c + 1, x_bytes, 32);

    uint8_t pubkey_u[65];
    pubkey_u[0] = 0x04;
    memcpy(pubkey_u + 1,  x_bytes, 32);
    memcpy(pubkey_u + 33, y_bytes, 32);

    uint8_t h160c[20], h160u[20];
    bw_hash160(pubkey_c, 33, h160c);
    bw_hash160(pubkey_u, 65, h160u);

    std::string addr_c = hash160_to_base58check(h160c, 0x00);
    std::string addr_u = hash160_to_base58check(h160u, 0x00);

    if (addr_c != target_address && addr_u != target_address)
        return res;

    res.privkey_hex         = privkey_hex;
    res.pubkey_compressed   = to_hex(pubkey_c, 33);
    res.pubkey_uncompressed = to_hex(pubkey_u, 65);
    res.addr_compressed     = addr_c;
    res.addr_uncompressed   = addr_u;

    bool compressed = (addr_c == target_address);
    res.privkey_wif = privkey_to_wif(privkey_bytes, compressed, true);

    return res;
}

// ============================================================================
// SHA-512  (local copy — needed for BIP32 HMAC-SHA512)
// ============================================================================

static const uint64_t BW_SHA512_K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

static inline uint64_t bw_rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
static inline uint64_t bw_ch64(uint64_t x,uint64_t y,uint64_t z){return(x&y)^(~x&z);}
static inline uint64_t bw_maj64(uint64_t x,uint64_t y,uint64_t z){return(x&y)^(x&z)^(y&z);}
static inline uint64_t bw_Sig0(uint64_t x){return bw_rotr64(x,28)^bw_rotr64(x,34)^bw_rotr64(x,39);}
static inline uint64_t bw_Sig1(uint64_t x){return bw_rotr64(x,14)^bw_rotr64(x,18)^bw_rotr64(x,41);}
static inline uint64_t bw_gam0(uint64_t x){return bw_rotr64(x, 1)^bw_rotr64(x, 8)^(x>> 7);}
static inline uint64_t bw_gam1(uint64_t x){return bw_rotr64(x,19)^bw_rotr64(x,61)^(x>>6);}

static uint64_t bw_load_be64(const uint8_t* p){
    return ((uint64_t)p[0]<<56)|((uint64_t)p[1]<<48)|((uint64_t)p[2]<<40)|((uint64_t)p[3]<<32)
          |((uint64_t)p[4]<<24)|((uint64_t)p[5]<<16)|((uint64_t)p[6]<<8)|(uint64_t)p[7];
}
static void bw_store_be64(uint8_t* p, uint64_t v){
    p[0]=(uint8_t)(v>>56); p[1]=(uint8_t)(v>>48); p[2]=(uint8_t)(v>>40); p[3]=(uint8_t)(v>>32);
    p[4]=(uint8_t)(v>>24); p[5]=(uint8_t)(v>>16); p[6]=(uint8_t)(v>>8);  p[7]=(uint8_t)v;
}

static void bw_sha512(const uint8_t* data, size_t len, uint8_t out[64]) {
    uint64_t h0=0x6a09e667f3bcc908ULL, h1=0xbb67ae8584caa73bULL;
    uint64_t h2=0x3c6ef372fe94f82bULL, h3=0xa54ff53a5f1d36f1ULL;
    uint64_t h4=0x510e527fade682d1ULL, h5=0x9b05688c2b3e6c1fULL;
    uint64_t h6=0x1f83d9abfb41bd6bULL, h7=0x5be0cd19137e2179ULL;

    size_t padded_len = ((len + 16) / 128 + 1) * 128;
    uint8_t* msg = new uint8_t[padded_len];
    memcpy(msg, data, len);
    memset(msg + len, 0, padded_len - len);
    msg[len] = 0x80;
    bw_store_be64(msg + padded_len - 8, (uint64_t)len * 8);

    for (size_t off = 0; off < padded_len; off += 128) {
        uint64_t w[80];
        for (int i = 0; i < 16; i++) w[i] = bw_load_be64(msg + off + i*8);
        for (int i = 16; i < 80; i++)
            w[i] = bw_gam1(w[i-2]) + w[i-7] + bw_gam0(w[i-15]) + w[i-16];
        uint64_t a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 80; i++) {
            uint64_t t1=h+bw_Sig1(e)+bw_ch64(e,f,g)+BW_SHA512_K[i]+w[i];
            uint64_t t2=bw_Sig0(a)+bw_maj64(a,b,c);
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=h;
    }
    delete[] msg;
    bw_store_be64(out+ 0,h0); bw_store_be64(out+ 8,h1);
    bw_store_be64(out+16,h2); bw_store_be64(out+24,h3);
    bw_store_be64(out+32,h4); bw_store_be64(out+40,h5);
    bw_store_be64(out+48,h6); bw_store_be64(out+56,h7);
}

static void bw_hmac_sha512(const uint8_t* key, size_t key_len,
                            const uint8_t* data, size_t data_len,
                            uint8_t out[64]) {
    uint8_t k_pad[128]; memset(k_pad, 0, 128);
    if (key_len > 128) bw_sha512(key, key_len, k_pad);
    else memcpy(k_pad, key, key_len);

    uint8_t ipad[128];
    for (int i = 0; i < 128; i++) ipad[i] = k_pad[i] ^ 0x36;

    size_t inner_len = 128 + data_len;
    uint8_t* inner_msg = new uint8_t[inner_len];
    memcpy(inner_msg, ipad, 128);
    memcpy(inner_msg + 128, data, data_len);
    uint8_t inner_hash[64];
    bw_sha512(inner_msg, inner_len, inner_hash);
    delete[] inner_msg;

    uint8_t opad[128];
    for (int i = 0; i < 128; i++) opad[i] = k_pad[i] ^ 0x5c;
    uint8_t outer_msg[192];
    memcpy(outer_msg, opad, 128);
    memcpy(outer_msg + 128, inner_hash, 64);
    bw_sha512(outer_msg, 192, out);
}

void brainwallet_hmac_sha512(const uint8_t* key, size_t key_len,
                              const uint8_t* data, size_t data_len,
                              uint8_t out[64]) {
    bw_hmac_sha512(key, key_len, data, data_len, out);
}

// ============================================================================
// BIP32 parent private key recovery
// parent_privkey = child_privkey - IL  mod N
// where IL = HMAC-SHA512(chain_code, parent_pubkey_33 || child_index_BE32)[0:32]
// ============================================================================

static void sub_mod_n(const fe a, const fe b, fe out) {
    if (cmp_fe(a, b) >= 0) {
        sub_fe_raw(a, b, out);
    } else {
        fe tmp;
        sub_fe_raw(b, a, tmp);
        if (fe_is_zero(tmp)) { memset(out, 0, 32); return; }
        sub_fe_raw(N, tmp, out);
    }
    if (cmp_fe(out, N) >= 0) sub_fe_raw(out, N, out);
}

BrainwalletResult brainwallet_bip32_parent_leak(
    const std::string& target_address,
    const std::string& parent_xpub,
    const std::string& child_privkey_hex,
    uint32_t child_index)
{
    BrainwalletResult empty;

    // Decode xpub (base58check → 78 bytes):
    //   [0..3]   version  (0x0488B21E mainnet xpub)
    //   [4]      depth
    //   [5..8]   parent fingerprint
    //   [9..12]  child index encoded in the xpub
    //   [13..44] chain_code (32 bytes)
    //   [45..77] compressed public key (33 bytes)
    uint8_t xpub_bytes[80] = {};
    size_t xpub_len = base58check_decode(parent_xpub, xpub_bytes, sizeof(xpub_bytes));
    if (xpub_len != 78) return empty;

    const uint8_t* chain_code = xpub_bytes + 13;
    const uint8_t* parent_pub = xpub_bytes + 45;

    if (child_index >= 0x80000000u) return empty; // non-hardened only

    // HMAC-SHA512 data: parent_pubkey_33 || child_index_BE32
    uint8_t hmac_data[37];
    memcpy(hmac_data, parent_pub, 33);
    hmac_data[33] = (uint8_t)(child_index >> 24);
    hmac_data[34] = (uint8_t)(child_index >> 16);
    hmac_data[35] = (uint8_t)(child_index >>  8);
    hmac_data[36] = (uint8_t)(child_index      );

    uint8_t I[64];
    bw_hmac_sha512(chain_code, 32, hmac_data, 37, I);

    // IL = I[0..31] as big-endian uint32[8]
    fe il_fe;
    for (int i = 0; i < 8; i++)
        il_fe[i] = ((uint32_t)I[i*4]<<24)|((uint32_t)I[i*4+1]<<16)
                  |((uint32_t)I[i*4+2]<<8)|(uint32_t)I[i*4+3];

    // Parse child_privkey_hex
    if (child_privkey_hex.size() != 64) return empty;
    fe cpk_fe;
    for (int i = 0; i < 8; i++) {
        uint32_t v = 0;
        for (int j = 0; j < 8; j++) {
            char c = child_privkey_hex[i*8+j];
            int n;
            if      (c>='0'&&c<='9') n=c-'0';
            else if (c>='a'&&c<='f') n=c-'a'+10;
            else if (c>='A'&&c<='F') n=c-'A'+10;
            else return empty;
            v = (v<<4)|(uint32_t)n;
        }
        cpk_fe[i] = v;
    }

    // parent_privkey = child_privkey - IL mod N
    fe parent_fe;
    sub_mod_n(cpk_fe, il_fe, parent_fe);
    if (fe_is_zero(parent_fe) || cmp_fe(parent_fe, N) >= 0) return empty;

    static const char HEX[] = "0123456789abcdef";
    char parent_hex[65]; parent_hex[64] = '\0';
    for (int i = 0; i < 8; i++) {
        uint32_t w = parent_fe[i];
        for (int j = 7; j >= 0; j--) { parent_hex[i*8+j] = HEX[w & 0xF]; w >>= 4; }
    }

    return brainwallet_from_privkey_hex(target_address, std::string(parent_hex, 64));
}

// ============================================================================
// WarpWallet key derivation
// privkey = scrypt(pass+"\x01", salt+"\x01", N=2^18, r=8, p=1) XOR
//           PBKDF2-SHA256(pass+"\x02", salt+"\x02", c=65536)
// ============================================================================
BrainwalletResult brainwallet_warpwallet(
    const std::string& target_address,
    const std::string& passphrase,
    const std::string& salt,
    uint64_t scrypt_n,
    uint32_t scrypt_r,
    uint32_t scrypt_p)
{
    BrainwalletResult empty;

    std::string p1 = passphrase + "\x01";
    std::string s1 = salt       + "\x01";
    std::string p2 = passphrase + "\x02";
    std::string s2 = salt       + "\x02";

    uint8_t key1[32] = {}, key2[32] = {};

    // Compute required memory: 2 * N * r * 128 bytes + 1MB margin
    uint64_t maxmem = 2ULL * scrypt_n * scrypt_r * 128ULL + 1024ULL * 1024ULL;

    // scrypt with caller-specified parameters
    int rc1 = EVP_PBE_scrypt(
        p1.c_str(), (size_t)p1.size(),
        (const unsigned char*)s1.c_str(), (size_t)s1.size(),
        scrypt_n, scrypt_r, scrypt_p,
        maxmem,
        key1, 32);
    if (rc1 <= 0) return empty;

    // PBKDF2-HMAC-SHA256(65536 iterations)
    int rc2 = PKCS5_PBKDF2_HMAC(
        p2.c_str(), (int)p2.size(),
        (const unsigned char*)s2.c_str(), (int)s2.size(),
        65536, EVP_sha256(), 32, key2);
    if (rc2 <= 0) return empty;

    // XOR the two keys
    uint8_t privkey[32];
    for (int i = 0; i < 32; i++) privkey[i] = key1[i] ^ key2[i];

    static const char HEX[] = "0123456789abcdef";
    char hex[65]; hex[64] = '\0';
    for (int i = 0; i < 32; i++) {
        hex[i*2]   = HEX[privkey[i] >> 4];
        hex[i*2+1] = HEX[privkey[i] & 0xF];
    }

    return brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
}

// ============================================================================
// Brainwallet SHA1 — privkey = SHA1(passphrase) padded to 32 bytes
// Tries both left-padding (12 zero bytes prefix) and right-padding (12 zero suffix).
// ============================================================================
BrainwalletResult brainwallet_sha1(
    const std::string& target_address,
    const std::string& passphrase)
{
    static const char HEX[] = "0123456789abcdef";

    uint8_t sha1_out[20];
    {
        unsigned int len = 20;
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
        EVP_DigestUpdate(ctx, passphrase.data(), passphrase.size());
        EVP_DigestFinal_ex(ctx, sha1_out, &len);
        EVP_MD_CTX_free(ctx);
    }

    // Variant 1: left-padded — 12 zero bytes + 20 SHA1 bytes
    {
        uint8_t prv[32] = {};
        memcpy(prv + 12, sha1_out, 20);
        char hex[65]; hex[64] = '\0';
        for (int i = 0; i < 32; i++) { hex[i*2] = HEX[prv[i]>>4]; hex[i*2+1] = HEX[prv[i]&0xF]; }
        BrainwalletResult r = brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
        if (!r.privkey_hex.empty()) return r;
    }
    // Variant 2: right-padded — 20 SHA1 bytes + 12 zero bytes
    {
        uint8_t prv[32] = {};
        memcpy(prv, sha1_out, 20);
        char hex[65]; hex[64] = '\0';
        for (int i = 0; i < 32; i++) { hex[i*2] = HEX[prv[i]>>4]; hex[i*2+1] = HEX[prv[i]&0xF]; }
        return brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
    }
}

// ============================================================================
// Brainwallet MD5 — privkey = MD5(passphrase) padded to 32 bytes
// Tries both left-padding (16 zero bytes prefix) and right-padding (16 zero suffix).
// ============================================================================
BrainwalletResult brainwallet_md5(
    const std::string& target_address,
    const std::string& passphrase)
{
    static const char HEX[] = "0123456789abcdef";

    uint8_t md5_out[16];
    {
        unsigned int len = 16;
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_DigestInit_ex(ctx, EVP_md5(), nullptr);
        EVP_DigestUpdate(ctx, passphrase.data(), passphrase.size());
        EVP_DigestFinal_ex(ctx, md5_out, &len);
        EVP_MD_CTX_free(ctx);
    }

    // Variant 1: left-padded — 16 zero bytes + 16 MD5 bytes
    {
        uint8_t prv[32] = {};
        memcpy(prv + 16, md5_out, 16);
        char hex[65]; hex[64] = '\0';
        for (int i = 0; i < 32; i++) { hex[i*2] = HEX[prv[i]>>4]; hex[i*2+1] = HEX[prv[i]&0xF]; }
        BrainwalletResult r = brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
        if (!r.privkey_hex.empty()) return r;
    }
    // Variant 2: right-padded — 16 MD5 bytes + 16 zero bytes
    {
        uint8_t prv[32] = {};
        memcpy(prv, md5_out, 16);
        char hex[65]; hex[64] = '\0';
        for (int i = 0; i < 32; i++) { hex[i*2] = HEX[prv[i]>>4]; hex[i*2+1] = HEX[prv[i]&0xF]; }
        return brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
    }
}

// ============================================================================
// Brainwallet HMAC — privkey = HMAC-SHA256(passphrase, "Bitcoin seed")
// ============================================================================
BrainwalletResult brainwallet_hmac(
    const std::string& target_address,
    const std::string& passphrase)
{
    static const char HEX[] = "0123456789abcdef";
    static const char KEY[] = "Bitcoin seed";

    uint8_t hmac_out[32];
    {
        unsigned int len = 32;
        HMAC(EVP_sha256(),
             KEY, (int)strlen(KEY),
             (const uint8_t*)passphrase.data(), (int)passphrase.size(),
             hmac_out, &len);
    }

    char hex[65]; hex[64] = '\0';
    for (int i = 0; i < 32; i++) { hex[i*2] = HEX[hmac_out[i]>>4]; hex[i*2+1] = HEX[hmac_out[i]&0xF]; }
    return brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
}

// ============================================================================
// Brainwallet Electrum v1 — privkey = SHA256(passphrase + passphrase)
// i.e. SHA256 of the passphrase concatenated with itself.
// ============================================================================
BrainwalletResult brainwallet_electrum_v1(
    const std::string& target_address,
    const std::string& passphrase)
{
    static const char HEX[] = "0123456789abcdef";

    std::string doubled = passphrase + passphrase;
    uint8_t sha_out[32];
    bw_sha256((const uint8_t*)doubled.data(), doubled.size(), sha_out);

    char hex[65]; hex[64] = '\0';
    for (int i = 0; i < 32; i++) { hex[i*2] = HEX[sha_out[i]>>4]; hex[i*2+1] = HEX[sha_out[i]&0xF]; }
    return brainwallet_from_privkey_hex(target_address, std::string(hex, 64));
}

// ============================================================================
// Privkey small brute force: for each d in [1, max_d], check if d*G.x == pubkey_x.
// pubkey_hex: 66-char compressed public key (02/03 + 32-byte x).
// ============================================================================
BrainwalletResult brainwallet_privkey_small(
    const std::string& target_address,
    const std::string& pubkey_hex,
    uint32_t max_d)
{
    BrainwalletResult empty;
    if (pubkey_hex.size() != 66) return empty;

    // Parse pubkey x-coordinate (bytes 1..32 of the 33-byte compressed key)
    uint8_t parity = 0;
    if      (pubkey_hex[0]=='0' && pubkey_hex[1]=='2') parity = 0;
    else if (pubkey_hex[0]=='0' && pubkey_hex[1]=='3') parity = 1;
    else return empty;

    fe pubkey_x = {};
    for (int i = 0; i < 8; i++) {
        uint32_t w = 0;
        for (int j = 0; j < 8; j++) {
            char c = pubkey_hex[2 + i*8 + j];
            int n;
            if      (c>='0'&&c<='9') n=c-'0';
            else if (c>='a'&&c<='f') n=c-'a'+10;
            else if (c>='A'&&c<='F') n=c-'A'+10;
            else return empty;
            w = (w<<4)|(uint32_t)n;
        }
        pubkey_x[i] = w;
    }

    // Walk d*G from d=1 up to max_d
    JacPoint P;
    memcpy(P.X, GX, sizeof(fe));
    memcpy(P.Y, GY, sizeof(fe));
    memset(P.Z, 0, sizeof(fe)); P.Z[7] = 1;
    P.infinity = false;

    const fe& Gx = *reinterpret_cast<const fe*>(GX);
    const fe& Gy = *reinterpret_cast<const fe*>(GY);
    static const char* HEXC = "0123456789abcdef";

    for (uint32_t d = 1; d <= max_d; d++) {
        if (jac_x_eq(P, pubkey_x)) {
            // Verify parity (y mod 2 == parity)
            // Get affine Y
            fe Zinv, Zinv2, Zinv3, Yaff;
            fe_inv(P.Z, Zinv);
            fe_mul(Zinv, Zinv, Zinv2);
            fe_mul(Zinv2, Zinv, Zinv3);
            fe_mul(P.Y, Zinv3, Yaff);
            uint32_t y_parity = Yaff[7] & 1;
            if (y_parity == parity) {
                // d is our private key
                fe d_fe = {};
                d_fe[7] = d;
                std::string d_hex;
                d_hex.reserve(64);
                for (int i = 0; i < 8; i++)
                    for (int j = 7; j >= 0; j--)
                        d_hex += HEXC[(d_fe[i] >> (j*4)) & 0xF];
                BrainwalletResult bwr = brainwallet_from_privkey_hex(target_address, d_hex);
                if (!bwr.privkey_hex.empty()) return bwr;
            }
        }
        JacPoint next;
        jac_add_affine(P, Gx, Gy, next);
        P = next;
    }
    return empty;
}
