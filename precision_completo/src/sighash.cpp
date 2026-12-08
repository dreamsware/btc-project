#include "sighash.h"
#include "blockchain.h"
#include <curl/curl.h>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

// ============================================================================
// SHA-256 (pure C, no OpenSSL)
// ============================================================================

static const uint32_t SHA256_K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t  buf[64];
    uint32_t buflen;
};

static inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_compress(uint32_t s[8], const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)b[i*4]<<24)|((uint32_t)b[i*4+1]<<16)|
               ((uint32_t)b[i*4+2]<<8)|(uint32_t)b[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
        w[i] = w[i-16]+s0+w[i-7]+s1;
    }
    uint32_t a=s[0],b2=s[1],c=s[2],d=s[3],e=s[4],f=s[5],g=s[6],h=s[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1  = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
        uint32_t ch  = (e&f)^(~e&g);
        uint32_t t1  = h+S1+ch+SHA256_K[i]+w[i];
        uint32_t S0  = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
        uint32_t maj = (a&b2)^(a&c)^(b2&c);
        uint32_t t2  = S0+maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b2; b2=a; a=t1+t2;
    }
    s[0]+=a; s[1]+=b2; s[2]+=c; s[3]+=d;
    s[4]+=e; s[5]+=f;  s[6]+=g; s[7]+=h;
}

static void sha256_init(Sha256Ctx& ctx) {
    ctx.state[0]=0x6a09e667; ctx.state[1]=0xbb67ae85;
    ctx.state[2]=0x3c6ef372; ctx.state[3]=0xa54ff53a;
    ctx.state[4]=0x510e527f; ctx.state[5]=0x9b05688c;
    ctx.state[6]=0x1f83d9ab; ctx.state[7]=0x5be0cd19;
    ctx.bitcount=0; ctx.buflen=0;
}

static void sha256_update(Sha256Ctx& ctx, const uint8_t* data, size_t len) {
    ctx.bitcount += (uint64_t)len * 8;
    while (len > 0) {
        uint32_t space = 64 - ctx.buflen;
        uint32_t take  = (uint32_t)(len < space ? len : space);
        memcpy(ctx.buf + ctx.buflen, data, take);
        ctx.buflen += take;
        data += take; len -= take;
        if (ctx.buflen == 64) { sha256_compress(ctx.state, ctx.buf); ctx.buflen = 0; }
    }
}

static void sha256_final(Sha256Ctx& ctx, uint8_t out[32]) {
    ctx.buf[ctx.buflen++] = 0x80;
    if (ctx.buflen > 56) {
        while (ctx.buflen < 64) ctx.buf[ctx.buflen++] = 0;
        sha256_compress(ctx.state, ctx.buf);
        ctx.buflen = 0;
    }
    while (ctx.buflen < 56) ctx.buf[ctx.buflen++] = 0;
    uint64_t bc = ctx.bitcount;
    for (int i = 0; i < 8; i++) ctx.buf[56+i] = (bc >> (56 - i*8)) & 0xff;
    sha256_compress(ctx.state, ctx.buf);
    for (int i = 0; i < 8; i++) {
        out[i*4+0]=(ctx.state[i]>>24)&0xff; out[i*4+1]=(ctx.state[i]>>16)&0xff;
        out[i*4+2]=(ctx.state[i]>> 8)&0xff; out[i*4+3]=(ctx.state[i]    )&0xff;
    }
}

static void sha256d(const uint8_t* data, size_t len, uint8_t out[32]) {
    Sha256Ctx ctx; uint8_t tmp[32];
    sha256_init(ctx); sha256_update(ctx, data, len); sha256_final(ctx, tmp);
    sha256_init(ctx); sha256_update(ctx, tmp, 32);   sha256_final(ctx, out);
}

// ============================================================================
// Hex utilities
// ============================================================================

static uint8_t hx(char c) {
    if (c>='0'&&c<='9') return (uint8_t)(c-'0');
    if (c>='a'&&c<='f') return (uint8_t)(c-'a'+10);
    if (c>='A'&&c<='F') return (uint8_t)(c-'A'+10);
    return 0;
}

