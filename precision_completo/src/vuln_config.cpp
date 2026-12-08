#include "vuln_config.h"
#include <fstream>
#include <string>
#include <cctype>

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    return s.substr(a, b - a + 1);
}

VulnConfig load_vuln_config(const std::string& path) {
    VulnConfig cfg;
    std::ifstream ifs(path);
    if (!ifs.is_open()) return cfg;

    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));
        bool enabled = (val == "1");

        if      (key == "PHANTOM_SIG")           cfg.phantom_sig           = enabled;
        else if (key == "DESERIALIZE_SIG")        cfg.deserialize_sig       = enabled;
        else if (key == "SIGHASH_SINGLE_BUG")     cfg.sighash_single_bug    = enabled;
        else if (key == "LOW_S")                  cfg.low_s                 = enabled;
        else if (key == "WEAK_R")                 cfg.weak_r                = enabled;
        else if (key == "NONCE_REUSE")            cfg.nonce_reuse           = enabled;
        else if (key == "ANDROID_SECURERANDOM")   cfg.android_securerandom  = enabled;
        else if (key == "DUPLICATE_Z_CROSS")      cfg.duplicate_z_cross     = enabled;
        else if (key == "RANGE_NONCE_KZ")         cfg.range_nonce_kz        = enabled;
        else if (key == "K_EQUALS_D")             cfg.k_equals_d            = enabled;
        else if (key == "RANGE_NONCE_KZP")        cfg.range_nonce_kzp       = enabled;
        else if (key == "K_XOR_Z")                cfg.k_xor_z               = enabled;
        else if (key == "K_PLUS_D")               cfg.k_plus_d              = enabled;
        else if (key == "K_MUL_D")                cfg.k_mul_d               = enabled;
        else if (key == "BIP32_PARENT_LEAK")      cfg.bip32_parent_leak     = enabled;
        else if (key == "MINI_PRIVATE_KEY")       cfg.mini_private_key      = enabled;
        else if (key == "BRAINWALLET_SHA256")     cfg.brainwallet_sha256    = enabled;
        else if (key == "BRAINWALLET_SHA256x2")   cfg.brainwallet_sha256x2  = enabled;
        else if (key == "K_SEQUENTIAL")           cfg.k_sequential          = enabled;
        else if (key == "WARPWALLET")             cfg.warpwallet            = enabled;
        else if (key == "K_TIMESTAMP")            cfg.k_timestamp           = enabled;
        else if (key == "CROSSCHAIN_ETH")         cfg.crosschain_eth        = enabled;
        else if (key == "WEAK_R_LATTICE")         cfg.weak_r_lattice        = enabled;
        else if (key == "K_FROM_LCG")             cfg.k_from_lcg            = enabled;
        else if (key == "JACOBIAN_COORD")         cfg.jacobian_coord        = enabled;
        else if (key == "K_FROM_MT")              cfg.k_from_mt             = enabled;
        else if (key == "PARTIAL_NONCE_LATTICE")  cfg.partial_nonce_lattice = enabled;
        else if (key == "WEAK_R_BSGS")            cfg.weak_r_bsgs           = enabled;
        else if (key == "K_EQUALS_NEG_Z")        cfg.k_equals_neg_z        = enabled;
        else if (key == "K_EQUALS_NEG_D")        cfg.k_equals_neg_d        = enabled;
        else if (key == "R_EQUALS_S")            cfg.r_equals_s            = enabled;
        else if (key == "K_FROM_R")              cfg.k_from_r              = enabled;
        else if (key == "S_EQUALS_R_INV")        cfg.s_equals_r_inv        = enabled;
        else if (key == "BRAINWALLET_SHA1")      cfg.brainwallet_sha1      = enabled;
        else if (key == "BRAINWALLET_MD5")       cfg.brainwallet_md5       = enabled;
        else if (key == "BRAINWALLET_HMAC")      cfg.brainwallet_hmac      = enabled;
        else if (key == "BRAINWALLET_ELECTRUM")  cfg.brainwallet_electrum  = enabled;
        else if (key == "K_FROM_XORSHIFT")       cfg.k_from_xorshift       = enabled;
        else if (key == "PRIVKEY_SMALL")         cfg.privkey_small         = enabled;
        else if (key == "DEBIAN_WEAK_KEY")       cfg.debian_weak_key       = enabled;
        else if (key == "SAME_K_DIFF_HASHTYPE")  cfg.same_k_diff_hashtype  = enabled;
        else if (key == "SCHNORR_NONCE_REUSE")   cfg.schnorr_nonce_reuse   = enabled;
        else if (key == "PADDING_ORACLE")         cfg.padding_oracle        = enabled;
        else if (key == "GAUSS_JACOBI")           cfg.gauss_jacobi          = enabled;
        else if (key == "BTC_RECOVER")            cfg.btc_recover           = enabled;
        else if (key == "POHLIG_HELLMAN")         cfg.pohlig_hellman        = enabled;
        else if (key == "WHITEBOX")               cfg.whitebox              = enabled;
        else if (key == "FAULT_INJECTION")        cfg.fault_injection       = enabled;
        else if (key == "SCALAR_TIMING")          cfg.scalar_timing         = enabled;
        else if (key == "QUANTUM_ESTIMATE")       cfg.quantum_estimate      = enabled;
        else if (key == "VECTOR76")               cfg.vector76              = enabled;
        else if (key == "DUST_TRACKING")          cfg.dust_tracking         = enabled;
    }
    return cfg;
}

