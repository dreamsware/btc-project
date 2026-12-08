#include "wif.h"
#include "base58.h"
#include <cstring>

std::string privkey_to_wif(const uint8_t privkey[32], bool compressed, bool mainnet) {
    uint8_t buf[34];
    buf[0] = mainnet ? 0x80 : 0xEF;
    std::memcpy(buf + 1, privkey, 32);

    size_t len = 33;
    if (compressed) {
        buf[33] = 0x01;
        len = 34;
    }

    return base58check_encode(buf, len);
}

bool wif_to_privkey(const std::string& wif, uint8_t privkey[32],
                    bool* compressed, bool* mainnet) {
    uint8_t decoded[64];
    size_t len = base58check_decode(wif, decoded, sizeof(decoded));

    if (len != 33 && len != 34) return false;

    uint8_t version = decoded[0];
    if (version != 0x80 && version != 0xEF) return false;

    if (mainnet) *mainnet = (version == 0x80);

    if (len == 34) {
        if (decoded[33] != 0x01) return false;
        if (compressed) *compressed = true;
    } else {
        if (compressed) *compressed = false;
    }

    std::memcpy(privkey, decoded + 1, 32);
    return true;
}