static std::vector<uint8_t> from_hex(const std::string& s) {
    std::vector<uint8_t> v;
    if (s.size()%2) return v;
    v.reserve(s.size()/2);
    for (size_t i=0; i<s.size(); i+=2)
        v.push_back((uint8_t)((hx(s[i])<<4)|hx(s[i+1])));
    return v;
}

static std::string to_hex32(const uint8_t* d) {
    static const char* H = "0123456789abcdef";
    std::string r; r.reserve(64);
    for (int i=0; i<32; i++) { r+=H[d[i]>>4]; r+=H[d[i]&0xf]; }
    return r;
}

// ============================================================================
// Bitcoin varint
// ============================================================================

static uint64_t rd_vi(const uint8_t* b, size_t total, size_t& pos) {
    if (pos>=total) return 0;
    uint8_t f=b[pos++];
    if (f<0xfd) return f;
    if (f==0xfd) {
        if (pos+2>total) return 0;
        uint64_t v=(uint64_t)b[pos]|((uint64_t)b[pos+1]<<8); pos+=2; return v;
    }
    if (f==0xfe) {
        if (pos+4>total) return 0;
        uint64_t v=0; for(int i=0;i<4;i++) v|=(uint64_t)b[pos+i]<<(i*8); pos+=4; return v;
    }
    if (pos+8>total) return 0;
    uint64_t v=0; for(int i=0;i<8;i++) v|=(uint64_t)b[pos+i]<<(i*8); pos+=8; return v;
}

static void wr_vi(std::vector<uint8_t>& o, uint64_t v) {
    if (v<0xfd) { o.push_back((uint8_t)v); return; }
    if (v<=0xffff) { o.push_back(0xfd); o.push_back(v&0xff); o.push_back((v>>8)&0xff); return; }
    if (v<=0xffffffff) { o.push_back(0xfe); for(int i=0;i<4;i++) o.push_back((v>>(i*8))&0xff); return; }
    o.push_back(0xff); for(int i=0;i<8;i++) o.push_back((v>>(i*8))&0xff);
}

static void wr_le4(std::vector<uint8_t>& o, uint32_t v) {
    for(int i=0;i<4;i++) o.push_back((v>>(i*8))&0xff);
}
static void wr_le8(std::vector<uint8_t>& o, int64_t v) {
    for(int i=0;i<8;i++) o.push_back(((uint64_t)v>>(i*8))&0xff);
}

// ============================================================================
// TX parser (minimal, for sighash computation)
// ============================================================================

struct TxIn {
    uint8_t  prev_txid[32];  // LE as stored in raw TX
    uint32_t prev_vout;
    std::vector<uint8_t> script;
    uint32_t sequence;
    std::vector<std::vector<uint8_t>> witness;
};

struct TxOut {
    int64_t value;
    std::vector<uint8_t> script;
};

struct ParsedTx {
    int32_t  version;
    bool     segwit;
    std::vector<TxIn>  vin;
    std::vector<TxOut> vout;
    uint32_t locktime;
};