void write_default_vuln_config(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "w");
    if (!fp) return;
    fprintf(fp,
"PHANTOM_SIG=1\n"
"#TEMPO: <1ms\n"
"#Nome: Phantom/NULL Signature - r o s uguale a zero\n"
"\n"
"DESERIALIZE_SIG=1\n"
"#TEMPO: <1ms\n"
"#Nome: DeserializeSignature - DER encoding non valido\n"
"\n"
"SIGHASH_SINGLE_BUG=1\n"
"#TEMPO: <1ms\n"
"#Nome: SIGHASH_SINGLE Bug - z fisso 0x01 (Bitcoin Core < 0.6.0)\n"
"\n"
"LOW_S=1\n"
"#TEMPO: <1ms\n"
"#Nome: Low S / Malleabilita firma - s > n/2\n"
"\n"
"WEAK_R=1\n"
"#TEMPO: <1ms\n"
"#Nome: Weak R Detection - R con zero bit iniziali (nonce piccolo)\n"
"\n"
"NONCE_REUSE=1\n"
"#TEMPO: <1ms\n"
"#Nome: Nonce Reuse - stessa k/R in >= 2 transazioni (key recovery)\n"
"\n"
"ANDROID_SECURERANDOM=1\n"
"#TEMPO: <1ms\n"
"#Nome: Android SecureRandom Bug (2013) - R duplicato stesso wallet\n"
"\n"
"DUPLICATE_Z_CROSS=0\n"
"#TEMPO: <1ms\n"
"#Nome: Z Duplicato Cross-Address - stesso sighash su indirizzi diversi\n"
"\n"
"RANGE_NONCE_KZ=1\n"
"#TEMPO: <1ms per firma\n"
"#Nome: Range Nonce k=z - nonce uguale al sighash (key recovery)\n"
"\n"
"K_EQUALS_D=1\n"
"#TEMPO: <1ms per firma\n"
"#Nome: k=d - nonce uguale alla chiave privata (key recovery)\n"
"\n"
"RANGE_NONCE_KZP=1\n"
"#TEMPO: <5ms\n"
"#Nome: Range Nonce k=Zh128||dh128 - sistema algebrico 2x2 (key recovery)\n"
"\n"
"K_XOR_Z=0\n"
"#TEMPO: <5ms per coppia\n"
"#Nome: k=d XOR z - pattern XOR tra nonce e sighash\n"
"\n"
"K_PLUS_D=0\n"
"#TEMPO: <5ms per coppia\n"
"#Nome: k=z+d mod n - pattern lineare nonce/chiave\n"
"\n"
"K_MUL_D=0\n"
"#TEMPO: <5ms per coppia\n"
"#Nome: k=z*d mod n - pattern moltiplicativo nonce/chiave\n"
"\n"
"BIP32_PARENT_LEAK=0\n"
"#TEMPO: <1ms (richiede xpub + child privkey esterni)\n"
"#Nome: BIP32 Parent Key Leak - xpub + child privkey espone parent\n"
"\n"
"MINI_PRIVATE_KEY=1\n"
"#TEMPO: <1s\n"
"#Nome: Mini Private Key (formato Casascius) - SHA256 check byte\n"
"\n"
"BRAINWALLET_SHA256=1\n"
"#TEMPO: 1-30s (dipende da wordlist)\n"
"#Nome: Brainwallet SHA256 - privkey = SHA256(passphrase)\n"
"\n"
"BRAINWALLET_SHA256x2=1\n"
"#TEMPO: 1-30s\n"
"#Nome: Brainwallet doppio SHA256 - privkey = SHA256(SHA256(passphrase))\n"
"\n"
"K_SEQUENTIAL=1\n"
"#TEMPO: 30s-5min (k=1..1048576 su CPU)\n"
"#Nome: k Sequenziale - nonce piccolo o incrementale (brute force k=1..2^20)\n"
"\n"
"WARPWALLET=0\n"
"#TEMPO: 5-60min per frase (scrypt pesante)\n"
"#Nome: WarpWallet - passphrase + salt via scrypt/pbkdf2\n"
"\n"
"K_TIMESTAMP=0\n"
"#TEMPO: 5-60min (brute force seed Unix timestamp 32-bit)\n"
"#Nome: k da Timestamp - seed PRNG basato su Unix epoch\n"
"\n"
"CROSSCHAIN_ETH=0\n"
"#TEMPO: 5-30min (richiede API Ethereum)\n"
"#Nome: Cross-Chain Ethereum - stessa chiave privata su BTC + ETH\n"
"\n"
"WEAK_R_LATTICE=0\n"
"#TEMPO: 10-60min (LLL reduction, richiede >= 3 firme WEAK_R)\n"
"#Nome: WEAK_R + Lattice Attack LLL - key recovery da nonce piccolo\n"
"\n"
"K_FROM_LCG=0\n"
"#TEMPO: 5-30min (Linear Congruential PRNG recovery)\n"
"#Nome: k da LCG - nonce da generatore lineare congruente\n"
"\n"
"JACOBIAN_COORD=0\n"
"#TEMPO: variabile (richiede coppie firme anomale specifiche)\n"
"#Nome: Jacobian Coordinate Manipulation - bug implementazione curva ellittica\n"
"\n"
"K_FROM_MT=0\n"
"#TEMPO: ore (Mersenne Twister, richiede >= 624 output nonce)\n"
"#Nome: k da Mersenne Twister MT19937 - recupero stato PRNG\n"
"\n"
"PARTIAL_NONCE_LATTICE=0\n"
"#TEMPO: ore (BKZ reduction, richiede molte firme con bias parziale)\n"
"#Nome: Partial Nonce Exposure + Lattice Attack BKZ\n"
"\n"
"WEAK_R_BSGS=1\n"
"#TEMPO: 1-60s (BSGS k<2^36, GPU baby steps + CPU giant steps)\n"
"#Nome: WEAK_R + Baby-Step Giant-Step - nonce recovery k<2^(2*b)\n"
"\n"
"K_EQUALS_NEG_Z=1\n"
"#TEMPO: <1ms\n"
"#Nome: k=-z mod n - nonce uguale al negato del sighash (key recovery)\n"
"\n"
"K_EQUALS_NEG_D=1\n"
"#TEMPO: <1ms\n"
"#Nome: k=-d mod n - nonce uguale al negato della chiave privata\n"
"\n"
"R_EQUALS_S=1\n"
"#TEMPO: <1ms\n"
"#Nome: r=s - firma simmetrica (nonce strutturato, anomalia statistica)\n"
"\n"
"K_FROM_R=1\n"
"#TEMPO: <1ms\n"
"#Nome: k=r - nonce uguale al proprio valore R (fixed-point ECDSA)\n"
"\n"
"S_EQUALS_R_INV=1\n"
"#TEMPO: <1ms\n"
"#Nome: s=r^-1 mod n - firma inversa (anomalia algebrica)\n"
"\n"
"BRAINWALLET_SHA1=1\n"
"#TEMPO: 1-30s (dipende da wordlist)\n"
"#Nome: Brainwallet SHA1 - privkey = SHA1(passphrase) con padding a 32 byte\n"
"\n"
"BRAINWALLET_MD5=1\n"
"#TEMPO: 1-30s (dipende da wordlist)\n"
"#Nome: Brainwallet MD5 - privkey = MD5(passphrase) con padding a 32 byte\n"
"\n"
"BRAINWALLET_HMAC=1\n"
"#TEMPO: 1-30s (dipende da wordlist)\n"
"#Nome: Brainwallet HMAC-SHA256 - privkey = HMAC-SHA256(pass, 'Bitcoin seed')\n"
"\n"
"BRAINWALLET_ELECTRUM=1\n"
"#TEMPO: 1-30s (dipende da wordlist)\n"
"#Nome: Brainwallet Electrum v1 - privkey = SHA256(passphrase+passphrase)\n"
"\n"
"K_FROM_XORSHIFT=0\n"
"#TEMPO: ore (GPU brute force XorShift32/64)\n"
"#Nome: k da XorShift - nonce da XorShift32 o XorShift64 PRNG\n"
"\n"
"PRIVKEY_SMALL=1\n"
"#TEMPO: 30s-5min (brute force d=1..2^20 su CPU)\n"
"#Nome: Chiave privata piccola - d < 2^20 brute force da pubkey\n"
"\n"
"DEBIAN_WEAK_KEY=0\n"
"#TEMPO: <1s (lookup lista chiavi deboli CVE-2008-0166)\n"
"#Nome: Debian Weak Key (CVE-2008-0166) - OpenSSL Debian/Ubuntu 2006-2008\n"
"\n"
"SAME_K_DIFF_HASHTYPE=1\n"
"#TEMPO: <1ms\n"
"#Nome: Stesso nonce, SIGHASH diverso - nonce riusato tra SIGHASH_ALL/NONE/etc\n"
"\n"
"SCHNORR_NONCE_REUSE=0\n"
"#TEMPO: <1ms\n"
"#Nome: Schnorr/Taproot Nonce Reuse - stesso nonce in firme P2TR (BIP340)\n"
"\n"
"PADDING_ORACLE=1\n"
"#TEMPO: <1ms\n"
"#Nome: Padding Oracle Attack - DER anomalie e pattern CBC/PKCS7 nelle firme\n"
"\n"
"GAUSS_JACOBI=1\n"
"#TEMPO: <1s (coppie di firme con delta nonce piccolo)\n"
"#Nome: Gauss-Jacobi Method - recupero chiave da coppie firme con nonce consecutivo\n"
"\n"
"BTC_RECOVER=1\n"
"#TEMPO: <5s (BIP39 seed comuni + mutazioni passphrase)\n"
"#Nome: BTCRecover - derivazione BIP39 con passphrase comuni e seed semplici\n"
"\n"
"POHLIG_HELLMAN=1\n"
"#TEMPO: 30s-5min (BSGS esteso k<2^42, richiede firma WEAK_R >= 21 bit)\n"
"#Nome: Pohlig-Hellman BSGS esteso - discrete log k<2^42 su GPU\n"
"\n"
"WHITEBOX=1\n"
"#TEMPO: <1ms (analisi statistica bias nonce)\n"
"#Nome: White-Box HNP Analysis - rilevamento bias nonce e fattibilita attacco reticolo\n"
"\n"
"FAULT_INJECTION=1\n"
"#TEMPO: <1ms (confronto bit-flip tra firme)\n"
"#Nome: Fault Injection Detection - Rowhammer bit-flip pattern in r/s\n"
"\n"
"SCALAR_TIMING=1\n"
"#TEMPO: <1ms (analisi clustering valori R)\n"
"#Nome: Scalar Timing / ScalarVenom - leak timing da moltiplicazione scalare\n"
"\n"
"QUANTUM_ESTIMATE=1\n"
"#TEMPO: <1ms (stima teorica)\n"
"#Nome: Quantum Attack Estimate - Shor/Grover risorse computazionali\n"
"\n"
"VECTOR76=1\n"
"#TEMPO: <5s (fetch raw tx + parse nSequence/locktime)\n"
"#Nome: Vector76 Double-Spend - rilevamento RBF + locktime anomalo\n"
"\n"
"DUST_TRACKING=1\n"
"#TEMPO: <2s (query API blockchain)\n"
"#Nome: Dust Tracking Attack - UTXO polvere per deanonimizzazione\n"
    );
    fclose(fp);
}
