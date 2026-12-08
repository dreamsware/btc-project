#include "bech32.h"
#include <algorithm>
#include <cstring>

namespace {

const char* BECH32_CHARSET = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

uint32_t bech32_polymod(const std::vector<uint8_t>& values) {
    const uint32_t GEN[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    uint32_t chk = 1;
    for (uint8_t v : values) {
        uint32_t b = chk >> 25;
        chk = ((chk & 0x1ffffff) << 5) ^ v;
        for (int i = 0; i < 5; i++) {
            if ((b >> i) & 1) chk ^= GEN[i];
        }
    }
    return chk;
}

std::vector<uint8_t> bech32_hrp_expand(const std::string& hrp) {
    std::vector<uint8_t> ret;
    for (char c : hrp) ret.push_back(c >> 5);
    ret.push_back(0);
    for (char c : hrp) ret.push_back(c & 31);
    return ret;
}

bool bech32_verify_checksum(const std::string& hrp, const std::vector<uint8_t>& data, uint32_t target) {
    auto exp = bech32_hrp_expand(hrp);
    exp.insert(exp.end(), data.begin(), data.end());
    return bech32_polymod(exp) == target;
}

std::vector<uint8_t> bech32_create_checksum(const std::string& hrp, const std::vector<uint8_t>& data, uint32_t target) {
    auto values = bech32_hrp_expand(hrp);
    values.insert(values.end(), data.begin(), data.end());
    for (int i = 0; i < 6; i++) values.push_back(0);
    uint32_t polymod = bech32_polymod(values) ^ target;
    std::vector<uint8_t> ret(6);
    for (int i = 0; i < 6; i++)
        ret[i] = (polymod >> (5 * (5 - i))) & 31;
    return ret;
}

// Convert 8-bit groups to 5-bit groups
bool convert_bits(std::vector<uint8_t>& out, const uint8_t* in, size_t in_len,
                  int from_bits, int to_bits, bool pad) {
    int acc = 0;
    int bits = 0;
    int maxv = (1 << to_bits) - 1;
    for (size_t i = 0; i < in_len; i++) {
        int value = in[i];
        if (value < 0 || (value >> from_bits)) return false;
        acc = (acc << from_bits) | value;
        bits += from_bits;
        while (bits >= to_bits) {
            bits -= to_bits;
            out.push_back((acc >> bits) & maxv);
        }
    }
    if (pad) {
        if (bits > 0) out.push_back((acc << (to_bits - bits)) & maxv);
    } else if (bits >= from_bits || ((acc << (to_bits - bits)) & maxv)) {
        return false;
    }
    return true;
}

} // anonymous namespace

std::string segwit_encode(const std::string& hrp, int witness_version,
                          const uint8_t* witness_program, size_t prog_len) {
    std::vector<uint8_t> data;
    data.push_back(witness_version);

    // Convert 8-bit to 5-bit
    if (!convert_bits(data, witness_program, prog_len, 8, 5, true))
        return "";

    // Bech32 for v0, Bech32m for v1+
    uint32_t target = (witness_version == 0) ? 1 : 0x2bc830a3;
    auto checksum = bech32_create_checksum(hrp, data, target);
    data.insert(data.end(), checksum.begin(), checksum.end());

    std::string result = hrp + "1";
    for (uint8_t d : data)
        result += BECH32_CHARSET[d];

    return result;
}

bool segwit_decode(const std::string& addr, std::string& hrp_out,
                   int& witness_version, std::vector<uint8_t>& witness_program) {
    // Find separator
    size_t pos = addr.rfind('1');
    if (pos == std::string::npos || pos == 0 || pos + 7 > addr.size())
        return false;

    hrp_out = addr.substr(0, pos);
    std::string data_part = addr.substr(pos + 1);

    // Build reverse map
    int8_t rev[128];
    std::memset(rev, -1, sizeof(rev));
    for (int i = 0; i < 32; i++)
        rev[(unsigned char)BECH32_CHARSET[i]] = (int8_t)i;

    std::vector<uint8_t> data;
    for (char c : data_part) {
        char lower = (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
        if (lower < 0 || rev[(unsigned char)lower] < 0) return false;
        data.push_back(rev[(unsigned char)lower]);
    }

    if (data.size() < 6) return false;

    witness_version = data[0];

    // Verify checksum (try both bech32 and bech32m)
    uint32_t target = (witness_version == 0) ? 1 : 0x2bc830a3;

    std::string hrp_lower = hrp_out;
    std::transform(hrp_lower.begin(), hrp_lower.end(), hrp_lower.begin(), ::tolower);

    if (!bech32_verify_checksum(hrp_lower, data, target))
        return false;

    // Remove checksum and version
    std::vector<uint8_t> payload(data.begin() + 1, data.end() - 6);

    // Convert 5-bit to 8-bit
    witness_program.clear();
    if (!convert_bits(witness_program, payload.data(), payload.size(), 5, 8, false))
        return false;

    if (witness_program.size() < 2 || witness_program.size() > 40)
        return false;
    if (witness_version == 0 && witness_program.size() != 20 && witness_program.size() != 32)
        return false;

    return true;
}