static ParsedTx parse_tx_sh(const std::vector<uint8_t>& raw) {
    ParsedTx tx{}; tx.segwit=false; tx.version=0; tx.locktime=0;
    const uint8_t* d=raw.data(); size_t total=raw.size(), pos=0;

    if (pos+4>total) return tx;
    tx.version=(int32_t)((uint32_t)d[pos]|(uint32_t)d[pos+1]<<8|
                          (uint32_t)d[pos+2]<<16|(uint32_t)d[pos+3]<<24);
    pos+=4;

    if (pos+2<=total && d[pos]==0x00 && d[pos+1]==0x01) { tx.segwit=true; pos+=2; }

    uint64_t nin=rd_vi(d,total,pos);
    if (nin==0||nin>100000) return tx;
    tx.vin.resize((size_t)nin);
    for (auto& in : tx.vin) {
        if (pos+36>total) return tx;
        memcpy(in.prev_txid, d+pos, 32); pos+=32;
        in.prev_vout=(uint32_t)d[pos]|(uint32_t)d[pos+1]<<8|
                     (uint32_t)d[pos+2]<<16|(uint32_t)d[pos+3]<<24; pos+=4;
        uint64_t sl=rd_vi(d,total,pos);
        if (pos+sl>total) return tx;
        in.script.assign(d+pos, d+pos+sl); pos+=(size_t)sl;
        if (pos+4>total) return tx;
        in.sequence=(uint32_t)d[pos]|(uint32_t)d[pos+1]<<8|
                    (uint32_t)d[pos+2]<<16|(uint32_t)d[pos+3]<<24; pos+=4;
    }

    uint64_t nout=rd_vi(d,total,pos);
    if (nout>1000000) return tx;
    tx.vout.resize((size_t)nout);
    for (auto& out : tx.vout) {
        if (pos+8>total) return tx;
        out.value=0; for(int i=0;i<8;i++) out.value|=(int64_t)d[pos+i]<<(i*8); pos+=8;
        uint64_t sl=rd_vi(d,total,pos);
        if (pos+sl>total) return tx;
        out.script.assign(d+pos, d+pos+sl); pos+=(size_t)sl;
    }

    if (tx.segwit) {
        for (auto& in : tx.vin) {
            uint64_t si=rd_vi(d,total,pos);
            in.witness.resize((size_t)si);
            for (auto& item : in.witness) {
                uint64_t il=rd_vi(d,total,pos);
                if (pos+il>total) return tx;
                item.assign(d+pos, d+pos+il); pos+=(size_t)il;
            }
        }
    }

    if (pos+4<=total)
        tx.locktime=(uint32_t)d[pos]|(uint32_t)d[pos+1]<<8|
                    (uint32_t)d[pos+2]<<16|(uint32_t)d[pos+3]<<24;
    return tx;
}

// ============================================================================
// HTTP GET helper (local to this TU)
// ============================================================================

static size_t sh_write_cb(void* ptr, size_t sz, size_t nm, void* ud) {
    size_t total=sz*nm;
    static_cast<std::string*>(ud)->append(static_cast<char*>(ptr), total);
    return total;
}

static bool sh_http_get(const std::string& url, std::string& resp, CURL* reuse, long timeout=20) {
    CURL* c = reuse ? reuse : curl_easy_init();
    if (!c) return false;
    resp.clear();
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sh_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Precision/1.0");
    CURLcode rc=curl_easy_perform(c);
    long code=0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (!reuse) curl_easy_cleanup(c);
    return (rc==CURLE_OK && code==200);
}

// ============================================================================
// JSON helper: extract vout[n].scriptpubkey and vout[n].value
// from mempool.space /api/tx/{txid} JSON response
// ============================================================================

static bool extract_vout_entry(const std::string& json, int n,
                                std::string& scriptpubkey, int64_t& value) {
    scriptpubkey.clear(); value=0;

    // Find "vout" key whose value is an array (skip "vout":0 entries inside vin)
    size_t search=0, arr_start=std::string::npos;
    while (search < json.size()) {
        size_t kp=json.find("\"vout\"", search);
        if (kp==std::string::npos) break;
        size_t cp=json.find(':', kp+6);
        if (cp==std::string::npos) break;
        size_t vp=cp+1;
        while (vp<json.size() && (json[vp]==' '||json[vp]=='\t'||json[vp]=='\n'||json[vp]=='\r')) vp++;
        if (vp<json.size() && json[vp]=='[') { arr_start=vp; break; }
        search=kp+6;
    }
    if (arr_start==std::string::npos) return false;

    // Walk the array to find the n-th top-level object
    int depth=0, obj_idx=0;
    size_t obj_start=std::string::npos;
    bool in_str=false, esc=false;

    for (size_t i=arr_start+1; i<json.size(); i++) {
        char c=json[i];
        if (esc) { esc=false; continue; }
        if (c=='\\'&&in_str) { esc=true; continue; }
        if (c=='"') { in_str=!in_str; continue; }
        if (in_str) continue;

        if (depth==0 && c==']') break;  // end of vout array

        if (c=='{') {
            if (depth==0 && obj_idx==n) obj_start=i;
            depth++;
        } else if (c=='}') {
            depth--;
            if (depth==0) {
                if (obj_idx==n && obj_start!=std::string::npos) {
                    std::string obj=json.substr(obj_start, i-obj_start+1);

                    // Extract "scriptpubkey" (exact key, not _asm/_type/_address)
                    {
                        size_t p=0;
                        while (p<obj.size()) {
                            size_t kpos=obj.find("\"scriptpubkey\"", p);
                            if (kpos==std::string::npos) break;
                            size_t cp2=obj.find(':', kpos+14);
                            if (cp2==std::string::npos) break;
                            size_t vp2=cp2+1;
                            while (vp2<obj.size()&&(obj[vp2]==' '||obj[vp2]=='\t')) vp2++;
                            if (vp2<obj.size()&&obj[vp2]=='"') {
                                vp2++;
                                size_t ep=obj.find('"', vp2);
                                if (ep!=std::string::npos) { scriptpubkey=obj.substr(vp2, ep-vp2); break; }
                            }
                            p=kpos+14;
                        }
                    }

                    // Extract "value"
                    {
                        size_t p=obj.find("\"value\"");
                        if (p!=std::string::npos) {
                            size_t cp2=obj.find(':', p+7);
                            if (cp2!=std::string::npos) {
                                size_t vp2=cp2+1;
                                while (vp2<obj.size()&&(obj[vp2]==' '||obj[vp2]=='\t')) vp2++;
                                std::string ns;
                                while (vp2<obj.size()&&obj[vp2]>='0'&&obj[vp2]<='9') ns+=obj[vp2++];
                                if (!ns.empty()) value=(int64_t)std::stoull(ns);
                            }
                        }
                    }
                    return true;
                }
                obj_idx++;
                obj_start=std::string::npos;
            }
        } else if (c=='[') {
            depth++;
        } else if (c==']' && depth>0) {
            depth--;
        }
    }
    return false;
}

// ============================================================================
// BIP143 sighash — SegWit P2WPKH (SIGHASH_ALL)
// prevout scriptPubKey must be "0014<40-hex-chars>" (P2WPKH)
// ============================================================================

static std::string bip143_sighash(const ParsedTx& tx, int idx,
                                   const std::string& spk_hex,
                                   int64_t amount, uint8_t sht) {
    // Extract 20-byte hash160 from "0014<40 hex>"
    if (spk_hex.size() < 44 || spk_hex.substr(0,4) != "0014") return "";
    auto h160=from_hex(spk_hex.substr(4,40));
    if (h160.size()!=20) return "";

    std::vector<uint8_t> pre;

    // 1. nVersion
    wr_le4(pre, (uint32_t)tx.version);

    // 2. hashPrevouts = SHA256d(all outpoints)
    {
        std::vector<uint8_t> buf;
        for (const auto& in : tx.vin) {
            buf.insert(buf.end(), in.prev_txid, in.prev_txid+32);
            wr_le4(buf, in.prev_vout);
        }
        uint8_t h[32]; sha256d(buf.data(), buf.size(), h);
        pre.insert(pre.end(), h, h+32);
    }

    // 3. hashSequence = SHA256d(all sequences)
    {
        std::vector<uint8_t> buf;
        for (const auto& in : tx.vin) wr_le4(buf, in.sequence);
        uint8_t h[32]; sha256d(buf.data(), buf.size(), h);
        pre.insert(pre.end(), h, h+32);
    }

    // 4. outpoint of this input
    pre.insert(pre.end(), tx.vin[idx].prev_txid, tx.vin[idx].prev_txid+32);
    wr_le4(pre, tx.vin[idx].prev_vout);

    // 5. scriptCode for P2WPKH: 0x19 76 a9 14 <hash160> 88 ac
    pre.push_back(0x19);  // script length = 25
    pre.push_back(0x76);  // OP_DUP
    pre.push_back(0xa9);  // OP_HASH160
    pre.push_back(0x14);  // OP_PUSH20
    pre.insert(pre.end(), h160.begin(), h160.end());
    pre.push_back(0x88);  // OP_EQUALVERIFY
    pre.push_back(0xac);  // OP_CHECKSIG

    // 6. value of the output spent (8-byte LE)
    wr_le8(pre, amount);

    // 7. nSequence of this input
    wr_le4(pre, tx.vin[idx].sequence);

    // 8. hashOutputs = SHA256d(all outputs)
    {
        std::vector<uint8_t> buf;
        for (const auto& out : tx.vout) {
            wr_le8(buf, out.value);
            wr_vi(buf, out.script.size());
            buf.insert(buf.end(), out.script.begin(), out.script.end());
        }
        uint8_t h[32]; sha256d(buf.data(), buf.size(), h);
        pre.insert(pre.end(), h, h+32);
    }

    // 9. nLocktime
    wr_le4(pre, tx.locktime);

    // 10. sighash type (4-byte LE)
    wr_le4(pre, (uint32_t)sht);

    uint8_t z[32]; sha256d(pre.data(), pre.size(), z);
    return to_hex32(z);
}

// ============================================================================
// Legacy P2PKH sighash (SIGHASH_ALL)
// prev_spk_hex: scriptPubKey of the output being spent ("76a914...88ac")
// ============================================================================

static std::string legacy_sighash(const ParsedTx& tx, int idx,
                                   const std::string& prev_spk_hex,
                                   uint8_t sht) {
    auto prev_script=from_hex(prev_spk_hex);

    std::vector<uint8_t> ser;
    wr_le4(ser, (uint32_t)tx.version);

    wr_vi(ser, tx.vin.size());
    for (size_t i=0; i<tx.vin.size(); i++) {
        ser.insert(ser.end(), tx.vin[i].prev_txid, tx.vin[i].prev_txid+32);
        wr_le4(ser, tx.vin[i].prev_vout);
        if ((int)i==idx) {
            wr_vi(ser, prev_script.size());
            ser.insert(ser.end(), prev_script.begin(), prev_script.end());
        } else {
            ser.push_back(0x00);  // empty scriptSig
        }
        wr_le4(ser, tx.vin[i].sequence);
    }

    wr_vi(ser, tx.vout.size());
    for (const auto& out : tx.vout) {
        wr_le8(ser, out.value);
        wr_vi(ser, out.script.size());
        ser.insert(ser.end(), out.script.begin(), out.script.end());
    }

    wr_le4(ser, tx.locktime);
    wr_le4(ser, (uint32_t)sht);  // sighash type appended for hashing

    uint8_t z[32]; sha256d(ser.data(), ser.size(), z);
    return to_hex32(z);
}

// ============================================================================
// compute_z_for_input — public API
// ============================================================================

std::string compute_z_for_input(const std::string& rawtx_hex,
                                 int               input_idx,
                                 uint8_t           sighash_type,
                                 CURL*             curl) {
    if (rawtx_hex.size() < 20 || rawtx_hex.size()%2 != 0) return "";

    auto raw = from_hex(rawtx_hex);
    if (raw.empty()) return "";

    ParsedTx tx = parse_tx_sh(raw);
    if (tx.vin.empty() || input_idx < 0 || input_idx >= (int)tx.vin.size()) return "";

    const TxIn& in = tx.vin[input_idx];

    // Build display txid of previous TX (reverse byte order: LE → big-endian display)
    char prev_txid_hex[65];
    for (int i=0; i<32; i++)
        snprintf(prev_txid_hex + i*2, 3, "%02x", in.prev_txid[31-i]);
    prev_txid_hex[64] = '\0';

    // Query previous TX to get prevout scriptPubKey + value (API rotation)
    std::string url = blockchain_api_base() + "/tx/" + prev_txid_hex;

    bool own = (curl == nullptr);
    CURL* h = own ? curl_easy_init() : curl;
    if (!h) return "";

    std::string response;
    bool ok = sh_http_get(url, response, h, 20);
    if (own) curl_easy_cleanup(h);

    if (!ok || response.empty()) return "";

    std::string spk_hex;
    int64_t prevout_value = 0;
    if (!extract_vout_entry(response, (int)in.prev_vout, spk_hex, prevout_value)) return "";
    if (spk_hex.empty()) return "";

    // Detect script type and compute sighash
    bool is_p2wpkh = (spk_hex.size()==44 && spk_hex.substr(0,4)=="0014");
    bool is_p2pkh  = (spk_hex.size()==50 && spk_hex.substr(0,6)=="76a914"
                      && spk_hex.substr(46)=="88ac");

    if (is_p2wpkh && tx.segwit)
        return bip143_sighash(tx, input_idx, spk_hex, prevout_value, sighash_type);

    if (is_p2pkh)
        return legacy_sighash(tx, input_idx, spk_hex, sighash_type);

    return "";  // unsupported script type
}

// ============================================================================
// compute_z_all_inputs — batch Z computation with prevout deduplication
// ============================================================================

std::map<int,std::string> compute_z_all_inputs(
    const std::string& rawtx_hex,
    uint8_t            sighash_type,
    CURL*              curl)
{
    std::map<int,std::string> result;
    if (rawtx_hex.size() < 20 || rawtx_hex.size() % 2 != 0) return result;

    auto raw = from_hex(rawtx_hex);
    ParsedTx tx = parse_tx_sh(raw);
    if (tx.vin.empty()) return result;

    bool own = (curl == nullptr);
    CURL* h = own ? curl_easy_init() : curl;
    if (!h) return result;

    // prevout_cache[prev_txid_hex][vout_idx] = {spk_hex, value}
    std::map<std::string, std::map<int, std::pair<std::string,int64_t>>> prevout_cache;

    for (int i = 0; i < (int)tx.vin.size(); i++) {
        const TxIn& in = tx.vin[i];
        char prev_txid_hex[65];
        for (int b = 0; b < 32; b++)
            snprintf(prev_txid_hex + b*2, 3, "%02x", in.prev_txid[31-b]);
        prev_txid_hex[64] = '\0';
        std::string ptxid(prev_txid_hex);

        // Fetch prevout tx solo se non già in cache (API rotation)
        if (!prevout_cache.count(ptxid)) {
            std::string url = blockchain_api_base() + "/tx/" + ptxid;
            std::string response;
            sh_http_get(url, response, h, 20);
            auto& vouts = prevout_cache[ptxid];
            for (int vi = 0; vi < 10000; vi++) {
                std::string spk; int64_t val = 0;
                if (!extract_vout_entry(response, vi, spk, val)) break;
                vouts[vi] = {spk, val};
            }
        }

        const auto& vouts = prevout_cache[ptxid];
        auto vit = vouts.find((int)in.prev_vout);
        if (vit == vouts.end()) continue;
        const std::string& spk_hex = vit->second.first;
        int64_t            value   = vit->second.second;
        if (spk_hex.empty()) continue;

        bool is_p2wpkh = (spk_hex.size()==44 && spk_hex.substr(0,4)=="0014");
        bool is_p2pkh  = (spk_hex.size()==50 && spk_hex.substr(0,6)=="76a914"
                          && spk_hex.substr(46)=="88ac");
        std::string z;
        if      (is_p2wpkh && tx.segwit) z = bip143_sighash(tx, i, spk_hex, value, sighash_type);
        else if (is_p2pkh)               z = legacy_sighash(tx, i, spk_hex, sighash_type);
        if (!z.empty()) result[i] = z;
    }

    if (own) curl_easy_cleanup(h);
    return result;
}
